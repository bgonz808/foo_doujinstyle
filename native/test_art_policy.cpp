// Now Playing art: a picture under the floor gives way to a less specific one twice its size.
#include "art_policy.hpp"
#include <cassert>
#include <chrono>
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

    // A lookup that found no picture is remembered, so the same question does not read the archive again (#199):
    // a plain "none" for five minutes, a failed attempt for thirty seconds.
    using doujin::art_policy::Misses;
    using namespace std::chrono_literals;
    const Misses::Clock::time_point t0{};
    Misses misses;
    assert(!misses.known("front", t0));
    misses.remember("front", false, t0);
    misses.remember("back", true, t0);
    assert(misses.known("front", t0 + 1s) && misses.known("back", t0 + 1s));
    assert(misses.known("front", t0 + 31s) && !misses.known("back", t0 + 31s));
    assert(!misses.known("front", t0 + 5min + 1s));
    assert(misses.answered() == 3);
    assert(!misses.known("", t0));  // no key, nothing remembered
}
