#pragma once

// Time histograms for the preferences page (owner request 2026-12-04): times in microseconds on one
// shared log axis from 100 us to 100 s, ten bins per decade (the spacing of 1/3-octave audio
// bands), a bin each for anything faster or slower, and 1-2-5 grid lines. 2 and 5 fall within
// 0.6% of bin edges (10^0.3, 10^0.7), so a grid line never cuts a bar. Portable: no drawing here.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace doujin::stats {
inline constexpr int per_decade = 10;
inline constexpr int decades = 6;  // 10^2 us .. 10^8 us
inline constexpr int bins = per_decade * decades + 2;
inline constexpr std::array<double, decades + 1> decade_us{1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8};

// Lower edge of a bin in microseconds: 0 for the faster bin, 100 s for the slower one.
inline double lower_edge(int bin) {
    if (bin <= 0) return 0;
    if (bin >= bins - 1) return decade_us.back();
    const auto step = bin - 1;
    const auto within = step % per_decade;
    const auto base = decade_us[static_cast<std::size_t>(step / per_decade)];
    return within ? base * std::pow(10.0, static_cast<double>(within) / per_decade) : base;
}

inline int bin_of(std::uint64_t us) {
    const auto value = static_cast<double>(us);
    if (value < decade_us.front()) return 0;
    if (value >= decade_us.back()) return bins - 1;
    int decade = 0;
    while (value >= decade_us[static_cast<std::size_t>(decade + 1)]) ++decade;
    int bin = 1 + decade * per_decade;
    while (bin + 1 < 1 + (decade + 1) * per_decade && value >= lower_edge(bin + 1)) ++bin;
    return bin;
}

// Where a time falls along the axis: 0 at 100 us, 1 at 100 s (clamped).
inline double axis_fraction(double us) {
    if (us <= decade_us.front()) return 0.0;
    if (us >= decade_us.back()) return 1.0;
    return (std::log10(us) - 2.0) / decades;
}

struct GridLine {
    double us;
    std::string label;  // UTF-8
};

// A grid value's label (UTF-8): whole microseconds, milliseconds or seconds.
inline std::string time_label(double us) {
    const auto whole = [](double value) { return std::to_string(static_cast<long long>(std::llround(value))); };
    if (us < 1e3) return whole(us) + " \xc2\xb5s";
    if (us < 1e6) return whole(us / 1e3) + " ms";
    return whole(us / 1e6) + " s";
}

// 1, 2 and 5 of every decade, then 100 s: labelled in us, ms or s.
inline std::vector<GridLine> grid_125() {
    std::vector<GridLine> lines;
    for (int decade = 0; decade < decades; ++decade)
        for (const double step : {1.0, 2.0, 5.0}) {
            const auto us = decade_us[static_cast<std::size_t>(decade)] * step;
            lines.push_back({us, time_label(us)});
        }
    lines.push_back({decade_us.back(), time_label(decade_us.back())});
    return lines;
}

class Histogram {
public:
    void add(std::uint64_t us) {
        ++counts_[static_cast<std::size_t>(bin_of(us))];
        ++total_;
    }
    std::uint64_t count(int bin) const { return counts_[static_cast<std::size_t>(bin)]; }
    std::uint64_t total() const { return total_; }
    void merge(const Histogram& other) {
        for (std::size_t bin = 0; bin < counts_.size(); ++bin) counts_[bin] += other.counts_[bin];
        total_ += other.total_;
    }
    void clear() {
        counts_.fill(0);
        total_ = 0;
    }

    // The time below which a share `q` (0..1) of the samples fall: geometric interpolation inside
    // its bin; the faster and slower bins report the axis' ends.
    std::optional<double> quantile(double q) const {
        if (!total_) return std::nullopt;
        const auto target = std::clamp(q, 0.0, 1.0) * static_cast<double>(total_);
        double below = 0;
        for (int bin = 0; bin < bins; ++bin) {
            const auto here = static_cast<double>(counts_[static_cast<std::size_t>(bin)]);
            if (here == 0 || below + here < target) {
                below += here;
                continue;
            }
            if (bin == 0) return lower_edge(1);
            if (bin == bins - 1) return lower_edge(bins - 1);
            const auto share = std::clamp((target - below) / here, 0.0, 1.0);
            const auto low = lower_edge(bin), high = lower_edge(bin + 1);
            return low * std::pow(high / low, share);
        }
        return lower_edge(bins - 1);
    }

private:
    std::array<std::uint64_t, bins> counts_{};
    std::uint64_t total_ = 0;
};
}  // namespace doujin::stats
