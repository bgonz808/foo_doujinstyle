#include "index_queue.hpp"

#include <cassert>
#include <optional>

int main() {
    using doujin::index_queue::Lane;
    using doujin::index_queue::Queue;
    using doujin::index_queue::Rank;
    using doujin::index_queue::Settings;
    const auto none = std::optional<std::int64_t>{};

    // Two lanes with their own slots: the site (pages, download-link lookups) and the download hosts (archives).
    // A release waits in the site lane, then in the host lane; a slot in one lane is no use to the other.
    {
        Queue queue(Settings{.site_slots = 2, .host_slots = 1});
        for (std::int64_t release : {1, 2, 3}) queue.add(release, Rank::listed, Lane::site, 0);
        assert(queue.take(Lane::host, 0) == none);
        assert(queue.take(Lane::site, 0) == 1 && queue.take(Lane::site, 0) == 2);
        assert(queue.take(Lane::site, 0) == none);   // both site slots are busy
        queue.advance(1, 1);                         // its link is known: it now waits for a host slot
        assert(queue.take(Lane::site, 1) == 3);      // and its site slot is free
        assert(queue.take(Lane::host, 1) == 1);
        queue.advance(2, 2);
        assert(queue.take(Lane::host, 2) == none);   // the one host slot is busy
        queue.finish(1);
        assert(queue.take(Lane::host, 3) == 2);
        assert(!queue.idle());
        queue.finish(2);
        queue.advance(3, 4);
        assert(queue.take(Lane::host, 4) == 3);
        queue.finish(3);
        assert(queue.idle());
    }

    // The higher rank goes first; within a rank, the one that has waited longest. A release wanted twice is one
    // job at the higher of the two ranks.
    {
        Queue queue(Settings{.site_slots = 1, .host_slots = 1});
        queue.add(10, Rank::idle, Lane::site, 0);
        queue.add(11, Rank::listed, Lane::site, 1);
        queue.add(12, Rank::listed, Lane::site, 2);
        queue.add(13, Rank::nearby, Lane::site, 3);
        assert(!queue.add(11, Rank::idle, Lane::site, 4));    // already wanted, and not lowered
        assert(!queue.add(12, Rank::play, Lane::site, 4));    // already wanted: raised
        assert(queue.take(Lane::site, 5) == 12);
        queue.finish(12);
        assert(queue.take(Lane::site, 5) == 13);
        queue.finish(13);
        assert(queue.take(Lane::site, 5) == 11);
        queue.finish(11);
        assert(queue.take(Lane::site, 5) == 10);
    }

    // Waiting raises a job one rank per step of waiting, so a stream of newer work cannot hold it back forever;
    // waiting never reaches the rank of something the listener pressed play on.
    {
        Queue queue(Settings{.site_slots = 1, .host_slots = 1, .age_step = 30});
        queue.add(20, Rank::idle, Lane::site, 0);
        queue.add(21, Rank::listed, Lane::site, 29);
        assert(queue.take(Lane::site, 29) == 21);    // not yet a step
        queue.finish(21);
        queue.add(22, Rank::listed, Lane::site, 31);
        assert(queue.take(Lane::site, 31) == 20);    // one step: level with listed, and older
        queue.finish(20);
        queue.finish(22);
        queue.add(23, Rank::idle, Lane::site, 100);
        queue.add(24, Rank::play, Lane::site, 10000);
        assert(queue.take(Lane::site, 10000) == 24);
    }

    // Play with no slot free: the running job of the lowest rank is moved aside, the one started last among equals
    // (the least done). Nothing is moved aside while a slot is free, for anything less than play, or for play's sake
    // when everything running is itself play.
    {
        Queue queue(Settings{.site_slots = 1, .host_slots = 2});
        queue.add(30, Rank::listed, Lane::host, 0);
        queue.add(31, Rank::listed, Lane::host, 0);
        assert(queue.take(Lane::host, 0) == 30);
        queue.add(32, Rank::play, Lane::host, 1);
        assert(queue.move_aside(Lane::host, 1) == none);      // a slot is free
        assert(queue.take(Lane::host, 1) == 32);
        queue.add(33, Rank::nearby, Lane::host, 2);
        assert(queue.move_aside(Lane::host, 2) == none);      // not play
        queue.add(34, Rank::play, Lane::host, 3);
        assert(queue.move_aside(Lane::host, 3) == 30);        // the listed one, not the playing one
        queue.aside(30, 3);                                   // its step stopped; it waits again, with what it kept
        assert(queue.take(Lane::host, 3) == 34);
        queue.add(35, Rank::play, Lane::host, 4);
        assert(queue.move_aside(Lane::host, 4) == none);      // both running are play
        queue.finish(32);
        assert(queue.take(Lane::host, 5) == 35);
        queue.finish(34);
        assert(queue.take(Lane::host, 6) == 33);              // near, before the listed ones
    }

    // A job over its time while others wait in its lane steps aside at its next step; twice at most, after which
    // only play moves it. With nothing waiting it keeps going.
    {
        Queue queue(Settings{.site_slots = 1, .host_slots = 1, .budget = 20});
        queue.add(40, Rank::listed, Lane::host, 0);
        assert(queue.take(Lane::host, 0) == 40);
        assert(!queue.over_time(40, 100));                    // nobody is waiting
        queue.add(41, Rank::listed, Lane::host, 1);
        assert(!queue.over_time(40, 19) && queue.over_time(40, 21));
        queue.aside(40, 21);
        assert(queue.take(Lane::host, 21) == 41);
        queue.finish(41);
        assert(queue.take(Lane::host, 22) == 40);
        queue.add(42, Rank::listed, Lane::host, 23);
        assert(queue.over_time(40, 50));
        queue.aside(40, 50);
        assert(queue.take(Lane::host, 50) == 42);
        queue.finish(42);
        assert(queue.take(Lane::host, 51) == 40);
        queue.add(43, Rank::listed, Lane::host, 52);
        assert(!queue.over_time(40, 500));                    // moved aside twice already
        queue.add(44, Rank::play, Lane::host, 53);
        assert(queue.move_aside(Lane::host, 53) == 40);       // play still can
    }

    // Raising a job that is waiting changes its place; raising one that is running or unknown changes nothing wrong.
    {
        Queue queue(Settings{.site_slots = 1, .host_slots = 1});
        queue.add(50, Rank::listed, Lane::site, 0);
        queue.add(51, Rank::listed, Lane::site, 1);
        queue.add(52, Rank::listed, Lane::site, 2);
        assert(queue.raise(52, Rank::play));
        assert(!queue.raise(99, Rank::play));
        assert(queue.take(Lane::site, 3) == 52);
        assert(queue.raise(52, Rank::play));
        assert(queue.waiting(Lane::site) == 2 && queue.running(Lane::site) == 1);
    }

    // The coordinator may choose among what waits in a lane: the first of the jobs it names, how a job stands now,
    // and the start of exactly that job when a slot is free.
    {
        Queue queue(Settings{.site_slots = 1, .host_slots = 1});
        queue.add(10, Rank::listed, Lane::site, 0);
        queue.add(12, Rank::listed, Lane::site, 1);
        queue.add(14, Rank::nearby, Lane::site, 2);
        const auto pages = [](std::int64_t key) { return key % 4 == 0; };
        const auto lookups = [](std::int64_t key) { return key % 4 == 2; };
        assert(queue.first(Lane::site, 3, pages) == 12);
        assert(queue.first(Lane::site, 3, lookups) == 14);   // the higher rank, though it came last
        assert(queue.first(Lane::host, 3, pages) == none);
        assert(queue.standing(14, 3) > queue.standing(12, 3) && queue.standing(10, 3) == queue.standing(12, 3));
        assert(queue.standing(99, 3) < 0);
        assert(!queue.start(99, 3));
        assert(queue.start(12, 3) && queue.running(Lane::site) == 1);
        assert(!queue.start(12, 3) && !queue.start(14, 3));    // running already; the lane's one slot is taken
        assert(queue.first(Lane::site, 3, pages) == none && queue.first(Lane::site, 3, lookups) == 14);
        queue.finish(12);
        assert(queue.start(14, 4) && queue.first(Lane::site, 4, lookups) == 10);
    }
}
