#pragma once
// Healing policy for archive range reads during playback: bounded retries of transient
// failures only. A validator mismatch, 403/404/410 or a TLS failure is never retried here
// (those need a link refresh or reindex); the caller keeps every other error fatal.
#include <algorithm>
#include <chrono>

namespace doujin::range_retry {

inline constexpr unsigned max_attempts = 3;

inline bool retryable_status(unsigned status) {
    switch (status) {
    case 408: case 425: case 429: case 500: case 502: case 503: case 504: return true;
    default: return false;
    }
}

// WinHTTP error codes (winhttp.h): 12002 TIMEOUT, 12029 CANNOT_CONNECT, 12030 CONNECTION_ERROR
// (reset), 12152 INVALID_SERVER_RESPONSE. Not retried: 12017 OPERATION_CANCELLED (our own
// abort/teardown), 12175 SECURE_FAILURE, 12005 INVALID_URL, 12006 UNRECOGNIZED_SCHEME,
// 12007 NAME_NOT_RESOLVED, 12038/12045 certificate errors.
inline bool retryable_winhttp(unsigned long code) {
    switch (code) {
    case 12002: case 12029: case 12030: case 12152: return true;
    default: return false;
    }
}

// Delay before retry number `attempt` (1-based): 250 ms doubling, capped at 2 s.
inline std::chrono::milliseconds delay(unsigned attempt) {
    const auto shift = std::min(attempt == 0 ? 0u : attempt - 1, 3u);
    return std::min(std::chrono::milliseconds(250 << shift), std::chrono::milliseconds(2000));
}

// WinHTTP limits in milliseconds; first_byte is the receive limit until the response headers arrive.
struct Timeouts {
    int resolve_ms, connect_ms, send_ms, first_byte_ms, receive_ms;
    bool operator==(const Timeouts&) const = default;
};
inline constexpr Timeouts full_timeouts{6000, 7000, 7000, 7000, 7000};

// Limits for attempt `attempt` (1-based) of `attempts`: shorter while a retry follows, full on the last.
inline constexpr Timeouts timeouts(unsigned attempt, unsigned attempts) {
    if (attempt == 0 || attempt >= attempts) return full_timeouts;
    auto limits = full_timeouts;
    const auto shift = std::min(attempt - 1, 4u);
    // Not under 2 s: Windows needs up to about 1.6 s to fall back from an IPv6 address that does not connect.
    limits.connect_ms = std::min(2000 << shift, full_timeouts.connect_ms);
    limits.first_byte_ms = std::min(2000 << shift, full_timeouts.first_byte_ms);
    return limits;
}

}  // namespace doujin::range_retry
