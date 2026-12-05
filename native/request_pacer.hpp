#pragma once

// Requests to one destination, spaced out (owner decisions 2026-12-05): a steady pace instead of
// bursts. reserve() hands each caller the next free slot - at once after a quiet spell, otherwise one
// interval after the previous slot - across threads; wait() sleeps until it. DoujinStyle's pace is
// shared by every request the worker sends it: search pages, release pages and download-link
// requests, from every thread.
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

// At most this many requests a second to DoujinStyle (owner decision 2026-12-05: "6 per second
// burst is admissible").
inline constexpr int site_requests_per_second = 6;

inline Pacer& site_pacer() {
    static Pacer pacer(std::chrono::duration_cast<Pacer::Clock::duration>(std::chrono::seconds(1)) /
                       site_requests_per_second);
    return pacer;
}

// The site's image files (/thumbs/, /covers/) keep their own lane (owner, 2026-12-05: a search page's
// 20 covers load in a fifth of a second in a browser - "1/5 of a second for 20 is 100 per second").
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
