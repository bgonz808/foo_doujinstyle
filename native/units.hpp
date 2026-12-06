#pragma once
// Byte counts written with their unit, computed at compile time in std::size_t; one that does not fit fails to compile.

#include <cstddef>
#include <limits>

namespace doujin {

consteval std::size_t kib(std::size_t count) {
    if (count > std::numeric_limits<std::size_t>::max() / 1024) throw "kib() overflows std::size_t";
    return count * 1024;
}

consteval std::size_t mib(std::size_t count) {
    if (count > std::numeric_limits<std::size_t>::max() / (std::size_t{1024} * 1024)) throw "mib() overflows std::size_t";
    return count * 1024 * 1024;
}

}  // namespace doujin
