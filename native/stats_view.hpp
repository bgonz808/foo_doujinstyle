#pragma once

// Zoomable time histogram (owner decisions 2026-12-04), as numbers only. Drawn from a slice's bins
// (80 per decade, sparse_histogram.hpp), so a view can be any log range of 100 us-100 s: bars of 10,
// 20, 40 or 80 per decade (the finest that keeps bars at least 6 px wide; the full view looks as
// before, zooming in reveals up to 80), each an exact sum of bins; the initial view fits the data to
// whole decades; quantiles within a bin; starts outside the view are counted at its edges (which also
// marks the faster/slower overflow). A bin straddling a view edge counts inside the view.
#include "log_histogram.hpp"
#include "sparse_histogram.hpp"
#include "start_stats.hpp"
#include "stats_chart.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::charts {

struct View {
    double low, high;  // microseconds
};

inline constexpr double min_decades = 0.25;
inline constexpr std::array<int, 4> resolutions{10, 20, 40, 80};
inline constexpr int min_bar_px = 6;

namespace detail {
inline constexpr double axis_low_log = 2, axis_high_log = 8;
// 10^x, exact at whole decades (views and bin edges land on them).
inline double p10(double x) {
    if (x == std::floor(x) && x >= 0 && x <= 15) {
        double value = 1;
        for (int i = 0; i < static_cast<int>(x); ++i) value *= 10;
        return value;
    }
    return std::pow(10.0, x);
}
inline double lg(double us) { return std::log10(std::max(us, 1.0)); }
// A log range of the given span placed inside the axis.
inline View place(double low, double span) {
    span = std::clamp(span, min_decades, axis_high_log - axis_low_log);
    low = std::clamp(low, axis_low_log, axis_high_log - span);
    return {p10(low), p10(low + span)};
}
}  // namespace detail

inline View full_view() { return {detail::p10(detail::axis_low_log), detail::p10(detail::axis_high_log)}; }

// Every prior's histograms of one outcome merged ("all shown").
inline stats::Bins all_priors(const std::array<stats::Bins, stats::priors>& by_prior) {
    stats::Bins all;
    for (const auto& bins : by_prior) all.merge(bins);
    return all;
}

// The data's whole decades (a start on a decade stays inside); the full axis when there is none.
inline View fit_view(const stats::Binned& binned) {
    std::optional<double> lowest, highest;  // lower edges of the lowest and highest bins with starts
    const auto scan = [&](const stats::Bins& bins) {
        if (bins.below()) lowest = 0;
        if (bins.above()) highest = std::numeric_limits<double>::infinity();
        for (int k = bins.first(); k < bins.last(); ++k)
            if (bins.count(k)) {
                lowest = std::min(lowest.value_or(bins.lower_edge(k)), bins.lower_edge(k));
                break;
            }
        for (int k = bins.last() - 1; k >= bins.first(); --k)
            if (bins.count(k)) {
                highest = std::max(highest.value_or(bins.lower_edge(k)), bins.lower_edge(k));
                break;
            }
    };
    for (std::size_t prior = 0; prior < stats::priors; ++prior) {
        scan(binned.completed[prior]);
        scan(binned.cancelled[prior]);
        scan(binned.failed[prior]);
    }
    if (!lowest || !highest) return full_view();
    const auto first = std::clamp(std::floor(detail::lg(*lowest)), detail::axis_low_log, detail::axis_high_log - 1);
    const auto last = std::clamp(std::floor(detail::lg(*highest)) + 1, first + 1, detail::axis_high_log);
    return detail::place(first, last - first);
}

// Zoom by `factor` (under 1 zooms in) around `at`, a fraction across the plot that stays put.
inline View zoom(const View& view, double at, double factor) {
    const auto low = detail::lg(view.low), span = detail::lg(view.high) - low;
    const auto anchor = low + at * span;
    const auto next = std::clamp(span * factor, min_decades, detail::axis_high_log - detail::axis_low_log);
    return detail::place(anchor - at * next, next);
}

