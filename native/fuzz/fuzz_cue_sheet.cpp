// libFuzzer: CUE text decoding (UTF-8/CP932), parsing and FILE resolution.
#include "cue_sheet.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view raw(reinterpret_cast<const char*>(data), size);
    static const std::vector<std::string> members{"Album/Disc-1.flac", "Album/disc-2.FLAC", "Album/Sub/x.wav", "y.ape"};
    if (const auto decoded = doujin::cue::decode(raw)) {
        if (const auto sheet = doujin::cue::parse(decoded->text)) {
            if (sheet->files.empty()) __builtin_trap();
            for (const auto& file : sheet->files) {
                std::uint64_t previous = 0;
                for (std::size_t i = 0; i < file.tracks.size(); ++i) {
                    if (i && file.tracks[i].start <= previous) __builtin_trap();
                    previous = file.tracks[i].start;
                }
                (void)doujin::cue::resolve("Album/disc.cue", file.name, members);
            }
        }
    }
    (void)doujin::cue::parse(raw);
    return 0;
}
