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

        // Within ten minutes the same pages come from the catalog: no requests.
        asked.clear();
        const auto again = search_job(db.get(), 200, Json{{"query", "touhou"}, {"pages", search_page_limit}}, fetch);
        assert(again.at("pages").size() == 3 && asked.empty());

        // A cap stops early.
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
