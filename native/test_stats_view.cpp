// Zoomable time histogram (owner decisions 2026-12-04): drawn from every start's exact time, so a
// view can be any log range of 100 us-100 s; bins of 10, 20, 40 or 80 per decade (the finest that
// keeps bars at least 6 px wide: the full view looks as before, zooming in reveals up to 80); the
// initial view fits the data to whole decades; scroll zooms around the pointer, dragging pans;
// quantiles are exact (not interpolated from bins); starts outside the view are counted at its edges.
#include "stats_view.hpp"
#include <cassert>
#include <cmath>
#include <string_view>
#include <vector>

namespace {
using namespace doujin;
bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }
double decades(const charts::View& v) { return std::log10(v.high) - std::log10(v.low); }
}  // namespace

int main() {
    using charts::Sample;
    using stats::Prior;
    // Views: full, fitted to the data's decades, zoomed and panned, always inside 100 us-100 s.
    const auto full = charts::full_view();
    assert(full.low == 100 && full.high == 1e8);
    assert(charts::fit_view({}).low == 100 && charts::fit_view({}).high == 1e8);
    const std::vector<Sample> seconds{{1'200'000, Prior::known_start}, {3'000'000, Prior::known_start}};
    const auto fitted = charts::fit_view(seconds);
    assert(fitted.low == 1e6 && fitted.high == 1e7);
    const std::vector<Sample> exact{{1'000'000, Prior::cached}};  // on a decade: still inside the view
    assert(charts::fit_view(exact).low == 1e6 && charts::fit_view(exact).high == 1e7);
    const auto in = charts::zoom(full, 0.5, 0.5);  // half the decades, around the middle
    assert(near(std::log10(in.low), 3.5) && near(std::log10(in.high), 6.5));
    const auto edge = charts::zoom(full, 0.0, 0.5);  // around the left edge: the left stays put
    assert(near(edge.low, 100) && near(decades(edge), 3));
    assert(charts::zoom(in, 0.5, 10).low == 100 && charts::zoom(in, 0.5, 10).high == 1e8);  // clamped out
    assert(near(decades(charts::zoom(fitted, 0.5, 0.01)), charts::min_decades));               // clamped in
    const auto panned = charts::pan(in, 0.25);  // a quarter of the span to the right
    assert(near(std::log10(panned.low), 4.25) && near(std::log10(panned.high), 7.25));
    assert(charts::pan(in, 10).high == 1e8 && near(decades(charts::pan(in, 10)), 3));

    // Resolution: the finest of 10/20/40/80 per decade keeping bars >= 6 px.
    assert(charts::per_decade(full, 600) == 10);   // 60 bars of 10 px (20/decade would be 5 px)
    assert(charts::per_decade(fitted, 500) == 80); // one decade, 80 bars of 6.25 px
    assert(charts::per_decade(charts::View{1e5, 1e7}, 500) == 40);
    assert(charts::per_decade(full, 100) == 10);   // never coarser than 10

    // Exact quantiles (linear interpolation between ranks).
    const std::vector<std::uint64_t> sorted{1, 2, 3, 4};
    assert(near(charts::quantile(sorted, 0.5), 2.5) && charts::quantile(sorted, 0.0) == 1 &&
           charts::quantile(sorted, 1.0) == 4);

    // Lay out a fitted view: bars on 1/80-decade edges, stacked by prior, outside starts counted.
    std::vector<Sample> samples;
    for (int i = 0; i < 6; ++i) samples.push_back({1'100'000, Prior::known_start});
    for (int i = 0; i < 2; ++i) samples.push_back({1'100'000, Prior::warm_session});
    samples.push_back({4'000'000, Prior::known_start});
    samples.push_back({900, Prior::cached});          // 900 us: before the view
    samples.push_back({200'000'000, Prior::nothing}); // 200 s: after the view (and the axis)
    const auto measure = [](std::string_view text) { return static_cast<int>(text.size()) * 6; };
    const auto plot = charts::lay_out(samples, fitted, 0, 800, 0, 100, measure, 4);
    assert(plot.per_decade == 80 && plot.bars.size() == 80);
    assert(plot.before == 1 && plot.after == 1 && plot.peak == 8);
    std::uint64_t shown = 0;
    for (const auto& bar : plot.bars) {
        assert(bar.right > bar.left && bar.left >= 0 && bar.right <= 800 && bar.low_us < bar.high_us);
        int stacked = 0;
        for (std::size_t p = 0; p < stats::priors; ++p) {
            shown += bar.counts[p];
            stacked += bar.heights[p];
        }
        std::uint64_t total = 0;
        for (const auto count : bar.counts) total += count;
        if (total == 8) assert(stacked == 100);
        if (total) assert(bar.low_us <= 1'100'000 || bar.low_us <= 4'000'000);
    }
    assert(shown == 9);
    // Grid: 1-2-5 per decade, and every digit once a view spans under ~1.2 decades; labels never overlap.
    bool has_3s = false;
    int last_right = -1000;
    for (const auto& mark : plot.grid) {
        if (mark.label == "3 s") has_3s = true;
        if (mark.label_left) {
            assert(*mark.label_left >= last_right + 4);
            last_right = *mark.label_left + measure(mark.label);
        }
    }
    assert(has_3s);
    const auto wide_plot = charts::lay_out(samples, full, 0, 600, 0, 100, measure, 4);
    for (const auto& mark : wide_plot.grid) assert(mark.label != "3 s");
    assert(wide_plot.per_decade == 10 && wide_plot.before == 0 && wide_plot.after == 1);

    // Markers and boxes from exact quantiles of the samples in the slice (not only the view).
    assert(plot.median_x && plot.p95_x && *plot.p95_x > *plot.median_x);
    assert(plot.median_x == static_cast<int>(std::lround(charts::x_at(1'100'000, fitted, 0, 800))));
    const auto& known = plot.boxes[static_cast<std::size_t>(Prior::known_start)];
    assert(known && known->low <= known->q1 && known->q1 <= known->median && known->median <= known->q3 &&
           known->q3 <= known->high);
    assert(plot.boxes[static_cast<std::size_t>(Prior::nothing)]);  // the 200 s start has a box (at the edge)
    assert(plot.boxes[stats::priors]);                                      // all shown

    // Cancelled and failed starts (owner decision 2026-12-04): never in the bars or the plain
    // quantiles; counted per prior for their own bins; optionally drawn at their cancel time; and
    // a Kaplan-Meier median that treats cancellations as right-censored.
    const std::vector<std::uint64_t> none{};
    assert(charts::km_quantile(sorted, none, 0.5) == 2);  // no censoring: the empirical step quantile
    const std::vector<std::uint64_t> events{10, 20, 30, 40}, censored_at{25};
    assert(charts::km_quantile(events, censored_at, 0.5) == 30);  // S: .8, .6, then .3 at 30
    assert(!charts::km_quantile(std::vector<std::uint64_t>{10}, std::vector<std::uint64_t>{20, 30, 40}, 0.5));
    std::vector<Sample> mixed{{1'100'000, Prior::known_start}, {1'100'000, Prior::known_start},
                              {2'000'000, Prior::known_start, stats::Outcome::cancelled},
                              {3'000'000, Prior::warm_session, stats::Outcome::cancelled},
                              {5'000'000, Prior::warm_session, stats::Outcome::failed}};
    const auto censored = charts::lay_out(mixed, fitted, 0, 800, 0, 100, measure, 4);
    std::uint64_t in_bars = 0;
    for (const auto& bar : censored.bars)
        for (std::size_t p = 0; p < stats::priors; ++p) {
            in_bars += bar.counts[p];
            assert(bar.censored[p] == 0);
        }
    assert(in_bars == 2);
    assert(censored.cancelled[static_cast<std::size_t>(Prior::known_start)] == 1 &&
           censored.cancelled[static_cast<std::size_t>(Prior::warm_session)] == 1 &&
           censored.failed[static_cast<std::size_t>(Prior::warm_session)] == 1);
    assert(censored.median_x == static_cast<int>(std::lround(charts::x_at(1'100'000, fitted, 0, 800))));
    assert(censored.km_median && *censored.km_median >= 1'100'000);
    const auto at_time = charts::lay_out(mixed, fitted, 0, 800, 0, 100, measure, 4, true);
    std::uint64_t hollow = 0;
    for (const auto& bar : at_time.bars)
        for (const auto count : bar.censored) hollow += count;
    assert(hollow == 2);  // the two cancellations, at their cancel time; the failure never
    assert(!plot.km_median);  // nothing cancelled: no corrected median
}
