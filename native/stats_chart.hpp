#pragma once

// Shapes shared by the statistics chart (stats_view.hpp): a grid mark with its placed label, and a
// box with whiskers. Label placement and bar splitting are in chart_geometry.hpp.
#include "chart_geometry.hpp"
#include <optional>
#include <string>

namespace doujin::charts {
struct GridMark {
    int x = 0;
    std::string label;              // UTF-8
    std::optional<int> label_left;  // none when it would collide with a neighbour
};

// A box and its whiskers on the axis (owner request 2026-12-04): box from p25 to p75 with the median
// inside, whiskers from p5 to p95 (not min/max: one stray start must not stretch them).
struct Whisker {
    int low = 0, q1 = 0, median = 0, q3 = 0, high = 0;
};
}  // namespace doujin::charts
