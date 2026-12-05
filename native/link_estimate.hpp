#pragma once

// Per-host link estimates from finished requests, and the read window sized from them.
#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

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
    static constexpr std::uint64_t throughput_floor = 64 * 1024;  // smaller bodies say little about bandwidth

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
    std::uint64_t minimum = 64 * 1024;
    std::uint64_t maximum = 2 * 1024 * 1024;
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

inline Registry& registry() {
    static Registry hosts;
    return hosts;
}
}  // namespace doujin::link
