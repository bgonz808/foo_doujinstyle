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
}
