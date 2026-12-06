#include "units.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

// Counts written with their binary prefix (kibi = 1024, mebi = 1024 * 1024), like std::chrono::days{30};
// built at compile time and used as std::size_t.
static_assert(std::size_t{units::kibi{64}} == 65536 && std::size_t{units::mebi{2}} == 2097152);
static_assert(units::mebi{1} == units::kibi{1024});
static_assert(units::kibi{96} + 1 == 98305);

int main() {
    const std::vector<unsigned char> buffer(units::kibi{4});
    const std::uint64_t entry_size = 10;
    return buffer.size() == 4096 && std::min<std::uint64_t>(entry_size, units::kibi{64}) == 10 ? 0 : 1;
}
