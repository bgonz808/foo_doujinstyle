#pragma once

// Every playback start and seek this session, with what was known beforehand (owner request
// 2026-12-04), for the preferences page's time-to-first-audio charts. Each start is ~32 bytes (its
// track is an index into a shared table of references); the whole session is kept (bounded) so any
// slice - host, archive storage, audio format, kind of start, session or recent - is a filter at
// paint time, bars stack by prior knowledge, and a picked bin lists its starts.
// Thread-safe: decoders record, the preferences page reads.
#include "sparse_histogram.hpp"
#include "start_policy.hpp"
#include "trace_time.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace doujin::stats {
// What was known before the start, most informed last (stack order). The recorder picks the most
// informed that applies.
enum class Prior : std::uint8_t { nothing, warm_session, known_start, cached };
// `priors` is the same bound; starts use the first four.
inline constexpr std::size_t categories = 8;
inline constexpr std::size_t priors = categories;
enum class Host : std::uint8_t { mediafire, mega, direct };
// `host_reader`: a member the component has no reader for, unpacked by foobar2000's built-in archive unpacker
// (foo_unpack, the "ZIP/GZIP/RAR/7-Zip Reader").
enum class Storage : std::uint8_t { stored, compressed, rar, plain, host_reader };
enum class Format : std::uint8_t { flac, mp3, wav, other };
// Headroom underruns are recorded as failed.
enum class Kind : std::uint8_t {
    file_start, cue_track, seek, chunk, request, stage, headroom, cursor, paint, first_byte, throughput, window, unused,
    refetched, saved, outcome, start_cache, archive_cursor, seek_cursor, prewarm, prewarm_used
};
// Which reader a sample's read came from (archive cursor samples): playback, another decode (the converter, a
// waveform seekbar), metadata, or background work (pre-warm); none when a kind does not say.
enum class Reader : std::uint8_t { none, playback, decode, metadata, background };
inline constexpr std::array<const char*, 5> reader_names{"", "Playback", "Other decode", "Metadata", "Background"};

// How a start ended (owner decision 2026-12-04): before first audio, a start was cancelled (the
// user moved on) or failed (an error); both are right-censored, never mixed into completed starts.
enum class Outcome : std::uint8_t { completed, cancelled, failed };

// Display names (labels are PROPOSAL; the chart, its tooltips and copied rows share them).
inline constexpr std::array<const char*, priors> prior_names{"Nothing known", "Warm session", "Start known", "Cached",
                                                             "", "", "", ""};
// Each kind's four categories, in the slots starts use for what was known.
inline constexpr std::array<const char*, priors> chunk_category_names{"Joined a read in flight", "New request",
                                                                      "New connection", "Retried", "", "", "", ""};
inline constexpr std::array<const char*, priors> request_category_names{"Reused connection", "New connection",
                                                                        "Link resolution", "Retried", "Streamed",
                                                                        "", "", ""};
// A start's stages, in order; "Other" is the time between them.
inline constexpr std::array<const char*, priors> stage_names{"Link resolution", "Archive directory", "Member open",
                                                             "Decoder open", "Decoder initialization",
                                                             "CUE track start", "First decode", "Other"};
// A distant read inside a compressed member: restoring a decompressor, fetching compressed input, inflating, waiting
// for another reader.
inline constexpr std::array<const char*, priors> archive_cursor_stage_names{"Restore", "Fetch", "Inflate", "Wait",
                                                                           "", "", "", ""};
inline const std::array<const char*, priors>& stage_names_of(Kind kind) {
    return kind == Kind::archive_cursor ? archive_cursor_stage_names : stage_names;
}

inline constexpr std::array<const char*, priors> cursor_category_names{"Sequential", "Forward jump", "Backward jump",
                                                                       "New cursor", "", "", "", ""};

// Search updates: the window taking in the worker's output between paints.
inline constexpr std::array<const char*, priors> paint_category_names{"Results list", "Album art", "Statistics chart",
                                                                      "Search updates", "", "", "", ""};

inline constexpr std::array<const char*, priors> first_byte_category_names{"New connection", "Reused connection",
                                                                           "", "", "", "", "", ""};