// Move by `by` of the span (positive: towards slower times).
inline View pan(const View& view, double by) {
    const auto low = detail::lg(view.low), span = detail::lg(view.high) - low;
    return detail::place(low + by * span, span);
}

// The finest resolution whose bars stay at least min_bar_px wide (never coarser than 10 per decade).
inline int per_decade(const View& view, int width) {
    const auto span = detail::lg(view.high) - detail::lg(view.low);
    for (auto at = resolutions.rbegin(); at != resolutions.rend(); ++at)
        if (span > 0 && width / (span * *at) >= min_bar_px) return *at;
    return resolutions.front();
}

inline double x_at(double us, const View& view, int left, int right) {
    const auto low = detail::lg(view.low), high = detail::lg(view.high);
    return left + (detail::lg(us) - low) / (high - low) * (right - left);
}

struct ViewBar {
    double low_us = 0, high_us = 0;
    int left = 0, right = 0;
    std::array<std::uint64_t, stats::priors> counts{};
    std::array<int, stats::priors> heights{};
    std::array<std::uint64_t, stats::priors> censored{};  // cancelled at this time (when drawn so)
    int censored_height = 0;                              // hollow, on top of the stack
};

struct ViewPlot {
    int per_decade = 10;
    std::vector<ViewBar> bars;
    std::vector<GridMark> grid;
    std::uint64_t peak = 0, before = 0, after = 0;
    std::optional<int> median_x, p95_x;
    std::array<std::optional<Whisker>, stats::priors + 1> boxes{};  // per prior, then all shown
    std::array<std::uint64_t, stats::priors> cancelled{}, failed{};  // their own bins, per prior
    std::optional<double> km_median;  // when anything was cancelled
};

