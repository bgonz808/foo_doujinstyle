#pragma once

// What happened on the way to a start's first audio.
#include "trace_time.hpp"
#include <algorithm>
#include <chrono>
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
    std::uint64_t took_us;
    std::string what;
};

class Trace {
public:
    static constexpr std::size_t most = 256;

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

// Work a start's thread did that stage times alone do not show: decompressor (re)starts, from a restore point or
// the member's start; bytes inflated and the nanoseconds it took; bytes handed to the decoder, in how many reads.
struct Work {
    std::uint64_t restarts = 0, inflated = 0, inflate_ns = 0, delivered = 0, reads = 0, read_ns = 0;
    Work operator-(const Work& earlier) const {
        return {restarts - earlier.restarts, inflated - earlier.inflated, inflate_ns - earlier.inflate_ns,
                delivered - earlier.delivered, reads - earlier.reads, read_ns - earlier.read_ns};
    }
};

inline thread_local Work* current_work = nullptr;

// Counts into `work` on this thread while it lives (the plugin opens one while a start is pending).
class WorkScope {
public:
    explicit WorkScope(Work* work) : previous_(std::exchange(current_work, work)) {}
    ~WorkScope() { current_work = previous_; }
    WorkScope(const WorkScope&) = delete;
    WorkScope& operator=(const WorkScope&) = delete;

private:
    Work* previous_;
};

inline bool counting() { return current_work != nullptr; }
inline void note_restart() {
    if (auto* work = current_work) ++work->restarts;
}
inline void note_inflate(std::uint64_t bytes, std::uint64_t nanoseconds) {
    if (auto* work = current_work) {
        work->inflated += bytes;
        work->inflate_ns += nanoseconds;
    }
}
// One read call of the decoder's: the bytes it got and the nanoseconds spent inside the call.
inline void note_delivered(std::uint64_t bytes, std::uint64_t nanoseconds) {
    if (auto* work = current_work) {
        work->delivered += bytes;
        ++work->reads;
        work->read_ns += nanoseconds;
    }
}

// Times one read call while a start is pending on this thread; done() counts its bytes and time.
class ReadTimer {
public:
    ReadTimer() : began_(counting() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
    void done(std::uint64_t bytes) const {
        if (counting())
            note_delivered(bytes, static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() - began_).count()));
    }

private:
    std::chrono::steady_clock::time_point began_;
};

// 1204 -> "1,204".
inline std::string grouped(std::uint64_t value) {
    auto text = std::to_string(value);
    for (auto at = text.size(); at > 3; at -= 3) text.insert(at - 3, 1, ',');
    return text;
}

// " · read 96 KiB in 12 reads (51.0 µs) · inflated 2.1 MiB in 9.80 ms · 2 restarts"; empty when nothing was counted.
inline std::string work_text(const Work& work) {
    std::string text;
    if (work.delivered || work.reads)
        text += " \xc2\xb7 read " + iec_label(static_cast<double>(work.delivered)) + " in " + grouped(work.reads) +
                (work.reads == 1 ? " read" : " reads") + " (" + trace_duration(static_cast<double>(work.read_ns) / 1e9) + ")";
    if (work.inflated)
        text += " \xc2\xb7 inflated " + iec_label(static_cast<double>(work.inflated)) + " in " +
                trace_duration(static_cast<double>(work.inflate_ns) / 1e9);
    if (work.restarts) text += " \xc2\xb7 " + std::to_string(work.restarts) + (work.restarts == 1 ? " restart" : " restarts");
    return text;
}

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

inline Book& book() {
    static Book timelines;
    return timelines;
}
}  // namespace doujin::timeline
