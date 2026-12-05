#pragma once

// Streamed sequential reads: one long request per sequential reader instead of a chain of windows
// (hosts that close every connection make each window pay connect, TLS and slow start).
#include "fetch_gate.hpp"
#include <cstdint>

namespace doujin::stream {

struct Settings {
    bool enabled = true;
    std::uint64_t start_after = 4 * 1024 * 1024;  // bytes read in order before a stream starts
    std::uint64_t max_lead = 32 * 1024 * 1024;    // how far the stream may run ahead of the reader
    double idle_seconds = 10;                     // a reader quiet this long ends its stream
};

inline bool should_start(const Settings& settings, ReadClass klass, std::uint64_t sequential_bytes) {
    return settings.enabled && (klass == ReadClass::streaming || klass == ReadClass::bulk) &&
           sequential_bytes >= settings.start_after;
}

inline bool should_pause(const Settings& settings, std::uint64_t received_end, std::uint64_t consumed_end) {
    return received_end > consumed_end && received_end - consumed_end > settings.max_lead;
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
