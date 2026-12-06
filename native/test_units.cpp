#include "units.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

// Byte counts written with their unit, like std::chrono::days{30}; built at compile time, used as std::size_t.
static_assert(std::size_t{units::KiB{64}} == 65536 && std::size_t{units::MiB{2}} == 2097152);
static_assert(units::MiB{1} == units::KiB{1024});
static_assert(units::KiB{96} + 1 == 98305);

int main() {
    const std::vector<unsigned char> buffer(units::KiB{4});
    const std::uint64_t entry_size = 10;
    return buffer.size() == 4096 && std::min<std::uint64_t>(entry_size, units::KiB{64}) == 10 ? 0 : 1;
}
