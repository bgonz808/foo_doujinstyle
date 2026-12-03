// libFuzzer: RAR4/RAR5 header walk over arbitrary archive bytes (bounded, CRC-validated).
#include "rar_catalog.hpp"
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view bytes(reinterpret_cast<const char*>(data), size);
    const auto read = [&](std::uint64_t at, std::size_t n) {
        if (at >= bytes.size()) return std::string();
        return std::string(bytes.substr(static_cast<std::size_t>(at), n));
    };
    try {
        const auto catalog = doujin::rar::walk(read, bytes.size(), 256);
        if (catalog) {
            for (const auto& m : catalog->members) {
                if (!m.directory && m.data_offset > bytes.size()) __builtin_trap();
            }
        }
    } catch (const std::runtime_error&) {
    }
    return 0;
}
