// One archive session has one transport. Owner-measured problem (release 10473, 0.2.0-dev.416):
// playback starts waited ~450 ms per read behind a background scanner's 2 MiB requests.
// Contract: waiters are served by reader class (playback start/seek, then streaming, then
// metadata, then background), FIFO within a class; background requests are capped so playback
// never waits behind more than one small request; only playback windows grow.
#include "fetch_gate.hpp"
#include <cassert>
#include <cstdint>

int main() {
    using doujin::FetchGate;
    using doujin::ReadClass;
    constexpr std::uint64_t kib = 1024;

    FetchGate gate;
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
    assert(read_class(ReaderRole::background, 50 * 1024 * kib) == ReadClass::background);
    assert(read_class(ReaderRole::metadata, 50 * 1024 * kib) == ReadClass::metadata);

    // Request windows per class: exact for starts/seeks and metadata, growing for streaming,
    // capped small for background so a playback waiter waits behind at most one small request.
    using doujin::class_read_ahead;
    assert(class_read_ahead(ReadClass::interactive, 0) == 0);
    assert(class_read_ahead(ReadClass::metadata, 50 * 1024 * kib) == 0);
    assert(class_read_ahead(ReadClass::streaming, 2048 * kib) == 2048 * kib);
    assert(class_read_ahead(ReadClass::background, 50 * 1024 * kib) == doujin::background_window);
    assert(doujin::background_window == 256 * kib);
    assert(class_read_ahead(ReadClass::background, 64 * kib) == 0);

    // Background readers follow playback of the same member. Owner console on 416 (release
    // 10473): the waveform seekbar read each 25-30 MB track in 4-13 s, beyond the 16 MiB shared
    // cache, so playback fetched the same bytes again; after a skip it kept reading the old track.
    using doujin::PlaybackFollow;
    using Decision = PlaybackFollow::Decision;
    constexpr std::uint64_t mib = 1024 * kib;
    static_assert(PlaybackFollow::lead == 2 * mib);
    PlaybackFollow follow;
    assert(follow.decide(100 * mib, 101 * mib) == Decision::unfollowed);  // nobody playing
    const auto track = follow.join(50 * mib, 450 * mib);                   // playback over a member
    // Until playback has fetched something itself it has no frontier: a background reader of
    // its member waits instead of fetching the opening bytes first (owner: "the seek bar wins
    // against the actual playhead" at a track start).
    assert(follow.decide(50 * mib, 50 * mib + 64 * kib) == Decision::wait);
    assert(follow.decide(214 * mib, 214 * mib + 64 * kib) == Decision::wait);
    follow.played(track, 214 * mib, 214 * mib + 64 * kib);                 // CUE track start
    assert(follow.decide(214 * mib, 215 * mib) == Decision::allow);        // what playback has, plus lead
    assert(follow.decide(216 * mib, 216 * mib + 64 * kib) == Decision::allow);
    assert(follow.decide(217 * mib, 218 * mib) == Decision::wait);         // beyond the lead: wait
    assert(follow.decide(60 * mib, 61 * mib) == Decision::unfollowed);     // before this run
    assert(follow.decide(500 * mib, 501 * mib) == Decision::unfollowed);   // another member
    follow.played(track, 214 * mib + 64 * kib, 216 * mib);                 // playback streams on
    assert(follow.decide(217 * mib, 218 * mib) == Decision::allow);
    follow.played(track, 300 * mib, 300 * mib + 64 * kib);                 // seek: a new run
    assert(follow.decide(217 * mib, 218 * mib) == Decision::unfollowed);
    assert(follow.decide(301 * mib, 302 * mib) == Decision::allow);
    assert(follow.decide(303 * mib, 304 * mib) == Decision::wait);
    // A waiting reader resumes when playback advances, and is released when playback leaves.
    int checks = 0;
    assert(follow.wait(303 * mib, 304 * mib, [&] {
        if (++checks == 2) follow.played(track, 300 * mib + 64 * kib, 302 * mib);
    }) == Decision::allow);
    checks = 0;
    assert(follow.wait(400 * mib, 401 * mib, [&] {
        if (++checks == 2) follow.leave(track);
    }) == Decision::unfollowed);
    assert(follow.decide(301 * mib, 302 * mib) == Decision::unfollowed);
    // Two playback readers (gapless preload): following either is enough.
    const auto a = follow.join(0, 100 * mib);
    const auto b = follow.join(100 * mib, 200 * mib);
    follow.played(a, 10 * mib, 11 * mib);
    follow.played(b, 100 * mib, 100 * mib + 64 * kib);
    assert(follow.decide(12 * mib, 13 * mib) == Decision::allow);
    assert(follow.decide(150 * mib, 151 * mib) == Decision::wait);
    // An abort while waiting propagates.
    bool threw = false;
    try {
        (void)follow.wait(150 * mib, 151 * mib, [] { throw 7; });
    } catch (int) {
        threw = true;
    }
    assert(threw);
}
