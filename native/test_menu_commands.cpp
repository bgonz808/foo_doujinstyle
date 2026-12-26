#include "menu_commands.hpp"

#include <cassert>

int main() {
    using namespace doujin::menu_commands;
    // A published track file's name begins with its release.
    assert(release_of_name(L"548-01 Cloud 9.djt") == 548 && release_of_name(L"33147-x.djt") == 33147);
    assert(release_of_name(L"548.djt") == 0 && release_of_name(L"-548-x.djt") == 0 && release_of_name(L"cover-548.djt") == 0 &&
           release_of_name(L"") == 0 && release_of_name(L"548") == 0);
    // Each release once, however many tracks it has.
    assert((releases({L"548-01.djt", L"12-a.djt", L"548-02.djt", L"notes.txt", L"12-b.djt", L"7-x.djt"}) ==
            std::vector<std::int64_t>{7, 12, 548}));
    assert(releases({}).empty() && releases({L"notes.txt"}).empty());
    // A draw picks one of them, whatever its size; of none, none.
    const std::vector<std::int64_t> three{7, 12, 548};
    assert(drawn(three, 0) == 7 && drawn(three, 1) == 12 && drawn(three, 2) == 548 && drawn(three, 3) == 7 &&
           drawn(three, 0xFFFFFFFFFFFFFFFFull) == three[0xFFFFFFFFFFFFFFFFull % 3]);
    assert(!drawn({}, 5));
}
