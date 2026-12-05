// A sparse, log-spaced histogram (owner decisions 2026-12-04): bins exist only where values land
// (the DDSketch / OpenTelemetry exponential / Prometheus native histogram idea), 80 per decade by
// default; small counters with an exact overflow table - or saturating, or plain for wide counters -
// chosen at compile time so an unused feature costs nothing; exact special bins below and above the
// range and for invalid values; pairs merge to a coarser resolution (never split); and
// Kaplan-Meier on bins (a life table) for cancelled starts.
#include "sparse_histogram.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace {
bool close_to(double got, double want, double tolerance) { return std::fabs(got / want - 1.0) <= tolerance; }

// Reference: the exact Kaplan-Meier on raw times (both sorted). Completed starts are events,
// cancelled ones right-censored; each start at or past an event time is at risk then. The smallest
// event time where the estimated share done reaches q; none when too much was cancelled to tell.
std::optional<double> exact_km(const std::vector<std::uint64_t>& events, const std::vector<std::uint64_t>& censored,
                               double q) {
    double surviving = 1.0;
    for (std::size_t at = 0; at < events.size();) {
        const auto time = events[at];
        std::size_t done = 0;
        while (at + done < events.size() && events[at + done] == time) ++done;
        const auto later_censored =
            static_cast<std::size_t>(censored.end() - std::lower_bound(censored.begin(), censored.end(), time));
        const auto at_risk = (events.size() - at) + later_censored;
        surviving *= 1.0 - static_cast<double>(done) / static_cast<double>(at_risk);
        if (1.0 - surviving >= q - 1e-12) return static_cast<double>(time);
        at += done;
    }
    return std::nullopt;
}
}  // namespace

