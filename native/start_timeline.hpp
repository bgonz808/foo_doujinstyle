#pragma once

// A start's timeline (owner decisions 2026-12-05): the whole list of things that happened on the way
// to first audio - stages, requests, waits - with when each began (since playback was asked for) and
// how long it took. The component fills one per file or CUE start; the starts list shows and copies
// the selected start's timeline. Portable.
#include "trace_time.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace doujin::timeline {

struct Event {
    std::uint64_t at_us;    // since playback was asked for
    std::uint64_t took_us;  // how long it took
    std::string what;
};

class Trace {
public:
    static constexpr std::size_t most = 256;  // events kept per start; the rest are counted

    void add(std::uint64_t at_us, std::uint64_t took_us, std::string what) {
        if (events_.size() < most) events_.push_back({at_us, took_us, std::move(what)});
        else ++dropped_;
    }
    const std::vector<Event>& events() const { return events_; }
    std::size_t dropped() const { return dropped_; }
    bool empty() const { return events_.empty(); }

    // One line an event, in the order they began: "+22.600 s<TAB>59.4 s<TAB>audio decoder open".
    std::string text() const {
        auto ordered = events_;
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const Event& a, const Event& b) { return a.at_us < b.at_us; });
        std::string text;
        for (const auto& event : ordered) {
            char at[32];
            std::snprintf(at, sizeof at, "+%.3f s", static_cast<double>(event.at_us) / 1e6);
            text += std::string(at) + '\t' + trace_duration(static_cast<double>(event.took_us) / 1e6) + '\t' +
                    event.what + '\n';
        }
        if (dropped_) text += "(" + std::to_string(dropped_) + " more events not kept)\n";
        return text;
    }

private:
    std::vector<Event> events_;
    std::size_t dropped_ = 0;
};

// The latest timelines, under rising ids (0 is none).
class Book {
public:
    static constexpr std::size_t kept = 64;

    std::uint32_t keep(Trace trace) {
        std::lock_guard lock(mutex_);
        const auto id = ++last_;
        traces_.emplace_back(id, std::move(trace));
        while (traces_.size() > kept) traces_.pop_front();
        return id;
    }
    std::optional<Trace> find(std::uint32_t id) const {
        std::lock_guard lock(mutex_);
        for (const auto& [kept_id, trace] : traces_)
            if (kept_id == id) return trace;
        return std::nullopt;
    }

private:
    mutable std::mutex mutex_;
    std::deque<std::pair<std::uint32_t, Trace>> traces_;
    std::uint32_t last_ = 0;
};

// The session's timelines (component and starts list).
inline Book& book() {
    static Book timelines;
    return timelines;
}
}  // namespace doujin::timeline
