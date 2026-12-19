#include "site_allowance.hpp"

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
}
