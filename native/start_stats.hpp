#pragma once

// Every playback start and seek this session, with what was known beforehand (owner request
// 2026-12-04), for the preferences page's time-to-first-audio charts. Each start is ~16 bytes; the
// whole session is kept (bounded) so any slice - host, archive storage, audio format, kind of
// start, session or recent - is a filter at paint time, and bars stack by prior knowledge.
// Thread-safe: decoders record, the preferences page reads.
#include "log_histogram.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string_view>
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

struct Start {
    std::uint64_t us;
    Prior prior;
    Host host;
    Storage storage;
    Format format;
    Kind kind;
    Outcome outcome = Outcome::completed;
};

// A start's time and prior alone (what the zoomable chart draws).
struct Timed {
    std::uint64_t us;
    Prior prior;
    Outcome outcome = Outcome::completed;
};

struct Slice {
    std::optional<Host> host{};
    std::optional<Storage> storage{};
    std::optional<Format> format{};
    std::optional<Kind> kind{};
    bool recent_only = false;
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

class StartLog {
public:
    explicit StartLog(std::size_t recent = 512, std::size_t cap = 65536) : recent_(recent), cap_(cap) {}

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

    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return starts_.size();
    }

    void clear() {
        std::lock_guard lock(mutex_);
        starts_.clear();
    }

private:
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
};
}  // namespace doujin::stats
