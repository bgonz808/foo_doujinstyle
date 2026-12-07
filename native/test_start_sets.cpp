// What starts read before first audio, kept in memory per audio file and served to the next start of that file.
#include "start_sets.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <span>
#include <string>
#include <vector>

int main() {
    using doujin::StartSets;
    std::vector<unsigned char> file(300'000);
    for (std::size_t i = 0; i < file.size(); ++i) file[i] = static_cast<unsigned char>(i * 31 + i / 977);
    const auto bytes = [&](std::size_t at, std::size_t size) { return std::span(file).subspan(at, size); };
    std::vector<unsigned char> out(100'000);
    static_assert(StartSets::Limits{}.budget == units::mebi{64} && StartSets::Limits{}.per_file == units::mebi{8});
    {
        // A head and a tail read by one start serve the next; a read not wholly held is not served.
        StartSets sets(StartSets::Limits{1'000'000, 200'000});
        sets.learn("a", 0, bytes(0, 4096));
        sets.learn("a", 4096, bytes(4096, 8192));  // adjacent: merged
        sets.learn("a", 250'000, bytes(250'000, 50'000));
        assert(sets.bytes() == 4096 + 8192 + 50'000 && sets.ranges("a") == 2);
        assert(sets.files() == 1 && sets.budget() == 1'000'000);
        assert(sets.serve("a", 100, out.data(), 10'000));
        assert(std::equal(out.begin(), out.begin() + 10'000, file.begin() + 100));
        assert(sets.serve("a", 260'000, out.data(), 40'000));
        assert(std::equal(out.begin(), out.begin() + 40'000, file.begin() + 260'000));
        assert(!sets.serve("a", 12'000, out.data(), 1000));     // past the head
        assert(!sets.serve("b", 0, out.data(), 10));            // another file
        sets.learn("a", 2000, bytes(2000, 20'000));             // overlapping: merged once
        assert(sets.ranges("a") == 2 && sets.bytes() == 22'000 + 50'000);
        assert(sets.serve("a", 0, out.data(), 22'000));
        assert(std::equal(out.begin(), out.begin() + 22'000, file.begin()));
    }
    {
        // Each file keeps at most its own cap; the store keeps its budget, the least recently used file going first.
        StartSets sets(StartSets::Limits{100'000, 60'000});
        sets.learn("a", 0, bytes(0, 50'000));
        sets.learn("a", 100'000, bytes(100'000, 30'000));  // past a's cap: not kept
        assert(sets.bytes() == 50'000 && sets.ranges("a") == 1);
        sets.learn("b", 0, bytes(0, 40'000));
        assert(sets.serve("a", 0, out.data(), 10));  // a is now the more recently used
        sets.learn("c", 0, bytes(0, 30'000));        // over budget: b goes
        assert(sets.ranges("b") == 0 && sets.ranges("a") == 1 && sets.ranges("c") == 1);
        assert(sets.bytes() == 80'000);
        sets.forget("a");
        assert(sets.ranges("a") == 0 && sets.bytes() == 30'000);
    }
    {
        // What the Caches page reads: files and the tracks they count for (a CUE image is one file, many tracks), bytes
        // learned by playing vs pre-warming, reads served (and when the last one was), writes that added bytes.
        StartSets sets;
        sets.learn("image", 0, bytes(0, 1000), StartSets::Source::played, "image#1");
        sets.learn("image", 50'000, bytes(50'000, 2000), StartSets::Source::played, "image#2");
        sets.learn("image", 50'000, bytes(50'000, 2000), StartSets::Source::played, "image#2");  // nothing new
        sets.learn("sibling", 0, bytes(0, 4000), StartSets::Source::warmed);
        assert(sets.serve("image", 10, out.data(), 100) && !sets.serve("image", 9000, out.data(), 10));
        const auto summary = sets.summary();
        assert(summary.files == 2 && summary.tracks == 2 && summary.played_bytes == 3000 && summary.warmed_bytes == 4000);
        assert(summary.served_reads == 1 && summary.served_bytes == 100 && summary.writes == 3);
        assert(summary.last_hit != std::chrono::steady_clock::time_point{});
        // Where one file's bytes came from, as a start opens it (Pre-warm used: pre-warmed, played before, not held).
        assert(sets.held("sibling").played == 0 && sets.held("sibling").warmed == 4000);
        assert(sets.held("image").played == 3000 && sets.held("image").warmed == 0);
        assert(sets.held("absent").played == 0 && sets.held("absent").warmed == 0);
        sets.forget("sibling");
        assert(sets.summary().warmed_bytes == 0 && sets.summary().files == 1);
        sets.clear();  // the Caches page's Clear
        assert(sets.bytes() == 0 && sets.files() == 0 && !sets.serve("image", 10, out.data(), 100));
    }
    {
        // A decoder's reads through the start sets: the first start reads the file underneath and is learned; the
        // next start of the same file is served from memory without touching it (no seeks, no reads).
        struct Underneath {
            std::span<const unsigned char> file;
            int seeks = 0, reads = 0;
            std::uint64_t at = 0;
            void seek(std::uint64_t to) {
                ++seeks;
                at = to;
            }
            std::size_t read(unsigned char* into, std::size_t size) {
                ++reads;
                const auto count = std::min<std::size_t>(size, file.size() - at);
                std::copy_n(file.begin() + static_cast<std::ptrdiff_t>(at), count, into);
                at += count;
                return count;
            }
        };
        StartSets sets;
        using Reader = doujin::StartSetReader<Underneath>;
        Reader first(Underneath{file}, "a", file.size(), sets);
        assert(first.read(out.data(), 4096) == 4096);
        first.seek(file.size() - 50'000);
        assert(first.read(out.data(), 80'000) == 50'000);  // asks past the end
        first.seek(4096);
        assert(first.read(out.data(), 1000) == 1000);
        assert(first.underneath().reads == 3 && first.served() == 0 && first.below() == 4096 + 50'000 + 1000);
        first.stop_learning();
        assert(first.read(out.data(), 1000) == 1000);  // read after the start: not learned
        assert(sets.ranges("a") == 2 && sets.bytes() == 5096 + 50'000);

        Reader again(Underneath{file}, "a", file.size(), sets);
        assert(again.read(out.data(), 4096) == 4096 && std::equal(out.begin(), out.begin() + 4096, file.begin()));
        again.seek(file.size() - 50'000);
        assert(again.read(out.data(), 80'000) == 50'000);
        assert(std::equal(out.begin(), out.begin() + 50'000, file.end() - 50'000));
        again.seek(4000);
        assert(again.read(out.data(), 1096) == 1096);
        assert(again.underneath().reads == 0 && again.underneath().seeks == 0 && again.served() == 4096 + 50'000 + 1096);
        assert(again.below() == 0);
        assert(again.read(out.data(), 100) == 100);  // past what was learned: the file underneath, at the right place
        assert(again.underneath().seeks == 1 && again.underneath().at == 5196);
        assert(std::equal(out.begin(), out.begin() + 100, file.begin() + 5096));
        assert(again.read(out.data(), 0) == 0 && again.position() == 5196);
    }
    {
        // A played file's learned ranges predict what a sibling's start will read: the head as is, the tail scaled
        // by size with a quarter more, clipped to the sibling; ranges in the middle need format knowledge, so none.
        using doujin::Extent;
        using doujin::predict_sibling;
        StartSets sets;
        sets.learn("played", 0, bytes(0, 40'000));
        sets.learn("played", 100'000, bytes(100'000, 1000));
        sets.learn("played", 200'000, bytes(200'000, 100'000));
        const auto learned = sets.extents("played");
        assert(learned.size() == 3 && learned[0].at == 0 && learned[2].at == 200'000 && learned[2].size == 100'000);
        const auto twice = predict_sibling(learned, 300'000, 600'000);
        assert(twice.size() == 2 && twice[0].at == 0 && twice[0].size == 40'000);
        assert(twice[1].size == 250'000 && twice[1].at == 350'000);  // 100,000 x 2 x 1.25, to the end
        const auto small = predict_sibling(learned, 300'000, 30'000);
        assert(small.size() == 1 && small[0].at == 0 && small[0].size == 30'000);  // clipped and merged
        sets.forget("played");
        sets.learn("played", 0, bytes(0, 40'000));
        assert(predict_sibling(sets.extents("played"), 300'000, 600'000).size() == 1);  // no tail learned
        assert(predict_sibling({}, 300'000, 600'000).empty());
    }
    {
        // Which siblings a played track pre-warms: the same archive (the same folder of it past 24 others), the
        // tracks after it first, then the ones before, at most 12; not itself, and each once.
        using doujin::prewarm_order;
        const std::vector<std::string> album{"CD1/01.m4a", "CD1/02.m4a", "CD1/03.m4a", "CD1/04.m4a",
                                             "CD1/05.m4a", "CD1/06.m4a", "CD1/03.m4a"};
        const std::vector<std::string> after{"CD1/04.m4a", "CD1/05.m4a", "CD1/06.m4a", "CD1/01.m4a", "CD1/02.m4a"};
        assert(prewarm_order("CD1/03.m4a", album) == after);
        std::vector<std::string> box;
        for (const char* disc : {"CD1/", "CD2/"})
            for (int track = 1; track <= 15; ++track)
                box.push_back(std::string(disc) + (track < 10 ? "0" : "") + std::to_string(track) + ".flac");
        const auto order = prewarm_order("CD2/03.flac", box);
        assert(order.size() == 12 && order.front() == "CD2/04.flac" && order[11] == "CD2/15.flac");
        assert(std::ranges::all_of(order, [](const std::string& name) { return name.starts_with("CD2/"); }));
        const auto wraps = prewarm_order("CD2/13.flac", box);
        assert(wraps[0] == "CD2/14.flac" && wraps[1] == "CD2/15.flac" && wraps[2] == "CD2/01.flac");
        assert(prewarm_order("01.m4a", {"01.m4a"}).empty());
    }
}
