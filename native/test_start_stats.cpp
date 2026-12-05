// Every playback start and seek this session, with what was known beforehand, so the preferences
// page can chart time to first audio sliced any way (owner request 2026-12-04: colour by prior
// knowledge; slice by host, archive storage, audio format, kind of start; session vs recent).
#include "start_stats.hpp"
#include <cassert>

int main() {
    using namespace doujin::stats;
    StartLog log(3, 5);  // recent = the last 3 starts; the session keeps at most 5
    const auto total = [](const std::array<Histogram, priors>& by_prior) {
        std::uint64_t n = 0;
        for (const auto& h : by_prior) n += h.total();
        return n;
    };
    assert(total(log.histograms({})) == 0 && log.size() == 0);

    log.record({2'000, Prior::nothing, Host::mediafire, Storage::stored, Format::flac, Kind::file_start});
    log.record({900, Prior::cached, Host::mediafire, Storage::stored, Format::flac, Kind::cue_track});
    log.record({40'000, Prior::warm_session, Host::mega, Storage::compressed, Format::mp3, Kind::file_start});
    log.record({300, Prior::known_start, Host::direct, Storage::plain, Format::wav, Kind::seek});

    // Colour (stack) by prior knowledge; every slice is a filter over the same samples.
    const auto all = log.histograms({});
    assert(total(all) == 4);
    assert(all[static_cast<std::size_t>(Prior::nothing)].total() == 1 && all[static_cast<std::size_t>(Prior::cached)].total() == 1);
    assert(total(log.histograms({.host = Host::mediafire})) == 2);
    assert(total(log.histograms({.storage = Storage::compressed})) == 1);
    assert(total(log.histograms({.format = Format::flac, .kind = Kind::cue_track})) == 1);
    assert(total(log.histograms({.kind = Kind::seek})) == 1);
    // Starts that ended before first audio keep their elapsed time and how they ended (owner
    // decision 2026-12-04: right-censored, never mixed into completed starts).
    {
        StartLog censored;
        censored.record({1'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start});
        censored.record({7'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                         Outcome::cancelled});
        censored.record({9'000, Prior::nothing, Host::mega, Storage::rar, Format::flac, Kind::file_start,
                         Outcome::failed});
        const auto all = censored.samples({});
        assert(all.size() == 3 && all[0].outcome == Outcome::completed && all[1].outcome == Outcome::cancelled &&
               all[2].outcome == Outcome::failed && all[1].us == 7'000);
        assert(total(censored.histograms({})) == 1);  // the bins hold completed starts only
    }
    // Raw samples for the zoomable chart: each matching start's exact time and prior, in order.
    const auto mediafire = log.samples({.host = Host::mediafire});
    assert(mediafire.size() == 2 && mediafire[0].us == 2'000 && mediafire[0].prior == Prior::nothing &&
           mediafire[1].us == 900 && mediafire[1].prior == Prior::cached);
    assert(log.samples({.recent_only = true}).size() == 3 && log.samples({.kind = Kind::seek}).size() == 1);
    // Recent: only the last 3 starts.
    assert(total(log.histograms({.recent_only = true})) == 3);
    assert(total(log.histograms({.host = Host::mediafire, .recent_only = true})) == 1);
    // The session is bounded: past the cap the oldest go.
    log.record({100, Prior::nothing, Host::mega, Storage::rar, Format::other, Kind::file_start});
    log.record({100, Prior::nothing, Host::mega, Storage::rar, Format::other, Kind::file_start});
    assert(log.size() == 5 && total(log.histograms({.storage = Storage::stored})) == 1);  // first start gone

    // Audio format from a reference's CODEC.
    assert(format_of("FLAC") == Format::flac && format_of("MP3") == Format::mp3);
    assert(format_of("PCM") == Format::wav && format_of("IEEE float PCM") == Format::wav);
    assert(format_of("Opus") == Format::other && format_of("") == Format::other);
    log.clear();
    assert(log.size() == 0);

    // A start is coloured by the most informed thing that applied: served from cache (no request),
    // then a start position already known (no search), then a warm session (no link resolution or
    // directory read), else nothing known.
    assert(prior_of(true, true, true) == Prior::cached);
    assert(prior_of(false, true, true) == Prior::known_start);
    assert(prior_of(false, false, true) == Prior::warm_session);
    assert(prior_of(false, false, false) == Prior::nothing);
}
