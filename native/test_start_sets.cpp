// What starts read before first audio, kept in memory per audio file and served to the next start of that file.
#include "start_sets.hpp"
#include <algorithm>
#include <cassert>
#include <span>
#include <vector>

int main() {
    using doujin::StartSets;
    std::vector<unsigned char> file(300'000);
    for (std::size_t i = 0; i < file.size(); ++i) file[i] = static_cast<unsigned char>(i * 31 + i / 977);
    const auto bytes = [&](std::size_t at, std::size_t size) { return std::span(file).subspan(at, size); };
    std::vector<unsigned char> out(100'000);
    {
        // A head and a tail read by one start serve the next; a read not wholly held is not served.
        StartSets sets(StartSets::Limits{1'000'000, 200'000});
        sets.learn("a", 0, bytes(0, 4096));
        sets.learn("a", 4096, bytes(4096, 8192));  // adjacent: merged
        sets.learn("a", 250'000, bytes(250'000, 50'000));
        assert(sets.bytes() == 4096 + 8192 + 50'000 && sets.ranges("a") == 2);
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
}