inline ViewPlot lay_out(const stats::Binned& binned, const View& view, int left, int right, int top, int bottom,
                        const std::function<int(std::string_view)>& measure, int label_gap,
                        bool cancelled_at_time = false) {
    ViewPlot plot;
    plot.per_decade = per_decade(view, right - left);
    const auto r = static_cast<double>(plot.per_decade);
    const stats::Bins scale;                           // the bins' edges: 80 per decade
    const int fine = scale.per_decade() / plot.per_decade;  // bins per bar: 1, 2, 4 or 8
    const auto low_log = detail::lg(view.low), high_log = detail::lg(view.high);
    const auto first = static_cast<long long>(std::floor(low_log * r + 1e-9));
    const auto last = static_cast<long long>(std::ceil(high_log * r - 1e-9));
    const auto pixel = [&](double us) {
        return std::clamp(static_cast<int>(std::lround(x_at(us, view, left, right))), left, right);
    };
    for (auto k = first; k < last; ++k) {
        ViewBar bar;
        bar.low_us = std::max(detail::p10(static_cast<double>(k) / r), view.low);
        bar.high_us = std::min(detail::p10(static_cast<double>(k + 1) / r), view.high);
        bar.left = pixel(bar.low_us);
        const int edge = pixel(bar.high_us);
        bar.right = std::max(bar.left + 1, edge - (edge - bar.left >= 5 ? 2 : 0));
        plot.bars.push_back(bar);
    }
    // A bin's bar, or none when it lies wholly outside the view (a straddling bin counts inside).
    const auto bar_of = [&](int bin) -> std::optional<std::size_t> {
        if (scale.lower_edge(bin + 1) <= view.low || scale.lower_edge(bin) >= view.high) return std::nullopt;
        const auto k = std::clamp(static_cast<long long>(stats::detail::floor_div(bin, fine)), first, last - 1);
        return static_cast<std::size_t>(k - first);
    };
    // Completed starts fill the bars and the plain quantiles; cancelled and failed starts are counted
    // for their own bins (cancellations can also be drawn at their cancel time).
    for (std::size_t prior = 0; prior < stats::priors; ++prior) {
        const auto& done = binned.completed[prior];
        plot.before += done.below();
        plot.after += done.above();
        for (int bin = done.first(); bin < done.last(); ++bin) {
            const auto n = done.count(bin);
            if (!n) continue;
            if (const auto at = bar_of(bin)) plot.bars[*at].counts[prior] += n;
            else if (scale.lower_edge(bin + 1) <= view.low) plot.before += n;
            else plot.after += n;
        }
        const auto& gone = binned.cancelled[prior];
        plot.cancelled[prior] = gone.total();
        plot.failed[prior] = binned.failed[prior].total();
        if (cancelled_at_time)
            for (int bin = gone.first(); bin < gone.last(); ++bin)
                if (const auto n = gone.count(bin))
                    if (const auto at = bar_of(bin)) plot.bars[*at].censored[prior] += n;
    }
    const auto total_of = [](const ViewBar& bar) {
        std::uint64_t total = 0;
        for (std::size_t prior = 0; prior < stats::priors; ++prior) total += bar.counts[prior] + bar.censored[prior];
        return total;
    };
    for (const auto& bar : plot.bars) plot.peak = std::max(plot.peak, total_of(bar));
    const int height = std::max(bottom - top, 0);
    for (auto& bar : plot.bars) {
        const auto total = total_of(bar);
        if (!total) continue;
        const auto tall = std::max(1, static_cast<int>(std::lround(static_cast<double>(total) * height /
                                                                   static_cast<double>(plot.peak))));
        std::array<std::uint64_t, stats::priors + 1> parts_of{};
        for (std::size_t prior = 0; prior < stats::priors; ++prior) {
            parts_of[prior] = bar.counts[prior];
            parts_of[stats::priors] += bar.censored[prior];
        }
        const auto parts = split_bar(tall, parts_of);
        for (std::size_t prior = 0; prior < stats::priors; ++prior) bar.heights[prior] = parts[prior];
        bar.censored_height = parts[stats::priors];
    }
    // Grid: 1-2-5 of every decade in view, or every digit when the view spans under ~1.2 decades.
    const bool every_digit = high_log - low_log < 1.2;
    std::vector<Label> labels;
    for (auto decade = static_cast<int>(std::floor(low_log)); decade <= static_cast<int>(std::ceil(high_log)); ++decade)
        for (int step = 1; step <= 9; ++step) {
            if (!every_digit && step != 1 && step != 2 && step != 5) continue;
            const auto us = detail::p10(decade) * step;
            if (us < view.low * (1 - 1e-9) || us > view.high * (1 + 1e-9)) continue;
            const auto x = pixel(us);
            plot.grid.push_back({x, stats::time_label(us), std::nullopt});
            labels.push_back({x, measure(plot.grid.back().label)});
        }
    const auto placed = place_labels(labels, left, right, label_gap);
    for (std::size_t i = 0; i < placed.size(); ++i) plot.grid[i].label_left = placed[i];
    // Quantiles of the whole slice (not only the view): markers and boxes, clamped to the plot.
    const auto box_of = [&](const stats::Bins& bins) {
        const auto at = [&](double q) { return pixel(*bins.quantile(q)); };
        return Whisker{at(0.05), at(0.25), at(0.5), at(0.75), at(0.95)};
    };
    int categories = 0;
    for (std::size_t prior = 0; prior < stats::priors; ++prior)
        if (binned.completed[prior].total()) {
            plot.boxes[prior] = box_of(binned.completed[prior]);
            ++categories;
        }
    // All shown: the categories pooled - or, for stages, the starts' own times (the stages add up to
    // time to first audio; owner decisions 2026-12-05).
    const auto all = binned.overall ? *binned.overall : all_priors(binned.completed);
    if (all.total()) {
        if (categories > 1) plot.boxes[stats::priors] = box_of(all);  // one category: its row says it all
        plot.median_x = pixel(*all.quantile(0.5));
        plot.p95_x = pixel(*all.quantile(0.95));
    }
    if (const auto cancelled = all_priors(binned.cancelled); cancelled.total())
        plot.km_median = stats::km_quantile(all, cancelled, 0.5);
    return plot;
}
}  // namespace doujin::charts
