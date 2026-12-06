#include "units.hpp"
#include <cstddef>
#include <type_traits>

// Byte counts written with their unit are computed at compile time in std::size_t.
static_assert(doujin::kib(64) == 65536 && doujin::mib(2) == 2097152 && doujin::mib(1) == doujin::kib(1024));
static_assert(std::is_same_v<decltype(doujin::kib(1)), std::size_t>);
static_assert(std::is_same_v<decltype(doujin::mib(1)), std::size_t>);

int main() {}
