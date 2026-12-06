#pragma once
// Byte counts written with their unit, like std::chrono::days{30}: built at compile time (a count that does not
// fit std::size_t fails to compile) and usable wherever a std::size_t is.

#include <cstddef>
#include <limits>

namespace units {

struct KiB {
    consteval KiB(std::size_t count) : bytes(count * 1024) {
        if (count > std::numeric_limits<std::size_t>::max() / 1024) throw "units::KiB overflows std::size_t";
    }
    constexpr operator std::size_t() const { return bytes; }
    std::size_t bytes;
};

struct MiB {
    consteval MiB(std::size_t count) : bytes(count * 1024 * 1024) {
        if (count > std::numeric_limits<std::size_t>::max() / (std::size_t{1024} * 1024))
            throw "units::MiB overflows std::size_t";
    }
    constexpr operator std::size_t() const { return bytes; }
    std::size_t bytes;
};

}  // namespace units
