// libFuzzer: bounded in-memory RAR member decoding (vendored UnRAR subset + first-party bridge).
// Input: [method selector][3-byte unpacked size][packed bytes]. Output must be exactly `size`
// bytes or nothing; never more.
#include "rar_unpack.hpp"
#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size < 4) return 0;
    static constexpr unsigned methods[] = {15, 20, 26, 29, 50, 70};
    const unsigned method = methods[data[0] % 6];
    const std::uint64_t unpacked = (std::uint64_t{data[1]} << 16 | std::uint64_t{data[2]} << 8 | data[3]) % (256 * 1024);
    const std::string_view packed(reinterpret_cast<const char*>(data + 4), size - 4);
    const auto out = doujin::rar::unpack(packed, method, unpacked);
    if (out && out->size() != unpacked) __builtin_trap();
    return 0;
}
