// Time histograms for the preferences page (owner request 2026-12-04): times in microseconds, bins
// by powers of ten with ten bins per decade (the spacing of 1/3-octave audio bands), 1-2-5 grid
// lines as engineers expect, one shared axis from 100 us to 100 s for every chart, and a bin each
// for anything faster or slower.
#include "log_histogram.hpp"
#include <cassert>
#include <cmath>
#include <string>

int main() {
    using namespace doujin::stats;
    static_assert(bins == 62);  // 6 decades x 10, plus faster and slower

    // Bin of a time: [100 us, 100 s) in tenth-decade steps; 0 below, 61 at or above 100 s.
    assert(bin_of(0) == 0 && bin_of(99) == 0);
    assert(bin_of(100) == 1 && bin_of(125) == 1 && bin_of(126) == 2);
    assert(bin_of(999) == 10 && bin_of(1000) == 11 && bin_of(1001) == 11);
    assert(bin_of(99'999'999) == 60 && bin_of(100'000'000) == 61 && bin_of(~std::uint64_t{0}) == 61);
    assert(lower_edge(1) == 100 && lower_edge(11) == 1000 && lower_edge(61) == 100'000'000);
    assert(std::fabs(lower_edge(2) - 125.89) < 0.01);

    // Grid lines at 1, 2 and 5 of every decade, labelled in the unit a reader expects.
    const auto grid = grid_125();
    assert(grid.size() == 19);
    assert(grid.front().us == 100 && grid.front().label == "100 \xc2\xb5s");
    assert(grid[1].us == 200 && grid[2].us == 500 && grid[3].us == 1000 && grid[3].label == "1 ms");
    assert(grid[9].label == "100 ms" && grid[12].label == "1 s" && grid[13].label == "2 s");
    assert(grid.back().us == 100'000'000 && grid.back().label == "100 s");
    // Every grid line sits on (or within 0.6% of) a bin edge, so lines never cut a bar.
    for (const auto& line : grid) {
        const auto edge = lower_edge(bin_of(static_cast<std::uint64_t>(line.us + 0.5)));
        const auto next = lower_edge(bin_of(static_cast<std::uint64_t>(line.us + 0.5)) + 1);
        assert(std::fabs(line.us - edge) / line.us < 0.006 || std::fabs(line.us - next) / line.us < 0.006);
    }

    // Log axis: 100 us at 0, 100 s at 1, 100 ms in the middle.
    assert(axis_fraction(100) == 0.0 && axis_fraction(100'000'000) == 1.0);
    assert(std::fabs(axis_fraction(100'000) - 0.5) < 1e-12);
    assert(axis_fraction(1) == 0.0 && axis_fraction(1e12) == 1.0);  // clamped

    // Counts and quantiles (geometric interpolation inside a bin).
    Histogram h;
    assert(h.total() == 0 && !h.quantile(0.5));
    for (int i = 0; i < 99; ++i) h.add(2'000);        // 2 ms
    h.add(5'000'000);                                  // one 5 s straggler
    assert(h.total() == 100 && h.count(bin_of(2'000)) == 99 && h.count(bin_of(5'000'000)) == 1);
    const auto median = *h.quantile(0.5);
    assert(median >= lower_edge(bin_of(2'000)) && median < lower_edge(bin_of(2'000) + 1));
    const auto worst = *h.quantile(1.0);
    assert(worst >= lower_edge(bin_of(5'000'000)) && worst <= lower_edge(bin_of(5'000'000) + 1));
    Histogram fast;
    fast.add(10);
    assert(*fast.quantile(0.5) == lower_edge(1));    // below the axis: reported at its floor
    h.clear();
    assert(h.total() == 0);
}
