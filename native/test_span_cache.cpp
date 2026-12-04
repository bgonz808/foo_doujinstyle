// Fetched byte spans of one archive session (shared by every reader of it). Owner question:
// when Stop aborts a request, does the cursor keep what it has? At 428 an interrupted window
// (Stop, or a dropped connection before its retry) discarded every byte already received.
// Contract: received bytes are kept as a span; a later read is served from it and a resumed
// fetch asks only for the remainder; the cache stays bounded in spans and bytes, LRU first out.
#include "span_cache.hpp"
#include <cassert>
#include <cstdint>
#include <vector>

namespace {
std::vector<unsigned char> bytes_at(std::uint64_t first, std::size_t count) {
    std::vector<unsigned char> out(count);
    for (std::size_t i = 0; i < count; ++i) out[i] = static_cast<unsigned char>((first + i) & 0xff);
    return out;
}
}  // namespace

int main() {
    using doujin::SpanCache;
    SpanCache cache(3, 3000);
    std::vector<unsigned char> out(4096);

    // Miss, then a hit served from a stored span (clipped to the span's end).
    assert(cache.copy(100, out.data(), 10) == 0);
    cache.insert(100, bytes_at(100, 1000));
    assert(cache.copy(150, out.data(), 2000) == 950);
    assert(out[0] == static_cast<unsigned char>(150 & 0xff));

    // An interrupted window [2000, 3000): 400 bytes arrived before Stop. They are kept, serve
    // a later read, and a resumed fetch for byte 2400 starts there, not at 2000.
    cache.insert(2000, bytes_at(2000, 400));
    assert(cache.copy(2100, out.data(), 1000) == 300);
    assert(cache.copy(2400, out.data(), 10) == 0);
    const auto resumed = cache.trim(2400, 2000, 2999);
    assert(resumed.first == 2400 && resumed.second == 2999);
    // A fetch never overlaps a cached span after it.
    const auto clipped = cache.trim(50, 0, 1999);
    assert(clipped.first == 0 && clipped.second == 99);

    // Bounded: count and bytes; least recently used leaves first.
    assert(cache.size() == 2 && cache.bytes() == 1400);
    (void)cache.copy(100, out.data(), 1);  // touch [100, 1100)
    cache.insert(5000, bytes_at(5000, 1500));
    assert(cache.size() == 3 && cache.bytes() == 2900);
    cache.insert(9000, bytes_at(9000, 1000));  // over both limits: [2000, 2400) then [100, 1100) go
    assert(cache.copy(2000, out.data(), 1) == 0);
    assert(cache.copy(100, out.data(), 1) == 0);
    assert(cache.copy(5000, out.data(), 1) == 1 && cache.copy(9000, out.data(), 1) == 1);
    assert(cache.size() == 2 && cache.bytes() == 2500);

    // Empty inserts are ignored.
    cache.insert(20000, {});
    assert(cache.size() == 2);
}
