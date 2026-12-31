#include "playlist_entry.hpp"

#include <cassert>
#include <chrono>
#include <string>
#include <vector>

int main() {
    namespace entry = doujin::entry;
    using doujin::discovery::SiteLink;
    const std::string release = "https://doujinstyle.com/?p=page&type=1&id=31795";

    // An entry is our prefix followed by the address it stands for, unchanged; the address comes back as it went in.
    const auto made = entry::make(release);
    assert(made == "foo_doujinstyle:" + release);
    assert(entry::address(made) == release);
    assert(entry::address(release).empty() && entry::address("").empty());
    assert(entry::address("FOO_DOUJINSTYLE:" + release) == release);   // a player may change the case of the first word

    // What an entry stands for, for every kind of address the component reads.
    const auto one = entry::read(made);
    assert(one && one->kind == SiteLink::Kind::release && one->release == 31795);
    assert(entry::release(made) == 31795);
    assert(entry::release(entry::make("https://doujinstyle.com/?p=search&type=blanket&result=c99")) == 0);
    assert(entry::release("C:\\Tracks\\31795-0123456789abcdef01234567.djt") == 0 && entry::release("") == 0);
    const auto kind_of = [](const char* target) {
        const auto link = entry::read(entry::make(target));
        return link ? std::optional(link->kind) : std::nullopt;
    };
    assert(kind_of("https://doujinstyle.com/?p=random") == SiteLink::Kind::random);
    assert(kind_of("https://doujinstyle.com/?p=home&page=3") == SiteLink::Kind::listing);
    assert(kind_of("https://doujinstyle.com/?p=search&source=1&type=blanket&result=C89&page=0") == SiteLink::Kind::search);

    // Not ours: the bare address, another first word, or our prefix on something the component does not read.
    assert(!entry::read(release));
    assert(!entry::read("doujinstyle:" + release));
    assert(!entry::read(entry::make("https://example.com/album")));
    assert(!entry::read("foo_doujinstyle:"));
    assert(!entry::read(""));

    // A list address with more pages: its first page's releases land now, the next pages as one entry each up to a
    // limit, and one last entry for every page after those. Nothing past the first page is fetched until asked.
    {
        const auto first = doujin::discovery::read_link("https://doujinstyle.com/?p=home&page=3");
        assert(first);
        const auto few = entry::pages_after(*first, 6, 10);          // six pages in all: 0..5; pages 4 and 5 remain
        assert((few.pages == std::vector<std::string>{entry::make("https://doujinstyle.com/?p=home&page=4"),
                                                      entry::make("https://doujinstyle.com/?p=home&page=5")}));
        assert(few.onward.empty());
        const auto many = entry::pages_after(*first, 1516, 10);
        assert(many.pages.size() == 10 && many.pages.front() == entry::make("https://doujinstyle.com/?p=home&page=4") &&
               many.pages.back() == entry::make("https://doujinstyle.com/?p=home&page=13"));
        assert(many.onward == entry::make_onward("https://doujinstyle.com/?p=home&page=14"));
        // How many pages there are is not known, only that there are more: one entry for all of them.
        const auto unknown = entry::pages_after(*first, std::nullopt, 10);
        assert(unknown.pages.empty() && unknown.onward == entry::make_onward("https://doujinstyle.com/?p=home&page=4"));
        // The last page, or a kind of address without pages: nothing more.
        assert(entry::pages_after(*first, 4, 10).pages.empty() && entry::pages_after(*first, 4, 10).onward.empty());
        const auto random = doujin::discovery::read_link("https://doujinstyle.com/?p=random");
        assert(random && entry::pages_after(*random, 50, 10).pages.empty() && entry::pages_after(*random, std::nullopt, 10).onward.empty());
        // A search keeps its query.
        const auto search = doujin::discovery::read_link("https://doujinstyle.com/?p=search&source=1&type=blanket&result=C89&page=0");
        assert(search && entry::pages_after(*search, 3, 10).pages.back() ==
                             entry::make("https://doujinstyle.com/?p=search&source=1&type=blanket&result=C89&page=2"));
    }
    // An entry for a page and every page after it is told apart from an entry for that page alone.
    {
        const std::string page = "https://doujinstyle.com/?p=home&page=14";
        const auto onward = entry::make_onward(page);
        assert(onward == "foo_doujinstyle:from:" + page);
        assert(entry::onward(onward) && !entry::onward(entry::make(page)) && !entry::onward(page));
        assert(entry::address(onward) == page);
        const auto link = entry::read(onward);
        assert(link && link->kind == SiteLink::Kind::listing && link->page == 14);
        const std::string mark(entry::symbol(entry::State::waiting));
        assert(entry::page_title(*link, false, page) == mark + " page 15: " + page);
        assert(entry::page_title(*link, true, page) == mark + " pages 15 and after: " + page);
        // A release's entry gives its address, by number or by name; a page's entry and other paths give none.
        const std::string numbered = "https://doujinstyle.com/?p=page&type=1&id=548", named = "https://doujinstyle.com/music/some-name";
        assert(entry::release_address(entry::make(numbered)) == numbered && entry::release_address(entry::make(named)) == named);
        assert(entry::release_address(entry::make(page)).empty() && entry::release_address(onward).empty() &&
               entry::release_address(numbered).empty() && entry::release_address("C:\\music\\548-01.djt").empty());
        // A random draw has no page number to give.
        const std::string draw = "https://doujinstyle.com/?p=random";
        const auto drawn = doujin::discovery::read_link(draw);
        assert(drawn && entry::page_title(*drawn, false, draw) == mark + " random releases: " + draw);
    }

    // What the row says: a mark for the state, then the album; the address while nothing is known of it yet.
    assert(entry::symbol(entry::State::waiting) != entry::symbol(entry::State::indexing));
    assert(entry::symbol(entry::State::indexing) != entry::symbol(entry::State::retry));
    assert(!entry::symbol(entry::State::waiting).empty());
    assert(entry::title(entry::State::waiting, "Ruthless Fear", release) == std::string(entry::symbol(entry::State::waiting)) + " Ruthless Fear");
    assert(entry::title(entry::State::indexing, "", release) == std::string(entry::symbol(entry::State::indexing)) + " " + release);
    assert(entry::title(entry::State::retry, "A\nB", release) == std::string(entry::symbol(entry::State::retry)) + " A B");
    // A row that has no tracks yet says why, briefly; a row still being worked on does not.
    const std::string failed(entry::symbol(entry::State::retry));
    assert(entry::title(entry::State::retry, "A", release, "no download\nlink") == failed + " A: no download link");
    assert(entry::title(entry::State::indexing, "A", release, "no download link") == std::string(entry::symbol(entry::State::indexing)) + " A");
    assert(entry::title(entry::State::retry, "A", release, std::string(200, 'x')) == failed + " A: " + std::string(96, 'x') + "\xE2\x80\xA6");

    // A release can be ready before its entry is on a playlist (the player adds what was dropped a little later):
    // its references are held for the entry's arrival, once, and only for a short while, so that an entry brought
    // back much later (an undo) is left as it is.
    {
        using Clock = std::chrono::steady_clock;
        const Clock::time_point start{};
        // What the listener asked to play is played when ready, once, and not after asking for something else.
        entry::AskedFor asked_for;
        assert(!asked_for.ready(5));
        asked_for.wait(5);
        assert(!asked_for.ready(6) && asked_for.ready(5) && !asked_for.ready(5));
        asked_for.wait(5);
        asked_for.asked();
        assert(!asked_for.ready(5));
        asked_for.wait(5);
        asked_for.wait(7);
        assert(!asked_for.ready(5) && asked_for.ready(7));
        entry::Awaited<std::string> awaited;
        assert(!awaited.take(5, start));
        awaited.keep(5, {"a", "b"}, start);
        awaited.keep(6, {"c"}, start);
        assert((awaited.take(5, start + std::chrono::seconds(3)) == std::vector<std::string>{"a", "b"}));
        assert(!awaited.take(5, start + std::chrono::seconds(3)));
        assert(!awaited.take(6, start + entry::Awaited<std::string>::held_for + std::chrono::seconds(1)));
        assert(!awaited.take(6, start));
        awaited.keep(7, {}, start);
        assert(!awaited.take(7, start));
    }

    // The worker names a release's tracks one line each, and may say other things of each in between (that its
    // file was just written, that a cover is ready). All of a release's tracks are gathered before its entry is
    // replaced: they are given out when something else is said in plain words, or when no more has come for a
    // moment, and never one track at a time.
    {
        using Clock = std::chrono::steady_clock;
        const Clock::time_point start{};
        const auto ms = [&](int count) { return start + std::chrono::milliseconds(count); };
        using Tracks = std::vector<std::pair<std::int64_t, std::vector<std::string>>>;
        entry::Gathered gathered;
        assert(gathered.line("\x1c" "5\t5-a.djt", ms(0)).empty());
        assert(gathered.line("\x19" "5\t5-a.djt", ms(1)).empty());      // "just written": says nothing is finished
        assert(gathered.line("\x1c" "5\t5-b.djt", ms(2)).empty());
        assert(gathered.line("\x19" "5\t5-b.djt", ms(3)).empty());
        assert(gathered.line("\x1d" "5", ms(4)).empty());                // a cover
        assert(gathered.line("\x1c" "6\t6-a.djt", ms(5)).empty());
        assert((gathered.line("  5   archive committed", ms(6)) == Tracks{{5, {"5-a.djt", "5-b.djt"}}, {6, {"6-a.djt"}}}));
        assert(gathered.line("  7   Found offer", ms(7)).empty());       // given out once

        // With nothing else said, a release's tracks are given out once no more has come for a moment.
        assert(gathered.line("\x1c" "8\t8-a.djt", ms(100)).empty());
        assert(gathered.settled(ms(150)).empty());
        assert(gathered.line("\x1c" "8\t8-b.djt", ms(200)).empty());
        assert(gathered.settled(ms(350)).empty());                       // the last came 150 ms ago
        assert((gathered.settled(ms(200) + entry::Gathered::quiet) == Tracks{{8, {"8-a.djt", "8-b.djt"}}}));
        assert(gathered.settled(ms(5000)).empty());

        // The same track named twice is one track; a line that names nothing is nothing; the end gives out the rest.
        assert(gathered.line("\x1c" "9\t9-a.djt", ms(6000)).empty());
        assert(gathered.line("\x1c" "9\t9-a.djt", ms(6001)).empty());
        assert(gathered.line("\x1c" "x\t9-b.djt", ms(6002)).empty() && gathered.line("\x1c" "9\t", ms(6003)).empty());
        assert((gathered.all() == Tracks{{9, {"9-a.djt"}}}));
        assert(gathered.all().empty());
    }

    // As the worker reads each track's header inside a release's archive it says so, with the track's length. An
    // entry's duration is the sum of what has been said of its release so far: it grows as the work is done, and
    // every part of it is a length that was read.
    {
        const auto line = entry::heard_line(5, 214.373);
        assert(line == "\x14" "5\t214373");
        assert((entry::read_heard(line) == std::pair<std::int64_t, double>{5, 214.373}));
        const auto silent = entry::read_heard("\x14" "5\t0");
        assert(silent && silent->second == 0);
        for (const char* other : {"", "\x14", "\x14" "5", "\x14" "x\t10", "\x14" "5\t-3", "\x14" "5\tten", "\x1c" "5\t10", "\x14" "0\t10"})
            assert(!entry::read_heard(other));
        // A note of the worker's own: it does not end the gathering of a release's tracks.
        entry::Gathered gathered;
        assert(gathered.line("\x1c" "5\t5-a.djt", {}).empty() && gathered.line(line, {}).empty());
        assert(gathered.all().size() == 1);
    }
}
