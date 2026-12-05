#pragma once

// Geometry of the preferences page's time histogram (owner request 2026-12-04), as numbers only:
// 62 equal slots (faster, 60 tenth-decade bins, slower) so the log axis is linear in pixels; bars
// scaled to the tallest and stacked by prior knowledge; 1-2-5 grid lines on the shared axis with
// labels that never collide (chart_geometry.hpp); median and p95 markers. The page draws it.
#include "chart_geometry.hpp"
#include "start_stats.hpp"
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace doujin::charts {

// Pixel x of a time on the axis spanning [left, right): 100 us at the first inner slot's left
// edge, 100 s at the last's.
inline int x_of(double us, int left, int right) {
    const auto slot = static_cast<double>(right - left) / stats::bins;
    return left + static_cast<int>(std::lround(slot * (1.0 + stats::axis_fraction(us) * (stats::bins - 2))));
}

struct Bar {
    int left = 0, right = 0;                  // a 2 px surface gap is left between bars that have room
    std::array<int, stats::priors> heights{};  // stacked from the baseline, index = Prior
};

struct GridMark {
    int x = 0;
    std::string label;              // UTF-8
    std::optional<int> label_left;  // none when it would collide with a neighbour
};

struct Plot {
    std::vector<Bar> bars;
    std::vector<GridMark> grid;
    std::optional<int> median_x, p95_x;
    std::uint64_t peak = 0;  // the tallest bar's count
};

// A box and its whiskers on the axis (owner request 2026-12-04): box from p25 to p75 with the median
// inside, whiskers from p5 to p95 (not min/max: one stray start must not stretch them).
struct Whisker {
    int low = 0, q1 = 0, median = 0, q3 = 0, high = 0;
};

inline std::optional<Whisker> whisker_of(const stats::Histogram& series, int left, int right) {
    if (!series.total()) return std::nullopt;
    const auto at = [&](double q) { return x_of(*series.quantile(q), left, right); };
    return Whisker{at(0.05), at(0.25), at(0.5), at(0.75), at(0.95)};
}

// `label_widths`: the pixel width of each grid_125() label as the page will draw it.
inline Plot lay_out(const std::array<stats::Histogram, stats::priors>& by_prior, int left, int right, int top,
                    int bottom, std::span<const int> label_widths, int label_gap) {
    Plot plot;
    const auto slot = static_cast<double>(right - left) / stats::bins;
    const int bar_gap = slot >= 4 ? 2 : 0;
    stats::Histogram all;
    for (const auto& series : by_prior) all.merge(series);
    for (int bin = 0; bin < stats::bins; ++bin) plot.peak = std::max(plot.peak, all.count(bin));
    const int height = std::max(bottom - top, 0);
    for (int bin = 0; bin < stats::bins; ++bin) {
        Bar bar;
        bar.left = left + static_cast<int>(std::lround(slot * bin));
        bar.right = std::max(bar.left + 1, left + static_cast<int>(std::lround(slot * (bin + 1))) - bar_gap);
        if (const auto total = all.count(bin); total && plot.peak) {
            const auto tall = std::max(1, static_cast<int>(std::lround(static_cast<double>(total) * height /
                                                                      static_cast<double>(plot.peak))));
            std::array<std::uint64_t, stats::priors> counts{};
            for (std::size_t prior = 0; prior < stats::priors; ++prior) counts[prior] = by_prior[prior].count(bin);
            const auto parts = split_bar(tall, counts);
            for (std::size_t prior = 0; prior < stats::priors; ++prior) bar.heights[prior] = parts[prior];
        }
        plot.bars.push_back(bar);
    }
    const auto lines = stats::grid_125();
    std::vector<Label> labels;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto x = x_of(lines[i].us, left, right);
        plot.grid.push_back({x, lines[i].label, std::nullopt});
        labels.push_back({x, i < label_widths.size() ? label_widths[i] : 0});
    }
    const auto placed = place_labels(labels, left, right, label_gap);
    for (std::size_t i = 0; i < placed.size(); ++i) plot.grid[i].label_left = placed[i];
    if (const auto median = all.quantile(0.5)) plot.median_x = x_of(*median, left, right);
    if (const auto p95 = all.quantile(0.95)) plot.p95_x = x_of(*p95, left, right);
    return plot;
}
}  // namespace doujin::charts
