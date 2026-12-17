#pragma once

// The Caches page: each cache's memory against its bound, what that memory is, whether the cache earns its keep, and
// how long it is kept (rows are grouped by lifetime).
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>
#include "start_timeline.hpp"
#include "trace_time.hpp"
#include "units.hpp"

namespace doujin {

// "1 session", "2 sessions", "1,204 reads"; `plural` for irregular nouns.
inline std::string count_of(std::uint64_t count, std::string_view singular, std::string_view plural = {}) {
    return timeline::grouped(count) + " " +
           (count == 1 ? std::string(singular) : plural.empty() ? std::string(singular) + "s" : std::string(plural));
}

// What every cache holds right now (the plugin fills it; cache_groups words it).
struct CacheSnapshot {
    std::uint64_t start_bytes = 0, start_budget = 0, start_files = 0, start_tracks = 0, start_played = 0,
                  start_warmed = 0, start_served_reads = 0, start_served_bytes = 0, start_writes = 0;
    std::array<std::uint64_t, 3> start_counts{};  // starts all served, partly served, not held
    std::chrono::steady_clock::time_point start_last_hit{};

    std::uint64_t cursor_bytes = 0, cursor_budget = 0, cursor_members = 0, cursor_starts = 0, cursor_tails = 0,
                  cursor_grid = 0, cursor_not_inflated = 0, cursor_writes = 0;
    std::map<std::uint64_t, std::uint64_t> cursor_spacing;  // grid spacing -> members at it
    std::array<std::uint64_t, 3> cursor_hits{}, cursor_used{};  // by tier: starts, tails, grid
    std::chrono::steady_clock::time_point cursor_last_hit{};

    std::uint64_t chunks_in_use = 0, chunk_spares = 0, chunk_spare_cap = 0, chunks_allocated = 0, chunks_taken = 0,
                  chunks_given = 0;
    double chunks_per_second = 0;  // how fast chunks are being handed out now (RateMeter)
    // Times a member's decompressor started over from the member's first byte; of those, for artwork or tag readers.
    std::uint64_t inflater_restarts = 0, inflater_restarts_metadata = 0;

    std::uint64_t session_active_bytes = 0, session_stream_bytes = 0, session_idle_bytes = 0, session_bound = 0,
                  sessions = 0, session_opens = 0, session_reuses = 0, session_reads = 0, session_writes = 0;

    std::uint64_t open_track_bytes = 0, closed_track_bytes = 0, open_track_budget = 0, open_tracks = 0,
                  closed_tracks = 0, open_track_reads = 0, open_track_writes = 0;

