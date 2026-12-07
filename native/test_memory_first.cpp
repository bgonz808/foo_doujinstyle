// Inflated bytes kept in memory up to a cap; a spill store only past it.
#include "memory_first.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
int opened = 0;

struct VectorSpill {
    VectorSpill() { ++opened; }
    void write(std::uint64_t at, const unsigned char* data, std::size_t size) {
        if (bytes.size() < at + size) bytes.resize(at + size);
        std::memcpy(bytes.data() + at, data, size);
    }
    void read(std::uint64_t at, unsigned char* data, std::size_t size) const {
        assert(at + size <= bytes.size());
        std::memcpy(data, bytes.data() + at, size);
    }
    std::vector<unsigned char> bytes;
};
}  // namespace

int main() {
    using Store = doujin::MemoryFirst<VectorSpill>;
    std::vector<unsigned char> source(3 * Store::chunk + 100);
    for (std::size_t i = 0; i < source.size(); ++i) source[i] = static_cast<unsigned char>(i * 7 + i / 251);
    std::vector<unsigned char> back(Store::chunk + 10);
    {
        // Under the cap: memory only, read back across chunks.
        Store small(4 * Store::chunk);
        small.append(source.data(), 1000);
        small.append(source.data() + 1000, source.size() - 1000);
        assert(small.size() == source.size() && !small.spilled() && opened == 0);
        assert(small.memory_bytes() == 4 * Store::chunk);
        small.read(Store::chunk - 5, back.data(), back.size());
        assert(std::equal(back.begin(), back.end(), source.begin() + Store::chunk - 5));
        bool refused = false;
        try {
            small.read(source.size() - 4, back.data(), 5);
        } catch (const std::out_of_range&) {
            refused = true;
        }
        assert(refused);
    }
    {
        // Past the cap: the rest goes to one spill store, opened when first needed.
        Store capped(Store::chunk + 7);
        capped.append(source.data(), source.size());
        assert(capped.spilled() && opened == 1 && capped.memory_bytes() == Store::chunk + 7);
        capped.read(Store::chunk, back.data(), 20);  // 7 bytes from memory, 13 from the spill
        assert(std::equal(back.begin(), back.begin() + 20, source.begin() + Store::chunk));
        capped.append(source.data(), 10);
        assert(opened == 1 && capped.size() == source.size() + 10);
        capped.read(source.size(), back.data(), 10);
        assert(std::equal(back.begin(), back.begin() + 10, source.begin()));
    }
}