inline constexpr std::array<const char*, priors> throughput_category_names{"New connection (cold)",
                                                                           "Reused connection (warm)", "Streamed",
                                                                           "", "", "", "", ""};
// Why a read window has its size.
// Unused stream bytes: bytes = received, requests = readers that read from the stream.
inline constexpr std::array<const char*, priors> unused_category_names{"Reader closed", "Reader moved away",
                                                                       "Reader idle", "Stream ended", "", "", "", ""};
// Refetched bytes: requested again recently (waste) or after eviction (the budget's cost).
inline constexpr std::array<const char*, priors> refetched_category_names{"Recent duplicate", "Re-read after eviction",
                                                                          "", "", "", "", "", ""};
// Saved bytes: one sample per reader as it closes; bytes = all it read, requests = its reads.
inline constexpr std::array<const char*, priors> saved_category_names{"From cache or a stream", "Joined a read in flight",
                                                                      "", "", "", "", "", ""};
// Request outcomes: how each HTTP request ended (status codes in the legend tooltips).
inline constexpr std::array<const char*, priors> outcome_category_names{"Succeeded", "Rate limited", "File gone",
                                                                        "Access denied", "Server error",
                                                                        "Connection failed", "Cancelled (seek/stop)", ""};
// Start cache: a playback start's time to first audio by how much of its reads the start cache served.
inline constexpr std::array<const char*, priors> start_cache_category_names{"All served", "Partly served", "Not held",
                                                                            "", "", "", "", ""};
// Archive cursor: a distant read inside a deflated member, in bytes inflated from where inflating started.
inline constexpr std::array<const char*, priors> archive_cursor_category_names{"Sticky cursor", "Grid cursor",
                                                                               "First pass", "Missed", "", "", "", ""};
// Seek by cursor: a seek's time on a compressed member, by what its distant read started from (none: In memory).
inline constexpr std::array<const char*, priors> seek_cursor_category_names{"Sticky cursor", "Grid cursor", "First pass",
                                                                            "Missed", "In memory", "", "", ""};
// Pre-warm: each file warmed, by what was warmed, in time. Pre-warm used: playback starts by where their start-cache
// bytes came from (pre-warmed and never played, played before, not held), in time to first audio.
inline constexpr std::array<const char*, priors> prewarm_category_names{"Head", "Head and tail", "Failed",
                                                                        "", "", "", "", ""};
inline constexpr std::array<const char*, priors> prewarm_used_category_names{"Pre-warmed", "Played before", "Not held",
                                                                             "", "", "", "", ""};
inline constexpr std::array<const char*, priors> window_category_names{"Link-limited", "Demand-limited", "Minimum",
                                                                       "Maximum", "Reader's own",
                                                                       "Start or seek reach", "", ""};

// Cursor and Window samples are bytes; Throughput is bytes per second; every other kind is microseconds.
inline bool measures_bytes(Kind kind) {
    return kind == Kind::cursor || kind == Kind::window || kind == Kind::unused || kind == Kind::refetched ||
           kind == Kind::saved || kind == Kind::archive_cursor;
}
inline bool measures_rate(Kind kind) { return kind == Kind::throughput; }

inline bool from_playback(Kind kind) { return kind != Kind::paint; }

// How many of the categories a kind uses (the legend shows these).
inline std::size_t category_count(Kind kind) {
    switch (kind) {
    case Kind::stage: return 8;
    case Kind::window: return 6;
    case Kind::outcome: return 7;
    case Kind::request: case Kind::seek_cursor: return 5;
    case Kind::throughput: case Kind::start_cache: case Kind::prewarm: case Kind::prewarm_used: return 3;
    case Kind::first_byte: case Kind::refetched: case Kind::saved: return 2;
    default: return 4;
    }
}

