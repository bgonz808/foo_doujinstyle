// Safety contract of the bounded RAR member decoder (vendored UnRAR subset + first-party bridge).
// Real-archive decoding is verified against CRC32 by the archive head probe; see #25 evidence.
#include "rar_unpack.hpp"
#include <algorithm>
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
    // A piece at a time: junk fails cleanly however it is fed, and what was decoded before the failure is not
    // taken for the member.
    using doujin::rar::Unpacked;
    for (const unsigned method : {15u, 20u, 29u, 50u, 70u}) {
        for (const std::size_t piece : {std::size_t{1}, std::size_t{7}, std::size_t{4096}}) {
            const std::string junk(4096, '\x5a');
            std::size_t given = 0;
            const auto outcome = doujin::rar::unpack_stream(method, 64 * 1024, 1 << 20,
                [&](char* to, std::size_t room) {
                    const auto count = std::min({room, piece, junk.size() - given});
                    junk.copy(to, count, given);
                    given += count;
                    return count;
                },
                [](std::string_view) { return true; });
            assert(outcome == Unpacked::failed);
        }
    }
    // Refused before anything is asked for: no method, or a look-back larger than the limit.
    bool asked = false;
    const auto never = [&](char*, std::size_t) { asked = true; return std::size_t{0}; };
    const auto any = [](std::string_view) { return true; };
    assert(doujin::rar::unpack_stream(0, 64 * 1024, 16, never, any) == Unpacked::failed && !asked);
    assert(doujin::rar::unpack_stream(29, doujin::rar::dictionary_limit + 1, 16, never, any) == Unpacked::failed && !asked);
    // A member of no bytes is complete without a sink call.
    bool told = false;
    assert(doujin::rar::unpack_stream(29, 64 * 1024, 0, never, [&](std::string_view) { told = true; return true; }) ==
           Unpacked::complete && !told);
    // Zero-length members decode to nothing.
    const auto empty = unpack({}, 29, 0);
    assert(empty && empty->empty());
}
