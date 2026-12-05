#pragma once

// Every playback start and seek this session, with what was known beforehand (owner request
// 2026-12-04), for the preferences page's time-to-first-audio charts. Each start is ~32 bytes (its
// track is an index into a shared table of references); the whole session is kept (bounded) so any
// slice - host, archive storage, audio format, kind of start, session or recent - is a filter at
// paint time, bars stack by prior knowledge, and a picked bin lists its starts.
// Thread-safe: decoders record, the preferences page reads.
#include "log_histogram.hpp"
#include "trace_time.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace doujin::stats {
// What was known before the start, most informed last (stack order). The recorder picks the most
// informed that applies.
enum class Prior : std::uint8_t { nothing, warm_session, known_start, cached };
inline constexpr std::size_t priors = 4;
enum class Host : std::uint8_t { mediafire, mega, direct };
enum class Storage : std::uint8_t { stored, compressed, rar, plain };
enum class Format : std::uint8_t { flac, mp3, wav, other };
enum class Kind : std::uint8_t { file_start, cue_track, seek };
// How a start ended (owner decision 2026-12-04): before first audio, a start was cancelled (the
// user moved on) or failed (an error); both are right-censored, never mixed into completed starts.
enum class Outcome : std::uint8_t { completed, cancelled, failed };

// Display names (labels are PROPOSAL; the chart, its tooltips and copied rows share them).
inline constexpr std::array<const char*, priors> prior_names{"Nothing known", "Warm session", "Start known", "Cached"};
inline constexpr std::array<const char*, 3> host_names{"MediaFire", "MEGA", "Direct"};
inline constexpr std::array<const char*, 4> storage_names{"ZIP stored", "ZIP deflated", "RAR", "No archive"};
inline constexpr std::array<const char*, 4> format_names{"FLAC", "MP3", "WAV", "Other"};
inline constexpr std::array<const char*, 3> kind_names{"Whole file", "CUE track", "Seek"};

// The track a start played (one shared entry per reference path).
struct TrackRef {
    std::string path, title, album, release_id;  // UTF-8
};

struct Start {
    std::uint64_t us;
    Prior prior;
    Host host;
    Storage storage;
    Format format;
    Kind kind;
    Outcome outcome = Outcome::completed;
    std::uint32_t track = 0;     // StartLog::track
    std::uint32_t requests = 0;  // archive range requests it took
    std::uint64_t bytes = 0;     // archive response bytes it took
};

// A start's time and prior alone (what the zoomable chart draws).
struct Timed {
    std::uint64_t us;
    Prior prior;
    Outcome outcome = Outcome::completed;
};

// A listed start: every dimension and its track.
struct Detail {
    std::uint64_t us;
    Prior prior;
    Host host;
    Storage storage;
    Format format;
    Kind kind;
    Outcome outcome;
    std::uint32_t requests;
    std::uint64_t bytes;
    TrackRef track;
};

struct Slice {
    std::optional<Host> host{};
    std::optional<Storage> storage{};
    std::optional<Format> format{};
    std::optional<Kind> kind{};
    bool recent_only = false;
};

// A picked bin: starts of one outcome with times in [low_us, high_us), optionally one prior.
struct Pick {
    double low_us = 0, high_us = std::numeric_limits<double>::infinity();
    std::optional<Prior> prior{};
    Outcome outcome = Outcome::completed;
};

// The most informed thing that applied to a start: served from cache (no request needed), a start
// position already known (no search), a warm session (no link resolution or directory read).
inline Prior prior_of(bool cached, bool known_start, bool warm_session) {
    if (cached) return Prior::cached;
    if (known_start) return Prior::known_start;
    return warm_session ? Prior::warm_session : Prior::nothing;
}

inline Format format_of(std::string_view codec) {
    if (codec == "FLAC") return Format::flac;
    if (codec == "MP3") return Format::mp3;
    if (codec == "PCM" || codec == "IEEE float PCM") return Format::wav;
    return Format::other;
}