inline const std::array<const char*, priors>& category_names(Kind kind) {
    if (kind == Kind::chunk || kind == Kind::headroom) return chunk_category_names;
    if (kind == Kind::request) return request_category_names;
    if (kind == Kind::stage) return stage_names;
    if (kind == Kind::cursor) return cursor_category_names;
    if (kind == Kind::paint) return paint_category_names;
    if (kind == Kind::first_byte) return first_byte_category_names;
    if (kind == Kind::throughput) return throughput_category_names;
    if (kind == Kind::window) return window_category_names;
    if (kind == Kind::unused) return unused_category_names;
    if (kind == Kind::refetched) return refetched_category_names;
    if (kind == Kind::saved) return saved_category_names;
    if (kind == Kind::outcome) return outcome_category_names;
    if (kind == Kind::start_cache) return start_cache_category_names;
    if (kind == Kind::archive_cursor) return archive_cursor_category_names;
    if (kind == Kind::seek_cursor) return seek_cursor_category_names;
    if (kind == Kind::prewarm) return prewarm_category_names;
    if (kind == Kind::prewarm_used) return prewarm_used_category_names;
    return prior_names;
}
inline constexpr std::array<const char*, 3> host_names{"MediaFire", "MEGA", "Direct"};
inline constexpr std::array<const char*, 5> storage_names{"ZIP stored", "ZIP deflated", "RAR", "No archive", "foo_unpack"};
inline constexpr std::array<const char*, 4> format_names{"FLAC", "MP3", "WAV", "Other"};
inline constexpr std::array<const char*, 21> kind_names{"Whole file", "CUE track", "Seek", "Next chunk", "Request",
                                                        "Stage", "Headroom", "Cursor", "Paint", "First byte",
                                                        "Throughput", "Window", "Unused stream bytes",
                                                        "Refetched bytes", "Saved bytes", "Request outcomes",
                                                        "Start cache", "Archive cursor", "Seek by cursor",
                                                        "Pre-warm", "Pre-warm used"};

// The outcome category of an HTTP status (Succeeded for 2xx); a 503 with Retry-After is a rate limit.
inline int outcome_of_status(unsigned status, bool retry_after) {
    if (status >= 200 && status < 300) return 0;
    if (status == 429 || (status == 503 && retry_after)) return 1;
    if (status == 404 || status == 410) return 2;
    if (status == 401 || status == 403) return 3;
    return 4;
}

// A start that names no track.
inline constexpr std::uint32_t no_track = std::numeric_limits<std::uint32_t>::max();

struct Start {
    std::uint64_t us;
    Prior prior;
    Host host;
    Storage storage;
    Format format;
    Kind kind;
    Outcome outcome = Outcome::completed;
    std::uint16_t used_blocks = 0;  // in the record's padding: 0 not known, else one more than the blocks
    std::uint32_t track = no_track;  // StartLog::track
    std::uint32_t requests = 0;  // archive range requests it took
    std::uint64_t bytes = 0;     // archive response bytes it took
    // Microseconds, nested stages excluded, 0 = skipped; in stage_names order.
    std::array<std::uint32_t, priors> stages{};
    std::uint32_t timeline = 0;  // its timeline in timeline::book() (0: none kept)
    Reader reader = Reader::none;  // in the record's padding
    // The time the link explains of it (link::explained_seconds), as a time_code; 0: no estimate. In the padding.
    std::uint8_t explained = 0;
    // The size of what was played, in blocks of 64 KiB rounded up, for its share fetched (policy::Measured); 0: not
    // known. In the record's padding: a start stays 72 bytes.
    std::uint16_t unit_blocks = 0;
    static constexpr std::uint64_t unit_block = 65'536;
    // Archive bytes read for the start, held already or not, in the same blocks rounded up.
    bool used_known() const { return used_blocks != 0; }
    std::uint64_t used() const { return used_blocks ? (used_blocks - 1) * unit_block : 0; }
    void used(std::uint64_t size) {
        used_blocks = static_cast<std::uint16_t>(1 + std::min<std::uint64_t>((size + unit_block - 1) / unit_block, UINT16_MAX - 1));
    }
    std::uint64_t unit() const { return unit_blocks * unit_block; }
    void unit(std::uint64_t size) {
        unit_blocks = static_cast<std::uint16_t>(std::min<std::uint64_t>((size + unit_block - 1) / unit_block, UINT16_MAX));
    }
};

