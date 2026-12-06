#pragma once

// Which byte ranges of one remote file were fetched, and when, so a request can tell how much of
// it was fetched before: recently (a duplicate) or long ago (a re-read after eviction). Not
// thread-safe; the owner serializes.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>

namespace doujin {

class FetchedRanges {
public:
    using Clock = std::chrono::steady_clock;
    struct Overlap {
        std::uint64_t recent = 0, older = 0;
    };

    explicit FetchedRanges(std::size_t cap = 4096) : cap_(cap) {}

    // Bytes of [first, last] fetched before `now`, split at `recent_window`.
    Overlap overlap(std::uint64_t first, std::uint64_t last, Clock::time_point now, Clock::duration recent_window) const {
        Overlap found;
        auto it = ranges_.upper_bound(first);
        if (it != ranges_.begin()) --it;
        for (; it != ranges_.end() && it->first <= last; ++it) {
            const auto lo = std::max(first, it->first), hi = std::min(last, it->second.last);
            if (lo > hi) continue;
            (now - it->second.at <= recent_window ? found.recent : found.older) += hi - lo + 1;
        }
        return found;
    }

    void add(std::uint64_t first, std::uint64_t last, Clock::time_point at) {
        if (last < first) return;
        // Cut the ranges this one covers, keeping what lies outside it.
        auto it = ranges_.upper_bound(first);
        if (it != ranges_.begin()) --it;
        while (it != ranges_.end() && it->first <= last) {
            const auto [lo, range] = *it;
            if (range.last < first) {
                ++it;
                continue;
            }
            it = ranges_.erase(it);
            if (lo < first) ranges_.emplace(lo, Range{first - 1, range.at});
            if (range.last > last) ranges_.emplace(last + 1, Range{range.last, range.at});
            it = ranges_.lower_bound(first);
        }
        auto [placed, inserted] = ranges_.emplace(first, Range{last, at});
        // Merge with touching neighbours fetched close in time.
        if (placed != ranges_.begin()) {
            const auto before = std::prev(placed);
            if (before->second.last + 1 == placed->first && close(before->second.at, at)) {
                before->second.last = placed->second.last;
                before->second.at = std::max(before->second.at, at);
                ranges_.erase(placed);
                placed = before;
            }
        }
        if (const auto after = std::next(placed);
            after != ranges_.end() && placed->second.last + 1 == after->first && close(after->second.at, at)) {
            placed->second.last = after->second.last;
            placed->second.at = std::max(after->second.at, placed->second.at);
            ranges_.erase(after);
        }
        while (ranges_.size() > cap_) forget_oldest();
    }

    std::size_t size() const { return ranges_.size(); }

private:
    struct Range {
        std::uint64_t last;
        Clock::time_point at;
    };

    static bool close(Clock::time_point a, Clock::time_point b) {
        return (a > b ? a - b : b - a) <= std::chrono::seconds(5);
    }

    void forget_oldest() {
        auto oldest = ranges_.begin();
        for (auto it = ranges_.begin(); it != ranges_.end(); ++it)
            if (it->second.at < oldest->second.at) oldest = it;
        ranges_.erase(oldest);
    }

    std::size_t cap_;
    std::map<std::uint64_t, Range> ranges_;  // by first byte; disjoint
};

}  // namespace doujin
