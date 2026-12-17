// The Caches page: each cache's memory against its bound, what it holds, whether it earns its keep, and its lifetime.
#include "cache_usage.hpp"
#include <cassert>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

int main() {
    using namespace std::chrono_literals;
    using doujin::count_of;
    assert(count_of(1, "session") == "1 session" && count_of(2, "session") == "2 sessions");
    assert(count_of(0, "entry", "entries") == "0 entries" && count_of(1204, "read") == "1,204 reads");

    const auto now = std::chrono::steady_clock::time_point{} + 1h;
    doujin::CacheSnapshot snapshot;
    snapshot.start_bytes = 12'900'000;
    snapshot.start_budget = units::mebi{64};
    snapshot.start_files = 2;
    snapshot.start_tracks = 24;
    snapshot.start_played = 9'000'000;
    snapshot.start_warmed = 3'900'000;
    snapshot.start_counts = {13, 5, 0};  // starts all served, partly served, not held
    snapshot.start_served_reads = 41;
    snapshot.start_served_bytes = 2'400'000;
    snapshot.start_writes = 12;
    snapshot.start_last_hit = now - 8s;
    snapshot.cursor_bytes = 14 * units::kibi{32};
    snapshot.cursor_budget = units::mebi{32};
    snapshot.cursor_members = 5;
    snapshot.cursor_starts = 4;
    snapshot.cursor_tails = 2;
    snapshot.cursor_grid = 8;
    snapshot.cursor_spacing = {{units::mebi{2}, 5}};
    snapshot.cursor_hits = {3, 2, 4};
    snapshot.cursor_used = {3, 2, 1};
    snapshot.cursor_not_inflated = units::mebi{230};
    snapshot.cursor_writes = 14;
    snapshot.cursor_last_hit = now - 3s;
    snapshot.chunks_in_use = 64;
    snapshot.chunk_spares = 12;
    snapshot.chunk_spare_cap = 32;
    snapshot.chunks_allocated = 80;
    snapshot.chunks_taken = 2000;
    snapshot.chunks_given = 1936;
    snapshot.session_active_bytes = units::mebi{15};
    snapshot.session_idle_bytes = units::mebi{2};
    snapshot.sessions = 2;
    snapshot.session_opens = 6;
    snapshot.session_reuses = 5;
    snapshot.session_reads = 900;
    snapshot.session_writes = 40;
    snapshot.session_stream_bytes = units::mebi{3};
    snapshot.session_bound = units::mebi{40};  // live: each session's span budget, stream read-ahead and tail
    snapshot.open_track_bytes = units::mebi{32};
    snapshot.closed_track_bytes = units::mebi{8};
    snapshot.open_track_budget = units::mebi{128};
    snapshot.open_tracks = 1;
    snapshot.closed_tracks = 1;
    snapshot.open_track_reads = 120;
    snapshot.open_track_writes = 64;

    const auto groups = doujin::cache_groups(snapshot, now);
    assert(groups.size() == 3);
    assert(groups[0].heading == "Kept until foobar2000 exits" && groups[0].rows.size() == 3);
    assert(groups[1].heading == "Kept per archive session (idle 60 s, then 10 min)" && groups[1].rows.size() == 1);
    assert(groups[2].heading == "Kept while a track is open" && groups[2].rows.size() == 2);

    const auto& start = groups[0].rows[0];
    assert(start.name == "Start cache" && start.used == 12'900'000 && start.bound == units::mebi{64});
    assert(start.size == "12.3 MiB of 64 MiB");
    assert(start.segments.size() == 2 && start.segments[0].label == "played" && start.segments[0].bytes == 9'000'000);
    assert(start.segments[1].label == "pre-warmed" && start.segments[1].bytes == 3'900'000);
    // Solid parts are in use or earned; reserve parts (hatched) are speculative or go first.
    assert(!start.segments[0].reserve && start.segments[1].reserve);
    assert(start.summary == "2 audio files (24 tracks) \xc2\xb7 hits 72% (13 of 18 starts)");
    assert(start.details == "served 41 reads (2.3 MiB) \xc2\xb7 12 writes \xc2\xb7 last hit 8 s ago \xc2\xb7 in memory");
    assert(start.reads == 41 && start.writes == 12);
    // What each dot counts (its tooltip); a row without such activity has no dot.
    assert(start.read_label == "reads it served" && start.write_label == "learns that added bytes");
    for (const auto& row : groups[0].rows)
        if (row.name == "Statistics") assert(row.read_label.empty() && row.write_label == "samples recorded");

    const auto& cursors = groups[0].rows[1];
    assert(cursors.name == "Archive cursor cache" && cursors.size == "448 KiB of 32 MiB" && cursors.bound == units::mebi{32});
    assert(cursors.segments.size() == 3 && cursors.segments[0].label == "starts" && cursors.segments[1].label == "tails" &&
           cursors.segments[2].label == "grid" && cursors.segments[2].bytes == 8 * units::kibi{32});
    assert(!cursors.segments[0].reserve && !cursors.segments[1].reserve && cursors.segments[2].reserve);
    assert(cursors.summary == "4 starts, 2 tails, 8 grid in 5 members \xc2\xb7 9 hits");
    assert(cursors.details == "grid spacing 2 MiB \xc3\x97" "5 \xc2\xb7 used: 3 of 4 starts, 2 of 2 tails, 1 of 8 grid \xc2\xb7 "
                              "230 MiB not inflated \xc2\xb7 14 writes \xc2\xb7 last hit 3 s ago \xc2\xb7 in memory");
    assert(cursors.reads == 9 && cursors.writes == 14);

    const auto& sessions = groups[1].rows[0];
    assert(sessions.name == "Archive sessions" && sessions.used == units::mebi{20} && sessions.bound == units::mebi{40});
    assert(sessions.size == "20 MiB of 40 MiB" && sessions.segments.size() == 3 && sessions.segments[0].label == "active");
    assert(sessions.segments[1].label == "streams" && sessions.segments[1].bytes == units::mebi{3});
    assert(sessions.segments[2].label == "idle" && sessions.segments[2].reserve && !sessions.segments[1].reserve);
    assert(sessions.summary == "2 sessions \xc2\xb7 reused 83% (5 of 6 opens)");
    assert(sessions.reads == 900 && sessions.writes == 40);

    const auto& open = groups[2].rows[0];
    assert(open.name == "Open tracks" && open.used == units::mebi{40} && open.bound == units::mebi{128});
    assert(open.size == "40 MiB of 128 MiB" && open.segments.size() == 2 && open.segments[0].label == "open");
    assert(open.segments[1].label == "closed" && open.segments[1].bytes == units::mebi{8} && open.segments[1].reserve);
    assert(open.summary == "1 track open \xc2\xb7 1 closed, kept 60 s");
    assert(open.details == "fetched bytes only, never a prefetch \xc2\xb7 playback opens only \xc2\xb7 in memory");
    assert(open.reads == 120 && open.writes == 64);

    const auto& windows = groups[2].rows[1];
    assert(windows.name == "Inflate windows" && windows.used == units::mebi{4} + 12 * units::kibi{64});
    assert(windows.segments[0].label == "in use" && windows.segments[1].label == "spare" && windows.segments[1].reserve);
    // The bar says how much is held; the line says how well the pool is reused, and the tip what a chunk is.
    assert(windows.summary == "reused 96% (1,920 of 2,000 chunks)");
    assert(windows.tighter.empty());
    assert(windows.details.starts_with("a chunk is 64 KiB of decompressed audio \xc2\xb7 64 in use \xc2\xb7 "));
    assert(windows.reads == 2000 && windows.writes == 1936);

    // How fast audio is being decompressed, and how often a decompressor had to start a member over, lead the line
    // when they are not zero: hundreds of MiB a second with nothing playing, or restarts by the thousand, is a
    // fault (#199: 10,000 chunks a second and 12,717 restarts from one artwork read). A compact form of the same
    // line is there for a page too narrow for the full one.
    auto busy = snapshot;
    busy.chunks_taken = 10'976'431;
    busy.chunks_allocated = 2'467'666;
    busy.chunks_per_second = 10412.6;
    busy.inflater_restarts = 12717;
    busy.inflater_restarts_metadata = 12709;
    const auto churning = doujin::cache_groups(busy, now)[2].rows[1];
    assert(churning.summary == "651 MiB/s \xc2\xb7 12,717 decompressor restarts (12,709 for artwork or tags) \xc2\xb7 "
                               "reused 78% (8,508,765 of 10,976,431 chunks)");
    // Tighter forms, tried in order when the page is too narrow: the same exact counts in fewer words, then
    // rounded counts. A count that is growing shows it digit by digit for as long as an exact form fits.
    assert(churning.tighter.size() == 2);
    assert(churning.tighter[0] == "651 MiB/s \xc2\xb7 12,717 restarts \xc2\xb7 reused 78% (8,508,765 of 10,976,431)");
    assert(churning.tighter[1] == "651 MiB/s \xc2\xb7 12.7 k restarts \xc2\xb7 reused 78% (8.5 M of 11.0 M)");
    busy.inflater_restarts = 12;
    busy.inflater_restarts_metadata = 0;
    busy.chunks_per_second = 0.4;
    const auto calm = doujin::cache_groups(busy, now)[2].rows[1];
    assert(calm.summary == "12 decompressor restarts \xc2\xb7 reused 78% (8,508,765 of 10,976,431 chunks)");
    assert(calm.tighter[0] == "12 restarts \xc2\xb7 reused 78% (8,508,765 of 10,976,431)");
    assert(calm.tighter[1] == "12 restarts \xc2\xb7 reused 78% (8.5 M of 11.0 M)");

    // Counts in a compact form: exact under ten thousand, then thousands and millions to one decimal.
    using doujin::cache_text::short_count;
    assert(short_count(0) == "0" && short_count(9999) == "9,999");
    assert(short_count(12717) == "12.7 k" && short_count(999'949) == "999.9 k");
    assert(short_count(8'508'765) == "8.5 M" && short_count(10'976'431) == "11.0 M");

    // A line is shown whole when it fits; else its compact form; else that with parts dropped from the end and an
    // ellipsis, never cut inside a part. The first part always stays.
    using doujin::cache_text::fit_line;
    const std::string full = "one two \xc2\xb7 three four \xc2\xb7 five six";
    const std::vector<std::string> brief{"one \xc2\xb7 three \xc2\xb7 five", "1 2 \xc2\xb7 3 4 \xc2\xb7 5 6"};
    const auto at_most = [](std::size_t limit) { return [limit](const std::string& text) { return text.size() <= limit; }; };
    assert(fit_line(full, brief, at_most(100)) == full);
    assert(fit_line(full, brief, at_most(24)) == brief[0]);
    assert(fit_line(full, brief, at_most(18)) == brief[1]);
    assert(fit_line(full, brief, at_most(14)) == "1 2 \xc2\xb7 3 4 \xe2\x80\xa6");
    assert(fit_line(full, brief, at_most(8)) == "1 2 \xe2\x80\xa6");
    assert(fit_line(full, brief, at_most(2)) == "1 2 \xe2\x80\xa6");
    assert(fit_line(full, {}, at_most(26)) == "one two \xc2\xb7 three four \xe2\x80\xa6");

    // The rate is the count's growth over at least a second; a look sooner than that repeats the last rate.
    doujin::RateMeter meter;
    assert(meter.update(1000, now) == 0.0);
    assert(meter.update(1500, now + 200ms) == 0.0);
    assert(meter.update(3000, now + 2s) == 1000.0);
    assert(meter.update(3050, now + 2s + 100ms) == 1000.0);
    assert(meter.update(3000, now + 4s) == 0.0);

    // Totals for the memory strip: every row's used bytes over every row's bound.
    const auto total = doujin::cache_total(groups);
    assert(total.used == start.used + cursors.used + sessions.used + open.used + windows.used);
    assert(total.bound == start.bound + cursors.bound + sessions.bound + open.bound + windows.bound);

    // A row's tooltip: name, size and parts, then its summary and details a line each.
    assert(doujin::cache_tip(start) ==
           "Start cache\n12.3 MiB of 64 MiB\nplayed 8.6 MiB, pre-warmed 3.7 MiB\n2 audio files (24 tracks)\n"
           "hits 72% (13 of 18 starts)\nserved 41 reads (2.3 MiB)\n12 writes\nlast hit 8 s ago\nin memory");
    // The memory strip's tooltip: the total, then every cache's share.
    assert(doujin::cache_strip_tip(groups).starts_with("All caches: 77.5 MiB of 270 MiB\nStart cache 12.3 MiB\n"
                                                       "Archive cursor cache 448 KiB\nStatistics 0 B\nArchive sessions 20 MiB\n"));
    // Copy: the total, then each group and a line per cache.
    const auto report = doujin::cache_report(groups);
    assert(report.starts_with("All caches: 77.5 MiB of 270 MiB\r\nKept until foobar2000 exits\r\n  Start cache: 12.3 MiB of "
                              "64 MiB (played 8.6 MiB, pre-warmed 3.7 MiB) \xc2\xb7 2 audio files (24 tracks) \xc2\xb7 hits 72% "
                              "(13 of 18 starts) \xc2\xb7 served 41 reads (2.3 MiB) \xc2\xb7 12 writes \xc2\xb7 last hit 8 s ago "
                              "\xc2\xb7 in memory\r\n  Archive cursor cache: 448 KiB of 32 MiB (starts 128 KiB, tails 64 KiB, "
                              "grid 256 KiB)"));
    assert(report.find("\r\nKept while a track is open\r\n  Open tracks: 40 MiB of 128 MiB (open 32 MiB, closed 8 MiB)") !=
           std::string::npos);

    {
        // The statistics themselves: their logs (records, each track's path once, histograms) and timelines.
        doujin::CacheSnapshot stats;
        stats.stats_start_bytes = 200'000;
        stats.stats_read_bytes = 1'000'000;
        stats.stats_paint_bytes = 50'000;
        stats.stats_timeline_bytes = 150'000;
        stats.stats_bound = units::mebi{15};
        stats.stats_samples = 15'000;
        stats.stats_timelines = 70;
        const auto row = doujin::cache_groups(stats, now)[0].rows[2];
        assert(row.name == "Statistics" && row.used == 1'400'000 && row.bound == units::mebi{15});
        assert(row.segments.size() == 4 && row.segments[0].label == "starts" && row.segments[1].label == "reads" &&
               row.segments[2].label == "paints" && row.segments[3].label == "timelines");
        assert(row.summary == "15,000 samples \xc2\xb7 70 timelines");
        assert(row.details == "each track's path stored once \xc2\xb7 the limit counts samples only \xc2\xb7 in memory");
    }

    // Nothing yet: no percentages over zero, no last hit.
    const auto empty = doujin::cache_groups(doujin::CacheSnapshot{}, now);
    assert(empty[0].rows[0].summary == "0 audio files (0 tracks) \xc2\xb7 no starts yet");
    assert(empty[0].rows[0].details == "served 0 reads (0 B) \xc2\xb7 0 writes \xc2\xb7 no hit yet \xc2\xb7 in memory");
}
