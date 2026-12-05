// Now Playing's pecking order (USER DECISIONS 2026-12-05): specificity first - art embedded in the
// track, then the track's own folder in the archive, then folders above it, then the release page
// (less specific: a release can be a whole discography) - with a 500 px floor: a more specific
// picture under 500 px on its long side gives way to a less specific one at least twice its size.
// Within one level the largest picture wins; the site icon is never album art.
#include "art_policy.hpp"
#include <cassert>
#include <string>

namespace {
std::string jpeg(unsigned width, unsigned height) {
    std::string bytes = "\xff\xd8\xff\xe0";
    bytes += std::string("\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 16);
    bytes += std::string("\xff\xc0\x00\x11\x08", 5);
    bytes += static_cast<char>(height >> 8);
    bytes += static_cast<char>(height & 0xff);
    bytes += static_cast<char>(width >> 8);
    bytes += static_cast<char>(width & 0xff);
    bytes += std::string("\x03\x01\x22\x00\x02\x11\x01\x03\x11\x01", 10);
    return bytes;
}
std::string png(unsigned width, unsigned height) {
    std::string bytes = "\x89PNG\r\n\x1a\n";
    bytes += std::string("\x00\x00\x00\x0dIHDR", 8);
    for (const auto value : {width, height})
        for (int shift = 24; shift >= 0; shift -= 8) bytes += static_cast<char>((value >> shift) & 0xff);
    return bytes + std::string("\x08\x06\x00\x00\x00", 5);
}
}  // namespace

int main() {
    using doujin::art_policy::long_side;
    using doujin::art_policy::replaces;
    assert(long_side(jpeg(300, 500)) == 500u);
    assert(long_side(jpeg(1500, 1499)) == 1500u);
    assert(long_side(png(640, 480)) == 640u);
    assert(!long_side("not a picture"));
    assert(!long_side(std::string("\xff\xd8\xff", 3)));  // cut short before its size

    static_assert(doujin::art_policy::floor_px == 500);
    assert(replaces(300, 600));        // small and specific gives way to twice its size
    assert(!replaces(300, 599));       // ... not to less
    assert(!replaces(500, 2000));      // at the floor, the specific picture stays
    assert(!replaces(std::nullopt, 2000));  // a picture we cannot measure stays
    assert(!replaces(300, std::nullopt));   // nor is it replaced by one we cannot measure
}
