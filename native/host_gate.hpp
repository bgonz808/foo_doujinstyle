#pragma once

// Connections per host: a cap per host key that halves when the host asks us to slow down (429, or 503
// with Retry-After) and grows back by one per success. Times are seconds on one steady clock.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>
#include <string_view>

namespace doujin::host {

struct Settings {
    std::size_t connections = 8;  // per host key
    double min_backoff = 2;       // seconds, when the host gave no Retry-After
    double max_backoff = 120;
};

// Retry-After as delay-seconds (RFC 9110 10.2.3); none for an HTTP-date or anything else.
inline std::optional<double> retry_after_seconds(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    if (value.empty() || value.size() > 9) return std::nullopt;
    double seconds = 0;
    for (const char c : value) {
        if (c < '0' || c > '9') return std::nullopt;
        seconds = seconds * 10 + (c - '0');
    }
    return seconds;
}

class Gate {
public:
    explicit Gate(Settings settings = {}) : settings_(settings) {}

    void configure(const Settings& settings) {
        {
            std::lock_guard lock(mutex_);
            settings_ = settings;
            for (auto& [key, host] : hosts_) host.limit = std::min(host.limit, settings_.connections);
        }
        changed_.notify_all();
    }

    // Seconds on the steady clock every time here is measured on.
    static double now() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // Takes a slot, asleep until one can be had: a slot frees, the host's delay ends, or `grace` seconds have
    // passed (then past the cap, never past the host's delay). False when a stop request ended the wait.
    bool acquire(const std::string& key, const std::stop_token& stop, double grace = 5) {
        std::unique_lock lock(mutex_);
        const auto began = now();
        const auto free = [&] {
            const auto at = now();
            const auto& host = state(key);
            return at >= host.resume_at && (host.open < host.limit || at - began >= grace);
        };
        while (!free()) {
            const auto at = now();
            const auto resume = state(key).resume_at;
            const auto until = at < resume ? resume : began + grace;
            changed_.wait_for(lock, stop, std::chrono::duration<double>(until - at), free);
            if (stop.stop_requested() && !free()) return false;
        }
        ++state(key).open;
        return true;
    }

    // `over_cap`: the caller has waited long enough to go past the cap (never past the host's delay).
    bool try_acquire(const std::string& key, double now, bool over_cap = false) {
        std::lock_guard lock(mutex_);
        auto& host = state(key);
        if (now < host.resume_at || (host.open >= host.limit && !over_cap)) return false;
        ++host.open;
        return true;
    }

    void release(const std::string& key) {
        {
            std::lock_guard lock(mutex_);
            auto& host = state(key);
            if (host.open) --host.open;
        }
        changed_.notify_all();
    }

    void rate_limited(const std::string& key, std::optional<double> retry_after, double now) {
        std::lock_guard lock(mutex_);
        auto& host = state(key);
        host.limit = std::max<std::size_t>(1, host.limit / 2);
        if (retry_after) {
            host.resume_at = now + std::min(*retry_after, settings_.max_backoff);
            return;
        }
        host.backoff = host.backoff > 0 ? std::min(host.backoff * 2, settings_.max_backoff) : settings_.min_backoff;
        host.resume_at = now + host.backoff;
    }

    void succeeded(const std::string& key) {
        {
            std::lock_guard lock(mutex_);
            auto& host = state(key);
            host.limit = std::min(host.limit + 1, settings_.connections);
            host.backoff = 0;
        }
        changed_.notify_all();
    }

    std::size_t limit(const std::string& key) {
        std::lock_guard lock(mutex_);
        return state(key).limit;
    }

    // Each host's requests in flight, current limit and seconds of back-off left (the Live page).
    struct Seen {
        std::string key;
        std::size_t open = 0, limit = 0;
        double waiting = 0;
    };
    std::vector<Seen> snapshot(double now) {
        std::lock_guard lock(mutex_);
        std::vector<Seen> out;
        out.reserve(hosts_.size());
        for (const auto& [key, host] : hosts_) out.push_back({key, host.open, host.limit, std::max(0.0, host.resume_at - now)});
        return out;
    }

    // Seconds until the host takes new requests again (0 when it does).
    double waiting(const std::string& key, double now) {
        std::lock_guard lock(mutex_);
        return std::max(0.0, state(key).resume_at - now);
    }

private:
    struct Host {
        std::size_t limit = 0, open = 0;
        double backoff = 0, resume_at = 0;
    };

    Host& state(const std::string& key) {
        auto [found, added] = hosts_.try_emplace(key);
        if (added) found->second.limit = settings_.connections;
        return found->second;
    }

    std::mutex mutex_;
    std::condition_variable_any changed_;  // a slot may now be had: a release, a raised limit, new settings
    Settings settings_;
    std::map<std::string, Host> hosts_;
};

inline Gate& gate() {
    static Gate shared;
    return shared;
}

}  // namespace doujin::host
