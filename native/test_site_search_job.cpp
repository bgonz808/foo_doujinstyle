// Depaginated searches: referral trail, provenance, cache, pruning and page caps.
#include "site_catalog.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;

// `total` below zero: a page that states no total (the random page).
static std::string results(int first_id, int count, int total) {
    std::string html = total < 0 ? std::string() : "<mainbar>Total Results Found: " + std::to_string(total) + "</mainbar>";
    for (int i = 0; i < count; ++i)
        html += "<div class='gridBox'><div class='gridDetails'><a href='/?p=page&amp;type=1&amp;id=" +
                std::to_string(first_id + i) + "'>Release " + std::to_string(first_id + i) + "</a></div></div>";
    return html;
}

int main() {
    using namespace doujin::discovery;
    const auto filename = fs::temp_directory_path() /
        ("dj-search-job-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".db");
    try {
        auto db = doujin::connect(filename.string(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        doujin::execute(db.get(), catalog_schema);
        // 45 results: pages of 20, 20 and 5.
        std::vector<std::tuple<std::string, std::string, std::string>> asked;  // url, referrer, policy
        const auto fetch = [&](const std::string& url, const std::string& referrer, const std::string& policy) {
            asked.emplace_back(url, referrer, policy);
            const auto page = std::stoi(std::string(parameter(url, "page")));
            return std::pair{results(1000 + page * 20, page < 2 ? 20 : 5, 45),
                             std::string("strict-origin-when-cross-origin")};
        };
        static_assert(search_page_limit == 250);
        const auto all = search_job(db.get(), 100, nlohmann::ordered_json{{"query", "touhou"}, {"pages", search_page_limit}}, fetch);
        assert(all.at("pages").size() == 3 && asked.size() == 3);
        std::size_t listed = 0;
        for (const auto& page : all.at("pages")) listed += page.at("releases").size();
        assert(listed == 45);
        // The referral trail: home, then each page from the one before, under its policy.
        assert(std::get<1>(asked[0]) == std::string(origin) + "/" && std::get<2>(asked[0]).empty());
        assert(std::get<1>(asked[1]) == std::get<0>(asked[0]) &&
               std::get<2>(asked[1]) == "strict-origin-when-cross-origin");
        assert(std::get<1>(asked[2]) == std::get<0>(asked[1]));
        assert(parameter(std::get<0>(asked[2]), "page") == "2");

        // Provenance with each fetched page.
        const auto provenance = [&](const std::string& url) {
            auto row = doujin::query(db.get(),
                "SELECT fetched, referrer, parser, body_bytes, status, wire_bytes, elapsed_us, protocol "
                "FROM page_fetches WHERE url=?", {url});
            assert(doujin::next(row.get()));
            return nlohmann::ordered_json{{"fetched", sqlite3_column_int64(row.get(), 0)}, {"referrer", doujin::string_column(row.get(), 1)},
                        {"parser", sqlite3_column_int(row.get(), 2)}, {"body_bytes", sqlite3_column_int64(row.get(), 3)},
                        {"status", sqlite3_column_type(row.get(), 4) == SQLITE_NULL ? nlohmann::ordered_json() : nlohmann::ordered_json(sqlite3_column_int(row.get(), 4))},
                        {"wire_bytes", sqlite3_column_type(row.get(), 5) == SQLITE_NULL ? nlohmann::ordered_json() : nlohmann::ordered_json(sqlite3_column_int64(row.get(), 5))},
                        {"elapsed_us", sqlite3_column_type(row.get(), 6) == SQLITE_NULL ? nlohmann::ordered_json() : nlohmann::ordered_json(sqlite3_column_int64(row.get(), 6))},
                        {"protocol", sqlite3_column_type(row.get(), 7) == SQLITE_NULL ? nlohmann::ordered_json() : nlohmann::ordered_json(doujin::string_column(row.get(), 7))}};
        };
        const auto second = provenance(std::get<0>(asked[1]));
        assert(second.at("fetched") == 100 && second.at("referrer") == std::get<0>(asked[0]));
        assert(second.at("parser") == listing_parser && second.at("body_bytes") == results(1020, 20, 45).size());
        assert(second.at("status").is_null() && second.at("protocol").is_null());  // a fixture measures nothing

        // Within ten minutes the same pages come from the catalog: no requests, provenance unchanged.
        const auto second_url = std::get<0>(asked[1]);
        asked.clear();
        const auto again = search_job(db.get(), 200, nlohmann::ordered_json{{"query", "touhou"}, {"pages", search_page_limit}}, fetch);
        assert(again.at("pages").size() == 3 && asked.empty());
        assert(provenance(second_url).at("fetched") == 100);

        // A fetch that measured its transfer records it all.
        const auto measured = [&](const std::string& url, const std::string& referrer, const std::string& policy) {
            asked.emplace_back(url, referrer, policy);
            return PageFetch{results(2000, 3, 3), "no-referrer",
                             nlohmann::ordered_json{{"status", 200}, {"wire_bytes", 900}, {"elapsed_us", 1234}, {"protocol", "HTTP/2"}}};
        };
        (void)search_job(db.get(), 250, nlohmann::ordered_json{{"query", "ambient"}, {"pages", 1}}, measured);
        const auto full = provenance(std::get<0>(asked.back()));
        assert(full.at("status") == 200 && full.at("wire_bytes") == 900 && full.at("elapsed_us") == 1234 &&
               full.at("protocol") == "HTTP/2" && full.at("body_bytes") == results(2000, 3, 3).size());

        // Stale search pages are pruned with their provenance; other cached pages stay.
        const auto old_search = std::string(origin) + "/?p=search&source=1&type=blanket&result=old&page=0";
        const auto old_chart = std::string(origin) + "/?p=home&page=3";
        doujin::write(db.get(), "INSERT INTO pages VALUES (?,?,?)", {old_search, "{}", 1});
        doujin::write(db.get(), "INSERT INTO pages VALUES (?,?,?)", {old_chart, "{}", 1});
        doujin::write(db.get(), "INSERT INTO page_fetches(url, fetched) VALUES (?,?)", {old_search, 1});
        (void)search_job(db.get(), 1 + page_keep_seconds + 1, nlohmann::ordered_json{{"query", "touhou"}, {"pages", 1}}, fetch);
        const auto count = [&](const char* sql, const std::string& url) {
            auto row = doujin::query(db.get(), sql, {url});
            doujin::next(row.get());
            return sqlite3_column_int(row.get(), 0);
        };
        assert(count("SELECT count(*) FROM pages WHERE url=?", old_search) == 0);
        assert(count("SELECT count(*) FROM page_fetches WHERE url=?", old_search) == 0);
        assert(count("SELECT count(*) FROM pages WHERE url=?", old_chart) == 1);
        assert(page_keep_seconds == std::chrono::seconds{std::chrono::days{30}}.count());

        // A cap stops early.
        asked.clear();
        const auto capped = search_job(db.get(), 300,
            nlohmann::ordered_json{{"query", "touhou"}, {"pages", 1}, {"refresh", true}}, fetch);
        assert(capped.at("pages").size() == 1 && asked.size() == 1);

        // Outside 1..250 pages is refused.
        for (const int pages : {0, 251}) {
            bool refused = false;
            try {
                (void)search_job(db.get(), 400, nlohmann::ordered_json{{"query", "touhou"}, {"pages", pages}}, fetch);
            } catch (const std::runtime_error&) {
                refused = true;
            }
            assert(refused);
        }
        // The query may be one of the site's own addresses (site_links.hpp). A search's address is that search,
        // from the page it names.
        {
            std::vector<std::string> urls;
            const auto serve = [&](const std::string& url, const std::string&, const std::string&) {
                urls.push_back(url);
                return std::pair{results(3000, 20, 45), std::string{}};
            };
            const auto found = search_job(db.get(), 5000, nlohmann::ordered_json{
                {"query", "https://doujinstyle.com/?p=search&source=1&type=tags&result=J-Core&page=1"}, {"pages", 1}}, serve);
            assert(urls == std::vector<std::string>{search_url("tags", "J-Core", 1)});
            assert(found.at("pages").size() == 1 && found.at("pages").at(0).at("releases").size() == 20);
        }
        // The page of random releases: a new draw every time, never answered from the catalog; more pages are
        // more draws, and a release drawn twice is listed once.
        {
            std::vector<std::pair<std::string, std::string>> draws_asked;  // url, referrer
            int draws = 0;
            const auto serve = [&](const std::string& url, const std::string& referrer, const std::string&) {
                draws_asked.emplace_back(url, referrer);
                return std::pair{results(draws++ % 2 == 0 ? 7000 : 7010, 20, -1), std::string{}};
            };
            const auto drawn = search_job(db.get(), 6000, nlohmann::ordered_json{{"query", " doujinstyle.com/?p=random "}, {"pages", 2}}, serve);
            assert(draws_asked.size() == 2 && draws_asked[0].first == random_url() && draws_asked[1].first == random_url());
            assert(draws_asked[0].second == std::string(origin) + "/" && draws_asked[1].second == random_url());
            assert(drawn.at("pages").size() == 2);
            assert(drawn.at("pages").at(0).at("releases").size() == 20 && drawn.at("pages").at(1).at("releases").size() == 10);
            draws_asked.clear();
            (void)search_job(db.get(), 6001, nlohmann::ordered_json{{"query", "https://doujinstyle.com/?p=random"}, {"pages", 1}}, serve);
            assert(draws_asked.size() == 1);
        }
        // A page of the listing by its address, and the pages after it.
        {
            std::vector<std::string> urls;
            const auto serve = [&](const std::string& url, const std::string&, const std::string&) {
                urls.push_back(url);
                return std::pair{results(9000 + 20 * static_cast<int>(urls.size()), 20, -1), std::string{}};
            };
            (void)search_job(db.get(), 7000, nlohmann::ordered_json{{"query", "https://doujinstyle.com/?p=home&page=1514"}, {"pages", 2}}, serve);
            assert((urls == std::vector<std::string>{listing_url(1514), listing_url(1515)}));
        }
        // Page events count from one wherever the address starts: the reader of them checks they arrive in order.
        {
            int served = 0;
            const auto serve = [&](const std::string&, const std::string&, const std::string&) {
                return std::pair{results(9500 + 20 * ++served, 20, -1), std::string{}};
            };
            std::vector<int> told;
            (void)search_job(db.get(), 7500, nlohmann::ordered_json{{"query", "https://doujinstyle.com/?p=home&page=700"},
                {"pages", 2}, {"stream_events", true}, {"refresh", true}}, serve,
                [&](const nlohmann::ordered_json& event) { told.push_back(event.at("page").get<int>()); });
            assert((told == std::vector<int>{1, 2}));
        }
        // One release's page is a list of that one release, read from its own page.
        {
            std::vector<std::string> urls;
            const auto serve = [&](const std::string& url, const std::string&, const std::string&) {
                urls.push_back(url);
                return std::pair{std::string("<mainbar><h2>Album Five</h2><span class='pageSpan1'>Artist:</span>"
                                             "<span class='pageSpan2'>Someone</span></mainbar>"), std::string{}};
            };
            const nlohmann::ordered_json ask{{"query", "https://doujinstyle.com/?p=page&type=1&id=5"}, {"pages", 3}};
            const auto one = search_job(db.get(), 8000, ask, serve);
            assert(urls == std::vector<std::string>{release_url(5)});
            assert(one.at("pages").size() == 1 && one.at("pages").at(0).at("releases").size() == 1);
            const auto& row = one.at("pages").at(0).at("releases").at(0);
            assert(row.at("id") == 5 && row.at("album") == "Album Five" && row.at("artist") == "Someone");
            assert(doujin::document(db.get(), "SELECT listing FROM releases WHERE id=?", 5).at("album") == "Album Five");
            // Soon after, the catalog answers; asked to refresh, the page is read again.
            (void)search_job(db.get(), 8001, ask, serve);
            assert(urls.size() == 1);
            auto refreshed = ask;
            refreshed["refresh"] = true;
            (void)search_job(db.get(), 8002, refreshed, serve);
            assert(urls.size() == 2);
        }
    } catch (...) {
        fs::remove(filename);
        throw;
    }
    fs::remove(filename);
}
