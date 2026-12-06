#pragma once
// Counts written with their binary prefix, like std::chrono::days{30}: kibi = 1024, mebi = 1024 * 1024 (IEC; SI kilo
// and mega are 1000-based). Built at compile time (a count that does not fit std::size_t fails to compile) and usable
// wherever a std::size_t is.

#include <cstddef>
#include <limits>

namespace units {

struct kibi {
    consteval kibi(std::size_t count) : value(count * 1024) {
        if (count > std::numeric_limits<std::size_t>::max() / 1024) throw "units::kibi overflows std::size_t";
    }
    constexpr operator std::size_t() const { return value; }
    std::size_t value;
};

struct mebi {
    consteval mebi(std::size_t count) : value(count * 1024 * 1024) {
        if (count > std::numeric_limits<std::size_t>::max() / (std::size_t{1024} * 1024))
            throw "units::mebi overflows std::size_t";
    }
    constexpr operator std::size_t() const { return value; }
    std::size_t value;
};

}  // namespace units
