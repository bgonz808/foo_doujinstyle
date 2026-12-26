#include "catalog_search_frontend.hpp"
#include <cassert>
#include <algorithm>
#include <set>
#include <string>
#include <vector>


int main() {
    using namespace doujin::search_frontend;
    const auto escaped = record(nlohmann::ordered_json{{"id", 52}, {"album", "Japanese\talbum\nname"},
        {"artist", "artist"}, {"tags", nlohmann::ordered_json::array({"C100", "M3-2026"})},
        {"technical", {{"advertised_format", "WAV"}}}}, "2026/11/23");
    assert(escaped.front() == '\x1e');
    assert(escaped.find("Japanese album name") != std::string::npos);
    assert(std::count(escaped.begin(), escaped.end(), '\t') == 7);
    assert(escaped.find("C100\x1fM3-2026") != std::string::npos);
    assert(printable_size(0) == "0 B");
    assert(printable_size(1024) == "1.00 KiB");

    Options options;
    options.db = "fixture.sqlite";
    options.output = "/tmp/fixture";
    options.root = "fixture-key";
    options.query = "tag:m3";
    options.result_rows = true;
    const nlohmann::ordered_json row{{"id", 52}, {"album", "Fixture album"},
                   {"artist", "Artist"}, {"tags", nlohmann::ordered_json::array({"C100"})}};
    nlohmann::ordered_json batch{{"releases", nlohmann::ordered_json::array({row})}, {"rows_on_page", 1},
               {"total_results", 1}, {"cache_hit", false},
               {"more", false}, {"site_icon", nullptr}};
    nlohmann::ordered_json page{{"kind", "search_page"}, {"page", 1}, {"batch", batch},
              {"ui_dates", {{"52", "2026/11/23"}}}};
    const nlohmann::ordered_json ref = nlohmann::ordered_json::array({52, "52-012345678901234567890123.djt", true});
    std::vector<std::string> output;
    std::set<std::string> calls;
    int publishes = 0;
    auto submit = [&](nlohmann::ordered_json cmd, const std::function<void(const nlohmann::ordered_json&)>& event) -> nlohmann::ordered_json {
        assert(cmd.at("db") == "fixture.sqlite");
        const auto op = cmd.at("operation").get<std::string>();
        calls.insert(op);
        if (op == "site_search_job") {
            assert(cmd.at("stream_events") == true);
            assert(cmd.at("query") == "tag:m3");
            event(page);
            return {{"pages", nlohmann::ordered_json::array({batch})}, {"late_error", ""}};
        }
        if (op == "publish_many") {
            assert(cmd.at("ids") == nlohmann::ordered_json::array({52}));
            ++publishes;
            return {{"references", 1}, {"written", publishes == 1 ? 1 : 0},
                    {"notifications", nlohmann::ordered_json::array({ref})}};
        }
        if (op == "catalog_index_dispatch") {
            nlohmann::ordered_json offer{{"id", 52}, {"had_observation", false},
                       {"offers", nlohmann::ordered_json::array()}, {"statuses", nlohmann::ordered_json::array()},
                       {"error", nullptr}};
            event(offer);
            return {{"events", nlohmann::ordered_json::array({offer})}, {"archives", nlohmann::ordered_json::array()},
                    {"offers_count", 1}, {"initial_archives_count", 0},
                    {"cancelled", false}, {"rate_limited", false}};
        }
        throw std::runtime_error("Unexpected operation");
    };
    auto emit = [&](std::string text) { output.push_back(std::move(text)); };
    const auto totals = run(options, submit, emit,
        [&](std::int64_t) -> nlohmann::ordered_json { return row; },  // NOLINT(performance-no-automatic-move): lambdas don't move captures
        [&](std::int64_t, const std::string&) {},
        [&](std::int64_t, const std::string&) {});
    assert(totals.listings == 1 && totals.references_written == 1);
    assert(totals.releases_with_tracks == 1);
    assert(totals.archives_attempted == 0);
    assert(publishes == 2);
    assert(calls == std::set<std::string>({"site_search_job", "publish_many", "catalog_index_dispatch"}));
    assert(std::any_of(output.begin(), output.end(), [](const auto& line) {
        return line.starts_with("\x1e" "52\tFixture album");
    }));
    assert(std::find(output.begin(), output.end(),
        "Page 1  •  1 results of 1 matches  •  saved by catalog") != output.end());
    // Progress: "\x16" page, tab, pages expected (0 unknown), tab, how many the site has in all (empty unknown).
    assert(std::find(output.begin(), output.end(), std::string("\x16") + "1\t1\t1") != output.end());
    assert(std::find(output.begin(), output.end(),
        "  52   Offer response committed") != output.end());
    assert(std::find(output.begin(), output.end(),
        "Already indexed: 1 track references (1 written).") != output.end());
    assert(std::count_if(output.begin(), output.end(), [](const auto& line) {
        return line.starts_with("\x1c" "52\t");
    }) == 1);

    // A release is published when its archive is indexed, not when the whole batch is: the archive step is told
    // where to publish, and the references it reports are passed on at once.
    {
        std::vector<std::string> lines;
        int published = 0;
        bool reported_early = false;
        const nlohmann::ordered_json job{{"release_id", 52}};
        const nlohmann::ordered_json unchanged = nlohmann::ordered_json::array({52, "52-012345678901234567890123.djt", false});
        auto indexing = [&](nlohmann::ordered_json cmd, const std::function<void(const nlohmann::ordered_json&)>& event) -> nlohmann::ordered_json {
            const auto op = cmd.at("operation").get<std::string>();
            if (op == "site_search_job") {
                event(page);
                return {{"pages", nlohmann::ordered_json::array({batch})}, {"late_error", ""}};
            }
            if (op == "publish_many") {
                const bool first = !published++;
                return {{"references", first ? 0 : 1}, {"written", 0},
                        {"notifications", first ? nlohmann::ordered_json::array() : nlohmann::ordered_json::array({unchanged})}};
            }
            if (op == "catalog_index_dispatch")
                return {{"events", nlohmann::ordered_json::array()}, {"archives", nlohmann::ordered_json::array({job})},
                        {"offers_count", 0}, {"initial_archives_count", 1}, {"cancelled", false}, {"rate_limited", false}};
            if (op == "catalog_archive_dispatch") {
                assert((cmd.at("publish") == nlohmann::ordered_json{{"output", "/tmp/fixture"}, {"root", "fixture-key"}}));
                nlohmann::ordered_json done{{"id", 7}, {"ids", nlohmann::ordered_json::array({52})}, {"ok", true},
                    {"format", "zip"}, {"audio_members", 1}, {"archive_http", {{"body_bytes", 100}}}};
                auto streamed = done;
                streamed["published"] = nlohmann::ordered_json::array({ref});
                event(streamed);
                reported_early = std::count(lines.begin(), lines.end(), "\x1c" "52\t52-012345678901234567890123.djt") == 1;
                return {{"events", nlohmann::ordered_json::array({done})}, {"attempted", 1}, {"selected", 1},
                        {"cancelled", false}, {"rate_limited", false}};
            }
            throw std::runtime_error("Unexpected operation");
        };
        const auto indexed = run(options, indexing, [&](std::string text) { lines.push_back(std::move(text)); },
            [&](std::int64_t) -> nlohmann::ordered_json { return row; },  // NOLINT(performance-no-automatic-move): lambdas don't move captures
            [&](std::int64_t, const std::string&) {},
            [&](std::int64_t, const std::string&) {});
        assert(reported_early);
        assert(indexed.archives_indexed == 1 && indexed.references_written == 1 && indexed.releases_with_tracks == 1);
        assert(std::count_if(lines.begin(), lines.end(), [](const auto& line) { return line.starts_with("\x1c"); }) == 1);
        assert(std::count_if(lines.begin(), lines.end(), [](const auto& line) { return line.starts_with("\x19"); }) == 1);
    }

    // Under the queue one operation does the lookups and the archive reads side by side; each event is passed on as
    // it arrives, and a release's references are reported with its archive.
    {
        Options queued = options;
        queued.queue = true;
        std::vector<std::string> lines;
        int published = 0;
        const nlohmann::ordered_json offer{{"id", 52}, {"had_observation", false},
            {"offers", nlohmann::ordered_json::array({nlohmann::ordered_json::array()})},
            {"statuses", nlohmann::ordered_json::array({"Found www.mediafire.com offer"})}, {"error", nullptr}};
        const nlohmann::ordered_json archive{{"id", 7}, {"ids", nlohmann::ordered_json::array({52})}, {"ok", true},
            {"format", "zip"}, {"audio_members", 1}, {"archive_http", {{"body_bytes", 100}}}};
        const nlohmann::ordered_json unchanged = nlohmann::ordered_json::array({52, "52-012345678901234567890123.djt", false});
        std::vector<std::string> operations;
        auto indexing = [&](nlohmann::ordered_json cmd, const std::function<void(const nlohmann::ordered_json&)>& event) -> nlohmann::ordered_json {
            const auto op = cmd.at("operation").get<std::string>();
            operations.push_back(op);
            if (op == "site_search_job") {
                event(page);
                return {{"pages", nlohmann::ordered_json::array({batch})}, {"late_error", ""}};
            }
            if (op == "publish_many") {
                const bool first = !published++;
                return {{"references", first ? 0 : 1}, {"written", 0},
                        {"notifications", first ? nlohmann::ordered_json::array() : nlohmann::ordered_json::array({unchanged})}};
            }
            if (op == "catalog_queue_dispatch") {
                assert(cmd.at("ids") == nlohmann::ordered_json::array({52}));
                assert((cmd.at("publish") == nlohmann::ordered_json{{"output", "/tmp/fixture"}, {"root", "fixture-key"}}));
                assert(cmd.at("site_slots") == 1);   // lookups one at a time: one visitor
                event({{"kind", "offer"}, {"event", offer}});
                assert(std::count(lines.begin(), lines.end(), "  52   Found www.mediafire.com offer") == 1);
                auto streamed = archive;
                streamed["published"] = nlohmann::ordered_json::array({ref});
                event({{"kind", "archive"}, {"event", streamed}});
                assert(std::count(lines.begin(), lines.end(), "\x1c" "52\t52-012345678901234567890123.djt") == 1);
                return {{"offers", nlohmann::ordered_json::array({offer})}, {"archives", nlohmann::ordered_json::array({archive})},
                        {"cancelled", false}, {"rate_limited", false}, {"moved_aside", 0}, {"unfinished", 0}};
            }
            throw std::runtime_error("Unexpected operation");
        };
        const auto indexed = run(queued, indexing, [&](std::string text) { lines.push_back(std::move(text)); },
            [&](std::int64_t) -> nlohmann::ordered_json { return row; },  // NOLINT(performance-no-automatic-move): lambdas don't move captures
            [&](std::int64_t, const std::string&) {},
            [&](std::int64_t, const std::string&) {});
        assert((operations == std::vector<std::string>{"site_search_job", "publish_many", "catalog_queue_dispatch", "publish_many"}));
        assert(indexed.archives_indexed == 1 && indexed.references_written == 1 && indexed.releases_with_tracks == 1);
        assert(std::count_if(lines.begin(), lines.end(), [](const auto& line) { return line.starts_with("\x1c"); }) == 1);
    }

    // Pages first: the worker is asked to read release pages ahead of the lookups, each kind under its own
    // allowance, and what a page says is shown as soon as it is read, before the release's download link is known.
    {
        Options first = options;
        first.queue = true;
        first.pages_first = true;
        first.page_allowance = "100,1,0.25";
        first.lookup_reserve = 5;
        first.site_jitter = 0.2;
        first.outcomes = true;   // and why a release that ended without tracks has none
        bool outcomes_asked = false;
        std::vector<std::string> lines;
        int published = 0;
        std::size_t shown_by_page = 0;
        const nlohmann::ordered_json offer{{"id", 52}, {"had_observation", false},
            {"offers", nlohmann::ordered_json::array({nlohmann::ordered_json::array()})},
            {"statuses", nlohmann::ordered_json::array({"Found www.mediafire.com offer"})}, {"error", nullptr}};
        auto indexing = [&](nlohmann::ordered_json cmd, const std::function<void(const nlohmann::ordered_json&)>& event) -> nlohmann::ordered_json {
            const auto op = cmd.at("operation").get<std::string>();
            if (op == "site_search_job") {
                // The list page says where it was: each of its releases' pages is read as coming from there.
                auto listed = batch;
                listed["url"] = "https://doujinstyle.com/?p=search&source=1&type=blanket&result=m3&page=0";
                auto listed_page = page;
                listed_page["batch"] = listed;
                event(listed_page);
                return {{"pages", nlohmann::ordered_json::array({listed})}, {"late_error", ""}};
            }
            if (op == "publish_many") {
                ++published;
                return {{"references", 0}, {"written", 0}, {"notifications", nlohmann::ordered_json::array()}};
            }
            if (op == "catalog_queue_dispatch") {
                assert(cmd.value("pages_first", false) && cmd.at("page_allowance") == "100,1,0.25");
                assert(cmd.at("lookup_reserve") == 5 && cmd.at("site_jitter") == 0.2);
                assert((cmd.at("page_referrers") == nlohmann::ordered_json{
                    {"52", "https://doujinstyle.com/?p=search&source=1&type=blanket&result=m3&page=0"}}));
                const auto before = lines.size();
                event({{"kind", "page"}, {"event", {{"id", 52}, {"had_observation", true}, {"error", nullptr}}}});
                shown_by_page = lines.size() - before;
                bool refused = false;
                try {
                    event({{"kind", "page"}, {"event", {{"id", 53}, {"had_observation", true}, {"error", nullptr}}}});
                } catch (const std::runtime_error&) { refused = true; }
                assert(refused);   // a page of a release that was not asked for
                event({{"kind", "offer"}, {"event", offer}});
                return {{"offers", nlohmann::ordered_json::array({offer})}, {"archives", nlohmann::ordered_json::array()},
                        {"pages", nlohmann::ordered_json::array()}, {"cancelled", false}, {"rate_limited", false},
                        {"moved_aside", 0}, {"unfinished", 0}};
            }
            if (op == "release_outcomes") {
                outcomes_asked = true;
                assert(cmd.at("ids") == nlohmann::ordered_json::array({52}));
                return {{"outcomes", nlohmann::ordered_json::array({"\x1f" "52\tgone\tits archive is a 7z, which cannot be read"})}};
            }
            throw std::runtime_error("Unexpected operation");
        };
        (void)run(first, indexing, [&](std::string text) { lines.push_back(std::move(text)); },
            [&](std::int64_t) -> nlohmann::ordered_json { return row; },  // NOLINT(performance-no-automatic-move): lambdas don't move captures
            [&](std::int64_t, const std::string&) {},
            [&](std::int64_t, const std::string&) {});
        assert(shown_by_page == 1 && published == 2);
        assert(outcomes_asked && lines.back() == "\x1f" "52\tgone\tits archive is a 7z, which cannot be read");
    }

    auto broken = submit;
    bool rejected = false;
    try {
        Options invalid = options;
        invalid.pages = 4;
        (void)run(invalid, broken, emit, [&](std::int64_t) -> nlohmann::ordered_json { return row; },  // NOLINT(performance-no-automatic-move): lambdas don't move captures
                  [&](std::int64_t, const std::string&) {}, [&](std::int64_t, const std::string&) {});
    } catch (const std::runtime_error&) { rejected = true; }
    assert(rejected);
}
