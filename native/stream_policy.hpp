#pragma once

// Streamed sequential reads: one long request per sequential reader instead of a chain of windows
// (hosts that close every connection make each window pay connect, TLS and slow start).
#include "fetch_gate.hpp"
#include <cstddef>
#include <cstdint>
#include <utility>

namespace doujin::stream {

struct Settings {
    bool enabled = true;
    std::uint64_t start_after = 4 * 1024 * 1024;  // bytes read in order before a stream starts
    std::uint64_t max_lead = 8 * 1024 * 1024;     // how far the stream may run ahead of the reader
    double idle_seconds = 60;                     // a reader quiet this long ends its stream
    std::size_t max_streams = 3;                  // per archive
    std::uint64_t keep_behind = 1024 * 1024;      // kept for small backward reads
};

inline bool should_start(const Settings& settings, ReadClass klass, std::uint64_t sequential_bytes) {
    return settings.enabled && (klass == ReadClass::streaming || klass == ReadClass::bulk) &&
           sequential_bytes >= settings.start_after;
}

inline bool should_pause(const Settings& settings, std::uint64_t received_end, std::uint64_t consumed_end) {
    return received_end > consumed_end && received_end - consumed_end > settings.max_lead;
}

inline bool room_for(const Settings& settings, std::size_t open) { return open < settings.max_streams; }

inline bool releasable(const Settings& settings, std::uint64_t chunk_end, std::uint64_t reader_at) {
    return chunk_end + settings.keep_behind <= reader_at;
}

// Inclusive byte range whose readers wait for the stream instead of requesting; empty once done.
inline std::pair<std::uint64_t, std::uint64_t> wait_zone(std::uint64_t received, std::uint64_t end,
                                                         std::uint64_t window) {
    if (received >= end) return {1, 0};
    return {received, (end - received < window ? end : received + window) - 1};
}

enum class Stop { none, jumped, idle };

// `at` is where the reader reads next; the stream covers [start, received) so far.
inline Stop stop_reason(const Settings& settings, std::uint64_t at, std::uint64_t start, std::uint64_t received,
                        double idle_seconds) {
    if (at < start || at > received + settings.max_lead) return Stop::jumped;
    if (idle_seconds > settings.idle_seconds) return Stop::idle;
    return Stop::none;
}
}  // namespace doujin::stream
