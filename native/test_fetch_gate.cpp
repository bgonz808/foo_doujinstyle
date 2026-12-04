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
}
