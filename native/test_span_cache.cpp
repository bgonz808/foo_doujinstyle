// Fetched bytes of one remote file, kept in fixed blocks within one byte budget.
#include "span_cache.hpp"
#include <cassert>
#include <cstdint>
#include <vector>

namespace {
std::vector<unsigned char> bytes_at(std::uint64_t first, std::size_t count) {
    std::vector<unsigned char> out(count);
    for (std::size_t i = 0; i < count; ++i) out[i] = static_cast<unsigned char>((first + i) & 0xff);
    return out;
}
}  // namespace

int main() {
    using doujin::SpanCache;
    std::vector<unsigned char> out(4096);

    {
        // Blocks of 1000 bytes. A read is served to the end of its block; the reader reads on.
        SpanCache cache(1000, 3000);
        assert(cache.copy(100, out.data(), 10) == 0);
        cache.insert(100, bytes_at(100, 1000));
        assert(cache.copy(150, out.data(), 2000) == 850);
        assert(out[0] == static_cast<unsigned char>(150 & 0xff));
        assert(cache.copy(1000, out.data(), 2000) == 100);

        // An interrupted window [2000, 3000): 400 bytes arrived before Stop. They are kept, serve
        // a later read, and a resumed fetch for byte 2400 starts there, not at 2000.
        cache.insert(2000, bytes_at(2000, 400));
        assert(cache.copy(2100, out.data(), 1000) == 300);
        assert(cache.copy(2400, out.data(), 10) == 0);
        const auto resumed = cache.trim(2400, 2000, 2999);
        assert(resumed.first == 2400 && resumed.second == 2999);
        // A fetch never overlaps cached bytes after it.
        const auto clipped = cache.trim(50, 0, 1999);
        assert(clipped.first == 0 && clipped.second == 99);
        assert(cache.size() == 3 && cache.bytes() == 1400);

        // Empty inserts are ignored.
        cache.insert(20000, {});
        assert(cache.size() == 3);
    }
    {
        // Bounded by bytes, not by how many pieces arrived: small pieces merge into their blocks,
        // and the least recently used block leaves first.
        SpanCache cache(1000, 3000);
        for (std::uint64_t at = 0; at < 3000; at += 100) cache.insert(at, bytes_at(at, 100));
        assert(cache.size() == 3 && cache.bytes() == 3000);
        assert(cache.copy(0, out.data(), 3000) == 1000);
        cache.insert(5000, bytes_at(5000, 1000));
        assert(cache.copy(1000, out.data(), 1) == 0);
        assert(cache.copy(0, out.data(), 1) == 1 && cache.copy(2000, out.data(), 1) == 1);
        assert(cache.copy(5000, out.data(), 1) == 1);
        assert(cache.bytes() == 3000);
    }
    {
        // Pieces inside a block merge into one run, overlaps included; a piece apart from the
        // block's run replaces it (the newer bytes are the ones a reader is at).
        SpanCache merge(1000, 1 << 20);
        merge.insert(100, bytes_at(100, 100));
        merge.insert(200, bytes_at(200, 100));
        merge.insert(150, bytes_at(150, 100));
        assert(merge.copy(100, out.data(), 1000) == 200);
        assert(out[199] == static_cast<unsigned char>(299 & 0xff));
        merge.insert(600, bytes_at(600, 50));
        assert(merge.copy(100, out.data(), 1) == 0 && merge.copy(600, out.data(), 100) == 50);
        assert(merge.size() == 1 && merge.bytes() == 50);
    }
    {
        // Run starts (a track start, a seek target) live in a protected area inside the same
        // budget, so a stream or a background scan cannot push them out before playback starts.
        SpanCache valued(1000, 3000, 1000);
        valued.insert(0, bytes_at(0, 300), SpanCache::Retention::start);
        valued.insert(300, bytes_at(300, 200));  // the reads that follow a start extend its block
        for (std::uint64_t at = 1000; at < 20000; at += 1000) valued.insert(at, bytes_at(at, 1000));
        assert(valued.copy(100, out.data(), 1000) == 400);
        assert(valued.bytes() <= 3000);
        valued.insert(50000, bytes_at(50000, 600), SpanCache::Retention::start);
        valued.insert(52000, bytes_at(52000, 600), SpanCache::Retention::start);
        // The protected area is bounded too. A run start pushed out of it is kept like any other bytes, not let go at
        // once: these two were used more lately than the stream's blocks, so those leave instead.
        assert(valued.copy(100, out.data(), 10) == 10);
        assert(valued.copy(50000, out.data(), 10) == 10);
        assert(valued.copy(52000, out.data(), 10) == 10);
        assert(valued.bytes() <= 3000);
        assert(valued.copy(18000, out.data(), 10) == 0 && valued.copy(19000, out.data(), 10) == 0);
        const auto start_trim = valued.trim(52600, 52000, 53000);
        assert(start_trim.first == 52600);  // trimming sees protected blocks
    }
    {
        // A seek: its first request fills the protected area, and a step back adds another run start. What the first
        // request fetched stays while the whole budget has room: a seek does not fetch its own bytes twice.
        SpanCache seek(1000, 10000, 2000);
        seek.insert(8000, bytes_at(8000, 2000), SpanCache::Retention::start);   // the first guess
        seek.insert(10000, bytes_at(10000, 2000));                              // reading on
        seek.insert(6800, bytes_at(6800, 1200), SpanCache::Retention::start);   // a step back
        assert(seek.copy(8000, out.data(), 1000) == 1000 && seek.copy(9000, out.data(), 1000) == 1000);
        assert(seek.copy(6800, out.data(), 200) == 200 && seek.copy(7000, out.data(), 1000) == 1000);
        assert(seek.bytes() == 5200);
        // Past the whole budget the least recently used leave, the protected area's own last.
        for (std::uint64_t at = 20000; at < 40000; at += 1000) seek.insert(at, bytes_at(at, 1000));
        assert(seek.bytes() <= 10000);
        assert(seek.copy(6800, out.data(), 200) == 200 && seek.copy(7000, out.data(), 1000) == 1000);  // still protected
        assert(seek.copy(9000, out.data(), 10) == 0);  // pushed out of the area, and then the oldest of the rest
    }
    {
        // Thinning (a session no longer in use) keeps only the run starts.
        SpanCache thin(1000, 3000, 1000);
        thin.insert(0, bytes_at(0, 500), SpanCache::Retention::start);
        thin.insert(1000, bytes_at(1000, 1000));
        thin.thin();
        assert(thin.copy(100, out.data(), 1) == 1 && thin.copy(1000, out.data(), 1) == 0);
        assert(thin.size() == 1 && thin.bytes() == 500);
    }
    {
        // Bytes playback has consumed (read to a block's end) leave before older unread bytes.
        SpanCache consumed(1000, 3000);
        consumed.insert(0, bytes_at(0, 1000));
        consumed.insert(1000, bytes_at(1000, 1000));
        consumed.insert(2000, bytes_at(2000, 1000));
        assert(consumed.copy(1500, out.data(), 500, true) == 500);
        consumed.insert(3000, bytes_at(3000, 1000));
        assert(consumed.copy(1000, out.data(), 1) == 0);
        assert(consumed.copy(0, out.data(), 1) == 1);
        assert(consumed.copy(2000, out.data(), 100, true) == 100);  // partly read: stays
        consumed.insert(4000, bytes_at(4000, 1000));
        assert(consumed.copy(2100, out.data(), 1) == 1);
    }
    {
        // Bytes a stream lets go after its readers read them come in as already read: they leave before
        // unread blocks, even newer ones; already-read bytes merged into an unread block keep it unread.
        SpanCache handed(1000, 3000);
        handed.insert(0, bytes_at(0, 1000));
        handed.insert(1000, bytes_at(1000, 1000));
        handed.insert(5000, bytes_at(5000, 1000), SpanCache::Retention::normal, true);
        handed.insert(9000, bytes_at(9000, 1000));
        assert(handed.copy(5000, out.data(), 1) == 0);
        assert(handed.copy(0, out.data(), 1) == 1 && handed.copy(1000, out.data(), 1) == 1);
        SpanCache mixed(1000, 2000);
        mixed.insert(0, bytes_at(0, 500));
        mixed.insert(500, bytes_at(500, 500), SpanCache::Retention::normal, true);
        mixed.insert(3000, bytes_at(3000, 1000), SpanCache::Retention::normal, true);
        mixed.insert(6000, bytes_at(6000, 1000));
        assert(mixed.copy(3000, out.data(), 1) == 0);
        assert(mixed.copy(0, out.data(), 1000) == 1000);
        SpanCache keep(1000, 1 << 20);
        keep.insert(100, bytes_at(100, 100));
        keep.insert(600, bytes_at(600, 50), SpanCache::Retention::normal, true);  // never replaces unread bytes
        assert(keep.copy(100, out.data(), 1) == 1 && keep.copy(600, out.data(), 1) == 0);
    }
    {
        // The budget can change while bytes are held: growing keeps them, shrinking evicts (already-read
        // blocks first) down to the new budget.
        SpanCache budget(1000, 3000);
        budget.insert(0, bytes_at(0, 3000));
        budget.set_budget(6000);
        budget.insert(5000, bytes_at(5000, 3000));
        assert(budget.bytes() == 6000);
        assert(budget.copy(0, out.data(), 6000) == 1000);
        (void)budget.copy(1500, out.data(), 10, true);
        (void)budget.copy(1000, out.data(), 1000, true);  // block 1 read to its end
        budget.set_budget(4000);
        assert(budget.bytes() <= 4000);
        assert(budget.copy(1000, out.data(), 1) == 0);  // the read block left first
    }
    {
        // Where the cached bytes starting at a position end, across blocks.
        SpanCache runs(1000, 1 << 20);
        runs.insert(1000, bytes_at(1000, 500));
        runs.insert(1500, bytes_at(1500, 700));
        runs.insert(3000, bytes_at(3000, 100));
        assert(runs.covered_until(1200) == 2200);
        assert(runs.covered_until(2200) == 2200);
        assert(runs.covered_until(900) == 900);
        assert(runs.covered_until(3050) == 3100);
    }
    {
        // Bytes of a track open for playback are kept in their own class: plain bytes still leave at their budget,
        // kept bytes (read or not) only past the kept budget, least recently used first.
        SpanCache open(1000, 2000);
        open.keep({{10'000, 19'999}}, 5000);
        for (std::uint64_t at = 10'000; at < 15'000; at += 1000)
            open.insert(at, bytes_at(at, 1000), SpanCache::Retention::normal, true);
        for (std::uint64_t at = 0; at < 3000; at += 1000) open.insert(at, bytes_at(at, 1000));
        assert(open.kept_bytes() == 5000 && open.bytes() == 7000);
        assert(open.copy(0, out.data(), 1) == 0 && open.copy(2000, out.data(), 1) == 1);
        for (std::uint64_t at = 10'000; at < 15'000; at += 1000) assert(open.copy(at, out.data(), 1000, true) == 1000);
        assert(open.kept_reads() == 5 && open.kept_writes() == 5 && open.kept_within(10'000, 12'999) == 3000);
        open.insert(15'000, bytes_at(15'000, 1000), SpanCache::Retention::normal, true);
        assert(open.kept_bytes() == 5000 && open.copy(10'000, out.data(), 1) == 0 && open.copy(15'000, out.data(), 1) == 1);

        // The track's grace ends: its bytes join the plain class and leave at its budget.
        open.keep({}, 0);
        assert(open.kept_bytes() == 0 && open.bytes() <= 2000);
    }
    {
        // An idle session keeps its run starts and the bytes of a track still kept.
        SpanCache idle(1000, 4000, 1000);
        idle.keep({{0, 2999}}, 3000);
        idle.insert(0, bytes_at(0, 3000));
        idle.insert(5000, bytes_at(5000, 1000));
        idle.thin();
        assert(idle.copy(0, out.data(), 1000) == 1000 && idle.copy(2000, out.data(), 1000) == 1000);
        assert(idle.copy(5000, out.data(), 1) == 0 && idle.kept_bytes() == 3000);
    }
}
