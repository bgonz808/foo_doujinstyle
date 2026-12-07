#pragma once

#include <array>
#include <cstdio>
#include <iterator>
#include <cmath>
#include <string>
#include <string_view>

namespace doujin {
inline std::string trace_duration(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) return "n/a";
    if (seconds == 0) return "0 ms";
    constexpr std::array scales{1e-9, 1e-6, 1e-3, 1.0, 60.0, 3600.0, 86400.0};
    constexpr std::array<std::string_view, scales.size()> units{" ns", " µs", " ms", " s", " min", " h", " d"};
    std::size_t unit = 0;
    while (unit + 1 < scales.size() && seconds / scales[unit] >= 999.5) ++unit;
    const auto value = seconds / scales.at(unit);
    const int decimals = value >= 99.95 ? 0 : (value >= 9.995 ? 1 : 2);
    // Integer formatting: std::to_chars for doubles brings 114 KB of tables into a binary.
    const long long scale = decimals == 2 ? 100 : decimals == 1 ? 10 : 1;
    const auto scaled = std::llround(value * static_cast<double>(scale));
    auto text = std::to_string(scaled / scale);
    if (decimals) {
        const auto fraction = std::to_string(scaled % scale);
        text += '.' + std::string(static_cast<std::size_t>(decimals) - fraction.size(), '0') + fraction;
    }
    text += units.at(unit);
    return text;
}

// Bytes in IEC units: "64 KiB", "1.5 MiB".
inline std::string iec_label(double bytes) {
    static constexpr const char* units[]{"B", "KiB", "MiB", "GiB", "TiB"};
    std::size_t unit = 0;
    while (bytes >= 1024 && unit + 1 < std::size(units)) {
        bytes /= 1024;
        ++unit;
    }
    const auto whole = std::llround(bytes);
    if (std::fabs(bytes - static_cast<double>(whole)) < 1e-9 || unit == 0) return std::to_string(whole) + " " + units[unit];
    char text[32];
    std::snprintf(text, sizeof text, "%.1f %s", bytes, units[unit]);
    return text;
}
} // namespace doujin
