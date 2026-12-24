// A file's key is kept by its address while the player runs.
#include "member_keys.hpp"
#include <cassert>
#include <string>

int main() {
    namespace keys = doujin::member_keys;
    assert(keys::of("https://example.invalid/a").empty());
    keys::keep("https://example.invalid/a", "first");
    keys::keep("https://example.invalid/b", "second");
    assert(keys::of("https://example.invalid/a") == "first" && keys::of("https://example.invalid/b") == "second");
    keys::keep("https://example.invalid/a", "newer");  // a track file read again says what holds now
    assert(keys::of("https://example.invalid/a") == "newer");
    keys::keep("", "nothing");
    keys::keep("https://example.invalid/c", "");
    assert(keys::of("").empty() && keys::of("https://example.invalid/c").empty());
    // It does not grow without end: past the limit what was kept is dropped, and what is asked for next is kept.
    for (std::size_t i = 0; i < keys::limit + 5; ++i) keys::keep("https://example.invalid/many/" + std::to_string(i), "k");
    assert(keys::of("https://example.invalid/many/" + std::to_string(keys::limit + 4)) == "k");
    assert(keys::of("https://example.invalid/a").empty());
}
