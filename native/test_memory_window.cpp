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
    {
        // Several resumed lanes (#199): the one that serves a read is the furthest along of those that keep it.
        using doujin::best_resumed;
        using doujin::LaneSpan;
        const std::optional<LaneSpan> none[]{std::nullopt, std::nullopt};
        assert(!best_resumed(100, none));
        const std::optional<LaneSpan> playing_and_head[]{LaneSpan{24'000'000, 24'500'000}, LaneSpan{0, 4096}};
        assert(best_resumed(24'600'000, playing_and_head) == 0u);  // playback keeps its own
        assert(best_resumed(389, playing_and_head) == 1u);         // the head reader its own
        const std::optional<LaneSpan> only_playing[]{LaneSpan{24'000'000, 24'500'000}, std::nullopt};
        assert(!best_resumed(389, only_playing));

        // A rebuilt lane takes the place of the lane its reader was on; a reader with none takes an empty place,
        // else the one used longest ago. A reader re-reading the head therefore never takes playback's lane.
        using doujin::lane_to_replace;
        const std::uint64_t empty_second[]{7, 0};
        assert(lane_to_replace(std::nullopt, empty_second) == 1u);
        const std::uint64_t playback_recent[]{90, 40};
        assert(lane_to_replace(std::nullopt, playback_recent) == 1u);
        const std::uint64_t playback_first_recent[]{40, 90};
        assert(lane_to_replace(std::nullopt, playback_first_recent) == 0u);
        assert(lane_to_replace(std::size_t{0}, playback_recent) == 0u);  // a seek moves the reader's own lane

        // The first bytes of a member stay in memory once inflated: a read inside them needs no lane.
        doujin::MemberHead head(8);
        assert(!head.covers(0, 4));
        const unsigned char first[]{1, 2, 3, 4, 5}, more[]{6, 7, 8, 9, 10}, skipped[]{99};
        head.inflated(0, first);
        assert(head.covers(0, 5) && !head.covers(3, 6));
        head.inflated(9, skipped);  // not the next bytes: ignored
        head.inflated(5, more);     // kept up to the limit
        assert(head.covers(0, 8) && !head.covers(0, 9));
        unsigned char out[3]{};
        head.read(4, out, 3);
        assert(out[0] == 5 && out[1] == 6 && out[2] == 7);
    }
    {
        // A lane keeps a window of its latest output, so one read longer than the window can never be held whole:
        // by the time its end is inflated its start has gone, and the read would start over for ever (#199: a
        // 2,123,463-byte embedded picture against a 2 MiB window). A long read is served in pieces that each fit.
        using doujin::lane_read_piece;
        constexpr std::size_t window = std::size_t{2} * 1024 * 1024;
        assert(lane_read_piece(4096, window) == 4096);
        assert(lane_read_piece(window / 2, window) == window / 2);
        assert(lane_read_piece(2'123'463, window) == window / 2);
        std::size_t left = 2'123'463, pieces = 0;
        while (left) {
            const auto piece = lane_read_piece(left, window);
            assert(piece > 0 && piece <= left && piece <= window / 2);
            left -= piece;
            ++pieces;
        }
        assert(pieces == 3);
    }
}
