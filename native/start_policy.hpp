#pragma once
// How a start's time to first audio is judged. A trial: its lines are not agreed.
#include <array>
#include <cstddef>
#include <cstdint>

namespace doujin::policy {

inline constexpr const char* version = "trial-0";

inline constexpr std::array<const char*, 4> band_labels{"<=1s", "1-5s", "5-60s", ">60s"};

inline std::size_t band(std::uint64_t) { return 0; }

}  // namespace doujin::policy
