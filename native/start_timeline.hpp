#pragma once

// What happened on the way to a start's first audio.
#include "trace_time.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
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
    std::size_t memory_bytes() const {
        std::size_t held = events_.capacity() * sizeof(Event);
        for (const auto& event : events_) held += event.what.capacity();
        return held;
    }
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

// Work done for a start that stage times alone do not show: decompressor (re)starts, from a restore point or
// the member's start; bytes inflated and the nanoseconds it took; the decoder's read calls (bytes, time, sizes by
// power of two, and those served straight from memory); waits on another reader of the same track; memory newly
// asked of the system.
struct Work {
    static constexpr std::size_t size_buckets = 33;  // std::bit_width of a read's size
    std::uint64_t restarts = 0, inflated = 0, inflate_ns = 0, delivered = 0, reads = 0, read_ns = 0, waits = 0,
                  wait_ns = 0, memory_reads = 0, memory_ns = 0, restored = 0, new_memory = 0,
                  restored_sticky = 0, start_cache = 0, archive_read = 0;
    std::array<std::uint64_t, size_buckets> sizes{};
    Work operator-(const Work& earlier) const {
        auto diff = *this;
        diff.restarts -= earlier.restarts;
        diff.inflated -= earlier.inflated;
        diff.inflate_ns -= earlier.inflate_ns;
        diff.delivered -= earlier.delivered;
        diff.reads -= earlier.reads;
        diff.read_ns -= earlier.read_ns;
        diff.waits -= earlier.waits;
        diff.wait_ns -= earlier.wait_ns;
        diff.memory_reads -= earlier.memory_reads;
        diff.memory_ns -= earlier.memory_ns;
        diff.restored -= earlier.restored;
        diff.restored_sticky -= earlier.restored_sticky;
        diff.start_cache -= earlier.start_cache;
        diff.archive_read -= earlier.archive_read;
        diff.new_memory -= earlier.new_memory;
        for (std::size_t bucket = 0; bucket < size_buckets; ++bucket) diff.sizes[bucket] -= earlier.sizes[bucket];
        return diff;
    }
};

