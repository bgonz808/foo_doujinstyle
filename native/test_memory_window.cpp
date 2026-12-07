// A lane keeps a window of its latest inflated bytes in memory; reads behind it rebuild from a restore point.
#include "memory_window.hpp"
#include <algorithm>
#include <cassert>
#include <optional>
#include <random>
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
        // written.
        MemoryWindow window(2 * chunk);
        auto space = window.reserve(chunk);
        assert(space.size() == chunk);
        std::copy_n(source.begin(), 1000, space.begin());
        window.commit(1000);
        space = window.reserve(chunk);  // the rest of the same chunk
        assert(space.size() == chunk - 1000);
        std::copy_n(source.begin() + 1000, space.size(), space.begin());
        window.commit(space.size());
        space = window.reserve(10);  // a new chunk
        assert(space.size() == 10);
        std::copy_n(source.begin() + chunk, 10, space.begin());
        window.commit(10);
        assert(window.size() == chunk + 10);
        window.read(chunk - 5, back.data(), 15);
        assert(std::equal(back.begin(), back.begin() + 15, source.begin() + chunk - 5));
    }
    {
        // Chunks are recycled: a window sliding over 10 MiB, and the next window after it, reuse spare chunks instead
        // of asking the allocator (and the system, for fresh pages) again. Spares are bounded.
        doujin::ChunkPool pool;
        {
            MemoryWindow window(2 * chunk, pool);
            for (int i = 0; i < 160; ++i) window.append(source.data(), chunk);
            assert(window.size() == 160 * chunk && pool.allocated() <= 4);
        }
        assert(pool.spares() == pool.allocated() && pool.in_use() == 0 && pool.cap() == 32);  // all given back
        assert(pool.taken() == pool.given() && pool.taken() >= 160);  // every take and give counted (activity dots)
        const auto before = pool.allocated();
        {
            MemoryWindow next(2 * chunk, pool);
            next.append(source.data(), 3 * chunk);
            next.read(chunk, back.data(), 10);
            assert(std::equal(back.begin(), back.begin() + 10, source.begin() + chunk));
        }
        assert(pool.allocated() == before);
        doujin::ChunkPool small(1);
        {
            MemoryWindow window(4 * chunk, small);
            window.append(source.data(), 3 * chunk);
        }
        assert(small.allocated() == 3 && small.spares() == 1);  // past the cap, chunks are freed
    }
    {
        // A start sees the memory it newly asked for; chunks reused from the pool are not new.
        doujin::ChunkPool pool;
        doujin::timeline::Tally tally;
        {
            const doujin::timeline::WorkScope scope(&tally);
            MemoryWindow first(4 * chunk, pool);
            first.append(source.data(), 2 * chunk);
        }
        assert(tally.snapshot().new_memory == 2 * chunk);
        {
            const doujin::timeline::WorkScope scope(&tally);
            MemoryWindow again(4 * chunk, pool);
            again.append(source.data(), 2 * chunk);
        }
        assert(tally.snapshot().new_memory == 2 * chunk);
    }
    {
        // Against a plain copy: random appends (through reserve and commit, partly filled) and random reads keep every
        // byte right, keep at least `keep` bytes, refuse what was dropped, and stay within keep plus two chunks.
        std::mt19937 random(11);
        doujin::ChunkPool pool;
        for (const std::size_t keep : {std::size_t{1}, chunk / 3, 2 * chunk, 5 * chunk + 17}) {
            MemoryWindow window(keep, pool);
            std::vector<unsigned char> copy;
            for (int step = 0; step < 2000; ++step) {
                auto space = window.reserve(1 + random() % (2 * chunk));
                const auto written = random() % (space.size() + 1);
                for (std::size_t i = 0; i < written; ++i) space[i] = static_cast<unsigned char>(random());
                copy.insert(copy.end(), space.begin(), space.begin() + static_cast<std::ptrdiff_t>(written));
                window.commit(written);
                assert(window.size() == copy.size());
                assert(copy.size() - window.first_kept() >= std::min<std::uint64_t>(keep, copy.size()));
                assert(window.memory_bytes() <= keep + 2 * chunk);
                const auto at = random() % (copy.size() + 1);
                const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(random() % (chunk + 9), copy.size() - at));
                std::vector<unsigned char> got(size);
                if (at < window.first_kept()) {
                    assert(refused(window, at, std::max<std::size_t>(size, 1)));
                } else {
                    window.read(at, got.data(), size);
                    assert(std::equal(got.begin(), got.end(), copy.begin() + static_cast<std::ptrdiff_t>(at)));
                }
            }
        }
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
