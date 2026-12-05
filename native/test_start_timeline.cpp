// A start's timeline (owner decisions 2026-12-05): "what if we had the whole list of things that
// happened and at what time, and how long each step took?" Each file or CUE start keeps its events -
// stages, requests, waits - with their time since playback was asked for and how long they took;
// the starts list shows the selected start's timeline and copies it as text.
#include "start_stats.hpp"
#include "start_timeline.hpp"
#include <cassert>
#include <string>

int main() {
    using doujin::timeline::Book;
    using doujin::timeline::Trace;

    // Events read in the order they began, whatever order they were added (a stage is added when it
    // ends, after the requests inside it).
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
    assert(book.find(last)->text().find("start " + std::to_string(Book::kept + 5)) != std::string::npos);
    assert(!book.find(0));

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