    std::uint64_t stats_start_bytes = 0, stats_read_bytes = 0, stats_paint_bytes = 0, stats_timeline_bytes = 0,
                  stats_bound = 0, stats_samples = 0, stats_timelines = 0, stats_writes = 0;
};

// A count's growth per second, over at least a second: a look sooner than that repeats the last rate.
class RateMeter {
public:
    double update(std::uint64_t count, std::chrono::steady_clock::time_point now) {
        if (!begun_) {
            begun_ = true;
            count_ = count;
            at_ = now;
            return rate_;
        }
        const auto seconds = std::chrono::duration<double>(now - at_).count();
        if (seconds < 1.0) return rate_;
        rate_ = count > count_ ? static_cast<double>(count - count_) / seconds : 0.0;
        count_ = count;
        at_ = now;
        return rate_;
    }

private:
    bool begun_ = false;
    std::uint64_t count_ = 0;
    std::chrono::steady_clock::time_point at_{};
    double rate_ = 0;
};

// Part of a cache's memory, by what it is. Reserve parts (hatched) are speculative or go first; others (solid) are
// in use or earned.
struct CacheSegment {
    std::string label;
    std::uint64_t bytes = 0;
    bool reserve = false;
    int color = -1;  // a palette slot of its own; -1: the row's colour
};

struct CacheRow {
    std::string name;
    std::uint64_t used = 0, bound = 0;  // bound: the budget, or the most it holds
    std::vector<CacheSegment> segments;
    std::string size, summary, details;  // details: the tooltip
    std::uint64_t reads = 0, writes = 0;  // ever, for the activity dots
    std::string held{}, limit{};          // above the bar's left and right ends (no bar when used and bound are 0)
    std::string read_label{}, write_label{};  // what the dots count (their tooltips); none: no dot
    std::vector<std::string> tighter{};       // the summary in tighter forms, tried in order on a narrow page
};

struct CacheGroup {
    std::string heading;
    std::vector<CacheRow> rows;
};

namespace cache_text {
inline const std::string dot = " \xc2\xb7 ";

inline std::string size(std::uint64_t bytes) { return iec_label(static_cast<double>(bytes)); }

// "72% (13 of 18 starts)"; "no starts yet" when nothing was counted.
inline std::string rate(std::uint64_t hits, std::uint64_t total, std::string_view noun) {
    if (!total) return "no " + std::string(noun) + "s yet";
    const auto percent = std::lround(100.0 * static_cast<double>(hits) / static_cast<double>(total));
    return std::to_string(percent) + "% (" + timeline::grouped(hits) + " of " + count_of(total, noun) + ")";
}

// A count in a compact form: exact under ten thousand, then thousands and millions to one decimal.
inline std::string short_count(std::uint64_t count) {
    if (count < 10'000) return timeline::grouped(count);
    char text[32];
    if (count < 999'950) std::snprintf(text, sizeof text, "%.1f k", static_cast<double>(count) / 1e3);
    else std::snprintf(text, sizeof text, "%.1f M", static_cast<double>(count) / 1e6);
    return text;
}

// Bytes a second: whole numbers from a hundred of the unit, one decimal below.
inline std::string per_second(double bytes) {
    static constexpr const char* units[]{"B", "KiB", "MiB", "GiB"};
    std::size_t unit = 0;
    while (bytes >= 1024 && unit + 1 < std::size(units)) {
        bytes /= 1024;
        ++unit;
    }
    char text[32];
    std::snprintf(text, sizeof text, bytes >= 100 || unit == 0 ? "%.0f %s/s" : "%.1f %s/s", bytes, units[unit]);
    return text;
}

// The line a row shows in the room it has: `full` when it fits (`fits` measures); else the first of `tighter` that
// does; else the tightest with whole parts dropped from the end and an ellipsis. Never cut inside a part; the first
// part stays.
template <class Fits>
std::string fit_line(const std::string& full, const std::vector<std::string>& tighter, Fits&& fits) {
    if (fits(full)) return full;
    for (const auto& form : tighter)
        if (fits(form)) return form;
    std::string line = tighter.empty() ? full : tighter.back();
    for (;;) {
        const auto cut = line.rfind(dot);
        if (cut == std::string::npos) return line + " \xe2\x80\xa6";
        line.erase(cut);
        if (fits(line + " \xe2\x80\xa6") || line.find(dot) == std::string::npos) return line + " \xe2\x80\xa6";
    }
}

// "last hit 8 s ago"; "no hit yet".
inline std::string last_hit(std::chrono::steady_clock::time_point when, std::chrono::steady_clock::time_point now) {
    if (when == std::chrono::steady_clock::time_point{}) return "no hit yet";
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now - when).count();
    if (seconds < 60) return "last hit " + std::to_string(seconds) + " s ago";
    if (seconds < 3600) return "last hit " + std::to_string(seconds / 60) + " min ago";
    return "last hit " + std::to_string(seconds / 3600) + " h ago";
}
}  // namespace cache_text

inline std::vector<CacheGroup> cache_groups(const CacheSnapshot& s, std::chrono::steady_clock::time_point now) {
    using namespace cache_text;
    const std::string memory = dot + "in memory";

    CacheRow start{"Start cache", s.start_bytes, s.start_budget,
                   {{"played", s.start_played}, {"pre-warmed", s.start_warmed, true}},
                   size(s.start_bytes) + " of " + size(s.start_budget),
                   count_of(s.start_files, "audio file") + " (" + count_of(s.start_tracks, "track") + ")" + dot +
                       (s.start_counts[0] + s.start_counts[1] + s.start_counts[2]
                            ? "hits " + rate(s.start_counts[0], s.start_counts[0] + s.start_counts[1] + s.start_counts[2], "start")
                            : std::string("no starts yet")),
                   "served " + count_of(s.start_served_reads, "read") + " (" + size(s.start_served_bytes) + ")" + dot +
                       count_of(s.start_writes, "write") + dot + last_hit(s.start_last_hit, now) + memory,
                   s.start_served_reads, s.start_writes};

    const auto points = s.cursor_starts + s.cursor_tails + s.cursor_grid;
    const auto share = [&](std::uint64_t count) { return points ? s.cursor_bytes * count / points : 0; };
    std::string spacing;
    for (const auto& [step, members] : s.cursor_spacing)
        spacing += (spacing.empty() ? "grid spacing " : ", ") + size(step) + " \xc3\x97" + std::to_string(members);
    if (!spacing.empty()) spacing += dot;
    const auto hits = s.cursor_hits[0] + s.cursor_hits[1] + s.cursor_hits[2];
    CacheRow cursors{"Archive cursor cache", s.cursor_bytes, s.cursor_budget,
                     {{"starts", share(s.cursor_starts)}, {"tails", share(s.cursor_tails)},
                      {"grid", share(s.cursor_grid), true}},
                     size(s.cursor_bytes) + " of " + size(s.cursor_budget),
                     std::to_string(s.cursor_starts) + " starts, " + std::to_string(s.cursor_tails) + " tails, " +
                         std::to_string(s.cursor_grid) + " grid in " + count_of(s.cursor_members, "member") + dot +
                         count_of(hits, "hit"),
                     spacing + "used: " + std::to_string(s.cursor_used[0]) + " of " + std::to_string(s.cursor_starts) +
                         " starts, " + std::to_string(s.cursor_used[1]) + " of " + std::to_string(s.cursor_tails) +
                         " tails, " + std::to_string(s.cursor_used[2]) + " of " + std::to_string(s.cursor_grid) + " grid" +
                         dot + size(s.cursor_not_inflated) + " not inflated" + dot + count_of(s.cursor_writes, "write") +
                         dot + last_hit(s.cursor_last_hit, now) + memory,
                     hits, s.cursor_writes};

    const auto stats_bytes = s.stats_start_bytes + s.stats_read_bytes + s.stats_paint_bytes + s.stats_timeline_bytes;
    CacheRow statistics{"Statistics", stats_bytes, s.stats_bound,
                        {{"starts", s.stats_start_bytes}, {"reads", s.stats_read_bytes}, {"paints", s.stats_paint_bytes},
                         {"timelines", s.stats_timeline_bytes}},
                        size(stats_bytes) + " of " + size(s.stats_bound),
                        count_of(s.stats_samples, "sample") + dot + count_of(s.stats_timelines, "timeline"),
                        "each track's path stored once" + dot + "the limit counts samples only" + memory,
                        0, s.stats_writes};

    const auto session_bytes = s.session_active_bytes + s.session_stream_bytes + s.session_idle_bytes;
    CacheRow sessions{"Archive sessions", session_bytes, s.session_bound,
                      {{"active", s.session_active_bytes}, {"streams", s.session_stream_bytes},
                       {"idle", s.session_idle_bytes, true}},
                      size(session_bytes) + " of " + size(s.session_bound),
                      count_of(s.sessions, "session") + dot + "reused " + rate(s.session_reuses, s.session_opens, "open"),
                      count_of(s.session_reads, "read") + " from memory" + dot + count_of(s.session_writes, "fetch", "fetches") +
                          " kept" + memory,
                      s.session_reads, s.session_writes};

    constexpr std::uint64_t chunk = units::kibi{64};
    const auto reused_chunks = s.chunks_taken - std::min(s.chunks_taken, s.chunks_allocated);
    CacheRow windows{"Inflate windows", (s.chunks_in_use + s.chunk_spares) * chunk,
                     (s.chunks_in_use + s.chunk_spare_cap) * chunk,
                     {{"in use", s.chunks_in_use * chunk}, {"spare", s.chunk_spares * chunk, true}},
                     size((s.chunks_in_use + s.chunk_spares) * chunk),
                     // What needs noticing leads: how fast audio is being decompressed, then restarts, then reuse.
                     (s.chunks_per_second >= 1.0 ? per_second(s.chunks_per_second * static_cast<double>(chunk)) + dot
                                                 : std::string{}) +
                         (s.inflater_restarts
                              ? count_of(s.inflater_restarts, "decompressor restart") +
                                    (s.inflater_restarts_metadata
                                         ? " (" + timeline::grouped(s.inflater_restarts_metadata) + " for artwork or tags)"
                                         : std::string{}) +
                                    dot
                              : std::string{}) +
                         "reused " + rate(reused_chunks, s.chunks_taken, "chunk"),
                     "a chunk is 64 KiB of decompressed audio" + dot + timeline::grouped(s.chunks_in_use) + " in use" + dot +
                         count_of(s.chunk_spares, "spare") + " of " + std::to_string(s.chunk_spare_cap) + dot +
                         count_of(s.chunks_allocated, "chunk") + " allocated" + memory,
                     s.chunks_taken, s.chunks_given};
    if (s.chunks_per_second >= 1.0 || s.inflater_restarts) {
        const auto percent = s.chunks_taken ? std::lround(100.0 * static_cast<double>(reused_chunks) /
                                                          static_cast<double>(s.chunks_taken))
                                            : 0;
        const auto form = [&](bool exact) {
            const auto count = [&](std::uint64_t value) { return exact ? timeline::grouped(value) : short_count(value); };
            return (s.chunks_per_second >= 1.0 ? per_second(s.chunks_per_second * static_cast<double>(chunk)) + dot
                                               : std::string{}) +
                   (s.inflater_restarts
                        ? count(s.inflater_restarts) + (s.inflater_restarts == 1 ? " restart" : " restarts") + dot
                        : std::string{}) +
                   "reused " + std::to_string(percent) + "% (" + count(reused_chunks) + " of " + count(s.chunks_taken) + ")";
        };
        windows.tighter = {form(true), form(false)};
    }

    const auto kept = s.open_track_bytes + s.closed_track_bytes;
    CacheRow open{"Open tracks", kept, s.open_track_budget,
                  {{"open", s.open_track_bytes}, {"closed", s.closed_track_bytes, true}},
                  size(kept) + " of " + size(s.open_track_budget),
                  count_of(s.open_tracks, "track") + " open" + dot + std::to_string(s.closed_tracks) + " closed, kept 60 s",
                  "fetched bytes only, never a prefetch" + dot + "playback opens only" + memory,
                  s.open_track_reads, s.open_track_writes};

    static const std::map<std::string, std::pair<std::string, std::string>> dot_labels{
        {"Start cache", {"reads it served", "learns that added bytes"}},
        {"Archive cursor cache", {"lookups it answered", "cursors kept"}},
        {"Statistics", {"", "samples recorded"}},
        {"Archive sessions", {"reads answered from memory", "fetches kept"}},
        {"Open tracks", {"reads from kept bytes", "fetched pieces kept"}},
        {"Inflate windows", {"chunks taken", "chunks given back"}}};
    std::vector<CacheGroup> groups{{"Kept until foobar2000 exits", {start, cursors, statistics}},
                                   {"Kept per archive session (idle 60 s, then 10 min)", {sessions}},
                                   {"Kept while a track is open", {open, windows}}};
    for (auto& group : groups)
        for (auto& row : group.rows) {
            row.held = size(row.used);
            row.limit = row.bound ? size(row.bound) : std::string();
            const auto& [read, write] = dot_labels.at(row.name);
            row.read_label = read;
            row.write_label = write;
        }
    return groups;
}

// Every row's used bytes over every row's bound: the memory strip.
struct CacheTotal {
    std::uint64_t used = 0, bound = 0;
};
inline CacheTotal cache_total(const std::vector<CacheGroup>& groups) {
    CacheTotal total;
    for (const auto& group : groups)
        for (const auto& row : group.rows) {
            total.used += row.used;
            total.bound += row.bound;
        }
    return total;
}

namespace cache_text {
inline std::string total(const std::vector<CacheGroup>& groups) {
    const auto sum = cache_total(groups);
    return "All caches: " + size(sum.used) + " of " + size(sum.bound);
}

// "played 8.6 MiB, pre-warmed 3.7 MiB"
inline std::string parts(const CacheRow& row) {
    std::string text;
    for (const auto& segment : row.segments) text += (text.empty() ? "" : ", ") + segment.label + " " + size(segment.bytes);
    return text;
}

// "a · b" as one line each.
inline std::string lines(std::string text) {
    for (auto at = text.find(dot); at != std::string::npos; at = text.find(dot, at + 1)) text.replace(at, dot.size(), "\n");
    return text;
}
}  // namespace cache_text

inline std::string cache_tip(const CacheRow& row) {
    using namespace cache_text;
    return row.name + "\n" + row.size + "\n" + parts(row) + "\n" + lines(row.summary) + "\n" + lines(row.details);
}

inline std::string cache_strip_tip(const std::vector<CacheGroup>& groups) {
    auto text = cache_text::total(groups);
    for (const auto& group : groups)
        for (const auto& row : group.rows) text += "\n" + row.name + " " + cache_text::size(row.used);
    return text;
}

// The Caches and Live pages' Copy: the caches' total first when `with_total`; a row with a size gives it and its
// parts, one without gives its labels.
inline std::string cache_report(const std::vector<CacheGroup>& groups, bool with_total = true) {
    using namespace cache_text;
    auto text = with_total ? total(groups) + "\r\n" : std::string();
    for (const auto& group : groups) {
        text += group.heading + "\r\n";
        for (const auto& row : group.rows) {
            text.append("  ").append(row.name).append(": ");
            if (!row.size.empty()) text.append(row.size).append(" (").append(parts(row)).append(")");
            else text.append(row.held).append(row.limit.empty() ? "" : ", ").append(row.limit);
            text.append(dot).append(row.summary).append(dot).append(row.details).append("\r\n");
        }
    }
    return text;
}

// The plugin's caches now, and the Caches page's Clear (component.cpp); the Statistics page draws them (search.cpp).
CacheSnapshot cache_snapshot();
void clear_start_cache();
void clear_archive_cursor_cache();
}  // namespace doujin
