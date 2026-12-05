#pragma once

// Time labels for the statistics chart's axis (owner request 2026-12-04): whole microseconds,
// milliseconds or seconds. (The fixed tenth-decade bins that lived here were replaced by the
// zoomable chart, stats_view.hpp, which bins raw samples at the view's resolution.)
#include <cmath>
#include <string>

namespace doujin::stats {
// A grid value's label (UTF-8): whole microseconds, milliseconds or seconds.
inline std::string time_label(double us) {
    const auto whole = [](double value) { return std::to_string(static_cast<long long>(std::llround(value))); };
    if (us < 1e3) return whole(us) + " \xc2\xb5s";
    if (us < 1e6) return whole(us / 1e3) + " ms";
    return whole(us / 1e6) + " s";
}
}  // namespace doujin::stats
