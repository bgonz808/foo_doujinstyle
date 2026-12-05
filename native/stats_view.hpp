#pragma once

// Zoomable time histogram (owner decisions 2026-12-04), as numbers only. Drawn from every start's
// exact time, so a view can be any log range of 100 us-100 s: bins of 10, 20, 40 or 80 per decade
// (the finest that keeps bars at least 6 px wide; the full view looks as before, zooming in reveals
// up to 80); the initial view fits the data to whole decades; quantiles are exact; starts outside
// the view are counted at its edges (which also marks the faster/slower overflow).
#include "log_histogram.hpp"
#include "start_stats.hpp"
#include "stats_chart.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::charts {

using Sample = stats::Timed;  // a start's exact time and prior (start_stats.hpp)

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

// The data's whole decades (a sample on a decade stays inside); the full axis when there is none.
inline View fit_view(std::span<const Sample> samples) {
    if (samples.empty()) return full_view();
    auto [low, high] = std::minmax_element(samples.begin(), samples.end(),
                                           [](const Sample& a, const Sample& b) { return a.us < b.us; });
    const auto first = std::clamp(std::floor(detail::lg(static_cast<double>(low->us))), detail::axis_low_log,
                                  detail::axis_high_log - 1);
    const auto last = std::clamp(std::floor(detail::lg(static_cast<double>(high->us))) + 1, first + 1,
                                 detail::axis_high_log);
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

// Exact quantile of sorted values, linear between ranks.
inline double quantile(std::span<const std::uint64_t> sorted, double q) {
    if (sorted.empty()) return 0;
    const auto at = std::clamp(q, 0.0, 1.0) * static_cast<double>(sorted.size() - 1);
    const auto below = static_cast<std::size_t>(std::floor(at));
    const auto above = std::min(below + 1, sorted.size() - 1);
    return static_cast<double>(sorted[below]) +
           (at - static_cast<double>(below)) * (static_cast<double>(sorted[above]) - static_cast<double>(sorted[below]));
}

// Kaplan-Meier quantile (owner decision 2026-12-04): completed starts are events, cancelled starts
// right-censored (time to first audio was at least that). Each start at or past an event time is at
// risk then. The smallest event time where the estimated share done reaches `q`; none when too
// much was cancelled to tell. Both inputs sorted.
inline std::optional<double> km_quantile(std::span<const std::uint64_t> events, std::span<const std::uint64_t> censored,
                                         double q) {
    double surviving = 1.0;
    for (std::size_t at = 0; at < events.size();) {
        const auto time = events[at];
        std::size_t done = 0;
        while (at + done < events.size() && events[at + done] == time) ++done;
        const auto later_censored = static_cast<std::size_t>(
            censored.end() - std::lower_bound(censored.begin(), censored.end(), time));
        const auto at_risk = (events.size() - at) + later_censored;
        surviving *= 1.0 - static_cast<double>(done) / static_cast<double>(at_risk);
        if (1.0 - surviving >= q - 1e-12) return static_cast<double>(time);
        at += done;
    }
    return std::nullopt;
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

inline ViewPlot lay_out(std::span<const Sample> samples, const View& view, int left, int right, int top, int bottom,
                        const std::function<int(std::string_view)>& measure, int label_gap,
                        bool cancelled_at_time = false) {
    ViewPlot plot;
    plot.per_decade = per_decade(view, right - left);
    const auto r = static_cast<double>(plot.per_decade);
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
    // Per prior, the sorted times of the completed starts (exact quantiles), and the bars' counts.
    // Cancelled and failed starts are counted for their own bins; cancellations can also be drawn
    // at their cancel time; neither enters the bars' counts or the plain quantiles.
    std::array<std::vector<std::uint64_t>, stats::priors + 1> sorted;
    std::vector<std::uint64_t> cancelled_times;
    const auto bin = [&](double us) -> std::optional<std::size_t> {
        auto k = static_cast<long long>(std::floor(detail::lg(us) * r));
        while (k > first && us < detail::p10(static_cast<double>(k) / r)) --k;
        while (k + 1 < last && us >= detail::p10(static_cast<double>(k + 1) / r)) ++k;
        if (k < first || k >= last) return std::nullopt;
        return static_cast<std::size_t>(k - first);
    };
    for (const auto& sample : samples) {
        const auto prior = static_cast<std::size_t>(sample.prior);
        const auto us = static_cast<double>(sample.us);
        const bool inside = us >= view.low && us < view.high;
        if (sample.outcome == stats::Outcome::failed) { ++plot.failed[prior]; continue; }
        if (sample.outcome == stats::Outcome::cancelled) {
            ++plot.cancelled[prior];
            cancelled_times.push_back(sample.us);
            if (cancelled_at_time && inside)
                if (const auto at = bin(us)) ++plot.bars[*at].censored[prior];
            continue;
        }
        sorted[prior].push_back(sample.us);
        sorted[stats::priors].push_back(sample.us);
        if (us < view.low) { ++plot.before; continue; }
        if (us >= view.high) { ++plot.after; continue; }
        if (const auto at = bin(us)) ++plot.bars[*at].counts[prior];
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
    // Exact quantiles of the whole slice: markers and boxes (clamped to the plot at its edges).
    for (std::size_t series = 0; series < sorted.size(); ++series) {
        auto& values = sorted[series];
        if (values.empty()) continue;
        std::sort(values.begin(), values.end());
        const auto at = [&](double q) { return pixel(quantile(values, q)); };
        plot.boxes[series] = Whisker{at(0.05), at(0.25), at(0.5), at(0.75), at(0.95)};
    }
    if (const auto& all = sorted[stats::priors]; !all.empty()) {
        plot.median_x = pixel(quantile(all, 0.5));
        plot.p95_x = pixel(quantile(all, 0.95));
    }
    if (!cancelled_times.empty()) {
        std::sort(cancelled_times.begin(), cancelled_times.end());
        plot.km_median = km_quantile(sorted[stats::priors], cancelled_times, 0.5);
    }
    return plot;
}
}  // namespace doujin::charts
