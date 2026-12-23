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


// What a start or a seek is judged on, and the judgment: the one place its levels are written. The statistics
// page and every test read the judgment from the statistics file; none of them holds a level of its own.
enum class Level : std::uint8_t { fine, warning, error };
inline constexpr std::array<const char*, 3> level_names{"", "warning", "error"};
struct Measured {
    std::uint64_t us = 0;
    bool reached = true;       // it reached audio, or the place sought
    bool failed = false;
    bool seek = false;
    bool cold = false;         // a start with no session open and nothing known: its link is still to be looked up
    std::uint32_t requests = 0;
    std::uint64_t bytes = 0;   // fetched for it
    std::uint64_t unit = 0;    // the size of what is played (a member; a CUE track's own stretch); 0: not known
};
struct Verdict {
    Level level = Level::fine;
    const char* why = "";      // the rule that gave the level
};
inline Verdict judge(const Measured&) { return {}; }

}  // namespace doujin::policy
