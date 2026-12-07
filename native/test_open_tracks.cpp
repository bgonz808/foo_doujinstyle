// Fetched bytes kept for tracks open for playback: one budget for them all, the playing track first, then tracks
// opened after it (the next one, opened early for gapless playback), then closed tracks for a grace period.
#include "open_tracks.hpp"
#include <cassert>
#include <chrono>

int main() {
    using namespace std::chrono_literals;
    constexpr std::uint64_t mib = 1 << 20;
    const auto t0 = std::chrono::steady_clock::time_point{} + 1h;
    doujin::OpenTracks tracks(128 * mib, 60s);
    assert(tracks.grants(t0).empty() && !tracks.next_expiry());

    tracks.open("a", 32 * mib, t0);           // playing
    tracks.open("b", 110 * mib, t0 + 170s);   // the next track
    auto grants = tracks.grants(t0 + 170s);
    assert(grants.size() == 2 && grants[0].key == "a" && grants[0].bytes == 32 * mib);
    assert(grants[1].key == "b" && grants[1].bytes == 96 * mib);  // what is left of the budget

    // a ends and b plays: b first, a keeps what is left for the grace period.
    tracks.close("a", t0 + 180s);
    grants = tracks.grants(t0 + 181s);
    assert(grants.size() == 2 && grants[0].key == "b" && grants[0].bytes == 110 * mib);
    assert(grants[1].key == "a" && grants[1].bytes == 18 * mib);
    assert(tracks.next_expiry() == t0 + 240s);

    // Back within the grace period: a is open again (one entry, not two), opened after b.
    tracks.open("a", 32 * mib, t0 + 200s);
    grants = tracks.grants(t0 + 200s);
    assert(grants.size() == 2 && grants[0].key == "b" && grants[1].key == "a" && grants[1].bytes == 18 * mib);
    assert(!tracks.next_expiry());

    // Two readers of one track: it closes when both have.
    tracks.open("b", 110 * mib, t0 + 201s);
    tracks.close("b", t0 + 202s);
    assert(tracks.grants(t0 + 203s)[0].key == "b" && !tracks.next_expiry());
    tracks.close("b", t0 + 204s);
    tracks.close("a", t0 + 210s);

    // Closed tracks: the most recently closed first; past the grace period, forgotten.
    grants = tracks.grants(t0 + 211s);
    assert(grants.size() == 2 && grants[0].key == "a" && grants[0].bytes == 32 * mib);
    assert(grants[1].key == "b" && grants[1].bytes == 96 * mib);
    assert(tracks.next_expiry() == t0 + 264s);
    grants = tracks.grants(t0 + 265s);
    assert(grants.size() == 1 && grants[0].key == "a");
    assert(tracks.grants(t0 + 271s).empty() && !tracks.next_expiry());

    // A track larger than the budget gets the whole budget.
    tracks.open("image", 400 * mib, t0 + 300s);
    assert(tracks.grants(t0 + 300s)[0].bytes == 128 * mib);
}
