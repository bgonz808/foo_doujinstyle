#pragma once

// Playback heal requests coalesced into one worker run per disc image (owner direction
// 2026-12-04: playback heals the reference library). Points are learned in bursts - a track's
// start located, then its end learned when it closes - so a request waits until its key (the
// image's saved map) has been quiet for the settle delay; the latest request for a key wins and
// settled keys go out oldest first. Pending keys are capped: past it the oldest is dropped (its
// next playback signals it again; nothing is lost from the catalog).
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace doujin::heal {

template <class Request>
class Settle {
public:
    using Clock = std::chrono::steady_clock;

    explicit Settle(Clock::duration delay, std::size_t cap = 64) : delay_(delay), cap_(cap) {}

    void signal(std::string key, Request request, Clock::time_point now) {
        pending_.insert_or_assign(std::move(key), Pending{std::move(request), now + delay_});
        while (pending_.size() > cap_) pending_.erase(oldest(pending_));
    }

    // The settled request due first, removed; nullopt while none has been quiet long enough.
    std::optional<Request> take(Clock::time_point now) {
        const auto first = oldest(pending_);
        if (first == pending_.end() || first->second.due > now) return std::nullopt;
        auto request = std::move(first->second.request);
        pending_.erase(first);
        return request;
    }

    std::optional<Clock::time_point> next_due() const {
        const auto first = oldest(pending_);
        if (first == pending_.end()) return std::nullopt;
        return first->second.due;
    }

    bool empty() const { return pending_.empty(); }
    void clear() { pending_.clear(); }

private:
    struct Pending {
        Request request;
        Clock::time_point due;
    };

    template <class Map>
    static auto oldest(Map& pending) {
        auto first = pending.begin();
        for (auto at = pending.begin(); at != pending.end(); ++at)
            if (at->second.due < first->second.due) first = at;
        return first;
    }

    Clock::duration delay_;
    std::size_t cap_;
    std::map<std::string, Pending> pending_;
};

}  // namespace doujin::heal
