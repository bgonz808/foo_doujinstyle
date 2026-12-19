#include "worker_control.hpp"

#include <cassert>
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
}
