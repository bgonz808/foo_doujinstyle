// Every playback start and seek this session, with what was known beforehand, so the preferences
// page can chart time to first audio sliced any way (owner request 2026-12-04: colour by prior
// knowledge; slice by host, archive storage, audio format, kind of start; session vs recent).
#include "start_stats.hpp"
#include <cassert>
#include <string>

int main() {
    using namespace doujin::stats;
    StartLog log(3, 5);  // recent = the last 3 starts; the session keeps at most 5
    // Completed starts matching a slice (what the chart's bars count).
    const auto total = [](const StartLog& from, const Slice& slice) {
        std::size_t n = 0;
        for (const auto& sample : from.samples(slice)) n += sample.outcome == Outcome::completed ? 1 : 0;
        return n;
    };
    const auto of_prior = [](const StartLog& from, Prior prior) {
        std::size_t n = 0;
        for (const auto& sample : from.samples({})) n += sample.prior == prior ? 1 : 0;
        return n;
    };
    assert(total(log, {}) == 0 && log.size() == 0);

    log.record({2'000, Prior::nothing, Host::mediafire, Storage::stored, Format::flac, Kind::file_start});
    log.record({900, Prior::cached, Host::mediafire, Storage::stored, Format::flac, Kind::cue_track});
    log.record({40'000, Prior::warm_session, Host::mega, Storage::compressed, Format::mp3, Kind::file_start});
    log.record({300, Prior::known_start, Host::direct, Storage::plain, Format::wav, Kind::seek});

    // Colour (stack) by prior knowledge; every slice is a filter over the same samples.
    assert(total(log, {}) == 4);
    assert(of_prior(log, Prior::nothing) == 1 && of_prior(log, Prior::cached) == 1);
    assert(total(log, {.host = Host::mediafire}) == 2);
    assert(total(log, {.storage = Storage::compressed}) == 1);
    assert(total(log, {.format = Format::flac, .kind = Kind::cue_track}) == 1);
    assert(total(log, {.kind = Kind::seek}) == 1);
    // A start through foobar2000's built-in archive unpacker (foo_unpack) is its own archive category, so that such
    // starts are counted.
    {
        StartLog through;
        through.record({6'000, Prior::nothing, Host::mediafire, Storage::host_reader, Format::flac, Kind::file_start});
        through.record({1'000, Prior::nothing, Host::mediafire, Storage::compressed, Format::flac, Kind::file_start});
        assert(total(through, {.storage = Storage::host_reader}) == 1 && total(through, {.storage = Storage::compressed}) == 1);
        assert(doujin::stats::storage_names.size() == 5 &&
               std::string_view(doujin::stats::storage_names[static_cast<std::size_t>(Storage::host_reader)]) == "foo_unpack");
    }
    // Starts that ended before first audio keep their elapsed time and how they ended (owner
    // decision 2026-12-04: right-censored, never mixed into completed starts).
    {
        StartLog censored;
        censored.record({1'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start});
        censored.record({7'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                         Outcome::cancelled});
        censored.record({9'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                         Outcome::failed});
        const auto all = censored.samples({});
        assert(all.size() == 3 && all[0].outcome == Outcome::completed && all[1].outcome == Outcome::cancelled &&
               all[2].outcome == Outcome::failed && all[1].us == 7'000);
        assert(total(censored, {}) == 1);  // the bars count completed starts only
        const auto split = censored.binned({});
        const auto nothing = static_cast<std::size_t>(Prior::nothing);
        assert(split.completed[nothing].total() == 1 && split.cancelled[nothing].total() == 1 &&
               split.failed[nothing].total() == 1 && split.total() == 3);
        const auto same = bin_samples(censored.samples({}));  // raw samples bin the same way
        assert(same.total() == 3 && same.cancelled[nothing].count(same.cancelled[nothing].index_of(7'000)) == 1);
    }
    // Picking a bin: each start names its reference path, requests and bytes.
    {
        StartLog picked;
        const auto album = picked.track("C:\\refs\\5-aa.djt");
        const auto again = picked.track("C:\\refs\\5-aa.djt");
        const auto other = picked.track("C:\\refs\\7-bb.djt");
        assert(album == again && album != other && picked.track_path(other) == "C:\\refs\\7-bb.djt");
        picked.record({1'200'000, Prior::known_start, Host::mediafire, Storage::stored, Format::flac, Kind::cue_track,
                       Outcome::completed, 0, album, 3, 196'608});
        picked.record({1'300'000, Prior::warm_session, Host::mediafire, Storage::stored, Format::flac, Kind::cue_track,
                       Outcome::completed, 0, other, 1, 65'536});
        picked.record({9'000'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                       Outcome::completed, 0, other, 9, 6'291'456});
        picked.record({2'000'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                       Outcome::cancelled, 0, album, 2, 131'072});
        // A bar: completed starts in [low, high); optionally one prior (a clicked segment).
        const auto bar = picked.details({}, {1'000'000, 1'500'000});
        assert(bar.size() == 2 && bar[0].path == "C:\\refs\\5-aa.djt" && bar[0].requests == 3 &&
               bar[1].path == "C:\\refs\\7-bb.djt");
        assert(picked.details({}, {1'000'000, 1'500'000, Prior::warm_session}).size() == 1);
        // The cancelled bin: its own outcome.
        const auto cancelled = picked.details({}, {0, 1e18, std::nullopt, Outcome::cancelled});
        assert(cancelled.size() == 1 && cancelled[0].us == 2'000'000);
        // A row for the clipboard: tab-separated, the time first, the reference path last.
        const auto row = row_text(bar[0], "Opening", "Album");
        assert(row.starts_with("1.20 s\tStart known\tMediaFire\tZIP stored\tFLAC\tCUE track\tAlbum \xe2\x80\xba Opening\t3\t196608\t"));
        assert(row.ends_with("C:\\refs\\5-aa.djt"));
        assert(row_text(bar[1], "Closing", "").find("\tClosing\t") != std::string::npos);  // no album: the title
    }
    // The track table keeps a path only while a start refers to it; a freed id is reused.
    {
        StartLog small(1, 2);
        const auto first = small.track("C:\\refs\\1-a.djt");
        small.record({100, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                      Outcome::completed, 0, first, 1, 1});
        const auto second = small.track("C:\\refs\\2-b.djt");
        small.record({100, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                      Outcome::completed, 0, second, 1, 1});
        assert(small.tracks_held() == 2);
        small.record({100, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                      Outcome::completed, 0, second, 1, 1});  // cap 2: the first start goes, and its path
        assert(small.tracks_held() == 1 && small.track_path(first).empty());
        const auto third = small.track("C:\\refs\\3-c.djt");
        assert(third == first && small.tracks_held() == 2 && small.track_path(third) == "C:\\refs\\3-c.djt");
        small.record({100, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start});
        assert(small.details({}, {0, 1e18}).back().path.empty() && small.tracks_held() == 2);
    }
    // Raw samples for the zoomable chart: each matching start's exact time and prior, in order.
    const auto mediafire = log.samples({.host = Host::mediafire});
    assert(mediafire.size() == 2 && mediafire[0].us == 2'000 && mediafire[0].prior == Prior::nothing &&
           mediafire[1].us == 900 && mediafire[1].prior == Prior::cached);
    assert(log.samples({.recent_only = true}).size() == 3 && log.samples({.kind = Kind::seek}).size() == 1);
    // Recent: only the last 3 starts.
    assert(total(log, {.recent_only = true}) == 3);
    assert(total(log, {.host = Host::mediafire, .recent_only = true}) == 1);
    // The session is bounded: past the cap the oldest go.
    log.record({100, Prior::nothing, Host::mega, Storage::rar, Format::other, Kind::file_start});
    log.record({100, Prior::nothing, Host::mega, Storage::rar, Format::other, Kind::file_start});
    assert(log.size() == 5 && total(log, {.storage = Storage::stored}) == 1);  // first start gone
    // Every change shows in generation(), even once the log is full.
    const auto before = log.generation();
    assert(before == 6);  // six starts recorded so far, one already dropped at the cap
    log.record({100, Prior::nothing, Host::mega, Storage::rar, Format::other, Kind::file_start});
    assert(log.size() == 5 && log.generation() == before + 1);
    // Session bins count every start, also past the cap; recent bins the raw log's last starts.
    const auto session = log.binned({});
    assert(session.total() == 7 && log.size() == 5);
    assert(log.binned({.host = Host::mediafire}).total() == 2);
    assert(log.binned({.format = Format::flac, .kind = Kind::cue_track}).total() == 1);
    assert(log.binned({.recent_only = true}).total() == 3);
    const auto& cached = session.completed[static_cast<std::size_t>(Prior::cached)];
    assert(cached.total() == 1 && cached.count(cached.index_of(900)) == 1);
    {
        StartLog emptied(2, 4);
        emptied.record({100, Prior::nothing, Host::mega, Storage::rar, Format::other, Kind::file_start});
        const auto recorded = emptied.generation();
        emptied.clear();
        assert(emptied.size() == 0 && emptied.generation() > recorded);
    }

    // Up to eight categories a kind; starts, next chunks and requests use four.
    static_assert(categories == 8 && priors == categories);
    assert(category_count(Kind::file_start) == 4 && category_count(Kind::seek) == 4);
    assert(category_count(Kind::chunk) == 4);

    // Stages: one category each, skipped ones counted apart, the starts' own times as the total.
    assert(category_count(Kind::stage) == 8);
    assert(std::string_view(category_names(Kind::stage)[0]) == "Link resolution");
    assert(std::string_view(category_names(Kind::stage)[6]) == "First decode");
    assert(std::string_view(category_names(Kind::stage)[7]) == "Other");
    {
        StartLog staged;
        Start cold{2'500'000, Prior::nothing, Host::mega, Storage::stored, Format::flac, Kind::file_start};
        cold.stages = {2'000'000, 300'000, 0, 0, 0, 0, 150'000, 50'000};
        Start warm{400'000, Prior::warm_session, Host::mega, Storage::stored, Format::flac, Kind::file_start};
        warm.stages = {0, 0, 0, 0, 0, 0, 350'000, 50'000};
        staged.record(cold);
        staged.record(warm);
        const auto stages = staged.binned({.kind = Kind::stage});
        assert(stages.completed[0].total() == 1 && stages.skipped[0] == 1);  // link resolution: once, skipped once
        assert(stages.completed[6].total() == 2 && stages.skipped[6] == 0);  // first decode: both
        assert(stages.overall && stages.overall->total() == 2);              // all shown: the starts' own times
        assert(staged.binned({.kind = Kind::stage, .recent_only = true}).completed[0].total() == 1);
        assert(staged.details({.kind = Kind::file_start}, {0, 1e18}).at(0).stages[0] == 2'000'000);
    }

    // Paint: repaints of the search results and the statistics chart.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::paint)]) == "Paint");
    // Paint also measures the window's own updates between paints.
    assert(category_count(Kind::paint) == 4);
    assert(std::string_view(category_names(Kind::paint)[3]) == "Search updates");
    assert(std::string_view(category_names(Kind::paint)[0]) == "Results list");
    assert(std::string_view(category_names(Kind::paint)[1]) == "Album art");
    assert(std::string_view(category_names(Kind::paint)[2]) == "Statistics chart");
    assert(!measures_bytes(Kind::paint));

    // Cursors: each fetch's window in bytes; the jump distance travels in `bytes`.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::cursor)]) == "Cursor");
    assert(category_count(Kind::cursor) == 4);
    assert(std::string_view(category_names(Kind::cursor)[0]) == "Sequential");
    assert(std::string_view(category_names(Kind::cursor)[3]) == "New cursor");
    assert(measures_bytes(Kind::cursor) && !measures_bytes(Kind::chunk) && !measures_bytes(Kind::file_start));
    {
        StartLog moves;
        moves.record({1'048'576, Prior{1}, Host::mega, Storage::stored, Format::flac, Kind::cursor,
                      Outcome::completed, 0, no_track, 1, 33'554'432});
        assert(moves.binned({.kind = Kind::cursor}).completed[1].total() == 1);
    }

    // Next chunks and requests name their own four categories.
    assert(std::string_view(category_names(Kind::seek)[0]) == "Nothing known");
    assert(std::string_view(category_names(Kind::chunk)[0]) == "Joined a read in flight");
    assert(std::string_view(category_names(Kind::chunk)[1]) == "New request");
    assert(std::string_view(category_names(Kind::chunk)[2]) == "New connection");
    assert(std::string_view(category_names(Kind::chunk)[3]) == "Retried");
    assert(std::string_view(category_names(Kind::request)[0]) == "Reused connection");
    assert(std::string_view(category_names(Kind::request)[2]) == "Link resolution");
    {
        StartLog reads;
        reads.record({120'000, Prior{1}, Host::mega, Storage::stored, Format::flac, Kind::chunk,
                      Outcome::completed, 0, no_track, 1, 65'536});
        assert(reads.binned({.kind = Kind::chunk}).completed[1].total() == 1);
        const auto listed = reads.details({.kind = Kind::chunk}, {});
        const auto row = row_text(listed.at(0), "", "");
        assert(row.find("\tNew request\t") != std::string::npos && row.find("\tNext chunk\t") != std::string::npos);
    }

    // A start that opened its archive session owns the session's first request (the directory, or the member's
    // first window): it is not "served from cache". A start on a session already open counts from where it found it.
    assert(doujin::stats::counted_from(false, 1) == 0 && doujin::stats::counted_from(false, 131072) == 0);
    assert(doujin::stats::counted_from(true, 7) == 7 && doujin::stats::counted_from(true, 0) == 0);

    // Audio format from a reference's CODEC.
    assert(format_of("FLAC") == Format::flac && format_of("MP3") == Format::mp3);
    assert(format_of("PCM") == Format::wav && format_of("IEEE float PCM") == Format::wav);
    assert(format_of("") == Format::other);  // no codec and no name: nothing to go by
    log.clear();
    assert(log.size() == 0);

    // A start is coloured by the most informed thing that applied: served from cache (no request),
    // then a start position already known (no search), then a warm session (no link resolution or
    // directory read), else nothing known.
    assert(prior_of(true, true, true) == Prior::cached);
    assert(prior_of(false, true, true) == Prior::known_start);
    assert(prior_of(false, false, true) == Prior::warm_session);
    assert(prior_of(false, false, false) == Prior::nothing);

    // Every kind but Paint comes from playback.
    for (const auto kind : {Kind::file_start, Kind::cue_track, Kind::seek, Kind::chunk, Kind::request,
                            Kind::stage, Kind::headroom, Kind::cursor})
        assert(from_playback(kind));
    assert(!from_playback(Kind::paint));

    // Flow control: each request's first byte and throughput, and each read window with its reason.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::first_byte)]) == "First byte");
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::throughput)]) == "Throughput");
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::window)]) == "Window");
    assert(category_count(Kind::first_byte) == 2);
    // One long streamed request's speed, apart from windowed requests.
    assert(category_count(Kind::throughput) == 3 && std::string_view(category_names(Kind::throughput)[2]) == "Streamed");
    assert(std::string_view(category_names(Kind::throughput)[0]) == "New connection (cold)");
    // A start or seek read that reached past what was asked (it beats another round trip).
    assert(category_count(Kind::window) == 6 &&
           std::string_view(category_names(Kind::window)[5]) == "Start or seek reach");
    // A streamed read: one long request serving a sequential reader.
    assert(category_count(Kind::request) == 5 && std::string_view(category_names(Kind::request)[4]) == "Streamed");
    assert(std::string_view(category_names(Kind::window)[0]) == "Link-limited");
    assert(std::string_view(category_names(Kind::window)[1]) == "Demand-limited");
    assert(measures_bytes(Kind::window) && !measures_bytes(Kind::throughput));

    // Bytes a stream received that no reader read, by why the stream stopped.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::unused)]) == "Unused stream bytes");
    assert(category_count(Kind::unused) == 4 && std::string_view(category_names(Kind::unused)[0]) == "Reader closed");
    assert(measures_bytes(Kind::unused));

    // Bytes requested again (a recent duplicate is waste; an older re-read is the cache's budget),
    // and bytes a reader got without a request of its own.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::refetched)]) == "Refetched bytes");
    assert(category_count(Kind::refetched) == 2 &&
           std::string_view(category_names(Kind::refetched)[0]) == "Recent duplicate" &&
           std::string_view(category_names(Kind::refetched)[1]) == "Re-read after eviction");
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::saved)]) == "Saved bytes");
    assert(category_count(Kind::saved) == 2 &&
           std::string_view(category_names(Kind::saved)[0]) == "From cache or a stream" &&
           std::string_view(category_names(Kind::saved)[1]) == "Joined a read in flight");
    assert(measures_bytes(Kind::refetched) && measures_bytes(Kind::saved));

    // How every HTTP request ended (time until it ended), host-agnostic.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::outcome)]) == "Request outcomes");
    assert(category_count(Kind::outcome) == 7);
    assert(std::string_view(category_names(Kind::outcome)[0]) == "Succeeded");
    assert(std::string_view(category_names(Kind::outcome)[1]) == "Rate limited");
    assert(std::string_view(category_names(Kind::outcome)[2]) == "File gone");
    assert(std::string_view(category_names(Kind::outcome)[3]) == "Access denied");
    assert(std::string_view(category_names(Kind::outcome)[4]) == "Server error");
    assert(std::string_view(category_names(Kind::outcome)[5]) == "Connection failed");
    assert(std::string_view(category_names(Kind::outcome)[6]) == "Cancelled (seek/stop)");
    assert(!measures_bytes(Kind::outcome) && !measures_rate(Kind::outcome));
    using doujin::stats::outcome_of_status;
    assert(outcome_of_status(206, false) == 0 && outcome_of_status(200, false) == 0);
    assert(outcome_of_status(429, false) == 1 && outcome_of_status(503, true) == 1);
    assert(outcome_of_status(503, false) == 4 && outcome_of_status(500, false) == 4);
    assert(outcome_of_status(404, false) == 2 && outcome_of_status(410, false) == 2);
    assert(outcome_of_status(403, false) == 3 && outcome_of_status(401, false) == 3);

    {
        // The whole log as tab-separated rows with raw values, for reading outside foobar2000.
        StartLog exported;
        Start request{};
        request.us = 1500;
        request.prior = static_cast<Prior>(1);
        request.host = Host::mediafire;
        request.storage = Storage::rar;
        request.format = Format::flac;
        request.kind = Kind::request;
        request.outcome = Outcome::cancelled;
        request.track = exported.track("file://a.djt");
        request.requests = 1;
        request.bytes = 4096;
        exported.record(request);
        Start rate = request;
        rate.kind = Kind::throughput;
        rate.us = 5000000;
        rate.prior = static_cast<Prior>(2);
        rate.outcome = Outcome::completed;
        rate.track = no_track;
        exported.record(rate);
        Start file{};
        file.us = 2000;
        file.kind = Kind::file_start;
        file.stages = {1, 2, 3, 0, 0, 0, 0, 0};
        exported.record(file);
        assert(export_rows(exported, "reads") ==
               std::string(export_header) +
                   "reads\t1\tRequest\tNew connection\tMediaFire\tRAR\tFLAC\tcancelled\t1500\tus\t4096\t1\t\tfile://a.djt\t\t\t\t\t\t\t\n"
                   "reads\t2\tThroughput\tStreamed\tMediaFire\tRAR\tFLAC\tcompleted\t5000000\tB/s\t4096\t1\t\t\t\t\t\t\t\t\t\n"
                   "reads\t3\tWhole file\tNothing known\tMediaFire\tZIP stored\tFLAC\tcompleted\t2000\tus\t0\t0\t1,2,3,0,0,0,0,0\t\t1\t<=1s\t\t\t\t\t\n");
        // The judgment of a start or a seek: one place holds the levels.
        {
            using namespace doujin::policy;
            const auto level = [](Measured m) { return judge(m).level; };
            // Time: a cold start warns from 1 s, a warm one and a seek from 0.5 s; all are an error from 5 s.
            assert(level({.us = 999'999, .cold = true}) == Level::fine && level({.us = 1'000'000, .cold = true}) == Level::warning);
            assert(level({.us = 499'999}) == Level::fine && level({.us = 500'000}) == Level::warning);
            assert(level({.us = 700'000, .seek = true, .cold = true}) == Level::warning);  // a seek is never cold
            assert(level({.us = 4'999'999, .cold = true}) == Level::warning && level({.us = 5'000'000, .cold = true}) == Level::error);
            assert(std::string_view(judge({.us = 5'000'000}).why) == "5 s or more");
            // A failure is an error however quick; a start left before it reached audio is not judged.
            assert(level({.us = 100, .reached = false, .failed = true}) == Level::error);
            assert(level({.us = 9'000'000, .reached = false}) == Level::fine);
            // How much of what is played was fetched, once the amount is more than a little.
            const std::uint64_t mib = 1'048'576;
            assert(level({.us = 100, .bytes = 4 * mib, .unit = 100 * mib}) == Level::fine);
            assert(level({.us = 100, .bytes = 12 * mib, .unit = 100 * mib}) == Level::warning);
            assert(level({.us = 100, .bytes = 60 * mib, .unit = 100 * mib}) == Level::error);
            assert(level({.us = 100, .bytes = std::uint64_t{921'600}, .unit = mib}) == Level::fine);   // most of a small track, but little
            assert(level({.us = 100, .bytes = 3 * mib}) == Level::fine);                   // size not known: no share to judge
            // The amount itself, whatever share it is: a large image hides a large fetch.
            assert(level({.us = 100, .bytes = 4 * mib, .unit = 400 * mib}) == Level::fine);
            assert(level({.us = 100, .bytes = 5 * mib, .unit = 400 * mib}) == Level::warning);
            assert(level({.us = 100, .bytes = 17 * mib, .unit = 400 * mib}) == Level::error);
            assert(std::string_view(judge({.us = 100, .bytes = 17 * mib}).why) == "over 16 MiB fetched");  // size not known
            // All of it fetched (nine tenths or more) is an error with a name of its own, to be counted.
            assert(std::string_view(judge({.us = 100, .bytes = 19 * mib, .unit = 20 * mib}).why) == "all of it fetched");
            assert(std::string_view(judge({.us = 100, .bytes = 12 * mib, .unit = 20 * mib}).why) == "over half of it fetched");
            assert(std::string_view(judge({.us = 100, .bytes = 30 * mib, .unit = 20 * mib}).why) == "all of it fetched");
            // The share is of what the start itself read: what another reader or read-ahead fetched meanwhile is not its own.
            assert(std::string_view(judge({.us = 100, .bytes = 3 * mib, .unit = 20 * mib}).why) == "over a tenth of it fetched");
            assert(level({.us = 100, .bytes = 3 * mib, .unit = 20 * mib, .used = mib / 2}) == Level::fine);
            assert(level({.us = 100, .bytes = 3 * mib, .unit = 20 * mib, .used = 0}) == Level::fine);
            assert(std::string_view(judge({.us = 100, .bytes = 3 * mib, .unit = 20 * mib, .used = 19 * mib}).why) ==
                   "over a tenth of it fetched");  // never more than was fetched
            assert(std::string_view(judge({.us = 100, .bytes = 19 * mib, .unit = 20 * mib, .used = 19 * mib}).why) == "all of it fetched");
            // Requests: many, and many small ones.
            assert(level({.us = 100, .requests = 7, .bytes = 3 * mib}) == Level::fine);
            assert(level({.us = 100, .requests = 8, .bytes = 3 * mib}) == Level::warning);
            assert(level({.us = 100, .requests = 20, .bytes = 3 * mib}) == Level::error);
            assert(level({.us = 100, .seek = true, .requests = 3, .bytes = 3 * mib}) == Level::warning);
            assert(level({.us = 100, .seek = true, .requests = 8, .bytes = 3 * mib}) == Level::error);
            assert(std::string_view(judge({.us = 100, .requests = 9, .bytes = std::uint64_t{82'944}}).why) == "very small requests");
            assert(level({.us = 100, .requests = 9, .bytes = std::uint64_t{368'640}}) == Level::warning);
            // The worst rule decides, and says why.
            const auto both = judge({.us = 700'000, .requests = 25, .bytes = 3 * mib});
            assert(both.level == Level::error && std::string_view(both.why) == "too many requests");
            assert(std::string_view(level_names[static_cast<std::size_t>(Level::warning)]) == "warning");
        }
        // A start is judged by the policy's lines; the row names the policy and the band, and keeps the raw time.
        using doujin::policy::band;
        assert(band(0) == 0 && band(1'000'000) == 0 && band(1'000'001) == 1);
        assert(band(5'000'000) == 1 && band(5'000'001) == 2);
        assert(band(60'000'000) == 2 && band(60'000'001) == 3);
        StartLog slow;
        Start late{};
        late.us = 7'300'000;
        late.kind = Kind::cue_track;
        slow.record(late);
        late.outcome = Outcome::cancelled;  // never reached audio: no band
        slow.record(late);
        const auto rows = export_rows(slow, "starts");
        assert(rows.find("\t7300000\tus\t0\t0\t0,0,0,0,0,0,0,0\t\t1\t5-60s\terror\t5 s or more\t\t\t\n") != rows.npos);
        assert(rows.find("\tcancelled\t7300000\tus\t0\t0\t\t\t\t\t\t\t\t\t\n") != rows.npos);  // left before audio: no band, no mark
        assert(std::string(export_header).ends_with("\treference\tpolicy\tband\tmark\twhy\tsize\texplained\tused\n"));
    }
    assert(measures_rate(Kind::throughput) && !measures_rate(Kind::window) && !measures_rate(Kind::first_byte));

    // The caches, seen: each playback start's time to first audio by how much of it the start cache served, and each
    // distant read inside a deflated member by the bytes inflated from the archive cursor it started at.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::start_cache)]) == "Start cache");
    assert(category_count(Kind::start_cache) == 3 && !measures_bytes(Kind::start_cache));
    assert(std::string_view(category_names(Kind::start_cache)[0]) == "All served");
    assert(std::string_view(category_names(Kind::start_cache)[1]) == "Partly served");
    assert(std::string_view(category_names(Kind::start_cache)[2]) == "Not held");
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::archive_cursor)]) == "Archive cursor");
    // Without a cursor: a first pass (never inflated there, so none could exist) or missed (inflated before, none kept).
    assert(category_count(Kind::archive_cursor) == 4 && measures_bytes(Kind::archive_cursor));
    assert(std::string_view(category_names(Kind::archive_cursor)[0]) == "Sticky cursor");
    assert(std::string_view(category_names(Kind::archive_cursor)[1]) == "Grid cursor");
    assert(std::string_view(category_names(Kind::archive_cursor)[2]) == "First pass");
    assert(std::string_view(category_names(Kind::archive_cursor)[3]) == "Missed");

    // Seeks on compressed members by what they started from: the archive cursor categories, or no distant read.
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::seek_cursor)]) == "Seek by cursor");
    assert(category_count(Kind::seek_cursor) == 5 && !measures_bytes(Kind::seek_cursor));
    for (std::size_t category = 0; category < 4; ++category)
        assert(std::string_view(category_names(Kind::seek_cursor)[category]) ==
               std::string_view(category_names(Kind::archive_cursor)[category]));
    assert(std::string_view(category_names(Kind::seek_cursor)[4]) == "In memory");

    // Pre-warm: each file warmed, by what was warmed (time). Pre-warm used: playback starts by where their start-cache
    // bytes came from (time to first audio).
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::prewarm)]) == "Pre-warm");
    assert(category_count(Kind::prewarm) == 3 && !measures_bytes(Kind::prewarm));
    assert(std::string_view(category_names(Kind::prewarm)[0]) == "Head");
    assert(std::string_view(category_names(Kind::prewarm)[1]) == "Head and tail");
    assert(std::string_view(category_names(Kind::prewarm)[2]) == "Failed");
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::prewarm_used)]) == "Pre-warm used");
    assert(category_count(Kind::prewarm_used) == 3 && !measures_bytes(Kind::prewarm_used));
    assert(std::string_view(category_names(Kind::prewarm_used)[0]) == "Pre-warmed");
    assert(std::string_view(category_names(Kind::prewarm_used)[1]) == "Played before");
    assert(std::string_view(category_names(Kind::prewarm_used)[2]) == "Not held");
    assert(from_playback(Kind::start_cache) && from_playback(Kind::archive_cursor));

    {
        // Archive cursor samples name the reader that asked and time their own stages.
        assert(std::string_view(stage_names_of(Kind::archive_cursor)[0]) == "Restore");
        assert(std::string_view(stage_names_of(Kind::archive_cursor)[1]) == "Fetch");
        assert(std::string_view(stage_names_of(Kind::archive_cursor)[2]) == "Inflate");
        assert(std::string_view(stage_names_of(Kind::archive_cursor)[3]) == "Wait");
        assert(std::string_view(stage_names_of(Kind::file_start)[0]) == "Link resolution");
        assert(std::string_view(reader_names[static_cast<std::size_t>(Reader::none)]).empty());
        assert(std::string_view(reader_names[static_cast<std::size_t>(Reader::playback)]) == "Playback");
        assert(std::string_view(reader_names[static_cast<std::size_t>(Reader::decode)]) == "Other decode");
        assert(std::string_view(reader_names[static_cast<std::size_t>(Reader::metadata)]) == "Metadata");
        assert(std::string_view(reader_names[static_cast<std::size_t>(Reader::background)]) == "Background");
        StartLog readers;
        Start sample{4096, static_cast<Prior>(2), Host::mediafire, Storage::compressed, Format::flac, Kind::archive_cursor,
                     Outcome::completed};
        sample.reader = Reader::decode;
        readers.record(sample);
        const auto rows = readers.details(Slice{}, Pick{});
        assert(rows.size() == 1 && rows[0].reader == Reader::decode);
        assert(sizeof(Start) == 72);  // the reader fits the record's padding
        // A time kept in one byte comes back within a twentieth of itself; none stays none.
        assert(time_code(0) == 0 && time_of_code(0) == 0);
        for (const std::uint64_t us : {1'000ULL, 37'000ULL, 500'000ULL, 1'160'000ULL, 5'230'000ULL, 90'000'000ULL}) {
            const auto back = time_of_code(time_code(us));
            assert(time_code(us) != 0 && back > us - us / 20 && back < us + us / 20);
        }
        assert(time_code(1) == 1 && time_code(UINT64_MAX / 2) == 255);
        // The statistics file carries what the link explains of a start beside the start's own time.
        StartLog told;
        Start with{};
        with.us = 1'200'000;
        with.kind = Kind::file_start;
        with.explained = time_code(800'000);
        told.record(with);
        const auto told_rows = export_rows(told, "starts");
        assert(std::string(export_header).ends_with("\tmark\twhy\tsize\texplained\tused\n"));
        const auto used_at = told_rows.rfind('\t');
        const auto explained = std::stoull(told_rows.substr(told_rows.rfind('\t', used_at - 1) + 1));
        assert(explained > 760'000 && explained < 840'000);
        // What a start itself read is kept in 64 KiB blocks, rounded up, in a record no larger than before.
        static_assert(sizeof(Start) == 72);
        Start reading{};
        assert(!reading.used_known() && reading.used() == 0);
        reading.used(0);
        assert(reading.used_known() && reading.used() == 0);
        reading.used(100'000);
        assert(reading.used() == 131'072);
        reading.used(1);
        assert(reading.used() == 65'536);
        // The timelines kept for starts and seeks are written out by the row they belong to.
        StartLog traced;
        Start plain_start{};
        plain_start.us = 100;
        plain_start.kind = Kind::file_start;
        traced.record(plain_start);                // row 1: no timeline
        Start sought{};
        sought.us = 5'670'000;
        sought.kind = Kind::seek;
        sought.timeline = 7;
        traced.record(sought);                     // row 2
        Start gone{};
        gone.us = 200;
        gone.kind = Kind::seek;
        gone.timeline = 9;                         // row 3: its timeline is no longer kept
        traced.record(gone);
        const auto timelines = export_timelines(traced, "starts", [](std::uint32_t id) {
            return id == 7 ? std::optional<std::string>("+0.000 s\t0.9 s\tstream from byte 100\n") : std::nullopt;
        });
        assert(timelines == "starts 2\tSeek\t5670000\n+0.000 s\t0.9 s\tstream from byte 100\n\n");
        assert(export_rows(traced, "starts").find("starts\t2\tSeek\t") != std::string::npos);
    }
    {
        // What a log costs in memory: its records, each track's path once, and its histograms.
        StartLog costs;
        const auto empty = costs.memory_bytes();
        const auto track = costs.track("C:\\Music\\DoujinStyle\\a fairly long reference name.djt");
        for (int i = 0; i < 100; ++i)
            costs.record({1000, Prior::nothing, Host::mediafire, Storage::stored, Format::flac, Kind::file_start,
                          Outcome::completed, 0, track});
        const auto hundred = costs.memory_bytes();
        assert(hundred >= empty + 100 * sizeof(Start));
        for (int i = 0; i < 100; ++i)
            costs.record({1000, Prior::nothing, Host::mediafire, Storage::stored, Format::flac, Kind::file_start,
                          Outcome::completed, 0, track});
        assert(costs.memory_bytes() - hundred < 100 * sizeof(Start) + 4096);  // the path is not stored again
        assert(costs.samples() == 200 && costs.cap() == 65536);
    }

    // A format is an open set of labels: the decoder's codec name when the catalog has it, else the member's
    // extension; a named file is never "Other". Labels are listed after the fixed four, in the order met.
    {
        using doujin::stats::format_list;
        using doujin::stats::format_name;
        using doujin::stats::format_of;
        assert(format_of("FLAC", "a.mp3") == Format::flac);
        assert(format_of("PCM", "a.bin") == Format::wav);
        assert(format_of("", "disc 1/01 Track.MP3") == Format::mp3);
        assert(format_of("", "x.wav") == Format::wav && format_of("", "x.flac") == Format::flac);
        const auto opus = format_of("Opus", "a.opus");
        assert(opus != Format::other && format_name(opus) == "Opus");
        assert(format_of("Opus", "b.ogg") == opus);
        const auto tak = format_of("", "a.TAK");
        assert(tak != Format::other && tak != opus && format_name(tak) == ".tak");
        assert(format_of("", "b.tak") == tak);
        assert(format_of("", "no extension") == Format::other);
        assert(format_of("", "odd.ex t") == Format::other && format_of("", "long.extension") == Format::other);
        assert(format_of("", "folder.d/name") == Format::other);
        assert(format_name(Format::other) == "Other" && format_name(Format::mp3) == "MP3");
        assert(format_name(format_of("AAC	LC", "a.m4a")) == "AAC??LC");
        const auto listed = format_list();
        assert(listed.size() >= 7 && listed[0] == "FLAC" && listed[3] == "Other");
        assert(listed[static_cast<std::size_t>(opus)] == "Opus" && listed[static_cast<std::size_t>(tak)] == ".tak");
        // The set is bounded: past its room a new label is "Other", and those already met keep their place.
        for (int i = 0; i < 400; ++i) (void)format_of("codec " + std::to_string(i), "");
        assert(format_list().size() <= 256);
        assert(format_of("one label too many", "") == Format::other);
        assert(format_of("Opus", "") == opus && format_name(tak) == ".tak");
    }
}
