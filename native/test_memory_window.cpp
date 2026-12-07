// A lane keeps a window of its latest inflated bytes in memory; reads behind it rebuild from a restore point.
#include "memory_window.hpp"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

namespace {
bool refused(doujin::MemoryWindow& window, std::uint64_t at, std::size_t size) {
    std::vector<unsigned char> out(size);
    try {
        window.read(at, out.data(), out.size());
    } catch (const std::out_of_range&) {
        return true;
    }
    return false;
}
}  // namespace

int main() {
    using doujin::MemoryWindow;
    constexpr auto chunk = MemoryWindow::chunk;
    std::vector<unsigned char> source(3 * chunk + 100);
    for (std::size_t i = 0; i < source.size(); ++i) source[i] = static_cast<unsigned char>(i * 7 + i / 251);
    std::vector<unsigned char> back(chunk + 10);
    {
        // Keeps at least the latest `keep` bytes, dropping whole chunks from the front; nothing else is stored.
        MemoryWindow window(2 * chunk);
        window.append(source.data(), 1000);
        window.append(source.data() + 1000, source.size() - 1000);
        assert(window.size() == source.size() && window.first_kept() == chunk);
        assert(window.memory_bytes() == 3 * chunk);
        window.read(chunk + 5, back.data(), back.size());
        assert(std::equal(back.begin(), back.end(), source.begin() + chunk + 5));
        assert(refused(window, chunk - 1, 2) && refused(window, source.size() - 4, 5));
        assert(!refused(window, source.size() - 4, 4));
    }
    {
        // Short output stays whole.
        MemoryWindow window(2 * chunk);
        window.append(source.data(), 5000);
        assert(window.first_kept() == 0 && window.memory_bytes() == chunk);
        window.read(0, back.data(), 5000);
        assert(std::equal(back.begin(), back.begin() + 5000, source.begin()));
    }
    {
        // Inflating writes straight into the window (no staging copy): reserve space at the end, then commit what was
        // written. Chunks start on a cache line.
        MemoryWindow window(2 * chunk);
        auto space = window.reserve(chunk);
        assert(space.size() == chunk && reinterpret_cast<std::uintptr_t>(space.data()) % 64 == 0);
        std::copy_n(source.begin(), 1000, space.begin());
        window.commit(1000);
        space = window.reserve(chunk);  // the rest of the same chunk
        assert(space.size() == chunk - 1000);
        std::copy_n(source.begin() + 1000, space.size(), space.begin());
        window.commit(space.size());
        space = window.reserve(10);  // a new chunk
        assert(space.size() == 10 && reinterpret_cast<std::uintptr_t>(space.data()) % 64 == 0);
        std::copy_n(source.begin() + chunk, 10, space.begin());
        window.commit(10);
        assert(window.size() == chunk + 10);
        window.read(chunk - 5, back.data(), 15);
        assert(std::equal(back.begin(), back.begin() + 15, source.begin() + chunk - 5));
    }
    {
        // Which lane serves a read: one that keeps it or can inflate forward to it, else a rebuilt one.
        using doujin::choose_lane;
        using doujin::LaneChoice;
        using doujin::LaneSpan;
        assert(choose_lane(100, {0, 500}, std::nullopt) == LaneChoice::prefix);
        assert(choose_lane(9000, {0, 500}, std::nullopt) == LaneChoice::prefix);
        assert(choose_lane(100, {200, 900}, std::nullopt) == LaneChoice::rebuild);
        assert(choose_lane(5000, {0, 900}, LaneSpan{4000, 6000}) == LaneChoice::resumed);
        assert(choose_lane(5000, {0, 7000}, LaneSpan{4000, 6000}) == LaneChoice::prefix);
        assert(choose_lane(100, {200, 900}, LaneSpan{50, 300}) == LaneChoice::resumed);
        assert(choose_lane(10, {200, 900}, LaneSpan{50, 300}) == LaneChoice::rebuild);
    }
}