int main() {
    using namespace doujin::stats;
    const double step = std::pow(10.0, 1.0 / 80);  // one bin's width at 80 per decade (2.9%)

    // Empty: nothing held.
    LogHistogram<> empty;
    assert(empty.total() == 0 && !empty.quantile(0.5) && empty.bins_held() == 0 && empty.per_decade() == 80);
    assert(empty.first() == empty.last());

    // Bins: decades fall exactly on edges; each bin is 10^(1/80) wide; counters appear only when used,
    // as one contiguous run between the lowest and highest bin seen.
    LogHistogram<> h;
    h.add(1'000);
    assert(h.bins_held() == 1 && h.count(h.index_of(1'000)) == 1);
    assert(h.lower_edge(h.index_of(1'000)) == 1'000.0);
    assert(h.index_of(999.99) == h.index_of(1'000) - 1);
    assert(close_to(h.lower_edge(h.index_of(1'000) + 1), 1'000 * step, 1e-12));
    h.add(1'000'000);  // three decades on: 3 x 80 + 1 counters
    assert(h.bins_held() == 241);
    h.add(10);  // grows at the front too
    assert(h.bins_held() == 401 && h.count(h.index_of(10)) == 1 && h.count(h.index_of(1'000)) == 1);
    assert(h.total() == 3 && h.in_range() == 3 && h.first() == h.index_of(10) && h.last() == h.index_of(1e6) + 1);

    // Exact special bins: below the range (zero included), above it, and invalid values. They never
    // mix with the bins; quantiles that land there report the range's ends.
    LogHistogram<> special(80, 1, 1e10);
    special.add(0);
    special.add(0.5);
    special.add(1e10);
    special.add(std::numeric_limits<double>::infinity());
    special.add(std::numeric_limits<double>::quiet_NaN());
    special.add(5'000);
    assert(special.below() == 2 && special.above() == 2 && special.invalid() == 1 && special.in_range() == 1);
    assert(special.total() == 6 && special.bins_held() == 1);
    assert(*special.quantile(0.0) == 1.0 && *special.quantile(1.0) == 1e10);

    // A full small counter goes on in an exact overflow table: counts stay exact.
    LogHistogram<std::uint8_t> small;
    for (int i = 0; i < 1'000; ++i) small.add(2'000);
    small.add(2'000, 70'000);  // many at once
    assert(small.count(small.index_of(2'000)) == 71'000 && small.overflowed_bins() == 1);
    small.add(3'000);
    assert(small.count(small.index_of(3'000)) == 1 && small.overflowed_bins() == 1 && small.total() == 71'001);
    // Or it saturates and says so (the total stays exact).
    LogHistogram<std::uint8_t, WhenFull::saturate> capped;
    for (int i = 0; i < 300; ++i) capped.add(2'000);
    assert(capped.count(capped.index_of(2'000)) == 255 && capped.saturated() && capped.total() == 300);
    // Or, with a wide counter, it counts plainly and carries no overflow store at all (u8/u16 refuse
    // this combination at compile time).
    LogHistogram<std::uint32_t, WhenFull::none> wide;
    wide.add(2'000, 100'000);
    assert(wide.count(wide.index_of(2'000)) == 100'000);
    static_assert(sizeof(LogHistogram<std::uint32_t, WhenFull::none>) <
                  sizeof(LogHistogram<std::uint32_t, WhenFull::exact>));

    // Quantiles: within a bin of the sample at that rank.
    std::vector<double> values;
    LogHistogram<> times;
    for (int i = 0; i < 2'000; ++i) {
        const double us = 400'000 * std::pow(10.0, (i % 97) / 60.0) * (1 + (i % 7) / 50.0);
        values.push_back(us);
        times.add(us);
    }
    std::sort(values.begin(), values.end());
    for (const double q : {0.05, 0.25, 0.5, 0.75, 0.95}) {
        const auto exact = values[static_cast<std::size_t>(q * static_cast<double>(values.size() - 1))];
        assert(close_to(*times.quantile(q), exact, step * step - 1));
    }

    // Merging: the same as adding everything to one.
    LogHistogram<> a, b, both;
    for (const double us : {900.0, 5'000.0, 5'000.0, 70'000.0}) {
        a.add(us);
        both.add(us);
    }
    for (const double us : {0.0, 5'000.0, 2e6}) {
        b.add(us);
        both.add(us);
    }
    a.merge(b);
    assert(a.total() == both.total() && a.below() == both.below() && a.first() == both.first() && a.last() == both.last());
    for (int k = both.first(); k < both.last(); ++k) assert(a.count(k) == both.count(k));

    // Coarser by merging pairs of bins: exact sums, decades still on edges, never a split.
    auto coarse = both;
    coarse.downscale();
    assert(coarse.per_decade() == 40 && coarse.total() == both.total() && coarse.below() == both.below());
    assert(coarse.lower_edge(coarse.index_of(1'000)) == 1'000.0);
    const auto sum = [](const auto& histogram, double low, double high) {
        std::uint64_t n = 0;
        for (int k = histogram.index_of(low); k < histogram.index_of(high); ++k) n += histogram.count(k);
        return n;
    };
    assert(sum(coarse, 1'000, 10'000) == sum(both, 1'000, 10'000) && sum(coarse, 1'000, 10'000) == 3);
    // A budget of counters: the resolution halves until the run fits.
    LogHistogram<> budget(80, 1, 1e10, 100);
    budget.add(2);
    budget.add(5e8);
    assert(budget.per_decade() == 10 && budget.bins_held() <= 100 && budget.total() == 2);

    // Kaplan-Meier on bins (a life table): cancelled starts count as "at least this long".
    std::vector<std::uint64_t> done, cancelled;
    LogHistogram<> done_bins, cancelled_bins;
    for (int i = 0; i < 400; ++i) {
        const auto us = static_cast<std::uint64_t>(300'000 * std::pow(10.0, (i % 50) / 200.0));
        if (i % 4 == 3) {
            cancelled.push_back(us);
            cancelled_bins.add(static_cast<double>(us));
        } else {
            done.push_back(us);
            done_bins.add(static_cast<double>(us));
        }
    }
    std::sort(done.begin(), done.end());
    std::sort(cancelled.begin(), cancelled.end());
    // The reference itself: no censoring gives the empirical step quantile; a censored start leaves
    // the risk set after its time.
    assert(exact_km({1, 2, 3, 4}, {}, 0.5) == 2);
    assert(exact_km({10, 20, 30, 40}, {25}, 0.5) == 30);  // S: .8, .6, then .3 at 30
    assert(!exact_km({10}, {20, 30, 40}, 0.5));
    const auto reference = exact_km(done, cancelled, 0.5);
    const auto binned_km = km_quantile(done_bins, cancelled_bins, 0.5);
    assert(reference && binned_km && close_to(*binned_km, *reference, step * step - 1));
    // Nothing cancelled: the plain median.
    const LogHistogram<> nothing_cancelled;
    assert(close_to(*km_quantile(done_bins, nothing_cancelled, 0.5), *done_bins.quantile(0.5), 1e-9));
    // Most starts cancelled after the only completion: no median yet.
    LogHistogram<> one_done, later_cancelled;
    one_done.add(1'000);
    later_cancelled.add(2'000, 10);
    assert(!km_quantile(one_done, later_cancelled, 0.5));
}
