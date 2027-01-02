// A start's timeline: its events in order, bounded, kept under rising ids.
#include "start_stats.hpp"
#include "start_timeline.hpp"
#include <cassert>
#include <memory>
#include <string>
#include <thread>

int main() {
    using doujin::timeline::Book;
    using doujin::timeline::Trace;
    {
        // Work a stage did that its time alone does not show, counted only while a start is pending on the thread.
        using namespace doujin::timeline;
        note_inflate(4096, 1'000);  // no start pending: not counted
        Tally tally;
        {
            const WorkScope scope(&tally);
            note_restart();
            note_restart();
            note_inflate(2'202'010, 9'800'000);
            note_delivered(98'304, 51'000);
        }
        note_restart();  // the scope ended
        const Work work = tally.snapshot();
        assert(work.restarts == 2 && work.inflated == 2'202'010 && work.inflate_ns == 9'800'000 && work.delivered == 98'304);
        assert(work.reads == 1 && work.read_ns == 51'000);  // read calls and the time inside them
        assert(work_text(work) ==
               " \xc2\xb7 read 96 KiB in 1 read (51.0 \xc2\xb5s) \xc2\xb7 inflated 2.1 MiB in 9.80 ms \xc2\xb7 2 restarts");
        note_delivered(1, 1);  // outside a scope: nothing changes
        assert(work_text(tally.snapshot() - work).empty());

        // The session's work (the Live page): every note counts, with or without a start pending.
        const auto session_before = session().snapshot();
        note_inflate(4096, 1'000);
        {
            const ReadTimer timer;
            timer.done(100, true);
        }
        const auto session_work = session().snapshot() - session_before;
        assert(session_work.inflated == 4096 && session_work.inflate_ns == 1'000);
        assert(session_work.delivered == 100 && session_work.reads == 1 && session_work.memory_reads == 1);
        Work many;
        many.reads = 1204;
        many.delivered = 98'304;
        many.read_ns = 5'100'000;
        assert(work_text(many) == " \xc2\xb7 read 96 KiB in 1,204 reads (5.10 ms)");
        Work one;
        one.restarts = 1;
        one.inflated = 512;
        one.inflate_ns = 450;
        assert(work_text(one) == " \xc2\xb7 inflated 512 B in 450 ns \xc2\xb7 1 restart");
        // Waiting on another reader of the same track (its decompressor is busy).
        Tally waited;
        {
            const WorkScope scope(&waited);
            note_wait(120'000'000);
        }
        assert(waited.snapshot().waits == 1 && waited.snapshot().wait_ns == 120'000'000);
        assert(work_text(waited.snapshot()) == " \xc2\xb7 waited 120 ms on another reader");
        // Archive bytes read for a start count for it; those read outside one do not.
        Tally archive;
        {
            const WorkScope scope(&archive);
            note_archive_read(4096);
            note_archive_read(100);
        }
        note_archive_read(7);
        assert(archive.snapshot().archive_read == 4196);
        Work twice;
        twice.waits = 2;
        twice.wait_ns = 1'500'000;
        assert(work_text(twice) == " \xc2\xb7 waited 1.50 ms on other readers in 2 waits");
        // Read sizes, by power of two, and the reads served straight from memory (no inflating, waiting or fetching).
        Tally sizes;
        {
            const WorkScope scope(&sizes);
            note_delivered(4096, 1'000);
            note_delivered(10'000, 2'000, true);
            note_delivered(16'000, 3'000, true);
        }
        const auto read = sizes.snapshot();
        assert(read.reads == 3 && read.memory_reads == 2 && read.memory_ns == 5'000);
        assert(work_text(read) ==
               " \xc2\xb7 read 29.4 KiB in 3 reads of 4 KiB-16 KiB (6.00 \xc2\xb5s; 2 from memory in 5.00 \xc2\xb5s)");
        // Restarts from a cursor of the archive cursor cache (sticky or grid) rather than the member's start, bytes the
        // start cache served, and memory a stage newly asked the system for.
        Tally kinds;
        {
            const WorkScope scope(&kinds);
            note_restart(true);
            note_new_memory(131'072);
        }
        assert(kinds.snapshot().restored == 1 && kinds.snapshot().new_memory == 131'072);
        assert(work_text(kinds.snapshot()) == " \xc2\xb7 1 restart from a grid cursor \xc2\xb7 128 KiB new memory");
        Tally sticky;
        {
            const WorkScope scope(&sticky);
            note_restart(true);
            note_sticky_restore();
            note_start_cache(286'720);
        }
        assert(work_text(sticky.snapshot()) == " \xc2\xb7 280 KiB from the start cache \xc2\xb7 1 restart from a sticky cursor");
        Work mixed;
        mixed.restarts = 3;
        mixed.restored = 1;
        assert(work_text(mixed) == " \xc2\xb7 3 restarts, 1 from a grid cursor");
        mixed.restored = 2;
        mixed.restored_sticky = 1;
        assert(work_text(mixed) == " \xc2\xb7 3 restarts, 2 from cursors (1 sticky, 1 grid)");
        assert(work_text(read - read).empty());
    }
    {
        // A reader opened during a start counts for it on any thread (foobar2000's read-ahead reads on its own),
        // until the start ends.
        using namespace doujin::timeline;
        auto tally = std::make_shared<Tally>();
        std::shared_ptr<Tally> reader;
        {
            const WorkScope scope(tally.get());
            reader = started_by();
            note_restart();
        }
        assert(reader == tally && !started_by());
        std::thread([&] {
            const Following follow(reader);
            note_inflate(4096, 1'000);
            const ReadTimer timer;
            timer.done(512);
        }).join();
        const auto work = tally->snapshot();
        assert(work.restarts == 1 && work.inflated == 4096 && work.reads == 1 && work.delivered == 512);
        tally->close();
        std::thread([&] {
            const Following follow(reader);
            note_inflate(1, 1);
        }).join();
        assert(tally->snapshot().inflated == 4096);
        Tally unshared;  // not owned by a start: readers keep nothing
        const WorkScope scope(&unshared);
        assert(!started_by());
    }

    // Events read in the order they began, whatever order they were added.
    Trace trace;
    trace.add(1'000, 20'000'000, "request bytes=0-262143 · 262144 B · reused connection");
    trace.add(0, 22'600'000, "ZIP member open");
    trace.add(22'600'000, 59'400'000, "audio decoder open");
    const auto text = trace.text();
    const auto member = text.find("ZIP member open"), request = text.find("request bytes=0-262143"),
               decoder = text.find("audio decoder open");
    assert(member != std::string::npos && request != std::string::npos && decoder != std::string::npos);
    assert(member < request && request < decoder);
    assert(text.find("+0.000 s\t22.6 s\tZIP member open") != std::string::npos);
    assert(text.find("+22.600 s\t59.4 s\taudio decoder open") != std::string::npos);

    // Bounded: past the cap, events are counted, not kept.
    Trace busy;
    for (int i = 0; i < 300; ++i) busy.add(static_cast<std::uint64_t>(i), 1, "cache hit");
    assert(busy.events().size() == Trace::most && busy.dropped() == 300 - Trace::most);
    assert(busy.text().find("44 more events not kept") != std::string::npos);

    // The book keeps the latest timelines under rising ids; older ones are let go.
    Book book;
    std::uint32_t first = 0, last = 0;
    for (std::size_t i = 0; i < Book::kept + 6; ++i) {
        Trace one;
        one.add(0, 1, "start " + std::to_string(i));
        last = book.keep(std::move(one));
        if (!first) first = last;
    }
    assert(first == 1 && last == Book::kept + 6);
    assert(!book.find(first) && !book.find(first + 5));
    assert(book.find(first + 6) && book.find(last));
    assert(book.find(last)->text().find("start " + std::to_string(Book::kept + 5)) != std::string::npos);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(!book.find(0));

    // Seeks keep theirs on their own shelf: many seeks do not push out the starts' timelines.
    std::uint32_t first_seek = 0, last_seek = 0;
    for (std::size_t i = 0; i < Book::kept + 10; ++i) {
        Trace one;
        one.add(0, 1, "seek " + std::to_string(i));
        last_seek = book.keep(std::move(one), Book::Shelf::seeks);
        if (!first_seek) first_seek = last_seek;
    }
    assert(first_seek == last + 1 && book.find(last) && book.find(first + 6));  // starts all still there
    assert(!book.find(first_seek + 9) && book.find(first_seek + 10) && book.find(last_seek));

    // Distant reads inside compressed members keep theirs on a third shelf.
    std::uint32_t first_distant = 0;
    for (std::size_t i = 0; i < Book::kept + 3; ++i) {
        Trace one;
        one.add(0, 1, "distant read " + std::to_string(i));
        const auto id = book.keep(std::move(one), Book::Shelf::distant_reads);
        if (!first_distant) first_distant = id;
    }
    assert(!book.find(first_distant + 2) && book.find(first_distant + 3));
    assert(book.find(last) && book.find(last_seek));  // starts and seeks untouched

    // What the book costs in memory: every kept event and its text; and how many timelines it holds.
    Book costs;
    assert(costs.memory_bytes() == 0 && costs.size() == 0);
    Trace long_one;
    for (int i = 0; i < 10; ++i) long_one.add(0, 1, std::string(100, 'x'));
    costs.keep(std::move(long_one));
    assert(costs.memory_bytes() >= 10 * (sizeof(doujin::timeline::Event) + 100) && costs.size() == 1);

    // A start carries its timeline's id into the starts list.
    using namespace doujin::stats;
    StartLog log;
    Start start{2'000'000, Prior::warm_session, Host::mega, Storage::stored, Format::flac, Kind::file_start};
    start.timeline = last;
    log.record(start);
    Slice everything;
    Pick pick;
    pick.low_us = 0;
    pick.high_us = 1e12;
    const auto rows = log.details(everything, pick);
    assert(rows.size() == 1 && rows[0].timeline == last);
}