// A time kept in one byte: twelve steps to each doubling of milliseconds (about 6% apart, to 40 minutes), 0 for none.
inline std::uint8_t time_code(std::uint64_t us) {
    if (!us) return 0;
    const auto steps = std::lround(12.0 * std::log2(static_cast<double>(us) / 1000.0 + 1.0));
    return static_cast<std::uint8_t>(std::clamp<long>(steps, 1, 255));
}
inline std::uint64_t time_of_code(std::uint8_t code) {
    return code ? static_cast<std::uint64_t>((std::exp2(code / 12.0) - 1.0) * 1000.0) : 0;
}

// A start's time and prior alone (what the zoomable chart draws).
struct Timed {
    std::uint64_t us;
    Prior prior;
    Outcome outcome = Outcome::completed;
};

// 80 bins per decade over 1 us to 10^10 us.
using Bins = LogHistogram<>;

// A slice's starts in bins, per prior: completed, cancelled and failed, each at its elapsed time.
struct Binned {
    std::array<Bins, priors> completed{}, cancelled{}, failed{};
    // For stages: how often each was skipped, and the starts' own times (the All shown row).
    std::array<std::uint64_t, priors> skipped{};
    std::optional<Bins> overall;

    std::size_t memory_bytes() const {
        std::size_t held = sizeof(Binned);
        for (const auto* bins : {&completed, &cancelled, &failed})
            for (const auto& one : *bins) held += one.memory_bytes();
        if (overall) held += overall->memory_bytes();
        return held;
    }

    void add_stages(const std::array<std::uint32_t, priors>& stages, std::uint64_t us) {
        for (std::size_t stage = 0; stage < priors; ++stage) {
            if (stages[stage]) completed[stage].add(static_cast<double>(stages[stage]));
            else ++skipped[stage];
        }
        if (!overall) overall.emplace();
        overall->add(static_cast<double>(us));
    }

    void add(const Timed& sample) {
        auto& by_prior = sample.outcome == Outcome::completed ? completed
                       : sample.outcome == Outcome::cancelled ? cancelled
                                                              : failed;
        by_prior[static_cast<std::size_t>(sample.prior)].add(static_cast<double>(sample.us));
    }
    void merge(const Binned& other) {
        for (std::size_t prior = 0; prior < priors; ++prior) {
            completed[prior].merge(other.completed[prior]);
            cancelled[prior].merge(other.cancelled[prior]);
            failed[prior].merge(other.failed[prior]);
            skipped[prior] += other.skipped[prior];
        }
        if (other.overall) {
            if (!overall) overall.emplace();
            overall->merge(*other.overall);
        }
    }
    std::uint64_t total() const {
        std::uint64_t n = 0;
        for (std::size_t prior = 0; prior < priors; ++prior)
            n += completed[prior].total() + cancelled[prior].total() + failed[prior].total();
        return n;
    }
};

inline Binned bin_samples(std::span<const Timed> samples) {
    Binned binned;
    for (const auto& sample : samples) binned.add(sample);
    return binned;
}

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
    std::string path;  // the reference (UTF-8); empty when the start named none
    std::array<std::uint32_t, priors> stages{};
    std::uint32_t timeline = 0;
    Reader reader = Reader::none;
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
// What a start's own requests and bytes are counted from: the session's totals as the start found it, or nothing
// when the start opened the session itself (the session's first request is then the start's).
inline std::uint64_t counted_from(bool session_reused, std::uint64_t after_open) { return session_reused ? after_open : 0; }
inline Prior prior_of(bool cached, bool known_start, bool warm_session) {
    if (cached) return Prior::cached;
    if (known_start) return Prior::known_start;
    return warm_session ? Prior::warm_session : Prior::nothing;
}

// Formats past the fixed four are labels met while running, numbered in the order met: one byte in a sample.
class FormatLabels {
public:
    Format intern(std::string_view label) {
        std::lock_guard lock(mutex_);
        for (std::size_t at = 0; at < labels_.size(); ++at)
            if (labels_[at] == label) return static_cast<Format>(format_names.size() + at);
        if (labels_.size() >= room) return Format::other;
        labels_.emplace_back(label);
        return static_cast<Format>(format_names.size() + labels_.size() - 1);
    }
    std::string name(Format format) const {
        const auto index = static_cast<std::size_t>(format);
        if (index < format_names.size()) return format_names[index];
        std::lock_guard lock(mutex_);
        return index - format_names.size() < labels_.size() ? labels_[index - format_names.size()] : format_names.back();
    }
    std::vector<std::string> list() const {
        std::vector<std::string> out(format_names.begin(), format_names.end());
        std::lock_guard lock(mutex_);
        out.insert(out.end(), labels_.begin(), labels_.end());
        return out;
    }

private:
    static constexpr std::size_t room = 256 - format_names.size();
    mutable std::mutex mutex_;
    std::vector<std::string> labels_;
};
inline FormatLabels& format_labels() {
    static FormatLabels labels;
    return labels;
}
inline std::string format_name(Format format) { return format_labels().name(format); }
inline std::vector<std::string> format_list() { return format_labels().list(); }

