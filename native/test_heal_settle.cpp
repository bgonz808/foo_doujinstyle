// Playback heal requests (owner direction 2026-12-04: playback heals the reference library): one
// worker run per disc image, not one per learned point. Requests coalesce by key (the image's
// saved map) and are sent once they have been quiet for the settle delay; the latest request for
// a key wins; settled keys go out oldest first.
#include "heal_settle.hpp"
#include <cassert>
#include <chrono>
#include <string>

int main() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    const Clock::time_point t0{};
    doujin::heal::Settle<std::string> settle(4s);
    assert(settle.empty() && !settle.next_due() && !settle.take(t0));

    settle.signal("disc-a", "a1", t0);
    assert(!settle.empty() && settle.next_due() == t0 + 4s);
    assert(!settle.take(t0 + 3s));                  // not quiet long enough
    settle.signal("disc-a", "a2", t0 + 3s);          // more points learned: replaces, restarts
    assert(settle.next_due() == t0 + 7s && !settle.take(t0 + 5s));
    settle.signal("disc-b", "b1", t0 + 4s);
    assert(settle.next_due() == t0 + 7s);
    assert(settle.take(t0 + 7s) == std::string("a2"));  // the latest request for the key
    assert(!settle.take(t0 + 7s));                       // b settles at 8 s
    assert(settle.next_due() == t0 + 8s && settle.take(t0 + 9s) == std::string("b1"));
    assert(settle.empty() && !settle.next_due());

    // Several settled at once: oldest due first.
    settle.signal("x", "x1", t0 + 10s);
    settle.signal("y", "y1", t0 + 11s);
    assert(settle.take(t0 + 20s) == std::string("x1") && settle.take(t0 + 20s) == std::string("y1"));

    // Bounded: past the cap the oldest pending key is dropped (it will be signalled again by its
    // next playback; nothing is lost from the catalog).
    doujin::heal::Settle<int> small(1s, 2);
    small.signal("k1", 1, t0);
    small.signal("k2", 2, t0 + 1ms);
    small.signal("k3", 3, t0 + 2ms);
    assert(small.take(t0 + 5s) == 2 && small.take(t0 + 5s) == 3 && small.empty());
    small.clear();
    assert(small.empty());
}
