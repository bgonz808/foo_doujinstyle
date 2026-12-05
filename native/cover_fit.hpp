#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace doujin::cover_fit {

inline constexpr std::uint32_t largest_side = 16384;  // bound for hostile files only

struct Placement {
    int x, y, width, height;
};

inline bool acceptable(std::uint32_t width, std::uint32_t height) {
    return width && height && width <= largest_side && height <= largest_side;
}

// Where a width x height cover goes in a tile x tile square.
inline Placement fit(std::uint32_t width, std::uint32_t height, int tile) {
    if (!width || !height || tile <= 0) return {0, 0, 0, 0};
    const double scale = std::min(static_cast<double>(tile) / width, static_cast<double>(tile) / height);
    const auto w = std::clamp(static_cast<int>(std::lround(width * scale)), 1, tile);
    const auto h = std::clamp(static_cast<int>(std::lround(height * scale)), 1, tile);
    return {(tile - w) / 2, (tile - h) / 2, w, h};
}
}  // namespace doujin::cover_fit