// A format from the decoder's codec name when the catalog has one, else from the member's extension (".tak").
inline Format format_of(std::string_view codec, std::string_view member = {}) {
    if (codec == "FLAC") return Format::flac;
    if (codec == "MP3") return Format::mp3;
    if (codec == "PCM" || codec == "IEEE float PCM") return Format::wav;
    if (!codec.empty()) {
        std::string label(codec.substr(0, 24));
        for (auto& c : label)
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = '?';
        return format_labels().intern(label);
    }
    const auto folder = member.find_last_of("/\\");
    const auto base = member.substr(folder == member.npos ? 0 : folder + 1);
    const auto dot = base.rfind('.');
    if (dot == base.npos || base.size() - dot - 1 == 0 || base.size() - dot - 1 > 8) return Format::other;
    std::string label(base.substr(dot));
    for (std::size_t at = 1; at < label.size(); ++at) {
        auto& c = label[at];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return Format::other;
    }
    if (label == ".flac") return Format::flac;
    if (label == ".mp3") return Format::mp3;
    if (label == ".wav" || label == ".wave") return Format::wav;
    return format_labels().intern(label);
}

// One listed start as a tab-separated line (UTF-8) for the clipboard: time, prior, host, storage,
// format, kind, "album > title" (as the list looked them up), requests, bytes, reference path.
inline std::string row_text(const Detail& detail, std::string_view title, std::string_view album) {
    const auto name = [](const auto& names, auto value) { return std::string(names[static_cast<std::size_t>(value)]); };
    std::string what = album.empty() ? std::string(title) : std::string(album) + " \xe2\x80\xba " + std::string(title);
    return trace_duration(static_cast<double>(detail.us) / 1e6) + '\t' + name(category_names(detail.kind), detail.prior) + '\t' +
           name(host_names, detail.host) + '\t' + name(storage_names, detail.storage) + '\t' +
           format_name(detail.format) + '\t' + name(kind_names, detail.kind) + '\t' + what + '\t' +
           std::to_string(detail.requests) + '\t' + std::to_string(detail.bytes) + '\t' + detail.path;
}

class StartLog {
public:
    explicit StartLog(std::size_t recent = 512, std::size_t cap = 65536) : recent_(recent), cap_(cap) {}

    // One id per path while any start names it; only the path is kept.
    std::uint32_t track(std::string_view path) {
        std::lock_guard lock(mutex_);
        if (const auto found = track_ids_.find(path); found != track_ids_.end()) return found->second;
        std::uint32_t id;
        if (!free_tracks_.empty()) {
            id = free_tracks_.back();
            free_tracks_.pop_back();
            paths_[id] = std::string(path);
        } else {
            id = static_cast<std::uint32_t>(paths_.size());
            paths_.emplace_back(path);
            uses_.push_back(0);
        }
        track_ids_.emplace(paths_[id], id);  // the key views the stored path (a deque keeps it in place)
        return id;
    }

    std::string track_path(std::uint32_t id) const {
        std::lock_guard lock(mutex_);
        return id < paths_.size() ? paths_[id] : std::string{};
    }

    std::size_t tracks_held() const {
        std::lock_guard lock(mutex_);
        return track_ids_.size();
    }

    void record(const Start& start) {
        std::lock_guard lock(mutex_);
        starts_.push_back(start);
        if (start.track < uses_.size()) ++uses_[start.track];
        while (starts_.size() > cap_) {
            release(starts_.front().track);
            starts_.pop_front();
        }
        groups_[group_of(start.host, start.storage, start.format, start.kind)].add({start.us, start.prior, start.outcome});
        if (staged(start))
            groups_[group_of(start.host, start.storage, start.format, Kind::stage)].add_stages(start.stages, start.us);
        ++generation_;
    }

