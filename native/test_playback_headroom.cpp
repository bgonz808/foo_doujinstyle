// Buffer headroom (owner decisions 2026-12-05, #160): how much decoded audio is ahead of what the
// listener hears when a decode has to wait on the network. A wait longer than the headroom is an
// underrun - an audible gap. The decoder may be on the playing track, or already on the next one
// (gapless): then the rest of the playing track counts too.
#include "playback_headroom.hpp"
#include "start_stats.hpp"
#include <cassert>
#include <cmath>
#include <optional>
#include <string_view>

int main() {
    using namespace doujin;
    const auto close = [](std::optional<double> got, double want) { return got && std::fabs(*got - want) < 1e-9; };
    // Decoding the playing track: decoded position minus what is heard.
    assert(close(headroom_seconds(12.5, {true, 11.0, 200.0}), 1.5));
    // Already decoding the next track: the rest of the playing one, plus what is decoded of the next.
    assert(close(headroom_seconds(0.4, {false, 198.0, 200.0}), 2.4));
    // Nothing known about playback (stopped, or not sampled yet): no headroom to report.
    assert(!headroom_seconds(3.0, std::nullopt));
    // Never negative (a stale sample can trail the decoder).
    assert(close(headroom_seconds(10.0, {true, 10.3, 200.0}), 0.0));
    // A wait longer than the headroom is an underrun.
    assert(underrun(2.0, 1.5) && !underrun(1.0, 1.5));

    // The statistics kind: Headroom, with the next chunk's categories (what the waiting read had to
    // do) and underruns in the failed end bin.
    using namespace doujin::stats;
    assert(std::string_view(kind_names[static_cast<std::size_t>(Kind::headroom)]) == "Headroom");
    assert(category_count(Kind::headroom) == 4 && std::string_view(category_names(Kind::headroom)[2]) == "New connection");
    StartLog log;
    log.record({800'000, Prior{1}, Host::mega, Storage::stored, Format::flac, Kind::headroom, Outcome::failed, no_track, 1, 0});
    log.record({3'000'000, Prior{0}, Host::mega, Storage::stored, Format::flac, Kind::headroom});
    const auto binned = log.binned({.kind = Kind::headroom});
    assert(binned.failed[1].total() == 1 && binned.completed[0].total() == 1);
}