// One listed start as a tab-separated line (UTF-8) for the clipboard: time, prior, host, storage,
// format, kind, "album > title", requests, bytes, reference path.
inline std::string row_text(const Detail& detail) {
    const auto name = [](const auto& names, auto value) { return std::string(names[static_cast<std::size_t>(value)]); };
    std::string what = detail.track.album.empty() ? detail.track.title
                                                  : detail.track.album + " \xe2\x80\xba " + detail.track.title;
    return trace_duration(static_cast<double>(detail.us) / 1e6) + '\t' + name(prior_names, detail.prior) + '\t' +
           name(host_names, detail.host) + '\t' + name(storage_names, detail.storage) + '\t' +
           name(format_names, detail.format) + '\t' + name(kind_names, detail.kind) + '\t' + what + '\t' +
           std::to_string(detail.requests) + '\t' + std::to_string(detail.bytes) + '\t' + detail.track.path;
}

class StartLog {
public:
    explicit StartLog(std::size_t recent = 512, std::size_t cap = 65536) : recent_(recent), cap_(cap) {}

    // The shared id of a track reference (the same path always gives the same id).
    std::uint32_t track(const TrackRef& ref) {
        std::lock_guard lock(mutex_);
        if (const auto found = track_ids_.find(ref.path); found != track_ids_.end()) return found->second;
        const auto id = static_cast<std::uint32_t>(tracks_.size());
        tracks_.push_back(ref);
        track_ids_.emplace(ref.path, id);
        return id;
    }

    TrackRef track_ref(std::uint32_t id) const {
        std::lock_guard lock(mutex_);
        return id < tracks_.size() ? tracks_[id] : TrackRef{};
    }

    void record(const Start& start) {
        std::lock_guard lock(mutex_);
        starts_.push_back(start);
        while (starts_.size() > cap_) starts_.pop_front();
    }

    // One histogram per prior (index = Prior) over the completed starts matching `slice`.
    std::array<Histogram, priors> histograms(const Slice& slice) const {
        std::array<Histogram, priors> by_prior;
        each(slice, [&](const Start& start) {
            if (start.outcome == Outcome::completed) by_prior[static_cast<std::size_t>(start.prior)].add(start.us);
        });
        return by_prior;
    }

    // Each matching start's exact time, prior and outcome, in recording order (the zoomable chart).
    std::vector<Timed> samples(const Slice& slice) const {
        std::vector<Timed> found;
        each(slice, [&](const Start& start) { found.push_back({start.us, start.prior, start.outcome}); });
        return found;
    }

    // The starts in a picked bin, in recording order.
    std::vector<Detail> details(const Slice& slice, const Pick& pick) const {
        std::vector<Detail> found;
        each(slice, [&](const Start& start) {
            const auto us = static_cast<double>(start.us);
            if (start.outcome != pick.outcome || us < pick.low_us || us >= pick.high_us ||
                (pick.prior && *pick.prior != start.prior))
                return;
            found.push_back({start.us, start.prior, start.host, start.storage, start.format, start.kind, start.outcome,
                             start.requests, start.bytes, start.track < tracks_.size() ? tracks_[start.track] : TrackRef{}});
        });
        return found;
    }

    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return starts_.size();
    }

    void clear() {
        std::lock_guard lock(mutex_);
        starts_.clear();
    }

private:
    // Takes the lock; `visit` runs under it.
    template <class Visit>
    void each(const Slice& slice, Visit visit) const {
        std::lock_guard lock(mutex_);
        const auto first = slice.recent_only && starts_.size() > recent_ ? starts_.size() - recent_ : 0;
        for (auto at = first; at < starts_.size(); ++at) {
            const auto& start = starts_[at];
            if ((slice.host && *slice.host != start.host) || (slice.storage && *slice.storage != start.storage) ||
                (slice.format && *slice.format != start.format) || (slice.kind && *slice.kind != start.kind))
                continue;
            visit(start);
        }
    }

    std::size_t recent_, cap_;
    mutable std::mutex mutex_;
    std::deque<Start> starts_;
    std::vector<TrackRef> tracks_;
    std::unordered_map<std::string, std::uint32_t> track_ids_;
};
}  // namespace doujin::stats
