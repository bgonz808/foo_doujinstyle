#include "worker_control.hpp"

#include <cassert>
#include <stop_token>
#include <thread>
#include <vector>

int main() {
    using doujin::index_queue::Rank;
    using doujin::worker_control::Mailbox;
    using doujin::worker_control::parse;
    using Raise = std::pair<std::int64_t, Rank>;

    // One line asks for one release at one rank, by the rank's name.
    assert((parse("raise 31795 play") == Raise{31795, Rank::play}));
    assert((parse("raise 7 queued\r") == Raise{7, Rank::queued}));
    assert((parse("raise 7 nearby") == Raise{7, Rank::nearby}));
    assert((parse("raise 7 listed") == Raise{7, Rank::listed}));
    assert((parse("raise 7 idle") == Raise{7, Rank::idle}));

    // Anything else is not a request: nothing is guessed.
    for (const char* line : {"", "raise", "raise 7", "raise seven play", "raise 7 urgent", "raise -7 play", "raise 0 play",
                             "raise 7 play now", "lower 7 play", "raise 99999999999999999999 play", " raise 7 play"})
        assert(!parse(line));

    // A worker asked to stay takes further searches, one line each: the page already in hand (or none), a tab,
    // and the address. Anything else is not a search.
    using doujin::worker_control::Search;
    assert((doujin::worker_control::parse_search("search pages/one.html\thttps://doujinstyle.com/?p=random") ==
            Search{"pages/one.html", "https://doujinstyle.com/?p=random"}));
    assert((doujin::worker_control::parse_search("search \thttps://doujinstyle.com/?p=page&type=1&id=5\r") ==
            Search{"", "https://doujinstyle.com/?p=page&type=1&id=5"}));
    for (const char* line : {"", "search", "search \t", "search nopage", "raise 5 play", "search a\tb\tc", " search \tx"})
        assert(!doujin::worker_control::parse_search(line));

    // Searches wait in order until the worker is ready for the next; the end of its input ends the waiting.
    {
        doujin::worker_control::Searches searches;
        searches.post({"", "first"});
        searches.post({"p", "second"});
        std::stop_source never;
        assert((searches.next(never.get_token()) == Search{"", "first"}));
        assert((searches.next(never.get_token()) == Search{"p", "second"}));
        std::thread later([&] { searches.post({"", "third"}); });
        assert((searches.next(never.get_token()) == Search{"", "third"}));
        later.join();
        std::thread closing([&] { searches.close(); });
        assert(!searches.next(never.get_token()));
        closing.join();
        assert(!searches.next(never.get_token()));
        doujin::worker_control::Searches stopped;
        std::stop_source source;
        std::thread stopping([&] { source.request_stop(); });
        assert(!stopped.next(source.get_token()));
        stopping.join();
    }

    // What was asked since the last look, in order, once.
    Mailbox mail;
    assert(mail.take().empty());
    mail.post({5, Rank::play});
    mail.post({6, Rank::nearby});
    assert((mail.take() == std::vector<Raise>{{5, Rank::play}, {6, Rank::nearby}}));
    assert(mail.take().empty());

    // From another thread.
    std::thread other([&] { for (std::int64_t release = 1; release <= 100; ++release) mail.post({release, Rank::play}); });
    std::size_t seen = 0;
    while (seen < 100) seen += mail.take().size();
    other.join();
    assert(seen == 100 && mail.take().empty());

    // A search asked for again by the listener says so: what failed lately is then tried again.
    assert((doujin::worker_control::parse_search("again pages/one.html\thttps://doujinstyle.com/?p=page&type=1&id=5") ==
            Search{"pages/one.html", "https://doujinstyle.com/?p=page&type=1&id=5", true}));
    const auto plain = doujin::worker_control::parse_search("search \thttps://doujinstyle.com/?p=random");
    assert(plain && !plain->again);
    assert(!doujin::worker_control::parse_search("againpages\tx"));
}
