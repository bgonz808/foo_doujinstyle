#pragma once

// A host whose reused connections stall gets a new connection per request for the session.
#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <mutex>
#include <string>

namespace doujin::connection_reuse {

inline constexpr double stall_floor_seconds = 5.0;  // shorter waits are not worth a new handshake
inline constexpr double stall_ratio = 4.0;          // ... nor are waits close to a new connection's

class Health {
public:
    // True only for the request that turned reuse off.
    bool record(bool new_connection, double seconds) {
        if (new_connection) {
            recent_[next_++ % recent_.size()] = seconds;
            count_ = std::min(count_ + 1, recent_.size());
            return false;
        }
        if (!reuse_ || !count_) return false;
        if (seconds < std::max(stall_floor_seconds, stall_ratio * new_median())) return false;
        reuse_ = false;
        stalled_ = seconds;
        return true;
    }
    bool reuse() const { return reuse_; }
    // The median of the latest new-connection times (0 before any).
    double new_median() const {
        if (!count_) return 0;
        auto times = recent_;
        const auto middle = times.begin() + static_cast<std::ptrdiff_t>(count_ / 2);
        std::nth_element(times.begin(), middle, times.begin() + static_cast<std::ptrdiff_t>(count_));
        return *middle;
    }
    double stalled_seconds() const { return stalled_; }  // the stall that decided (0 while reusing)

private:
    std::array<double, 16> recent_{};
    std::size_t next_ = 0, count_ = 0;
    bool reuse_ = true;
    double stalled_ = 0;
};

class Registry {
public:
    bool record(const std::string& host, bool new_connection, double seconds) {
        std::lock_guard lock(mutex_);
        return hosts_[host].record(new_connection, seconds);
    }
    bool reuse(const std::string& host) const {
        std::lock_guard lock(mutex_);
        const auto found = hosts_.find(host);
        return found == hosts_.end() || found->second.reuse();
    }
    Health health(const std::string& host) const {
        std::lock_guard lock(mutex_);
        const auto found = hosts_.find(host);
        return found == hosts_.end() ? Health{} : found->second;
    }

private:
    mutable std::mutex mutex_;
    std::map<std::string, Health> hosts_;
};

inline Registry& registry() {
    static Registry hosts;
    return hosts;
}
}  // namespace doujin::connection_reuse
