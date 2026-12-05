// Safety contract of the bounded RAR member decoder (vendored UnRAR subset + first-party bridge).
// Real-archive decoding is verified against CRC32 by the archive head probe; see #25 evidence.
#include "rar_unpack.hpp"
#include <cassert>
#include <string>

int main() {
    using doujin::rar::unpack;
    using doujin::rar::unpack_method;
    // Algorithm selection is explicit; unknown versions are unsupported, never guessed.
    assert(unpack_method(false, 29) == 29 && unpack_method(false, 36) == 29);
    assert(unpack_method(false, 20) == 20 && unpack_method(false, 26) == 26 && unpack_method(false, 15) == 15);
    assert(unpack_method(true, 0) == 50 && unpack_method(true, 1) == 70);
    assert(unpack_method(false, 30) == 0 && unpack_method(true, 2) == 0);
    // Corrupt or truncated input fails cleanly for every algorithm family; the process survives.
    for (const unsigned method : {15u, 20u, 29u, 50u, 70u}) {
        for (const auto& junk : {std::string(), std::string(1, '\0'), std::string(512, '\x5a'), std::string(4096, '\xff')})
            assert(!unpack(junk, method, 4096));
    }
    // Unsupported methods and sizes above the materialization limit are refused before decoding.
    assert(!unpack(std::string(64, '\0'), 0, 16));
    assert(!unpack(std::string(64, '\0'), 29, doujin::rar::unpack_limit + 1));
    // Zero-length members decode to nothing.
    const auto empty = unpack({}, 29, 0);
    assert(empty && empty->empty());
}
