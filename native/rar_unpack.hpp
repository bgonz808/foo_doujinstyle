#pragma once
// Bounded in-memory decoding of one RAR member (first-party interface to the vendored,
// unmodified UnRAR 7.3.2 decompression subset). Only non-solid, unencrypted members are
// accepted; the caller supplies the complete packed bytes and the exact unpacked size.
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include "units.hpp"

namespace doujin::rar {

// Largest member this decoder will materialize (CUE sheets, logs, covers, small sidecars).
inline constexpr std::uint64_t unpack_limit = doujin::mib(4);

// UnRAR algorithm for a member: RAR4 unpack version (15, 20, 26, 29, 36) or RAR5 algorithm
// version (0 = RAR 5.0, 1 = RAR 7.0). 0 when unsupported.
inline unsigned unpack_method(bool rar5, unsigned unpack_version) {
    if (rar5) return unpack_version == 0 ? 50u : unpack_version == 1 ? 70u : 0u;
    switch (unpack_version) {
    case 15: case 20: case 26: case 29: return unpack_version;
    case 36: return 29;  // RAR 3.6 alternative hash; same RAR 3.x algorithm
    default: return 0;
    }
}

// Decodes `packed` with the given UnRAR method into exactly `size` bytes. Returns nullopt for
// corrupt or truncated data, unsupported methods, sizes above unpack_limit, or allocation
// failure; never writes past `size`.
std::optional<std::string> unpack(std::string_view packed, unsigned method, std::uint64_t size);

}  // namespace doujin::rar
