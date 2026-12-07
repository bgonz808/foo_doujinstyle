#pragma once
// Fetched bytes kept for tracks open for playback (the open-track tier): one budget for them all, handed out in
// order: open tracks by when they opened (the playing one, then the next one opened early for gapless playback),
// then closed tracks for a grace period, the most recently closed first. Each gets at most its own size. A track is
// one entry however many readers open it; it closes when the last one does. Thread-safe.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "units.hpp"

namespace doujin {

class OpenTracks {
public:
    using Clock = std::chrono::steady_clock;
    struct Grant {
        std::string key;
        std::uint64_t bytes = 0;
        bool open = true;  // false: closed, within its grace period
    };

    OpenTracks() : OpenTracks(units::mebi{128}, std::chrono::seconds(60)) {}
    OpenTracks(std::uint64_t budget, std::chrono::seconds grace) : budget_(budget), grace_(grace) {}

    void open(const std::string& key, std::uint64_t size) {
        const std::lock_guard lock(mutex_);
        auto found = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.key == key; });
        if (found == entries_.end()) {
            entries_.push_back({key, size, 0, 0, {}});
            found = std::prev(entries_.end());
        }
        if (!found->opens++) found->order = ++order_;  // opened again: after the tracks already open
        found->size = size;
    }

    void close(const std::string& key, Clock::time_point now) {
        const std::lock_guard lock(mutex_);
        for (auto& entry : entries_)
            if (entry.key == key && entry.opens && !--entry.opens) entry.closed = now;
    }

    // What each track may keep now; closed tracks past their grace are forgotten.
    std::vector<Grant> grants(Clock::time_point now) {
        const std::lock_guard lock(mutex_);
        std::erase_if(entries_, [&](const Entry& entry) { return !entry.opens && now - entry.closed >= grace_; });
        std::vector<const Entry*> order;
        order.reserve(entries_.size());
        for (const auto& entry : entries_) order.push_back(&entry);
        std::sort(order.begin(), order.end(), [](const Entry* a, const Entry* b) {
            if (bool(a->opens) != bool(b->opens)) return a->opens > b->opens;
            return a->opens ? a->order < b->order : a->closed > b->closed;
        });
        std::vector<Grant> out;
        out.reserve(order.size());
        auto left = budget_;
        for (const auto* entry : order) {
            const auto bytes = std::min(entry->size, left);
            left -= bytes;
            out.push_back({entry->key, bytes, entry->opens > 0});
        }
        return out;
    }

    // When the next closed track's grace ends.
    std::optional<Clock::time_point> next_expiry() const {
        const std::lock_guard lock(mutex_);
        std::optional<Clock::time_point> next;
        for (const auto& entry : entries_)
            if (!entry.opens && (!next || entry.closed + grace_ < *next)) next = entry.closed + grace_;
        return next;
    }

    std::uint64_t budget() const { return budget_; }

private:
    struct Entry {
        std::string key;
        std::uint64_t size = 0;
        unsigned opens = 0;
        std::uint64_t order = 0;  // when it was last opened, among opens
        Clock::time_point closed{};
    };

    const std::uint64_t budget_;
    const std::chrono::seconds grace_;
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
    std::uint64_t order_ = 0;
};

}  // namespace doujin
