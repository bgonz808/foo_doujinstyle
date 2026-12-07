// Archive sessions outlive a track briefly (owner, 0.2.0-dev.447 console: every track of the
// same archive opened a new session, re-fetching the disc header over a new connection).
// Contract: the session in use stays whole until it has been idle `active_for`; then it is
// thinned (run starts and header kept) and kept `thinned_for`; a session superseded by another
// archive is thinned at once; at most `max_thinned` thinned sessions are kept; reopening a kept
// session makes it active again. Memory stays bounded and is released when idle.
#include "session_linger.hpp"
#include <cassert>
#include <chrono>
#include <memory>
#include <string>

namespace {
using Clock = std::chrono::steady_clock;
struct FakeSession {
    Clock::time_point used{};
    int thinned = 0;
    Clock::time_point last_used() const { return used; }
    void thin() { ++thinned; }
};
}  // namespace

int main() {
    using namespace std::chrono_literals;
    using Linger = doujin::SessionLinger<FakeSession>;
    Linger linger(60s, 10min, 2);
    const Clock::time_point t0{};

    auto a = std::make_shared<FakeSession>();
    a->used = t0;
    linger.retain("A", a, t0);
    assert(linger.held() == 1 && *linger.next_deadline() == t0 + 60s);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty
    a->used = t0 + 50s;  // still playing
    linger.sweep(t0 + 100s);
    assert(a->thinned == 0 && linger.held() == 1);
    assert(*linger.next_deadline() == t0 + 110s);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    linger.sweep(t0 + 111s);  // idle 61 s: thinned, still held
    assert(a->thinned == 1 && linger.held() == 1 && a.use_count() == 2);
    std::size_t visited = 0;
    linger.each([&](const FakeSession& session, bool active) { visited += &session == a.get() && !active; });  // every held session (Caches page)
    assert(visited == 1);
    assert(*linger.next_deadline() == t0 + 111s + 10min);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    linger.sweep(t0 + 111s + 10min);  // released
    assert(linger.held() == 0 && a.use_count() == 1 && !linger.next_deadline());

    // Switching archives thins the previous one at once; at most two thinned are kept.
    auto b = std::make_shared<FakeSession>(), c = std::make_shared<FakeSession>(),
         d = std::make_shared<FakeSession>(), e = std::make_shared<FakeSession>();
    const auto t1 = t0 + 1h;
    linger.retain("B", b, t1);
    linger.retain("C", c, t1 + 1s);
    assert(b->thinned == 1 && c->thinned == 0 && linger.held() == 2);
    linger.retain("D", d, t1 + 2s);
    linger.retain("E", e, t1 + 3s);
    assert(c->thinned == 1 && d->thinned == 1 && e->thinned == 0);
    assert(linger.held() == 3 && b.use_count() == 1);  // B, the oldest thinned, was released
    // Reopening a kept session makes it active again (the active one is thinned).
    linger.retain("C", c, t1 + 4s);
    assert(e->thinned == 1 && c->thinned == 1 && linger.held() == 3);
    // Retaining the active session again changes nothing.
    linger.retain("C", c, t1 + 5s);
    assert(c->thinned == 1 && e->thinned == 1);
    // On shutdown everything is released (connections closed while the host is still up).
    linger.clear();
    assert(linger.held() == 0 && c.use_count() == 1 && e.use_count() == 1 && !linger.next_deadline());
}
