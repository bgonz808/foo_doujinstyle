// Depaginated searches (owner decisions 2026-12-05): every page of a query by default - a cap of 1, 5
// or 20 pages when asked, and a 250-page safety stop - each page fetched as someone clicking "next"
// would: referred by the page before it, under that page's referrer policy; page 1 referred by the
// site's home page, as a search typed there. Pages already fetched within ten minutes come from the
// catalog with no request at all.
#include "site_catalog.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <string>
#include <tuple>
#include <vector>

using doujin::Json;
namespace fs = std::filesystem;

static std::string results(int first_id, int count, int total) {
    std::string html = "<mainbar>Total Results Found: " + std::to_string(total) + "</mainbar>";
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
        const auto all = search_job(db.get(), 100, Json{{"query", "touhou"}, {"pages", search_page_limit}}, fetch);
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

        // Provenance with each fetched page (owner decisions 2026-12-05), in its own table: when,
        // which referrer was sent, which parser read it, the body's size - plus what the transport
        // measured, when the fetch reports it.
        const auto provenance = [&](const std::string& url) {
            auto row = doujin::query(db.get(),
                "SELECT fetched, referrer, parser, body_bytes, status, wire_bytes, elapsed_us, protocol "
                "FROM page_fetches WHERE url=?", {url});
            assert(doujin::next(row.get()));
            return Json{{"fetched", sqlite3_column_int64(row.get(), 0)}, {"referrer", doujin::string_column(row.get(), 1)},
                        {"parser", sqlite3_column_int(row.get(), 2)}, {"body_bytes", sqlite3_column_int64(row.get(), 3)},
                        {"status", sqlite3_column_type(row.get(), 4) == SQLITE_NULL ? Json() : Json(sqlite3_column_int(row.get(), 4))},
                        {"wire_bytes", sqlite3_column_type(row.get(), 5) == SQLITE_NULL ? Json() : Json(sqlite3_column_int64(row.get(), 5))},
                        {"elapsed_us", sqlite3_column_type(row.get(), 6) == SQLITE_NULL ? Json() : Json(sqlite3_column_int64(row.get(), 6))},
                        {"protocol", sqlite3_column_type(row.get(), 7) == SQLITE_NULL ? Json() : Json(doujin::string_column(row.get(), 7))}};
        };
        const auto second = provenance(std::get<0>(asked[1]));
        assert(second.at("fetched") == 100 && second.at("referrer") == std::get<0>(asked[0]));
        assert(second.at("parser") == listing_parser && second.at("body_bytes") == results(1020, 20, 45).size());
        assert(second.at("status").is_null() && second.at("protocol").is_null());  // a fixture measures nothing

        // Within ten minutes the same pages come from the catalog: no requests, provenance unchanged.
        const auto second_url = std::get<0>(asked[1]);
        asked.clear();
        const auto again = search_job(db.get(), 200, Json{{"query", "touhou"}, {"pages", search_page_limit}}, fetch);
        assert(again.at("pages").size() == 3 && asked.empty());
        assert(provenance(second_url).at("fetched") == 100);

        // A fetch that measured its transfer records it all.
        const auto measured = [&](const std::string& url, const std::string& referrer, const std::string& policy) {
            asked.emplace_back(url, referrer, policy);
            return PageFetch{results(2000, 3, 3), "no-referrer",
                             Json{{"status", 200}, {"wire_bytes", 900}, {"elapsed_us", 1234}, {"protocol", "HTTP/2"}}};
        };
        (void)search_job(db.get(), 250, Json{{"query", "ambient"}, {"pages", 1}}, measured);
        const auto full = provenance(std::get<0>(asked.back()));
        assert(full.at("status") == 200 && full.at("wire_bytes") == 900 && full.at("elapsed_us") == 1234 &&
               full.at("protocol") == "HTTP/2" && full.at("body_bytes") == results(2000, 3, 3).size());

        // Search pages not fetched in 30 days go, with their provenance; every release they listed
        // stays in `releases`. Other cached pages (charts, browsing) are not touched.
        const auto old_search = std::string(origin) + "/?p=search&source=1&type=blanket&result=old&page=0";
        const auto old_chart = std::string(origin) + "/?p=home&page=3";
        doujin::write(db.get(), "INSERT INTO pages VALUES (?,?,?)", {old_search, "{}", 1});
        doujin::write(db.get(), "INSERT INTO pages VALUES (?,?,?)", {old_chart, "{}", 1});
        doujin::write(db.get(), "INSERT INTO page_fetches(url, fetched) VALUES (?,?)", {old_search, 1});
        (void)search_job(db.get(), 1 + page_keep_seconds + 1, Json{{"query", "touhou"}, {"pages", 1}}, fetch);
        const auto count = [&](const char* sql, const std::string& url) {
            auto row = doujin::query(db.get(), sql, {url});
            doujin::next(row.get());
            return sqlite3_column_int(row.get(), 0);
        };
        assert(count("SELECT count(*) FROM pages WHERE url=?", old_search) == 0);
        assert(count("SELECT count(*) FROM page_fetches WHERE url=?", old_search) == 0);
        assert(count("SELECT count(*) FROM pages WHERE url=?", old_chart) == 1);
        assert(page_keep_seconds == 30 * 24 * 3600);

        // A cap stops early.
        asked.clear();
        const auto capped = search_job(db.get(), 300,
            Json{{"query", "touhou"}, {"pages", 1}, {"refresh", true}}, fetch);
        assert(capped.at("pages").size() == 1 && asked.size() == 1);

        // Outside 1..250 pages is refused.
        for (const int pages : {0, 251}) {
            bool refused = false;
            try {
                (void)search_job(db.get(), 400, Json{{"query", "touhou"}, {"pages", pages}}, fetch);
            } catch (const std::runtime_error&) {
                refused = true;
            }
            assert(refused);
        }
    } catch (...) {
        fs::remove(filename);
        throw;
    }
    fs::remove(filename);
}
