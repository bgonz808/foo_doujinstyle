#pragma once

#include <algorithm>
#include <optional>

namespace doujin {

// As last sampled; seconds.
struct Playing {
    bool same_track;
    double position, length;
};

// Never negative: a sample can trail the decoder.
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