    // Session bins stay exact past the raw log's cap; recent_only bins the raw log's last starts.
    Binned binned(const Slice& slice) const {
        Binned found;
        if (slice.recent_only && slice.kind == Kind::stage) {
            auto starts = slice;
            starts.kind.reset();
            each(starts, [&](const Start& start) { if (staged(start)) found.add_stages(start.stages, start.us); });
            return found;
        }
        if (slice.recent_only) {
            each(slice, [&](const Start& start) { found.add({start.us, start.prior, start.outcome}); });
            return found;
        }
        std::lock_guard lock(mutex_);
        for (const auto& [key, group] : groups_) {
            const auto part = [&](int shift) { return static_cast<std::uint8_t>(key >> shift); };
            if ((slice.host && static_cast<std::uint8_t>(*slice.host) != part(24)) ||
                (slice.storage && static_cast<std::uint8_t>(*slice.storage) != part(16)) ||
                (slice.format && static_cast<std::uint8_t>(*slice.format) != part(8)) ||
                (slice.kind && static_cast<std::uint8_t>(*slice.kind) != part(0)))
                continue;
            found.merge(group);
        }
        return found;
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
                             start.requests, start.bytes, start.track < paths_.size() ? paths_[start.track] : std::string{},
                             start.stages, start.timeline, start.reader});
        });
        return found;
    }

    std::size_t size() const {
        std::lock_guard lock(mutex_);
        return starts_.size();
    }
    std::size_t samples() const { return size(); }
    std::size_t cap() const { return cap_; }

    // Its memory: the records, each track's path once (with its lookup), and the session histograms.
    std::size_t memory_bytes() const {
        std::lock_guard lock(mutex_);
        std::size_t held = starts_.size() * sizeof(Start) + paths_.size() * sizeof(std::string) +
                           uses_.capacity() * sizeof(std::uint32_t) + free_tracks_.capacity() * sizeof(std::uint32_t) +
                           track_ids_.size() * (sizeof(std::pair<const std::string_view, std::uint32_t>) + 2 * sizeof(void*));
        for (const auto& path : paths_) held += path.capacity();
        for (const auto& [group, binned] : groups_) held += binned.memory_bytes();
        return held;
    }

    void clear() {
        std::lock_guard lock(mutex_);
        starts_.clear();
        groups_.clear();
        track_ids_.clear();
        paths_.clear();
        uses_.clear();
        free_tracks_.clear();
        ++generation_;
    }

    // Every kept start with its track's path, in recording order.
    template <class Visit>
    void visit(Visit visit) const {
        std::lock_guard lock(mutex_);
        for (const auto& start : starts_)
            visit(start, start.track < paths_.size() ? std::string_view(paths_[start.track]) : std::string_view{});
    }

    // Counts every change; size() stops changing once the log holds its cap.
    std::uint64_t generation() const {
        std::lock_guard lock(mutex_);
        return generation_;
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
    // Completed file and CUE starts carry stages.
    static bool staged(const Start& start) {
        return start.outcome == Outcome::completed && (start.kind == Kind::file_start || start.kind == Kind::cue_track);
    }

    static std::uint32_t group_of(Host host, Storage storage, Format format, Kind kind) {
        return static_cast<std::uint32_t>(host) << 24 | static_cast<std::uint32_t>(storage) << 16 |
               static_cast<std::uint32_t>(format) << 8 | static_cast<std::uint32_t>(kind);
    }

    std::deque<Start> starts_;
    std::map<std::uint32_t, Binned> groups_;  // session bins per host/storage/format/kind seen
    std::uint64_t generation_ = 0;
    // A start let go: its track's path is freed with the last start that names it.
    void release(std::uint32_t id) {
        if (id >= uses_.size() || uses_[id] == 0 || --uses_[id]) return;
        track_ids_.erase(paths_[id]);
        std::string().swap(paths_[id]);
        free_tracks_.push_back(id);
    }

    std::deque<std::string> paths_;                                 // by track id; empty when free
    std::vector<std::uint32_t> uses_;                               // starts naming each track
    std::vector<std::uint32_t> free_tracks_;                        // ids to reuse
    std::unordered_map<std::string_view, std::uint32_t> track_ids_; // views of paths_
};

