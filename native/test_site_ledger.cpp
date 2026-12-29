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

    // The site answering that too much was asked is a refusal too.
    {
        std::vector<ledger::Request> some;
        some.reserve(5);
        for (int at = 0; at < 5; ++at)
            some.push_back({2'000'000 + at * 200, 50, "worker", 1, "release page", "GET", at == 4 ? 429 : 200, 0, 100, "/"});
        const auto told = ledger::summarise(some);
        assert(told.refused == 1 && told.first_refused == 2'000'800 && told.before_first_refusal.at(60) == 4);
    }

    // Nothing recorded.
    const auto empty = ledger::summarise({});
    assert(empty.requests == 0 && empty.most_at_once == 0 && empty.first_refused == 0);

    // The report is plain lines a person can read.
    const auto report = ledger::report(seen);
    assert(report.find("requests: 24") != report.npos && report.find("refused: 3") != report.npos);
    assert(report.find("most at once: 3") != report.npos && report.find("lookup: 23") != report.npos);

    // A row also says whether the request named the page it came from; rows written before that do not say.
    {
        ledger::Request named;
        named.started = 5;
        named.who = "worker";
        named.kind = "picture";
        named.method = "GET";
        named.status = 304;
        named.target = "/thumbs/5.jpg";
        named.opened_connection = 0;
        named.cookies_set = 0;
        named.referer = 1;
        auto written = ledger::line(named);
        written.pop_back();
        assert(ledger::read(written) == named);
        const auto older = ledger::read("5\t0\tworker\t0\tpicture\tGET\t200\t0\t0\t/thumbs/5.jpg\t0\t0");
        assert(older && older->referer == -1);
    }

    // The report sets what was asked beside how it was asked and what was spared: requests that named their page,
    // answers of "not modified", what was not asked because it was already known, and where the site jobs' time went.
    {
        const auto request = [](const char* kind, int status, int referer, std::int64_t bytes) {
            ledger::Request made;
            made.started = 1000;
            made.who = "worker";
            made.kind = kind;
            made.method = std::string(kind) == "lookup" ? "POST" : "GET";
            made.status = status;
            made.bytes = bytes;
            made.target = "/";
            made.opened_connection = 0;
            made.cookies_set = 0;
            made.referer = referer;
            return made;
        };
        std::vector<ledger::Request> mixed{request("list page", 200, 0, 9000), request("picture", 200, 1, 30000),
            request("picture", 304, 1, 0), request("release page", 200, 1, 12000), request("lookup", 302, 1, 0),
            ledger::job(true, 5, 1000, 0.3, 0.2, 0.1, 0.004, 0.001), ledger::job(false, 5, 2000, 0.9, 0.5, 0.04, 0.007, 0.002),
            ledger::not_asked(3000, "picture still fresh"), ledger::not_asked(3000, "picture still fresh"),
            ledger::not_asked(3000, "page kept")};
        const auto counted = ledger::summarise(mixed);
        assert(counted.requests == 5 && counted.by_kind.at("picture") == 2 && !counted.by_kind.contains("page job"));
        assert(counted.not_modified == 1 && counted.named_page == 4 && counted.named_no_page == 1 && counted.bytes == 51000);
        assert(counted.jobs.at("page job").count == 1 && counted.jobs.at("page job").waited == 300 && counted.jobs.at("page job").allowance == 200);
        assert(counted.jobs.at("lookup job").ran == 40 && counted.jobs.at("lookup job").saved == 7 && counted.jobs.at("lookup job").told == 2);
        assert(counted.not_asked.at("picture still fresh") == 2 && counted.not_asked.at("page kept") == 1);
        const auto said = ledger::report(counted);
        for (const char* expected : {"requests: 5", "answered not modified: 1", "named the page they came from: 4, did not: 1",
                                     "bytes received: 51000", "not asked, picture still fresh: 2", "not asked, page kept: 1",
                                     "lookup job: 1, waited 900 ms in all, of which allowance 500 ms; ran 40 ms; saved in 7 ms; told in 2 ms"})
            assert(said.find(expected) != said.npos);
    }
}
