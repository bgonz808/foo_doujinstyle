// Connection reuse is learned per host from the requests' own times.
#include "connection_reuse.hpp"
#include <cassert>

int main() {
    using doujin::connection_reuse::Health;
    using doujin::connection_reuse::Registry;

    // Healthy reuse: a reused request no slower than new ones keeps reuse on.
    Health healthy;
    assert(healthy.reuse());
    assert(!healthy.record(true, 0.30));
    assert(!healthy.record(false, 0.25));
    assert(healthy.reuse());

    // The first reused request that stalls turns reuse off, once.
    Health mega;
    mega.record(true, 0.29);
    mega.record(true, 0.31);
    assert(mega.record(false, 20.1));  // this request is the one that decided
    assert(!mega.reuse());
    assert(!mega.record(false, 20.0));  // decided already: not reported again
    assert(mega.new_median() > 0.28 && mega.new_median() < 0.32);
    assert(mega.stalled_seconds() > 20.0 && mega.stalled_seconds() < 20.2);

    // Below the floor: slow relative to new connections, but too short to matter.
    Health brief;
    brief.record(true, 0.3);
    assert(!brief.record(false, 1.5));
    assert(brief.reuse());
    // Above the floor but not much slower than new connections on this host.
    Health slow_host;
    slow_host.record(true, 1.0);
    assert(!slow_host.record(false, 3.0));
    assert(slow_host.reuse());
    // No new-connection time yet: no baseline, no decision.
    Health unknown;
    assert(!unknown.record(false, 20.0));
    assert(unknown.reuse());

    // A slow reused request is not a stall: true stalls take ~20 s, slow links a few seconds.
    Health slow_link;
    slow_link.record(true, 0.3);
    assert(!slow_link.record(false, 3.0));
    assert(slow_link.reuse());
    static_assert(doujin::connection_reuse::stall_floor_seconds == 5.0);

    // The registry keeps hosts apart.
    Registry registry;
    registry.record("MEGA", true, 0.3);
    assert(registry.record("MEGA", false, 20.1));
    registry.record("MediaFire", true, 0.4);
    registry.record("MediaFire", false, 0.2);
    assert(!registry.reuse("MEGA"));
    assert(registry.reuse("MediaFire"));
    assert(registry.reuse("example.org"));
    const auto seen = registry.health("MEGA");
    assert(!seen.reuse() && seen.stalled_seconds() > 20.0);
}
