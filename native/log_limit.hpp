#pragma once
// A limit on one repeated console message: a burst per interval prints, the rest are counted, and the next interval's
// first message reports how many were held back.
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

namespace doujin::log_limit {

struct Decision {
    bool print;
    std::uint64_t held;         // held back since the last printed message
    std::chrono::seconds over;  // how long ago that interval began
};

class Limiter {
public:
    using Clock = std::chrono::steady_clock;

    explicit Limiter(unsigned burst = 5, std::chrono::seconds interval = std::chrono::seconds(5)) :
        burst_(burst), interval_(interval) {}

    Decision allow(Clock::time_point now = Clock::now()) {
        const std::lock_guard lock(mutex_);
        ++total_;
        if (!begun_ || now - began_ >= interval_) {
            const Decision decision{true, held_, std::chrono::duration_cast<std::chrono::seconds>(begun_ ? now - began_ : Clock::duration{})};
            begun_ = true;
            began_ = now;
            printed_ = 1;
            held_ = 0;
            return decision;
        }
        if (printed_ < burst_) {
            ++printed_;
            return {true, 0, {}};
        }
        ++held_;
        return {false, 0, {}};
    }

    std::uint64_t total() const {
        const std::lock_guard lock(mutex_);
        return total_;
    }

private:
    const unsigned burst_;
    const std::chrono::seconds interval_;
    mutable std::mutex mutex_;
    Clock::time_point began_{};
    bool begun_ = false;
    unsigned printed_ = 0;
    std::uint64_t held_ = 0, total_ = 0;
};

inline std::string suffix(const Decision& decision) {
    if (!decision.held) return {};
    return " (" + std::to_string(decision.held) + " more like this in the last " + std::to_string(decision.over.count()) + " s)";
}

}  // namespace doujin::log_limit
