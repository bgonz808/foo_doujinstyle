// Geometry of the preferences page's time histogram (owner request 2026-12-04), as numbers only:
// 62 equal slots (faster, 60 tenth-decade bins, slower) so the log axis is linear in pixels; bars
// scaled to the tallest, stacked by prior knowledge (every non-empty series keeps a pixel); 1-2-5
// grid lines on the shared axis with labels that never collide; median and p95 markers.
#include "stats_chart.hpp"
#include <cassert>
#include <vector>

int main() {
    using namespace doujin;
    // The copied helpers (chart_geometry.hpp): labels never overlap; a crowd thins from the middle.
    const std::vector<charts::Label> crowd{{0, 20}, {10, 20}, {20, 20}, {100, 20}};
    const auto roomy = charts::place_labels(crowd, 0, 1000, 4);
    assert(roomy[0] && roomy[1] && roomy[2] && roomy[3] && *roomy[0] + 20 + 4 <= *roomy[1]);
    const auto tight = charts::place_labels(crowd, 0, 70, 4);
    assert(tight[0] && tight[3] && (!tight[1] || !tight[2]));
    const std::vector<std::uint64_t> counts{1000, 1, 0, 5};
    const auto parts = charts::split_bar(50, counts);
    assert(parts[0] + parts[1] + parts[2] + parts[3] == 50 && parts[1] >= 1 && parts[2] == 0 && parts[3] >= 1);

    // An empty chart: bars and grid, no markers.
    std::array<stats::Histogram, stats::priors> by_prior{};
    std::vector<int> widths(stats::grid_125().size(), 30);
    auto plot = charts::lay_out(by_prior, 0, 620, 0, 100, widths, 4);
    assert(plot.bars.size() == stats::bins && plot.peak == 0 && !plot.median_x && !plot.p95_x);
    assert(plot.grid.size() == widths.size());
    // Slots are 10 px wide here: 100 us sits at the first inner slot's left, 100 s at the last's.
    assert(charts::x_of(100, 0, 620) == 10 && charts::x_of(100'000'000, 0, 620) == 610);
    assert(plot.grid.front().x == 10 && plot.grid.back().x == 610);
    for (const auto& bar : plot.bars) assert(bar.right > bar.left && bar.right - bar.left <= 10);

    // Samples: the tallest bar fills the plot; each bar's stack adds up to its height.
    for (int i = 0; i < 40; ++i) by_prior[static_cast<std::size_t>(stats::Prior::nothing)].add(2'000);
    for (int i = 0; i < 10; ++i) by_prior[static_cast<std::size_t>(stats::Prior::cached)].add(2'000);
    for (int i = 0; i < 25; ++i) by_prior[static_cast<std::size_t>(stats::Prior::warm_session)].add(50'000);
    by_prior[static_cast<std::size_t>(stats::Prior::known_start)].add(5'000'000);
    plot = charts::lay_out(by_prior, 0, 620, 0, 100, widths, 4);
    assert(plot.peak == 50);
    const auto& tallest = plot.bars[static_cast<std::size_t>(stats::bin_of(2'000))];
    int stacked = 0;
    for (const auto part : tallest.heights) stacked += part;
    assert(stacked == 100 && tallest.heights[static_cast<std::size_t>(stats::Prior::cached)] == 20);
    const auto& lone = plot.bars[static_cast<std::size_t>(stats::bin_of(5'000'000))];
    assert(lone.heights[static_cast<std::size_t>(stats::Prior::known_start)] >= 1);  // never vanishes
    // Markers: the median falls in the 2 ms bar, p95 beyond it.
    assert(plot.median_x && *plot.median_x >= tallest.left && *plot.median_x <= tallest.left + 10);
    assert(plot.p95_x && *plot.p95_x > *plot.median_x);
    // A narrow chart keeps the axis' ends labelled and drops labels rather than overlap them.
    plot = charts::lay_out(by_prior, 0, 186, 0, 100, widths, 4);
    assert(plot.grid.front().label_left && plot.grid.back().label_left);
    int shown = 0;
    for (const auto& mark : plot.grid) shown += mark.label_left ? 1 : 0;
    assert(shown < static_cast<int>(widths.size()));

    // Box and whiskers per category and for all shown (owner request 2026-12-04): on the same axis,
    // the box from p25 to p75 with the median inside, whiskers from p5 to p95 (not min/max: one
    // stray start must not stretch them).
    assert(!charts::whisker_of(stats::Histogram{}, 0, 620));
    stats::Histogram spread;
    for (int i = 0; i < 90; ++i) spread.add(1'000);       // 1 ms
    for (int i = 0; i < 10; ++i) spread.add(1'000'000);   // 1 s
    const auto box = *charts::whisker_of(spread, 0, 620);
    assert(box.low <= box.q1 && box.q1 <= box.median && box.median <= box.q3 && box.q3 <= box.high);
    assert(box.median < charts::x_of(1'300, 0, 620) && box.high >= charts::x_of(1'000'000, 0, 620));
    stats::Histogram single;
    single.add(50'000);
    const auto one = *charts::whisker_of(single, 0, 620);
    assert(one.low >= charts::x_of(50'000, 0, 620) - 10 && one.high <= charts::x_of(50'000, 0, 620) + 10);
}