// A start's Work, counted from every thread that reads for it until the start ends.
class Tally : public std::enable_shared_from_this<Tally> {
public:
    void restart(bool from_point) {
        restarts_.fetch_add(1, std::memory_order_relaxed);
        if (from_point) restored_.fetch_add(1, std::memory_order_relaxed);
    }
    void allocate(std::uint64_t bytes) { new_memory_.fetch_add(bytes, std::memory_order_relaxed); }
    void sticky_restore() { restored_sticky_.fetch_add(1, std::memory_order_relaxed); }
    void serve(std::uint64_t bytes) { start_cache_.fetch_add(bytes, std::memory_order_relaxed); }
    void read_archive(std::uint64_t bytes) { archive_read_.fetch_add(bytes, std::memory_order_relaxed); }
    void inflate(std::uint64_t bytes, std::uint64_t nanoseconds) {
        inflated_.fetch_add(bytes, std::memory_order_relaxed);
        inflate_ns_.fetch_add(nanoseconds, std::memory_order_relaxed);
    }
    void deliver(std::uint64_t bytes, std::uint64_t nanoseconds, bool from_memory) {
        delivered_.fetch_add(bytes, std::memory_order_relaxed);
        reads_.fetch_add(1, std::memory_order_relaxed);
        read_ns_.fetch_add(nanoseconds, std::memory_order_relaxed);
        sizes_[std::min<std::size_t>(std::bit_width(bytes), Work::size_buckets - 1)].fetch_add(1, std::memory_order_relaxed);
        if (from_memory) {
            memory_reads_.fetch_add(1, std::memory_order_relaxed);
            memory_ns_.fetch_add(nanoseconds, std::memory_order_relaxed);
        }
    }
    void wait(std::uint64_t nanoseconds) {
        waits_.fetch_add(1, std::memory_order_relaxed);
        wait_ns_.fetch_add(nanoseconds, std::memory_order_relaxed);
    }
    Work snapshot() const {
        Work work;
        work.restarts = restarts_.load(std::memory_order_relaxed);
        work.inflated = inflated_.load(std::memory_order_relaxed);
        work.inflate_ns = inflate_ns_.load(std::memory_order_relaxed);
        work.delivered = delivered_.load(std::memory_order_relaxed);
        work.reads = reads_.load(std::memory_order_relaxed);
        work.read_ns = read_ns_.load(std::memory_order_relaxed);
        work.waits = waits_.load(std::memory_order_relaxed);
        work.wait_ns = wait_ns_.load(std::memory_order_relaxed);
        work.memory_reads = memory_reads_.load(std::memory_order_relaxed);
        work.memory_ns = memory_ns_.load(std::memory_order_relaxed);
        work.restored = restored_.load(std::memory_order_relaxed);
        work.restored_sticky = restored_sticky_.load(std::memory_order_relaxed);
        work.start_cache = start_cache_.load(std::memory_order_relaxed);
        work.archive_read = archive_read_.load(std::memory_order_relaxed);
        work.new_memory = new_memory_.load(std::memory_order_relaxed);
        for (std::size_t bucket = 0; bucket < Work::size_buckets; ++bucket)
            work.sizes[bucket] = sizes_[bucket].load(std::memory_order_relaxed);
        return work;
    }
    void close() { open_.store(false, std::memory_order_relaxed); }
    bool open() const { return open_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> restarts_{0}, inflated_{0}, inflate_ns_{0}, delivered_{0}, reads_{0}, read_ns_{0},
        waits_{0}, wait_ns_{0}, memory_reads_{0}, memory_ns_{0}, restored_{0}, new_memory_{0}, restored_sticky_{0},
        start_cache_{0}, archive_read_{0};
    std::array<std::atomic<std::uint64_t>, Work::size_buckets> sizes_{};
    std::atomic<bool> open_{true};
};

inline thread_local Tally* current_tally = nullptr;

// Counts into `tally` on this thread while it lives (the plugin opens one while a start is pending).
class WorkScope {
public:
    explicit WorkScope(Tally* tally) : previous_(std::exchange(current_tally, tally)) {}
    ~WorkScope() { current_tally = previous_; }
    WorkScope(const WorkScope&) = delete;
    WorkScope& operator=(const WorkScope&) = delete;

private:
    Tally* previous_;
};

// The start a reader opened now reads for; empty outside a start.
inline std::shared_ptr<Tally> started_by() { return current_tally ? current_tally->weak_from_this().lock() : nullptr; }

// Counts this thread's work for the start a reader was opened under, while that start is pending.
class Following {
public:
    explicit Following(const std::shared_ptr<Tally>& tally) : scope_(tally && tally->open() ? tally.get() : current_tally) {}

private:
    WorkScope scope_;
};

inline bool counting() { return current_tally && current_tally->open(); }

// The whole session's work, every thread, with or without a start pending (the Live page).
inline Tally& session() {
    static Tally tally;
    return tally;
}

// A decompressor (re)started, from the member's start or from a restore point.
inline void note_restart(bool from_point = false) {
    session().restart(from_point);
    if (counting()) current_tally->restart(from_point);
}
// A restart from a sticky cursor of the archive cursor cache (where a decoder jumped), not a grid one.
inline void note_sticky_restore() {
    session().sticky_restore();
    if (counting()) current_tally->sticky_restore();
}
// Bytes the start cache served.
inline void note_start_cache(std::uint64_t bytes) {
    session().serve(bytes);
    if (counting()) current_tally->serve(bytes);
}
// Archive bytes read for the start, held already or not, on whichever thread works for it.
inline void note_archive_read(std::uint64_t bytes) {
    if (counting()) current_tally->read_archive(bytes);
}
// Memory newly asked of the system (not reused).
inline void note_new_memory(std::uint64_t bytes) {
    session().allocate(bytes);
    if (counting()) current_tally->allocate(bytes);
}
inline void note_inflate(std::uint64_t bytes, std::uint64_t nanoseconds) {
    session().inflate(bytes, nanoseconds);
    if (counting()) current_tally->inflate(bytes, nanoseconds);
}
// One read call of the decoder's: the bytes it got, the nanoseconds spent inside the call, and whether the bytes
// came straight from memory (no inflating, waiting or fetching).
inline void note_delivered(std::uint64_t bytes, std::uint64_t nanoseconds, bool from_memory = false) {
    session().deliver(bytes, nanoseconds, from_memory);
    if (counting()) current_tally->deliver(bytes, nanoseconds, from_memory);
}
// A wait for another reader of the same track to let go of its decompressor.
inline void note_wait(std::uint64_t nanoseconds) {
    session().wait(nanoseconds);
    if (counting()) current_tally->wait(nanoseconds);
}

// Times one read call while a start is pending on this thread; done() counts its bytes and time.
class ReadTimer {
public:
    ReadTimer() : began_(std::chrono::steady_clock::now()) {}
    void done(std::uint64_t bytes, bool from_memory = false) const {
        note_delivered(bytes,
                       static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now() - began_).count()),
                       from_memory);
    }

private:
    std::chrono::steady_clock::time_point began_;
};

