// Healing: which archive range failures are worth a bounded retry during playback.
#include "range_retry.hpp"
#include <cassert>
#include <chrono>

int main() {
    using namespace doujin::range_retry;
    // Transient server conditions retry; a changed, forbidden or missing archive does not
    // (that needs a link refresh or reindex, never a blind retry).
    for (const unsigned status : {408u, 425u, 429u, 500u, 502u, 503u, 504u}) assert(retryable_status(status));
    for (const unsigned status : {200u, 206u, 301u, 400u, 401u, 403u, 404u, 410u, 412u, 416u}) assert(!retryable_status(status));
    // WinHTTP: timeouts, refused/reset connections and malformed responses are transient;
    // TLS failures, bad URLs and cancellation (12017, usually our own abort) are not.
    for (const unsigned long code : {12002ul, 12029ul, 12030ul, 12152ul}) assert(retryable_winhttp(code));
    for (const unsigned long code : {12017ul, 12175ul, 12005ul, 12006ul, 12007ul, 12038ul, 12045ul, 0ul}) assert(!retryable_winhttp(code));
    // Bounded: three attempts in total, exponential backoff capped at two seconds.
    assert(max_attempts == 3);
    assert(delay(1) == std::chrono::milliseconds(250));
    assert(delay(2) == std::chrono::milliseconds(500));
    assert(delay(5) == std::chrono::milliseconds(2000) && delay(30) == std::chrono::milliseconds(2000));

    // Timeouts (#193). A request with no retry after it keeps the full limits. Where retries follow, early attempts
    // give up sooner on a connection that does not open or a response that does not begin, and the last attempt
    // has the full limits again, so nothing that succeeded before fails now.
    assert(timeouts(1, 1) == full_timeouts);
    assert(timeouts(max_attempts, max_attempts) == full_timeouts);
    const auto first = timeouts(1, max_attempts), second = timeouts(2, max_attempts);
    // Opening a connection is given 2 s on the first attempt: Windows takes up to about 1.6 s to fall back from an
    // IPv6 address that does not connect, and a shorter limit abandons the attempt just before it would succeed.
    assert(first.connect_ms == 2000 && second.connect_ms == 4000);
    assert(first.first_byte_ms == 2000 && second.first_byte_ms == 4000);
    assert(second.first_byte_ms <= full_timeouts.first_byte_ms);
    // Only the wait for a connection and for the response to begin shortens: once bytes arrive, the limit on a
    // pause between them is the full one on every attempt.
    assert(first.receive_ms == full_timeouts.receive_ms && second.receive_ms == full_timeouts.receive_ms);
    assert(first.resolve_ms == full_timeouts.resolve_ms && first.send_ms == full_timeouts.send_ms);
    // An attempt number past the end, or zero, is never shorter than the full limits.
    assert(timeouts(max_attempts + 1, max_attempts) == full_timeouts && timeouts(0, 0) == full_timeouts);
}
