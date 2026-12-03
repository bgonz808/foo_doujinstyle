#pragma once
// Playback window of a CUE track over its decoded member (portable; used by TrackInput).
// Positions are tracked as seconds from the track start at the last seek plus samples kept
// since, so the end sample is exact at any rate and independent of chunk sizes.
#include "descriptor.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace doujin::track_range {

class Window {
public:
    explicit Window(std::optional<TrackFrames> frames) : frames_(frames) {}

    double start_seconds() const { return frames_ ? static_cast<double>(frames_->start) / 75.0 : 0.0; }
    double seek_target(double seconds) const { return start_seconds() + seconds; }

    void on_seek(double seconds) {
        offset_ = seconds;
        since_ = 0;
        ended_ = false;
    }

    // Samples of a decoded chunk to keep (count samples at rate); once the end is reached the
    // window reports ended() and keeps nothing more. Unknown rates pass through unchanged.
    std::size_t keep(std::size_t count, unsigned rate) {
        if (ended_) return 0;
        if (!frames_ || !frames_->end || rate == 0) return count;
        const auto length = static_cast<double>(*frames_->end - frames_->start) / 75.0;
        const auto limit = static_cast<std::uint64_t>(std::llround(length * rate));
        const auto position = static_cast<std::uint64_t>(std::llround(offset_ * rate)) + since_;
        if (position >= limit) {
            ended_ = true;
            return 0;
        }
        auto kept = count;
        if (static_cast<std::uint64_t>(count) >= limit - position) {
            kept = static_cast<std::size_t>(limit - position);
            ended_ = true;
        }
        since_ += kept;
        return kept;
    }

    bool ended() const { return ended_; }

private:
    std::optional<TrackFrames> frames_;
    double offset_ = 0;
    std::uint64_t since_ = 0;
    bool ended_ = false;
};

}  // namespace doujin::track_range
