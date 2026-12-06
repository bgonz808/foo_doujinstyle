// Which bytes of a remote file were fetched, and when: refetches split recent from older.
#include "fetched_ranges.hpp"
#include <cassert>

int main() {
    using doujin::FetchedRanges;
    using namespace std::chrono_literals;
    const auto t0 = FetchedRanges::Clock::time_point{} + 1000s;

    FetchedRanges ranges;
    const auto none = ranges.overlap(0, 999, t0, 60s);
    assert(none.recent == 0 && none.older == 0);

    // Ranges fetched close together in time and touching merge into one.
    ranges.add(1000, 1999, t0);
    ranges.add(2000, 2999, t0 + 1s);
    assert(ranges.size() == 1);

    // A request over [1500, 3499] fetches 1500 bytes again ten seconds later: a recent duplicate.
    const auto again = ranges.overlap(1500, 3499, t0 + 10s, 60s);
    assert(again.recent == 1500 && again.older == 0);
    // Two minutes later the same bytes are an older re-read (a re-listen, after eviction).
    const auto later = ranges.overlap(1500, 3499, t0 + 120s, 60s);
    assert(later.recent == 0 && later.older == 1500);

    // A new fetch takes over the bytes it covers; what it does not cover keeps its own time.
    ranges.add(1500, 3499, t0 + 120s);
    const auto mixed = ranges.overlap(1000, 3499, t0 + 130s, 60s);
    assert(mixed.recent == 2000 && mixed.older == 500);

    // One fetch over several older ranges takes over all of them.
    FetchedRanges spread;
    spread.add(0, 10, t0);
    spread.add(20, 30, t0 + 10s);
    spread.add(40, 50, t0 + 20s);
    spread.add(5, 45, t0 + 200s);
    const auto spread_all = spread.overlap(0, 50, t0 + 210s, 60s);
    assert(spread_all.recent == 41 && spread_all.older == 10);
    assert(spread.size() == 3);

    // Bounded: past the cap the oldest ranges are forgotten.
    FetchedRanges small(2);
    small.add(0, 99, t0);
    small.add(1000, 1099, t0 + 100s);
    small.add(2000, 2099, t0 + 200s);
    assert(small.size() == 2);
    const auto forgotten = small.overlap(0, 99, t0 + 201s, 60s);
    assert(forgotten.recent == 0 && forgotten.older == 0);
    const auto kept = small.overlap(1000, 1099, t0 + 201s, 60s);
    assert(kept.older == 100);
}