inline constexpr const char* export_header =
    "log\tn\tkind\tcategory\thost\tarchive\tformat\toutcome\tvalue\tunit\tbytes\trequests\tstages\treference\tpolicy\tband\tmark\twhy\tsize\texplained\tused\n";

// The whole log as tab-separated rows with raw values (UTF-8), one per start, in recording order.
// The timelines kept for a log's starts and seeks, as text: each under a line "<log> <n><TAB><kind><TAB><value>"
// that names its row of the statistics file (export_rows counts rows the same way), and a blank line after.
// `find(id)` gives a timeline's text (start_timeline.hpp, Trace::text), or nothing when it is no longer kept.
template <class Find> std::string export_timelines(const StartLog& log, std::string_view name, Find&& find) {
    std::string text;
    std::size_t n = 0;
    log.visit([&](const Start& start, std::string_view) {
        ++n;
        if (!start.timeline) return;
        const auto found = find(start.timeline);
        if (!found) return;
        text += std::string(name) + ' ' + std::to_string(n) + '\t' + kind_names[static_cast<std::size_t>(start.kind)] +
                '\t' + std::to_string(start.us) + '\n' + *found + '\n';
    });
    return text;
}

inline std::string export_rows(const StartLog& log, std::string_view name) {
    static constexpr std::array<const char*, 3> outcomes{"completed", "cancelled", "failed"};
    const auto named = [](const auto& names, auto value) { return std::string(names[static_cast<std::size_t>(value)]); };
    std::string text = export_header;
    std::size_t n = 0;
    log.visit([&](const Start& start, std::string_view path) {
        std::string stages;
        if (start.outcome == Outcome::completed && (start.kind == Kind::file_start || start.kind == Kind::cue_track))
            for (std::size_t at = 0; at < start.stages.size(); ++at)
                stages += (at ? "," : "") + std::to_string(start.stages[at]);
        // A start that reached audio is judged; the raw time stays in its own column.
        const bool judged = start.outcome == Outcome::completed && (start.kind == Kind::file_start || start.kind == Kind::cue_track);
        // Starts and seeks are judged, with what they took (start_policy.hpp); other rows carry no mark.
        const bool weighed = start.kind == Kind::file_start || start.kind == Kind::cue_track || start.kind == Kind::seek;
        const auto verdict = weighed ? policy::judge({start.us, start.outcome == Outcome::completed, start.outcome == Outcome::failed,
                                                      start.kind == Kind::seek, start.prior == Prior::nothing, start.requests,
                                                      start.bytes, start.unit(),
                                                      start.used_known() ? std::optional(start.used()) : std::nullopt})
                                     : policy::Verdict{};
        std::string reference(path);
        std::replace_if(reference.begin(), reference.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
        text += std::string(name) + '\t' + std::to_string(++n) + '\t' + named(kind_names, start.kind) + '\t' +
                named(category_names(start.kind), start.prior) + '\t' + named(host_names, start.host) + '\t' +
                named(storage_names, start.storage) + '\t' + format_name(start.format) + '\t' +
                named(outcomes, start.outcome) + '\t' + std::to_string(start.us) + '\t' +
                (measures_bytes(start.kind) ? "B" : measures_rate(start.kind) ? "B/s" : "us") + '\t' +
                std::to_string(start.bytes) + '\t' + std::to_string(start.requests) + '\t' + stages + '\t' +
                reference + '\t' + (judged ? policy::version : "") + '\t' +
                (judged ? policy::band_labels[policy::band(start.us)] : "") + '\t' +
                policy::level_names[static_cast<std::size_t>(verdict.level)] + '\t' + verdict.why + '\t' +
                (start.unit_blocks ? std::to_string(start.unit()) : std::string()) + '\t' +
                (start.explained ? std::to_string(time_of_code(start.explained)) : std::string()) + '\t' +
                (start.used_known() ? std::to_string(start.used()) : std::string()) + '\n';
    });
    return text;
}
}  // namespace doujin::stats
