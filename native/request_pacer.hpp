#pragma once

// Requests to one destination at a steady pace, across threads.
#include <algorithm>
#include <chrono>
#include <mutex>
#include <string_view>
#include <thread>

namespace doujin {

class Pacer {
public:
    using Clock = std::chrono::steady_clock;

    explicit Pacer(Clock::duration interval) : interval_(interval) {}

    Clock::duration interval() const { return interval_; }

    // The start of the next free slot at or after `now`.
    Clock::time_point reserve(Clock::time_point now) {
        std::lock_guard lock(mutex_);
        const auto start = std::max(now, next_);
        next_ = start + interval_;
        return start;
    }

    void wait() { std::this_thread::sleep_until(reserve(Clock::now())); }

private:
    const Clock::duration interval_;
    std::mutex mutex_;
    Clock::time_point next_{};
};

inline constexpr int site_requests_per_second = 6;

inline Pacer& site_pacer() {
    static Pacer pacer(std::chrono::duration_cast<Pacer::Clock::duration>(std::chrono::seconds(1)) /
                       site_requests_per_second);
    return pacer;
}

// The site's image files (/thumbs/, /covers/) keep their own lane.
inline constexpr int image_requests_per_second = 100;

inline Pacer& image_pacer() {
    static Pacer pacer(std::chrono::duration_cast<Pacer::Clock::duration>(std::chrono::seconds(1)) /
                       image_requests_per_second);
    return pacer;
}

inline bool site_image(std::string_view url) {
    constexpr std::string_view origin = "https://doujinstyle.com/";
    if (!url.starts_with(origin)) return false;
    const auto path = url.substr(origin.size());
    if (path.find("..") != path.npos || path.find_first_of("?#") != path.npos) return false;
    return path.starts_with("thumbs/") || path.starts_with("covers/");
}
}  // namespace doujin
