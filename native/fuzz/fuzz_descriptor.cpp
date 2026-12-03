// libFuzzer: .djt track-reference parsing (strict fields, locators, member data, CUE frames).
#include "descriptor.hpp"
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    try {
        const auto descriptor = doujin::parse_descriptor(text);
        if (descriptor.track_frames && descriptor.track_frames->end &&
            *descriptor.track_frames->end <= descriptor.track_frames->start)
            __builtin_trap();
        if (descriptor.member_data && descriptor.member_data->packed_size != descriptor.member_data->size)
            __builtin_trap();
    } catch (const std::exception&) {
    }
    return 0;
}
