// Zoomable log histogram: views, resolution, layout, quantiles and the bytes axis.
#include "stats_view.hpp"
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace {
using namespace doujin;
bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }
double decades(const charts::View& v) { return std::log10(v.high) - std::log10(v.low); }
}  // namespace

int main() {
    using stats::Prior;
    using stats::Timed;
    using stats::bin_samples;
    // Views: full, fitted to the data's decades, zoomed and panned, always inside 100 us-1000 s.
    const auto full = charts::full_view();
    assert(full.low == 100 && full.high == 1e9);
    assert(charts::fit_view(stats::Binned{}).low == 100 && charts::fit_view(stats::Binned{}).high == 1e9);
    const std::vector<Timed> slow{{103'000'000, Prior::known_start}, {112'000'000, Prior::known_start}};
    assert(charts::fit_view(bin_samples(slow)).low == 1e8 && charts::fit_view(bin_samples(slow)).high == 1e9);
    const std::vector<Timed> seconds{{1'200'000, Prior::known_start}, {3'000'000, Prior::known_start}};
    const auto fitted = charts::fit_view(bin_samples(seconds));
    assert(fitted.low == 1e6 && fitted.high == 1e7);
    const std::vector<Timed> exact{{1'000'000, Prior::cached}};  // on a decade: still inside the view
    assert(charts::fit_view(bin_samples(exact)).low == 1e6 && charts::fit_view(bin_samples(exact)).high == 1e7);
    const auto in = charts::zoom(full, 0.5, 0.5);  // half the decades, around the middle
    assert(near(std::log10(in.low), 3.75) && near(std::log10(in.high), 7.25));
    const auto edge = charts::zoom(full, 0.0, 0.5);  // around the left edge: the left stays put
    assert(near(edge.low, 100) && near(decades(edge), 3.5));
    assert(charts::zoom(in, 0.5, 10).low == 100 && charts::zoom(in, 0.5, 10).high == 1e9);  // clamped out
    assert(near(decades(charts::zoom(fitted, 0.5, 0.01)), charts::min_decades));               // clamped in
    const auto panned = charts::pan(in, 0.25);  // a quarter of the span to the right
    assert(near(std::log10(panned.low), 4.625) && near(std::log10(panned.high), 8.125));
    assert(charts::pan(in, 10).high == 1e9 && near(decades(charts::pan(in, 10)), 3.5));

    // Resolution: the finest of 10/20/40/80 per decade keeping bars >= 6 px.
    assert(charts::per_decade(full, 600) == 10);   // 70 bars of 8.6 px (20/decade would be 4.3 px)
    assert(charts::per_decade(fitted, 500) == 80); // one decade, 80 bars of 6.25 px
    assert(charts::per_decade(charts::View{1e5, 1e7}, 500) == 40);
    assert(charts::per_decade(full, 100) == 10);   // never coarser than 10

    // Lay out a fitted view: bars on 1/80-decade edges, stacked by prior, outside starts counted.
    std::vector<Timed> samples;
    samples.reserve(11);
    for (int i = 0; i < 6; ++i) samples.push_back({1'100'000, Prior::known_start});
    for (int i = 0; i < 2; ++i) samples.push_back({1'100'000, Prior::warm_session});
    samples.push_back({4'000'000, Prior::known_start});
    samples.push_back({900, Prior::cached});          // 900 us: before the view
    samples.push_back({2'000'000'000, Prior::nothing}); // 2000 s: after the view (and the axis)
    const auto binned = bin_samples(samples);
    const auto measure = [](std::string_view text) { return static_cast<int>(text.size()) * 6; };
    const auto plot = charts::lay_out(binned, fitted, 0, 800, 0, 100, measure, 4);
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
        if (total == 8) assert(stacked == 100 && bar.low_us <= 1'100'000 && 1'100'000 < bar.high_us);
        if (total == 1) assert(bar.low_us <= 4'000'000 && 4'000'000 < bar.high_us);
    }
    assert(shown == 9);
    // A coarser view sums bins exactly: 10 per decade over the full axis.
    const auto wide_plot = charts::lay_out(binned, full, 0, 600, 0, 100, measure, 4);
    std::uint64_t wide_shown = 0;
    for (const auto& bar : wide_plot.bars)
        for (const auto count : bar.counts) wide_shown += count;
    assert(wide_plot.per_decade == 10 && wide_plot.before == 0 && wide_plot.after == 1 && wide_shown == 10);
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
    for (const auto& mark : wide_plot.grid) assert(mark.label != "3 s");

    // Markers and boxes from the slice's bins, within a bin (10 px here) of the exact value.
    const auto x_of = [&](double us) { return static_cast<int>(std::lround(charts::x_at(us, fitted, 0, 800))); };
    assert(plot.median_x && plot.p95_x && *plot.p95_x > *plot.median_x);
    assert(std::abs(*plot.median_x - x_of(1'100'000)) <= 10);
    const auto& known = plot.boxes[static_cast<std::size_t>(Prior::known_start)];
    assert(known && known->low <= known->q1 && known->q1 <= known->median && known->median <= known->q3 &&
           known->q3 <= known->high);
    assert(plot.boxes[static_cast<std::size_t>(Prior::nothing)]);  // the 200 s start has a box (at the edge)
    assert(plot.boxes[stats::priors]);                                      // all shown
    // Stages: All shown and markers from the starts' own times, not the stages pooled.
    stats::Binned staged;
    staged.add_stages({100'000, 0, 0, 0, 0, 0, 1'000'000, 0}, 3'000'000);
    staged.add_stages({0, 0, 0, 0, 0, 0, 1'000'000, 0}, 3'000'000);
    const auto stage_plot = charts::lay_out(staged, charts::full_view(), 0, 600, 0, 100, measure, 4);
    const auto full_x = [&](double us) { return static_cast<int>(std::lround(charts::x_at(us, charts::full_view(), 0, 600))); };
    assert(stage_plot.boxes[0] && stage_plot.boxes[6] && stage_plot.boxes[stats::priors]);
    assert(std::abs(*stage_plot.median_x - full_x(3'000'000)) <= 2 && std::abs(stage_plot.boxes[stats::priors]->median - full_x(3'000'000)) <= 2);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty

    // A bytes axis: 1 KiB-4 GiB, powers of two in IEC units.
    const auto& bytes = charts::bytes_axis;
    const auto all_bytes = charts::full_view(bytes);
    assert(all_bytes.low == 1024 && all_bytes.high == 4294967296.0);
    assert(doujin::iec_label(1024) == "1 KiB" && doujin::iec_label(65536) == "64 KiB" &&
           doujin::iec_label(1048576) == "1 MiB" && doujin::iec_label(4294967296.0) == "4 GiB" && doujin::iec_label(512) == "512 B");
    const std::vector<Timed> windows{{262'144, Prior::nothing}, {1'048'576, Prior::warm_session}};
    const auto fitted_bytes = charts::fit_view(bin_samples(windows), bytes);
    assert(fitted_bytes.low >= 1024 && fitted_bytes.low <= 262'144 && fitted_bytes.high > 1'048'576);
    const auto byte_plot = charts::lay_out(bin_samples(windows), all_bytes, 0, 600, 0, 100, measure, 4, false, bytes);
    bool has_mib = false;
    for (const auto& mark : byte_plot.grid) has_mib |= mark.label == "1 MiB";
    assert(has_mib && byte_plot.boxes[stats::priors]);
    assert(charts::zoom(all_bytes, 0.5, 10, bytes).low == 1024);  // clamped to the bytes axis
    assert(charts::full_view().low == 100);                         // time stays the default
    // Throughput: the bytes grid, labelled per second.
    const auto& rate = charts::rate_axis;
    const auto rate_plot = charts::lay_out(bin_samples(windows), charts::full_view(rate), 0, 600, 0, 100, measure, 4,
                                           false, rate);
    bool has_rate = false;
    for (const auto& mark : rate_plot.grid) has_rate |= mark.label == "1 MiB/s";
    assert(has_rate);

    // Any of eight categories draws: a sample in the seventh is counted, stacked and boxed.
    const std::vector<Timed> seventh{{1'100'000, static_cast<Prior>(6)}, {1'200'000, Prior::cached}};
    const auto eight = charts::lay_out(bin_samples(seventh), fitted, 0, 800, 0, 100, measure, 4);
    std::uint64_t in_seventh = 0;
    for (const auto& bar : eight.bars) in_seventh += bar.counts[6];
    assert(in_seventh == 1 && eight.boxes[6] && eight.boxes[stats::priors]);

    // One category with data: no All shown row; the median and p95 markers stay.
    const std::vector<Timed> lone{{1'000'000, Prior::cached}, {2'000'000, Prior::cached}};
    const auto single = charts::lay_out(bin_samples(lone), fitted, 0, 800, 0, 100, measure, 4);
    assert(single.boxes[static_cast<std::size_t>(Prior::cached)] && !single.boxes[stats::priors]);
    assert(single.median_x && single.p95_x);

    // Cancelled and failed starts (owner decision 2026-12-04): never in the bars or the plain
    // quantiles; counted per prior for their own bins; optionally drawn at their cancel time; and
    // a Kaplan-Meier median that treats cancellations as right-censored.
    const std::vector<Timed> mixed{{1'100'000, Prior::known_start}, {1'100'000, Prior::known_start},
                                   {2'000'000, Prior::known_start, stats::Outcome::cancelled},
                                   {3'000'000, Prior::warm_session, stats::Outcome::cancelled},
                                   {5'000'000, Prior::warm_session, stats::Outcome::failed}};
    const auto censored = charts::lay_out(bin_samples(mixed), fitted, 0, 800, 0, 100, measure, 4);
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
    assert(std::abs(*censored.median_x - x_of(1'100'000)) <= 10);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty
    assert(censored.km_median && *censored.km_median >= 1'000'000);
    const auto at_time = charts::lay_out(bin_samples(mixed), fitted, 0, 800, 0, 100, measure, 4, true);
    std::uint64_t hollow = 0;
    for (const auto& bar : at_time.bars)
        for (const auto count : bar.censored) hollow += count;
    assert(hollow == 2);  // the two cancellations, at their cancel time; the failure never
    assert(!plot.km_median);  // nothing cancelled: no corrected median

    {
        // Box-and-whisker rows pack: each box (whiskers included) joins the first row it clears by the
        // gap, in series order; boxes that overlap take new rows; the pooled box comes last.
        using doujin::charts::pack_rows;
        assert((pack_rows({{10, 30}, {40, 60}, {25, 45}, {70, 90}, {0, 100}}, 4) == std::vector<int>{0, 0, 1, 0, 2}));
        assert((pack_rows({{10, 30}, {33, 50}}, 4) == std::vector<int>{0, 1}));  // within the gap: apart
        assert((pack_rows({{10, 30}, {35, 50}}, 4) == std::vector<int>{0, 0}));
        assert((pack_rows({{50, 60}, {10, 20}}, 4) == std::vector<int>{0, 0}));  // order of x does not matter
        assert(pack_rows({}, 4).empty());
    }
}
