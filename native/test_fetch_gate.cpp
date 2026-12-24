// One archive session has one transport. Owner-measured problem (release 10473, 0.2.0-dev.416):
// playback starts waited ~450 ms per read behind a background scanner's 2 MiB requests.
// Contract: waiters are served by reader class (playback start/seek, then streaming, then
// metadata, then background), FIFO within a class; background requests are capped so playback
// never waits behind more than one small request; only playback windows grow.
#include "fetch_gate.hpp"
#include <cassert>
#include <chrono>
#include <cstdint>

int main() {
    using doujin::FetchGate;
    using doujin::ReadClass;
    constexpr std::uint64_t kib = 1024, mib = 1024 * kib;

    using Clock = std::chrono::steady_clock;
    Clock::time_point now{};
    FetchGate gate([&] { return now; });
    const auto b1 = gate.enqueue(ReadClass::background);
    assert(gate.try_begin(b1));
    const auto b2 = gate.enqueue(ReadClass::background);
    const auto i1 = gate.enqueue(ReadClass::interactive);
    const auto s1 = gate.enqueue(ReadClass::streaming);
    const auto m1 = gate.enqueue(ReadClass::metadata);
    const auto i2 = gate.enqueue(ReadClass::interactive);
    // One transport: nobody else starts while a request is in flight.
    assert(!gate.try_begin(i1) && !gate.try_begin(b2));
    gate.end(b1);
    // Playback start/seek first (FIFO within its class), background last.
    assert(!gate.try_begin(b2) && !gate.try_begin(s1) && !gate.try_begin(i2));
    assert(gate.try_begin(i1));
    gate.end(i1);
    assert(!gate.try_begin(s1));
    assert(gate.try_begin(i2));
    gate.end(i2);
    assert(gate.try_begin(s1));
    gate.end(s1);
    assert(!gate.try_begin(b2));
    assert(gate.try_begin(m1));
    gate.end(m1);
    // A playback start just ended: background waits until the session has been quiet.
    assert(!gate.try_begin(b2));
    now += doujin::startup_quiet;
    assert(gate.try_begin(b2));
    gate.end(b2);
    // A waiter that gives up (Stop) leaves the queue without blocking anyone.
    const auto held = gate.enqueue(ReadClass::background);
    assert(gate.try_begin(held));
    const auto gone = gate.enqueue(ReadClass::interactive);
    const auto next = gate.enqueue(ReadClass::background);
    gate.cancel(gone);
    gate.end(held);
    assert(gate.try_begin(next));
    gate.end(next);

    // Reader classes from role and contiguity.
    using doujin::ReaderRole;
    using doujin::read_class;
    assert(read_class(ReaderRole::playback, 0) == ReadClass::interactive);
    assert(read_class(ReaderRole::playback, 127 * kib) == ReadClass::interactive);
    assert(read_class(ReaderRole::playback, 128 * kib) == ReadClass::streaming);
    assert(read_class(ReaderRole::background, 50 * mib) == ReadClass::background);
    assert(read_class(ReaderRole::metadata, 50 * mib) == ReadClass::metadata);

    // Request windows per class: one start_window read at a playback start/seek (owner console
    // on 447: a track start paid two 64 KiB round trips at the start position), exact for
    // metadata, growing for streaming, capped small for background so a playback waiter waits
    // behind at most one small request.
    using doujin::class_read_ahead;
    static_assert(doujin::start_window == 256 * kib);
    assert(class_read_ahead(ReadClass::interactive, 0) == doujin::start_window);
    assert(class_read_ahead(ReadClass::interactive, 100 * kib) == doujin::start_window);
    // Where a windowed fetch begins: a start/seek read begins exactly at the start position (not
    // aligned down, which would spend the window on bytes before the track); streaming and
    // background windows align down to the cache block when that stays within the window.
    using doujin::fetch_start;
    constexpr std::uint64_t block = 256 * kib;
    assert(fetch_start(143 * mib + 77, doujin::start_window, ReadClass::interactive, block) ==
           143 * mib + 77);
    assert(fetch_start(10 * block + 5, 2048 * kib, ReadClass::streaming, block) == 10 * block);
    assert(fetch_start(10 * block + 5, 256 * kib, ReadClass::background, block) == 10 * block);
    // A step back that lands just before held bytes reaches as far back again as the gap it fills, so that the next,
    // smaller step back is already held; at most step_back_most, and never before the file's first byte.
    using doujin::step_back_start;
    assert(step_back_start(7'411'541, 8'127'707, 0) == 7'411'541 - doujin::step_back_most);   // a gap of 716 KiB: capped
    assert(step_back_start(7'283'151, 7'411'541, 0) == 7'283'151 - (7'411'541 - 7'283'151));   // a gap of 128 KiB: as far again
    assert(step_back_start(1000, 3000, 0) == 0 && step_back_start(1000, 3000, 500) == 500);    // not before its first byte
    assert(step_back_start(1000, 3000, 1000) == 1000);
    assert(step_back_start(5000, 5000, 0) == 5000 && step_back_start(5000, 4000, 0) == 5000);  // nothing held after it
    assert(fetch_start(10 * block + 5, 0, ReadClass::streaming, block) == 10 * block + 5);  // exact read
    assert(class_read_ahead(ReadClass::metadata, 50 * mib) == 0);
    assert(class_read_ahead(ReadClass::streaming, 2048 * kib) == 2048 * kib);
    assert(class_read_ahead(ReadClass::background, 50 * mib) == doujin::background_window);
    assert(doujin::background_window == 256 * kib);
    assert(class_read_ahead(ReadClass::background, 64 * kib) == 0);

    // Background readers follow playback of the same member. Owner console on 416 (release
    // 10473): the waveform seekbar read each 25-30 MB track in 4-13 s, beyond the 16 MiB shared
    // cache, so playback fetched the same bytes again; after a skip it kept reading the old track.
    using doujin::PlaybackFollow;
    using Decision = PlaybackFollow::Decision;
    // Lead: half the 16 MiB session cache. Owner console on 0.2.0-dev.464: Minibar aborted its
    // scans ("Scanning too slow, aborting...") when paced to the playhead with a 2 MiB lead.
    constexpr std::uint64_t L = PlaybackFollow::lead;
    static_assert(L == 8 * mib);
    PlaybackFollow follow;
    assert(follow.decide(100 * mib, 101 * mib) == Decision::unfollowed);  // nobody playing
    const auto track = follow.join(50 * mib, 450 * mib);                   // playback over a member
    // Until playback has fetched something itself it has no frontier: a background reader of
    // its member waits instead of fetching the opening bytes first (owner: "the seek bar wins
    // against the actual playhead" at a track start).
    assert(follow.decide(50 * mib, 50 * mib + 64 * kib) == Decision::wait);
    assert(follow.decide(214 * mib, 214 * mib + 64 * kib) == Decision::wait);
    const std::uint64_t s = 214 * mib;
    follow.played(track, s, s + 64 * kib);                                  // CUE track start
    assert(follow.decide(s, s + mib) == Decision::allow);                   // what playback has, plus lead
    assert(follow.decide(s + L, s + L + 64 * kib) == Decision::allow);
    assert(follow.decide(s + L + mib, s + L + 2 * mib) == Decision::wait);  // beyond the lead: wait
    assert(follow.decide(60 * mib, 61 * mib) == Decision::unfollowed);      // before this run
    assert(follow.decide(500 * mib, 501 * mib) == Decision::unfollowed);    // another member
    follow.played(track, s + 64 * kib, s + 2 * mib);                        // playback streams on
    assert(follow.decide(s + L + mib, s + L + 2 * mib) == Decision::allow);
    const std::uint64_t seek_at = 300 * mib;
    follow.played(track, seek_at, seek_at + 64 * kib);                                  // seek: a new run
    assert(follow.decide(s + L + mib, s + L + 2 * mib) == Decision::unfollowed);
    assert(follow.decide(seek_at + mib, seek_at + 2 * mib) == Decision::allow);
    assert(follow.decide(seek_at + L + mib, seek_at + L + 2 * mib) == Decision::wait);
    // A waiting reader resumes when playback advances, and is released when playback leaves.
    int checks = 0;
    assert(follow.wait(seek_at + L + mib, seek_at + L + 2 * mib, [&] {
        if (++checks == 2) follow.played(track, seek_at + 64 * kib, seek_at + 2 * mib);
    }) == Decision::allow);
    checks = 0;
    assert(follow.wait(400 * mib, 401 * mib, [&] {
        if (++checks == 2) follow.leave(track);
    }) == Decision::unfollowed);
    assert(follow.decide(seek_at + mib, seek_at + 2 * mib) == Decision::unfollowed);
    // Two playback readers (gapless preload): following either is enough.
    const auto a = follow.join(0, 100 * mib);
    const auto b = follow.join(100 * mib, 200 * mib);
    follow.played(a, 10 * mib, 11 * mib);
    follow.played(b, 100 * mib, 100 * mib + 64 * kib);
    assert(follow.decide(12 * mib, 13 * mib) == Decision::allow);
    assert(follow.decide(150 * mib, 151 * mib) == Decision::wait);
    // A follower's read inside the lead fetches bytes playback will consume: it gets playback's
    // streaming class (not held after a start, so a seekbar scan keeps pace at network speed);
    // a waiting, unfollowed or orphaned one stays background.
    assert(doujin::follower_class(Decision::allow) == ReadClass::streaming);
    assert(doujin::follower_class(Decision::wait) == ReadClass::background);
    assert(doujin::follower_class(Decision::unfollowed) == ReadClass::background);
    // An abort while waiting propagates.
    bool threw = false;
    try {
        (void)follow.wait(150 * mib, 151 * mib, [] { throw 7; });
    } catch (int) {
        threw = true;
    }
    assert(threw);

    // Playback starts and seeks own the transport. Owner, on 0.2.0-dev.438: after a track
    // change the old track's seekbar scan kept fetching chunk by chunk while the new track
    // waited seconds. A background request is not admitted while a start/seek request is
    // waiting or in flight, nor until the session has been quiet for startup_quiet after
    // one; streaming and metadata requests are not held back.
    {
        Clock::time_point t{};
        FetchGate quiet([&] { return t; });
        const auto scan = quiet.enqueue(ReadClass::background);
        const auto start = quiet.enqueue(ReadClass::interactive);
        assert(quiet.try_begin(start));
        quiet.end(start);
        assert(!quiet.try_begin(scan));
        t += doujin::startup_quiet / 2;
        const auto meta = quiet.enqueue(ReadClass::metadata);
        assert(quiet.try_begin(meta));
        quiet.end(meta);
        const auto stream = quiet.enqueue(ReadClass::streaming);
        assert(quiet.try_begin(stream));
        quiet.end(stream);
        assert(!quiet.try_begin(scan));
        t += doujin::startup_quiet;
        assert(quiet.try_begin(scan));
        quiet.end(scan);
        static_assert(doujin::startup_quiet == std::chrono::milliseconds(1000));
    }

    // A background reader that was following a playback reader is cancelled once that
    // reader leaves (track changed or stopped): its reason to read is gone. One that never
    // followed (nothing was playing) is unaffected; a leader that only seeked elsewhere is
    // not a departure.
    {
        PlaybackFollow f;
        PlaybackFollow::Follower scan;
        const auto lead = f.join(0, 100 * mib);
        f.played(lead, 10 * mib, 11 * mib);
        assert(f.decide(10 * mib, 11 * mib, scan) == Decision::allow);
        f.played(lead, 50 * mib, 51 * mib);  // seek: still the leader
        assert(f.decide(12 * mib, 13 * mib, scan) == Decision::unfollowed);
        int n = 0;
        assert(f.wait(60 * mib, 61 * mib, [&] { if (++n == 2) f.leave(lead); }, scan) == Decision::orphaned);
        const auto next_track = f.join(0, 100 * mib);  // the next track, same member
        f.played(next_track, 5 * mib, 6 * mib);
        assert(f.decide(5 * mib, 6 * mib, scan) == Decision::orphaned);  // stays cancelled
        PlaybackFollow::Follower independent;
        assert(f.decide(200 * mib, 201 * mib, independent) == Decision::unfollowed);
        assert(f.decide(5 * mib, 6 * mib, independent) == Decision::allow);
    }

    // Bulk: windowed from the first read, after playback and metadata, clear of a start's quiet window.
    {
        using doujin::ReaderRole;
        constexpr std::uint64_t far = 64 * mib;
        assert(doujin::read_class(ReaderRole::bulk, 0) == ReadClass::bulk);
        assert(doujin::read_class(ReaderRole::bulk, far) == ReadClass::bulk);
        assert(doujin::class_read_ahead(ReadClass::bulk, 0) == doujin::start_window);
        assert(doujin::class_read_ahead(ReadClass::bulk, far) == doujin::stored_read_ahead(far));
        assert(doujin::class_read_ahead(ReadClass::bulk, far) > doujin::background_window);
        Clock::time_point t{};
        FetchGate bulk_gate([&] { return t; });
        const auto start = bulk_gate.enqueue(ReadClass::interactive);
        assert(bulk_gate.try_begin(start));
        const auto converting = bulk_gate.enqueue(ReadClass::bulk);
        const auto playing = bulk_gate.enqueue(ReadClass::streaming);
        const auto tags = bulk_gate.enqueue(ReadClass::metadata);
        bulk_gate.end(start);
        assert(!bulk_gate.try_begin(converting) && bulk_gate.try_begin(playing));
        bulk_gate.end(playing);
        assert(!bulk_gate.try_begin(converting) && bulk_gate.try_begin(tags));
        bulk_gate.end(tags);
        assert(!bulk_gate.try_begin(converting));  // the start's quiet window
        t += doujin::startup_quiet;
        assert(bulk_gate.try_begin(converting));
        bulk_gate.end(converting);
    }

    // Parallel lanes: several requests per archive at once, one lane always kept for a start or seek.
    {
        Clock::time_point t{};
        FetchGate lanes([&] { return t; }, 3);
        const auto playing = lanes.enqueue(ReadClass::streaming);
        const auto converting = lanes.enqueue(ReadClass::bulk);
        const auto tags = lanes.enqueue(ReadClass::metadata);
        assert(lanes.try_begin(playing));
        assert(lanes.try_begin(tags));             // alongside, in class order
        assert(!lanes.try_begin(converting));      // the last lane stays free for a start or seek
        const auto seek = lanes.enqueue(ReadClass::interactive);
        assert(lanes.try_begin(seek));             // at once, in the kept lane
        const auto more = lanes.enqueue(ReadClass::interactive);
        assert(!lanes.try_begin(more));            // every lane busy
        lanes.end(playing);
        assert(lanes.try_begin(more));             // a freed lane goes to the start first
        lanes.end(tags);
        assert(!lanes.try_begin(converting));      // two in flight: the last lane stays kept
        lanes.end(seek);
        assert(!lanes.try_begin(converting));      // a start just ended: bulk waits out the quiet
        t += doujin::startup_quiet;
        assert(lanes.try_begin(converting));
        lanes.end(more);
        lanes.end(converting);
        static_assert(doujin::archive_lanes == 3);
    }
    {
        // Playback and conversion reads reach past what they ask, start and seek windows included
        // (a stored member's start reads a fixed start window, not an exact read); metadata and
        // background reads stay as asked.
        using doujin::ReadClass;
        assert(doujin::reaches(ReadClass::interactive));
        assert(doujin::reaches(ReadClass::streaming));
        assert(doujin::reaches(ReadClass::bulk));
        assert(!doujin::reaches(ReadClass::metadata));
        assert(!doujin::reaches(ReadClass::background));
    }
}
