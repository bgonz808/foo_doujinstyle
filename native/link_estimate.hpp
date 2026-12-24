#pragma once

// Per-host link estimates from finished requests, and the read window sized from them.
#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include "units.hpp"

namespace doujin::link {

struct Sample {
    bool new_connection;
    double first_byte_seconds;
    double transfer_seconds;  // first byte to last
    std::uint64_t bytes;
};

class Estimate {
public:
    static constexpr double default_weight = 0.25;
    static constexpr std::uint64_t throughput_floor = units::kibi{64};  // smaller bodies say little about bandwidth

    explicit Estimate(double weight = default_weight) : weight_(weight) {}

    void record(const Sample& sample) {
        auto& first = sample.new_connection ? first_new_ : first_reused_;
        blend(first, sample.first_byte_seconds);
        if (sample.bytes >= throughput_floor && sample.transfer_seconds > 0)
            blend(sample.new_connection ? throughput_new_ : throughput_reused_,
                  static_cast<double>(sample.bytes) / sample.transfer_seconds);
    }

    std::optional<double> first_byte(bool new_connection) const {
        return new_connection ? first_new_ : first_reused_;
    }
    // Bytes per second once data flows; new connections ramp up (TCP slow start), reused ones are warm.
    std::optional<double> throughput(bool new_connection) const {
        return new_connection ? throughput_new_ : throughput_reused_;
    }

private:
    void blend(std::optional<double>& value, double sample) const {
        value = value ? *value + weight_ * (sample - *value) : sample;
    }

    double weight_;
    std::optional<double> first_new_, first_reused_, throughput_new_, throughput_reused_;
};

struct Policy {
    double target_seconds = 1.5;
    double setup_share = 0.2;
    std::uint64_t minimum = units::kibi{64};
    std::uint64_t maximum = units::mebi{2};
};

// Setup at most `setup_share` of a request, finished within `target_seconds`; the target wins.
inline std::optional<std::uint64_t> window(const Estimate& estimate, bool new_connection, const Policy& policy) {
    auto rate = estimate.throughput(new_connection);
    if (!rate) rate = estimate.throughput(!new_connection);
    auto first = estimate.first_byte(new_connection);
    if (!first) first = estimate.first_byte(!new_connection);
    if (!rate || !first) return std::nullopt;
    const auto amortised = *rate * *first * (1.0 / policy.setup_share - 1.0);
    const auto in_time = *rate * policy.target_seconds;
    const auto size = std::min(amortised, in_time);
    return std::clamp(static_cast<std::uint64_t>(size), policy.minimum, policy.maximum);
}

// How far a start or seek read reaches: what was asked plus the bytes that arrive faster than
// `share` of another round trip would take, ending on a block boundary; at most `maximum` (on a
// block edge), never less than asked. With no estimate yet, to the end of the block.
inline std::uint64_t reach(const Estimate& estimate, bool new_connection, std::uint64_t at, std::uint64_t wanted,
                           std::uint64_t block, std::uint64_t maximum, double share = 1.0) {
    block = std::max<std::uint64_t>(block, 1);
    auto rate = estimate.throughput(new_connection);
    if (!rate) rate = estimate.throughput(!new_connection);
    auto first = estimate.first_byte(new_connection);
    if (!first) first = estimate.first_byte(!new_connection);
    const auto extra = rate && first ? static_cast<std::uint64_t>(std::max(0.0, *rate * *first * share)) : 0;
    const auto end = (at + wanted + extra + block - 1) / block * block;
    const auto limit = std::max(at + wanted, (at + maximum) / block * block);
    return std::min(end, limit) - at;
}


// What the link itself explains of something that took `requests` requests and `bytes` bytes: each request's wait
// for its first byte (the first on a new connection when `new_connection`, the rest on the open one), and the bytes
// at the measured rate. Nothing when the host has no estimate yet. What it does not explain is ours: decoding,
// waiting on another reader, looking a link up.
inline std::optional<double> explained_seconds(const Estimate& estimate, bool new_connection, unsigned requests,
                                               std::uint64_t bytes) {
    if (!requests) return 0.0;
    auto open = estimate.first_byte(false);
    auto fresh = estimate.first_byte(true);
    if (!open) open = fresh;
    if (!fresh) fresh = open;
    auto rate = estimate.throughput(new_connection);
    if (!rate) rate = estimate.throughput(!new_connection);
    if (!open || !fresh) return std::nullopt;
    const auto waits = (new_connection ? *fresh : *open) + (requests - 1) * *open;
    return waits + (rate && *rate > 0 ? static_cast<double>(bytes) / *rate : 0.0);
}

// What a start needs in hand so that its audio lasts until more can arrive: the wait for the next request's first
// byte and for `next_request` bytes of it, a margin, and that much audio at the track's bitrate after its header.
struct Runway {
    double wait_seconds;
    std::uint64_t bytes;
};
inline std::optional<Runway> runway(const Estimate& estimate, bool new_connection, std::uint32_t kbps, std::uint64_t header,
                                    std::uint64_t next_request = units::kibi{128}, double margin_seconds = 0.5) {
    const auto wait = explained_seconds(estimate, new_connection, 1, next_request);
    if (!wait || !kbps) return std::nullopt;
    const auto audio = static_cast<double>(kbps) * 1000.0 / 8.0 * (*wait + margin_seconds);
    return Runway{*wait, header + static_cast<std::uint64_t>(audio)};
}

class Registry {
public:
    void record(const std::string& host, const Sample& sample, double weight = Estimate::default_weight) {
        std::lock_guard lock(mutex_);
        hosts_.try_emplace(host, weight).first->second.record(sample);
    }
    Estimate estimate(const std::string& host) const {
        std::lock_guard lock(mutex_);
        const auto found = hosts_.find(host);
        return found == hosts_.end() ? Estimate{} : found->second;
    }
    std::map<std::string, Estimate> all() const {
        std::lock_guard lock(mutex_);
        return hosts_;
    }

private:
    mutable std::mutex mutex_;
    std::map<std::string, Estimate> hosts_;
};

// Which service each server (the per-host gate's key) belongs to, learned from the session that sent a request to it:
// a hoster's page or API requests are its front end, its content ranges its downloads; a server no hoster's session
// used is its own origin. No domain lists.
class Origins {
public:
    struct Seen {
        std::string origin;
        bool content = false;
    };
    void note(const std::string& server, const std::string& origin, bool content) {
        std::lock_guard lock(mutex_);
        servers_[server] = {origin.empty() ? server : origin, content};
    }
    std::string origin_of(const std::string& server) const {
        std::lock_guard lock(mutex_);
        const auto found = servers_.find(server);
        return found == servers_.end() ? server : found->second.origin;
    }
    std::map<std::string, Seen> all() const {
        std::lock_guard lock(mutex_);
        return servers_;
    }

private:
    mutable std::mutex mutex_;
    std::map<std::string, Seen> servers_;
};

inline Origins& origins() {
    static Origins servers;
    return servers;
}

inline Registry& registry() {
    static Registry hosts;
    return hosts;
}
}  // namespace doujin::link
