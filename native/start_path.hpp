#pragma once

// Golden paths (owner decisions 2026-12-05): a start's situation decides exactly which stages it must
// pass through on its way from playback intent to first audio (start_stats.hpp stage_names). A stage
// that ran but should not have, or was skipped but should have run, is a path mismatch - a shortcut
// that is not one, or a layer bypassed. The table holds for every host and archive format: they
// differ only in these facts. Portable; the component checks each completed start against it.
#include "start_stats.hpp"
#include <array>
#include <cstdint>
#include <string>

namespace doujin {

struct StartSituation {
    bool archived;         // read from an archive on a host (otherwise a plain audio file)
    bool resolves_links;   // the host resolves a share link first (MediaFire, MEGA)
    bool warm;             // the archive session was already open
    bool link_remembered;  // a remembered direct link stood in for resolution
    bool cue_seek;         // a CUE track that begins after the image's start
};

// The stages a start must run, one bit a stage (bit k = stage_names[k]); Other is never expected.
inline std::uint8_t expected_stages(const StartSituation& situation) {
    std::uint8_t stages = 1u << 2 | 1u << 3 | 1u << 4 | 1u << 6;  // open, decoder open, initialization, first decode
    if (situation.archived && !situation.warm) {
        stages |= 1u << 1;  // the archive's directory (a ZIP tail, a RAR member's opening window)
        if (situation.resolves_links && !situation.link_remembered) stages |= 1u << 0;
    }
    if (situation.cue_seek) stages |= 1u << 5;
    return stages;
}

// The stages a start ran (any time at all), Other left out.
inline std::uint8_t observed_stages(const std::array<std::uint32_t, stats::priors>& stages) {
    std::uint8_t ran = 0;
    for (std::size_t stage = 0; stage + 1 < stages.size(); ++stage)
        if (stages[stage]) ran |= static_cast<std::uint8_t>(1u << stage);
    return ran;
}

struct PathCheck {
    std::uint8_t missing = 0, unexpected = 0;
    bool ok() const { return !missing && !unexpected; }
};

inline PathCheck check_path(const StartSituation& situation, const std::array<std::uint32_t, stats::priors>& stages) {
    const auto expected = expected_stages(situation), ran = observed_stages(stages);
    return {static_cast<std::uint8_t>(expected & ~ran), static_cast<std::uint8_t>(ran & ~expected)};
}

// "missing Link resolution; unexpected CUE track start" (empty when the path is as expected).
inline std::string describe(const PathCheck& check) {
    const auto names = [](std::uint8_t mask) {
        std::string text;
        for (std::size_t stage = 0; stage + 1 < stats::stage_names.size(); ++stage)
            if (mask & (1u << stage)) text += (text.empty() ? "" : ", ") + std::string(stats::stage_names[stage]);
        return text;
    };
    std::string text;
    if (check.missing) text = "missing " + names(check.missing);
    if (check.unexpected) text += (text.empty() ? "unexpected " : "; unexpected ") + names(check.unexpected);
    return text;
}
}  // namespace doujin