// " of 4 KiB-16 KiB": from the power of two below the smallest read to the one above the largest; empty for one read.
inline std::string size_range(const Work& work) {
    if (work.reads < 2) return {};
    std::optional<std::size_t> low, high;
    for (std::size_t bucket = 0; bucket < Work::size_buckets; ++bucket)
        if (work.sizes[bucket]) {
            if (!low) low = bucket;
            high = bucket;
        }
    if (!low || !high) return {};
    const double from = *low ? std::ldexp(1.0, static_cast<int>(*low) - 1) : 0.0;
    return " of " + iec_label(from) + "-" + iec_label(std::ldexp(1.0, static_cast<int>(*high)));
}

// 1204 -> "1,204".
inline std::string grouped(std::uint64_t value) {
    auto text = std::to_string(value);
    for (auto at = text.size(); at > 3; at -= 3) text.insert(at - 3, 1, ',');
    return text;
}

// " · read 96 KiB in 12 reads (51.0 µs) · inflated 2.1 MiB in 9.80 ms · 2 restarts"; empty when nothing was counted.
inline std::string work_text(const Work& work) {
    std::string text;
    if (work.delivered || work.reads) {
        text += " \xc2\xb7 read " + iec_label(static_cast<double>(work.delivered)) + " in " + grouped(work.reads) +
                (work.reads == 1 ? " read" : " reads") + size_range(work) + " (" +
                trace_duration(static_cast<double>(work.read_ns) / 1e9);
        if (work.memory_reads)
            text += "; " + grouped(work.memory_reads) + " from memory in " +
                    trace_duration(static_cast<double>(work.memory_ns) / 1e9);
        text += ')';
    }
    if (work.start_cache) text += " \xc2\xb7 " + iec_label(static_cast<double>(work.start_cache)) + " from the start cache";
    if (work.inflated)
        text += " \xc2\xb7 inflated " + iec_label(static_cast<double>(work.inflated)) + " in " +
                trace_duration(static_cast<double>(work.inflate_ns) / 1e9);
    if (work.restarts) {
        text += " \xc2\xb7 " + grouped(work.restarts) + (work.restarts == 1 ? " restart" : " restarts");
        if (work.restored) {
            const auto sticky = std::min(work.restored_sticky, work.restored), grid = work.restored - sticky;
            text += work.restored == work.restarts ? std::string(" from ") : ", " + grouped(work.restored) + " from ";
            text += !grid    ? (sticky == 1 ? std::string("a sticky cursor") : std::string("sticky cursors"))
                  : !sticky ? (grid == 1 ? std::string("a grid cursor") : std::string("grid cursors"))
                            : "cursors (" + grouped(sticky) + " sticky, " + grouped(grid) + " grid)";
        }
    }
    if (work.waits)
        text += " \xc2\xb7 waited " + trace_duration(static_cast<double>(work.wait_ns) / 1e9) +
                (work.waits == 1 ? std::string(" on another reader") : " on other readers in " + grouped(work.waits) + " waits");
    if (work.new_memory) text += " \xc2\xb7 " + iec_label(static_cast<double>(work.new_memory)) + " new memory";
    return text;
}

// The latest timelines, under rising ids (0 is none): the latest `kept` of each shelf.
class Book {
public:
    static constexpr std::size_t kept = 64;
    enum class Shelf : std::uint8_t { starts, seeks, distant_reads };

    std::uint32_t keep(Trace trace, Shelf shelf = Shelf::starts) {
        std::lock_guard lock(mutex_);
        auto& traces = traces_[static_cast<std::size_t>(shelf)];
        const auto id = ++last_;
        traces.emplace_back(id, std::move(trace));
        while (traces.size() > kept) traces.pop_front();
        return id;
    }
    std::size_t size() const {
        std::lock_guard lock(mutex_);
        std::size_t held = 0;
        for (const auto& traces : traces_) held += traces.size();
        return held;
    }
    std::size_t memory_bytes() const {
        std::lock_guard lock(mutex_);
        std::size_t held = 0;
        for (const auto& traces : traces_)
            for (const auto& [id, trace] : traces) held += sizeof(std::pair<std::uint32_t, Trace>) + trace.memory_bytes();
        return held;
    }

    std::optional<Trace> find(std::uint32_t id) const {
        std::lock_guard lock(mutex_);
        for (const auto& traces : traces_)
            for (const auto& [kept_id, trace] : traces)
                if (kept_id == id) return trace;
        return std::nullopt;
    }

private:
    mutable std::mutex mutex_;
    std::array<std::deque<std::pair<std::uint32_t, Trace>>, 3> traces_;
    std::uint32_t last_ = 0;
};

inline Book& book() {
    static Book timelines;
    return timelines;
}
}  // namespace doujin::timeline
