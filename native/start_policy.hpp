#pragma once
// How a start's time to first audio is judged. A trial: its lines are not agreed.
#include <array>
#include <cstddef>
#include <cstdint>

namespace doujin::policy {

inline constexpr const char* version = "trial-0";

// The last microsecond of each band but the slowest.
inline constexpr std::array<std::uint64_t, 3> lines_us{1'000'000, 5'000'000, 60'000'000};
inline constexpr std::array<const char*, 4> band_labels{"<=1s", "1-5s", "5-60s", ">60s"};

inline std::size_t band(std::uint64_t us) {
    std::size_t at = 0;
    while (at < lines_us.size() && us > lines_us[at]) ++at;
    return at;
}

}  // namespace doujin::policy
