// Reusing resolved download links, per hosting provider, with a circuit breaker. Owner, on
// 0.2.0-dev.447 ("Reuse recent MediaFire download links (experimental)" turned on: sessions
// opened in ~250 ms instead of ~1.2 s): tie reuse to hosting rather than MediaFire, take the
// fast way by default, fall back to the safe way only when demanded, and retry the fast way
// after a bounded period even if that only relearns the fallback.
#include "link_reuse.hpp"
#include <cassert>
#include <chrono>

int main() {
    using namespace std::chrono_literals;
    using doujin::links::Host;
    using doujin::links::LinkBreaker;
    using doujin::links::policy;
    using Clock = std::chrono::steady_clock;

    // Which hosts' resolved links may be reused, and for how long.
    assert(policy(Host::mediafire).reusable && policy(Host::mediafire).lifetime == 5min);
    assert(!policy(Host::mega).reusable);    // not implemented for MEGA yet
    assert(!policy(Host::direct).reusable);  // nothing resolved to reuse

    LinkBreaker breaker;
    const Clock::time_point t0{};
    assert(breaker.try_fast(Host::mediafire, t0));  // fast by default
    breaker.failed(Host::mediafire, t0);            // the reused link failed: fall back
    assert(!breaker.try_fast(Host::mediafire, t0 + 1min));
    assert(!breaker.try_fast(Host::mediafire, t0 + 9min));
    assert(breaker.try_fast(Host::mediafire, t0 + 10min));  // one more try after the cool-down
    breaker.failed(Host::mediafire, t0 + 10min);            // still failing: longer cool-down
    assert(!breaker.try_fast(Host::mediafire, t0 + 29min));
    assert(breaker.try_fast(Host::mediafire, t0 + 30min));
    breaker.failed(Host::mediafire, t0 + 30min);  // 40 min
    breaker.failed(Host::mediafire, t0 + 70min);  // capped at 60 min
    assert(!breaker.try_fast(Host::mediafire, t0 + 129min));
    assert(breaker.try_fast(Host::mediafire, t0 + 130min));
    breaker.succeeded(Host::mediafire);  // fast again; the next failure starts over at 10 min
    assert(breaker.try_fast(Host::mediafire, t0 + 131min));
    breaker.failed(Host::mediafire, t0 + 131min);
    assert(breaker.try_fast(Host::mediafire, t0 + 141min));

    // Hosts are independent.
    LinkBreaker other;
    other.failed(Host::mega, t0);
    assert(other.try_fast(Host::mediafire, t0) && !other.try_fast(Host::mega, t0 + 1min));
}
