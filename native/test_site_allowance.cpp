#include "site_allowance.hpp"

#include <algorithm>
#include <cassert>
#include <filesystem>

int main(int argc, char** argv) {
    namespace allowance = doujin::site_allowance;
    using allowance::Settings;
    const auto folder = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
    const auto file = folder / "site-allowance-test.sqlite";
    std::filesystem::remove(file);
    auto db = doujin::connect(file.string(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);

    // Twenty at once, one more every 45 seconds, never two within a second of each other.
    const Settings usual{.at_once = 20, .refill_seconds = 45, .apart_seconds = 1};

    // A page of twenty goes out as fast as the spacing allows.
    double now = 1'000'000;
    for (int lookup = 0; lookup < 20; ++lookup) {
        assert(allowance::wait(db.get(), "lookup", usual, now) == 0);
        allowance::spend(db.get(), "lookup", usual, now);
        assert(allowance::wait(db.get(), "lookup", usual, now) > 0);   // the next is a second away, at least
        now += 1;
    }
    // The twenty-first waits for the refill: 45 s after the first was spent, 26 s from now.
    assert(allowance::wait(db.get(), "lookup", usual, now) == 25);
    now += 25;
    assert(allowance::wait(db.get(), "lookup", usual, now) == 0);
    allowance::spend(db.get(), "lookup", usual, now);
    assert(allowance::wait(db.get(), "lookup", usual, now) == 45);

    // It is remembered: another connection, as another worker would have, sees the same state.
    {
        auto other = doujin::connect(file.string(), SQLITE_OPEN_READWRITE);
        assert(allowance::wait(other.get(), "lookup", usual, now + 5) == 40);
    }

    // Left alone it fills up again, and no further than twenty.
    now += 45 * 30;
    assert(allowance::left(db.get(), "lookup", usual, now) == 20);
    now += 100000;
    assert(allowance::left(db.get(), "lookup", usual, now) == 20);

    // Kinds are separate: pictures do not spend lookups.
    allowance::spend(db.get(), "picture", usual, now);
    assert(allowance::left(db.get(), "lookup", usual, now) == 20 && allowance::left(db.get(), "picture", usual, now) == 19);

    // Changed settings apply at once to what is kept, and a reset gives everything back.
    const Settings smaller{.at_once = 5, .refill_seconds = 10, .apart_seconds = 0};
    assert(allowance::left(db.get(), "lookup", smaller, now) == 5);
    for (int lookup = 0; lookup < 5; ++lookup) allowance::spend(db.get(), "lookup", smaller, now);
    assert(allowance::left(db.get(), "lookup", smaller, now) == 0 && allowance::wait(db.get(), "lookup", smaller, now) == 10);
    allowance::reset(db.get());
    assert(allowance::left(db.get(), "lookup", smaller, now) == 5 && allowance::wait(db.get(), "lookup", smaller, now) == 0);

    // A clock that went backwards does not hand out more or lock things up.
    allowance::spend(db.get(), "lookup", smaller, now);
    assert(allowance::left(db.get(), "lookup", smaller, now - 5000) == 4);
    assert(allowance::wait(db.get(), "lookup", smaller, now - 5000) == 0);

    // The site refused: nothing may be asked of it until the pause ends; a reset ends it.
    assert(allowance::paused_until(db.get(), now) == 0);
    allowance::pause(db.get(), now, 3 * 3600);
    assert(allowance::paused_until(db.get(), now + 60) == now + 3 * 3600);
    assert(allowance::paused_until(db.get(), now + 3 * 3600 + 1) == 0);
    allowance::pause(db.get(), now, 3 * 3600);
    allowance::reset(db.get());
    assert(allowance::paused_until(db.get(), now + 60) == 0);

    // The settings in force are remembered; other settings start the allowance afresh, and end a pause.
    {
        assert(allowance::configure(db.get(), usual));          // first seen
        assert(!allowance::configure(db.get(), usual));         // already in force: nothing is given back
        for (int lookup = 0; lookup < 20; ++lookup) allowance::spend(db.get(), "lookup", usual, now);
        allowance::pause(db.get(), now, 3600);
        assert(!allowance::configure(db.get(), usual));
        assert(allowance::left(db.get(), "lookup", usual, now) == 0 && allowance::paused_until(db.get(), now) > 0);
        assert(allowance::configure(db.get(), smaller));        // changed
        assert(allowance::left(db.get(), "lookup", smaller, now) == 5 && allowance::paused_until(db.get(), now) == 0);
        assert(allowance::configure(db.get(), usual));
        assert(allowance::left(db.get(), "lookup", usual, now) == 20);
    }

    // Settings as the player hands them to the worker: three numbers; anything else is the usual.
    assert((allowance::parse("20,45,1") == usual));
    assert((allowance::parse("5,10,0") == smaller));
    assert((allowance::parse("") == Settings{}) && (allowance::parse("20,45") == Settings{}) && (allowance::parse("x,45,1") == Settings{}));
    assert((allowance::parse("0,45,1") == Settings{}) && (allowance::parse("20,0,1") == Settings{}) && (allowance::parse("20,45,-1") == Settings{}));
    assert((Settings{} == usual));

    // Some of the allowance can be held back: a request that must leave five in hand waits while five or fewer are
    // left, and one that need not (the listener pressed play) goes.
    {
        allowance::reset(db.get());
        const Settings ten{.at_once = 10, .refill_seconds = 60, .apart_seconds = 0};
        double at = 2'000'000;
        for (int spent = 0; spent < 5; ++spent) {
            assert(allowance::wait(db.get(), "lookup", ten, at, 5) == 0);
            allowance::spend(db.get(), "lookup", ten, at);
        }
        assert(allowance::left(db.get(), "lookup", ten, at) == 5);
        assert(allowance::wait(db.get(), "lookup", ten, at, 5) == 60);   // until one more is restored
        assert(allowance::wait(db.get(), "lookup", ten, at) == 0);
        assert(allowance::wait(db.get(), "lookup", ten, at + 60, 5) == 0);
    }

    // The spacing can vary from one request to the next, by up to a share of itself either way, so that requests do
    // not fall on an even beat. The same request always waits the same.
    {
        allowance::reset(db.get());
        const Settings uneven{.at_once = 100, .refill_seconds = 1, .apart_seconds = 1, .jitter = 0.2};
        double at = 3'000'000, least = 9, most = 0;
        for (int request = 0; request < 40; ++request) {
            allowance::spend(db.get(), "page", uneven, at);
            const auto wait = allowance::wait(db.get(), "page", uneven, at);
            assert(wait == allowance::wait(db.get(), "page", uneven, at));
            assert(wait >= 0.8 && wait <= 1.2);
            least = std::min(least, wait);
            most = std::max(most, wait);
            at += 2.5;
        }
        assert(most - least > 0.1);
        assert((allowance::parse("100,1,0.25") == Settings{.at_once = 100, .refill_seconds = 1, .apart_seconds = 0.25}));
    }
}
