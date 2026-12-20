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

    // What the row says: a mark for the state, then the album; the address while nothing is known of it yet.
    assert(entry::symbol(entry::State::waiting) != entry::symbol(entry::State::indexing));
    assert(entry::symbol(entry::State::indexing) != entry::symbol(entry::State::retry));
    assert(!entry::symbol(entry::State::waiting).empty());
    assert(entry::title(entry::State::waiting, "Ruthless Fear", release) == std::string(entry::symbol(entry::State::waiting)) + " Ruthless Fear");
    assert(entry::title(entry::State::indexing, "", release) == std::string(entry::symbol(entry::State::indexing)) + " " + release);
    assert(entry::title(entry::State::retry, "A\nB", release) == std::string(entry::symbol(entry::State::retry)) + " A B");

    // A release can be ready before its entry is on a playlist (the player adds what was dropped a little later):
    // its references are held for the entry's arrival, once, and only for a short while, so that an entry brought
    // back much later (an undo) is left as it is.
    {
        using Clock = std::chrono::steady_clock;
        const Clock::time_point start{};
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
}
