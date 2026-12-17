#pragma once

// Streamed sequential reads: one long request per sequential reader instead of a chain of windows
// (hosts that close every connection make each window pay connect, TLS and slow start).
#include "fetch_gate.hpp"
#include <cstddef>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>
#include "units.hpp"

namespace doujin::stream {

struct Settings {
    bool enabled = true;
    std::uint64_t start_after = units::mebi{4};  // bytes read in order before a stream starts
    std::uint64_t max_lead = units::mebi{8};     // how far the stream may run ahead of the reader
    double idle_seconds = 60;                     // a reader quiet this long ends its stream
    std::size_t max_streams = 3;                  // per archive
    std::uint64_t keep_behind = units::mebi{1};      // kept for small backward reads
    bool bulk_at_once = true;                     // conversions read in order from the start
    double grace_seconds = 3;                     // a stream whose readers left waits for the next one
    double start_lead_seconds = 10;               // lead right after a start or seek
    double steady_lead_seconds = 30;              // lead once listening
};

// `known_demand`: bytes the reader is known to need in order from here (0 when unknown).
inline bool should_start(const Settings& settings, ReadClass klass, std::uint64_t sequential_bytes,
                         std::uint64_t known_demand = 0) {
    if (!settings.enabled) return false;
    if (known_demand >= settings.start_after) return true;
    if (klass == ReadClass::bulk && settings.bulk_at_once) return true;
    return (klass == ReadClass::streaming || klass == ReadClass::bulk) && sequential_bytes >= settings.start_after;
}

// Whether a read of a compressed member reports to the streams: playback under way and conversions always; a start or
// seek read when the read in hand already needs a stream's worth in order (`demand`), outside the bounded startup
// attempt. Artwork, tag and background readers never.
inline bool reports(const Settings& settings, ReadClass klass, bool playback, bool bounded, std::uint64_t demand) {
    if (playback || klass == ReadClass::bulk) return true;
    return settings.enabled && !bounded && klass == ReadClass::interactive && demand >= settings.start_after;
}

// The first other stream's origin inside (start, end), or end.
inline std::uint64_t end_before(std::uint64_t start, std::uint64_t end, const std::vector<std::uint64_t>& origins) {
    for (const auto origin : origins)
        if (start < origin && origin < end) end = origin;
    return end;
}

// A stream not yet at `at` ends there when another reader reads at `at`.
inline std::optional<std::uint64_t> cut_before(std::uint64_t received, std::uint64_t end, std::uint64_t at) {
    if (received <= at && at < end) return at;
    return std::nullopt;
}

// A stream keeps [front, received) and will reach a window past it soon.
inline bool joins(std::uint64_t at, std::uint64_t front, std::uint64_t received, std::uint64_t window) {
    return front <= at && at < received + window;
}

inline std::optional<std::uint64_t> slowest(const std::vector<std::uint64_t>& positions) {
    if (positions.empty()) return std::nullopt;
    return *std::min_element(positions.begin(), positions.end());
}

inline std::optional<std::uint64_t> fastest(const std::vector<std::uint64_t>& positions) {
    if (positions.empty()) return std::nullopt;
    return *std::max_element(positions.begin(), positions.end());
}

// Kept bytes from `front` to `received` exceed the lead plus what is kept behind.
inline bool over_budget(const Settings& settings, std::uint64_t front, std::uint64_t received) {
    return received > front && received - front > settings.max_lead + settings.keep_behind;
}

// The read-ahead a stream holds: seconds of its reader's own consumption, growing a second per second
// of listening from start_lead_seconds to steady_lead_seconds; between `floor` and max_lead. A reader
// of the whole member (a conversion) never skips: max_lead at once.
inline std::uint64_t lead_bytes(const Settings& settings, double rate, double listened_seconds, std::uint64_t floor,
                                bool whole = false) {
    const auto cap = std::max(floor, settings.max_lead);
    if (whole) return cap;
    if (rate <= 0) return floor;
    const auto seconds = std::min(settings.steady_lead_seconds,
                                  settings.start_lead_seconds + std::max(0.0, listened_seconds));
    return std::clamp(static_cast<std::uint64_t>(rate * seconds), floor, cap);
}

inline bool grace_over(const Settings& settings, double orphaned_seconds) {
    return orphaned_seconds > settings.grace_seconds;
}

inline bool should_pause(const Settings& settings, std::uint64_t received_end, std::uint64_t consumed_end) {
    return received_end > consumed_end && received_end - consumed_end > settings.max_lead;
}

// `yielding`: open streams waiting for a next reader, which give up their slot when one is needed.
inline bool room_for(const Settings& settings, std::size_t open, std::size_t yielding = 0) {
    return open - std::min(open, yielding) < settings.max_streams;
}

// The archive cache: room for each reader's windows, at least `base`, at most `ceiling`; nothing past its run starts
// for a session thinned for being idle while no reader has it open.
inline std::uint64_t cache_budget(std::size_t readers, std::uint64_t base, std::uint64_t per_reader,
                                  std::uint64_t ceiling, bool thinned = false) {
    if (thinned && readers == 0) return 0;
    return std::clamp<std::uint64_t>(readers * per_reader, base, std::max(base, ceiling));
}

inline bool releasable(const Settings& settings, std::uint64_t chunk_end, std::uint64_t reader_at) {
    return chunk_end + settings.keep_behind <= reader_at;
}

// Inclusive byte range whose readers wait for the stream instead of requesting; empty once done.
inline std::pair<std::uint64_t, std::uint64_t> wait_zone(std::uint64_t received, std::uint64_t end,
                                                         std::uint64_t window) {
    if (received >= end) return {1, 0};
    return {received, (end - received < window ? end : received + window) - 1};
}

}  // namespace doujin::stream
