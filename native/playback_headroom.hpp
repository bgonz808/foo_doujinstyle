#pragma once

// Buffer headroom (owner decisions 2026-12-05, #160): how much decoded audio is ahead of what the
// listener hears at the moment a decode has to wait on the network. A wait longer than that is an
// underrun - an audible gap. Portable arithmetic; the component samples playback on the main thread.
#include <algorithm>
#include <optional>

namespace doujin {

// What is playing, as last sampled: whether it is the track being decoded, the position heard and
// the playing track's length (seconds).
struct Playing {
    bool same_track;
    double position, length;
};

// Decoded audio ahead of the listener: on the playing track, the decoded position minus what is
// heard; already on the next track (gapless), the rest of the playing one plus what is decoded of the
// next. None when playback is unknown; never negative (a sample can trail the decoder).
inline std::optional<double> headroom_seconds(double decoded, const Playing& playing) {
    const auto ahead = playing.same_track ? decoded - playing.position
                                          : (playing.length - playing.position) + decoded;
    return std::max(ahead, 0.0);
}
inline std::optional<double> headroom_seconds(double, std::nullopt_t) { return std::nullopt; }
inline std::optional<double> headroom_seconds(double decoded, const std::optional<Playing>& playing) {
    return playing ? headroom_seconds(decoded, *playing) : std::nullopt;
}

inline bool underrun(double wait_seconds, double headroom) { return wait_seconds > headroom; }
}  // namespace doujin
