#include "site_ledger.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    namespace ledger = doujin::site_ledger;
    using ledger::Request;

    // What a request to the site is, from how it is made.
    assert(ledger::kind("POST", "https://doujinstyle.com/") == "lookup");
    assert(ledger::kind("GET", "https://doujinstyle.com/?p=page&type=1&id=31795") == "release page");
    assert(ledger::kind("GET", "https://doujinstyle.com/?p=home&page=3") == "list page");
    assert(ledger::kind("GET", "https://doujinstyle.com/?p=search&source=1&type=blanket&result=C89&page=0") == "list page");
    assert(ledger::kind("GET", "https://doujinstyle.com/?p=random") == "list page");
    assert(ledger::kind("GET", "https://doujinstyle.com/thumbs/31795.jpg") == "picture");
    assert(ledger::kind("GET", "https://doujinstyle.com/covers/31795.png") == "picture");
    assert(ledger::kind("GET", "https://doujinstyle.com/?p=guides") == "other");

    // One request is one line, and reads back as it was written. The address is kept without its origin; a tab or a
    // line break in it cannot break the line.
    const Request one{1'766'000'000'123, 340, "worker", 4242, "lookup", "POST", 200, 0, 5120, "/"};
    const auto text = ledger::line(one);
    assert(text == "1766000000123\t340\tworker\t4242\tlookup\tPOST\t200\t0\t5120\t/\n");
    assert(ledger::read(text.substr(0, text.size() - 1)) == one);
    assert(!ledger::read("") && !ledger::read("not a line") && !ledger::read("1\t2\tworker"));
    Request odd = one;
    odd.target = "/?p=search&result=a\tb\nc";
    const auto cleaned = ledger::read(ledger::line(odd).substr(0, ledger::line(odd).size() - 1));
    assert(cleaned && cleaned->target == "/?p=search&result=a b c");
    assert(ledger::target("https://doujinstyle.com/?p=home&page=3") == "/?p=home&page=3");
    assert(ledger::target("https://doujinstyle.com") == "/");

    // Whether a request opened a connection of its own, and how many cookies the site set with its answer (never
    // what they were), are kept when they are known. A line written before these existed still reads.
    {
        Request fresh = one;
        fresh.opened_connection = 1;
        fresh.cookies_set = 2;
        const auto written = ledger::line(fresh);
        assert(written == "1766000000123\t340\tworker\t4242\tlookup\tPOST\t200\t0\t5120\t/\t1\t2\n");
        assert(ledger::read(written.substr(0, written.size() - 1)) == fresh);
        const auto old = ledger::read("1766000000123\t340\tworker\t4242\tlookup\tPOST\t200\t0\t5120\t/");
        assert(old && old->opened_connection == -1 && old->cookies_set == -1);
        std::vector<Request> some;
        some.reserve(6);
        for (int at = 0; at < 6; ++at) {
            auto request = one;
            request.started = 5'000'000 + at * 20'000;
            request.opened_connection = at < 4 ? 1 : 0;
            some.push_back(request);
        }
        const auto told = ledger::summarise(some);
        assert(told.connections == 4 && told.most_connections_in.at(60) == 3 && told.most_connections_in.at(600) == 4);
        assert(ledger::report(told).find("connections opened: 4") != std::string::npos);
    }

    // Lines are added to the end of a file, from as many writers as there are.
    const auto folder = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
    const auto file = folder / "site-ledger-test.tsv";
    std::filesystem::remove(file);
    ledger::append(file, one);
    ledger::append(file, odd);
    {
        std::ifstream in(file, std::ios::binary);
        const std::string kept((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(kept == ledger::line(one) + ledger::line(odd));
    }

    // What happened, for looking back after the site stops answering. Twenty lookups one second apart, three of
    // them overlapping, then a page, then three requests the site dropped.
    std::vector<Request> history;
    history.reserve(24);
    for (int at = 0; at < 20; ++at)
        history.push_back({1'000'000 + at * 1000, at < 3 ? 2500 : 300, "worker", 1, "lookup", "POST", 200, 0, 100, "/"});
    history.push_back({1'030'000, 200, "player", 2, "list page", "GET", 200, 0, 70000, "/?p=home&page=3"});
    for (int at = 0; at < 3; ++at)
        history.push_back({1'100'000 + at * 500, 50, "worker", 1, "lookup", "POST", 0, 12030, 0, "/"});
    const auto seen = ledger::summarise(history);
    assert(seen.requests == 24 && seen.refused == 3);
    assert(seen.by_kind.at("lookup") == 23 && seen.by_kind.at("list page") == 1);
    assert(seen.most_at_once == 3);                    // the first three overlap
    assert(seen.most_in.at(1) == 2);                   // any one second: the two refusals half a second apart
    assert(seen.most_in.at(10) == 10 && seen.most_in.at(60) == 21 && seen.most_in.at(3600) == 24);
    assert(seen.first_refused == 1'100'000);
    assert(seen.before_first_refusal.at(60) == 0 && seen.before_first_refusal.at(600) == 21);
    assert(seen.first == 1'000'000 && seen.last == 1'101'000);

    // Nothing recorded.
    const auto empty = ledger::summarise({});
    assert(empty.requests == 0 && empty.most_at_once == 0 && empty.first_refused == 0);

    // The report is plain lines a person can read.
    const auto report = ledger::report(seen);
    assert(report.find("requests: 24") != report.npos && report.find("refused: 3") != report.npos);
    assert(report.find("most at once: 3") != report.npos && report.find("lookup: 23") != report.npos);
}
