// A repeated console message is limited to a burst per interval; what was held back is counted and reported.
#include "log_limit.hpp"
#include <cassert>
#include <chrono>

using namespace std::chrono_literals;

int main() {
    using doujin::log_limit::Limiter;
    const Limiter::Clock::time_point t0{};

    // The first messages of an interval print as they come.
    Limiter limiter(3, 5s);
    for (int i = 0; i < 3; ++i) {
        const auto decision = limiter.allow(t0 + std::chrono::milliseconds(i));
        assert(decision.print && decision.held == 0);
    }
    // Past the burst they are held back, and counted.
    for (int i = 0; i < 40; ++i) assert(!limiter.allow(t0 + 1s).print);
    assert(limiter.total() == 43);

    // The next interval's first message prints and says how many were held and over how long.
    const auto next = limiter.allow(t0 + 6s);
    assert(next.print && next.held == 40);
    assert(next.over >= 5s && next.over <= 6s);
    // Reported once: the message after it carries nothing.
    const auto after = limiter.allow(t0 + 6s + 1ms);
    assert(after.print && after.held == 0);

    // A quiet spell changes nothing: an occasional message always prints.
    Limiter rare(3, 5s);
    for (int i = 0; i < 20; ++i) assert(rare.allow(t0 + std::chrono::seconds(10 * i)).print);

    // The text a caller appends.
    assert(doujin::log_limit::suffix({true, 0, 0s}).empty());
    assert(doujin::log_limit::suffix({true, 40, 6s}) == " (40 more like this in the last 6 s)");
}
