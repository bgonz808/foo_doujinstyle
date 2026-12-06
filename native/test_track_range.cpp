// CUE track windows over a decoded member: start seek, seek offsets and the exact sample at
// which playback ends (CD frames are 1/75 s; 44.1 kHz gives exactly 588 samples per frame).
#include "track_range.hpp"
#include <cassert>
#include <cstdint>

int main() {
    using doujin::TrackFrames;
    using doujin::track_range::Window;
    // Track 2 of a sheet: INDEX 01 at 03:12:30 (14430), next track at 07:00:74 (31574).
    Window window(TrackFrames{14430, 31574});
    assert(window.start_seconds() == 14430.0 / 75.0);
    assert(window.seek_target(10.0) == 14430.0 / 75.0 + 10.0);
    std::uint64_t kept = 0;
    while (!window.ended()) kept += window.keep(4096, 44100);
    assert(kept == std::uint64_t{31574u - 14430u} * 588u);
    assert(window.keep(4096, 44100) == 0 && window.ended());
    // Seeking reopens the window from the new offset and ends at the same absolute sample.
    window.on_seek(200.0);
    assert(!window.ended());
    kept = 0;
    while (!window.ended()) kept += window.keep(1152, 44100);
    assert(kept == (31574u - 14430u) * 588u - 200u * 44100u);
    // A seek past the end yields no audio.
    window.on_seek(1000.0);
    assert(window.keep(4096, 44100) == 0 && window.ended());
    // 48 kHz images: 640 samples per CD frame.
    Window high(TrackFrames{0, 1});
    assert(high.keep(4096, 48000) == 640 && high.ended());
    // The last track (open end) and whole-member references never truncate.
    Window last(TrackFrames{31574, std::nullopt});
    for (int i = 0; i < 1000; ++i) assert(last.keep(4096, 44100) == 4096);
    assert(!last.ended());
    Window whole(std::nullopt);
    assert(whole.start_seconds() == 0.0 && whole.seek_target(5.0) == 5.0);
    assert(whole.keep(4096, 44100) == 4096 && !whole.ended());
    // A chunk without a sample rate cannot be placed; it is passed through, never dropped.
    Window unknown(TrackFrames{0, 75});
    assert(unknown.keep(100, 0) == 100 && !unknown.ended());
}
