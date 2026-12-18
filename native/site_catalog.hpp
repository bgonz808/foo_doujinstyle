#pragma once

#include "catalog_ingest.hpp"
#include "search_pages.hpp"
#include "site_offers.hpp"
#include "catalog_ui_date.hpp"
#include <chrono>

namespace doujin::discovery {
inline constexpr sqlite3_int64 listing_ttl = 600;
// Raise when listing() changes.
inline constexpr int listing_parser = 1;
inline constexpr sqlite3_int64 page_keep_seconds = std::chrono::seconds{std::chrono::days{30}}.count();
inline constexpr std::size_t listing_limit = 20;
inline constexpr std::int64_t listing_page_limit = 100000;  // a listing page's number, as an address may name it

struct Snapshot {
    nlohmann::ordered_json page;
    sqlite3_int64 fetched = 0;
};

inline Snapshot snapshot(sqlite3* db, const std::string& url) {
    auto saved = query(db, "SELECT snapshot,fetched FROM pages WHERE url=?", {url});
    if (!next(saved.get())) return {};
    return {nlohmann::ordered_json::parse(string_column(saved.get(), 0)), sqlite3_column_int64(saved.get(), 1)};
}

inline PageFetch as_page_fetch(PageFetch page) { return page; }
inline PageFetch as_page_fetch(std::pair<std::string, std::string> page) {
    return {std::move(page.first), std::move(page.second), nlohmann::ordered_json::object()};
}

inline void ensure_page_fetches(sqlite3* db) {
    execute(db, "CREATE TABLE IF NOT EXISTS page_fetches(url TEXT PRIMARY KEY, fetched INTEGER NOT NULL, "
                "referrer TEXT, parser INTEGER, status INTEGER, wire_bytes INTEGER, body_bytes INTEGER, "
                "elapsed_us INTEGER, protocol TEXT)");
}

inline void save_page_fetch(sqlite3* db, const std::string& url, sqlite3_int64 now, const std::string& referrer,
                            const nlohmann::ordered_json& measured, std::size_t body_bytes) {
    ensure_page_fetches(db);
    const auto field = [&](const char* key) { return measured.is_object() ? measured.value(key, nlohmann::ordered_json()) : nlohmann::ordered_json(); };
    write(db, "INSERT OR REPLACE INTO page_fetches VALUES (?,?,?,?,?,?,?,?,?)",
          {url, now, referrer, listing_parser, field("status"), field("wire_bytes"),
           static_cast<std::int64_t>(body_bytes), field("elapsed_us"), field("protocol")});
}

// The releases a pruned page listed stay in `releases`.
inline void prune_search_pages(sqlite3* db, sqlite3_int64 now) {
    const auto pattern = std::string(origin) + "/?p=search&%";
    Transaction transaction(db);
    write(db, "DELETE FROM pages WHERE fetched < ? AND url LIKE ?", {now - page_keep_seconds, pattern});
    ensure_page_fetches(db);
    write(db, "DELETE FROM page_fetches WHERE fetched < ? AND url LIKE ?", {now - page_keep_seconds, pattern});
    transaction.commit();
}

template<typename Fetch>
nlohmann::ordered_json search_page(sqlite3* db, const std::string& url, sqlite3_int64 now, bool refresh, Fetch fetch,
                 const std::function<void()>& with_page = {}) {
    const auto what = parameter(url, "p");
    const auto release = what == "page" ? release_id(url) : std::nullopt;
    if (!site_url(url) || (what != "search" && what != "random" && what != "home" && !release))
        throw std::runtime_error("Unexpected DoujinStyle search URL");
    // A release's page as a list of one is kept apart from the page as the offers step keeps it.
    const auto key = release ? url + "#list" : url;
    if (!refresh) {
        auto saved = snapshot(db, key);
        if (saved.page.is_object() && saved.page.contains("releases") && saved.fetched >= now - listing_ttl)
            return {{"snapshot", std::move(saved.page)}, {"cache_hit", true}};
    }
    nlohmann::ordered_json page;
    if (release) {
        auto read = detail(fetch(url), *release, url, "");
        auto row = std::move(read.at("row"));
        row["download_forms"] = std::move(read.at("forms"));
        page = {{"total_results", 1}, {"rows_on_page", 1}, {"releases", nlohmann::ordered_json::array({std::move(row)})}};
    } else {
        page = listing(fetch(url), listing_limit, true);
    }
    Transaction transaction(db);
    save_page(db, {{"url", key}, {"page", page}, {"now", now}, {"checkpoint", nullptr}});
    if (with_page) with_page();
    transaction.commit();
    return {{"snapshot", std::move(page)}, {"cache_hit", false}};
}

// Page 1 is referred by the site's home page; each later page by the one before it.
template<typename Fetch>
nlohmann::ordered_json search_job_page(sqlite3* db, sqlite3_int64 now, const nlohmann::ordered_json& request, Fetch fetch) {
    const auto& number = request.at("page");
    const auto& seen = request.at("seen");
    const auto& kind = request.at("kind").get_ref<const std::string&>();
    // A search's pages are capped; a listing page is whichever the site has.
    const bool search = search_kind(kind);
    if (!number.is_number_integer() || number < 1 || (search && number > search_page_limit) || number > listing_page_limit ||
        !seen.is_array() || seen.size() > search_page_limit * listing_limit ||
        (!search && kind != "random" && kind != "home" && kind != "release"))
        throw std::runtime_error("Invalid DoujinStyle search page request");
    const auto page = number.get<std::size_t>();
    std::set<std::int64_t> ids;
    for (const auto& id : seen) {
        if (!id.is_number_integer() || id < 0 || id > std::numeric_limits<std::int64_t>::max())
            throw std::runtime_error("Invalid release ID in DoujinStyle search page request");
        ids.insert(id.get<std::int64_t>());
    }
    const auto& query = request.at("query").get_ref<const std::string&>();
    const auto url = kind == "random"  ? random_url()
                   : kind == "release" ? release_url(std::string_view(query))
                   : kind == "home"    ? listing_url(static_cast<std::int64_t>(page) - 1)
                                      : search_url(kind, query, static_cast<std::int64_t>(page) - 1);
    const auto referrer = request.value("referrer", std::string(origin) + "/");
    const auto referrer_policy = request.value("policy", std::string{});
    std::string policy;
    nlohmann::ordered_json measured;
    std::size_t body_bytes = 0;
    // The random page is a new draw each time: never answered from the catalog.
    nlohmann::ordered_json response = search_page(db, url, now, kind == "random" || request.value("refresh", false), [&](const std::string& target) {
        auto fetched = as_page_fetch(fetch(target, referrer, referrer_policy));
        policy = std::move(fetched.policy);
        measured = std::move(fetched.provenance);
        body_bytes = fetched.body.size();
        return std::move(fetched.body);
    }, [&] { save_page_fetch(db, url, now, referrer, measured, body_bytes); });
    auto result = std::move(response.at("snapshot"));
    auto releases = nlohmann::ordered_json::array();
    std::size_t examined = 0;
    for (auto& row : result.at("releases")) {
        if (examined++ == listing_limit) break;
        if (!ids.insert(row.at("id").get<std::int64_t>()).second) continue;
        row.erase("download_form");
        row.erase("download_forms");
        releases.push_back(std::move(row));
    }
    result["releases"] = std::move(releases);
    result["cache_hit"] = response.at("cache_hit");
    result["url"] = url;          // the next page's referrer
    result["policy"] = policy;    // and its policy (empty from cache: the default applies)
    const auto& total = result.at("total_results");
    result["more"] = result.at("rows_on_page").get<std::size_t>() != 0 &&
        (total.is_null() || total > page * listing_limit);
    return result;
}

// One native foreground search transaction at a time. Each page is committed
// before it becomes visible to the coordinator; a later-page failure returns
// the earlier pages with their deduplicated release identities intact.
// The helper owns URL construction, pagination, and stop/continue decisions.
template<typename Fetch, typename Report>
nlohmann::ordered_json search_job(sqlite3* db, sqlite3_int64 now, const nlohmann::ordered_json& request, Fetch fetch, const Report& report) {
    const auto& original = request.at("query").get_ref<const std::string&>();
    const auto pages = request.at("pages").get<int>();
    if (original.empty() || original.size() > 2048 || pages < 1 || pages > static_cast<int>(search_page_limit))
        throw std::runtime_error("Invalid foreground search request");
    auto query = original;
    std::string kind = "blanket";
    int first_page = 1;
    // One of the site's own addresses in place of a query: the search, listing page or random draw it names.
    if (const auto link = read_link(original)) {
        kind = link->kind == SiteLink::Kind::search ? link->search
             : link->kind == SiteLink::Kind::random ? "random"
             : link->kind == SiteLink::Kind::release ? "release" : "home";
        query = link->kind == SiteLink::Kind::release ? std::to_string(link->release) : link->query;
        if (link->page >= listing_page_limit) throw std::runtime_error("Invalid foreground search request");
        first_page = static_cast<int>(link->page) + 1;
    } else if (query.size() >= 4 && lower_ascii(query.substr(0, 4)) == "tag:") {
        kind = "tags";
        query.erase(0, 4);
        const auto first = query.find_first_not_of(" \t\r\n");
        if (first == query.npos) throw std::runtime_error("Empty DoujinStyle tag search");
        query.erase(0, first);
        query.erase(query.find_last_not_of(" \t\r\n") + 1);
    }
    prune_search_pages(db, now);
    std::set<std::int64_t> seen;
    auto steps = nlohmann::ordered_json::array();
    std::string late_error;
    std::string referrer = std::string(origin) + "/", policy;
    for (int page = first_page; page < first_page + pages; ++page) {
        auto ids = nlohmann::ordered_json::array();
        for (const auto id : seen) ids.push_back(id);
        auto page_request = nlohmann::ordered_json{{"query", query}, {"kind", kind}, {"page", page},
                                  {"seen", std::move(ids)}, {"refresh", request.value("refresh", false)},
                                  {"referrer", referrer}, {"policy", policy}};
        nlohmann::ordered_json batch;
        try {
            batch = search_job_page(db, now, page_request, fetch);
        } catch (const std::exception& error) {
            if (page == first_page) throw;
            late_error = error.what();
            break;
        }
        for (const auto& row : batch.at("releases")) seen.insert(row.at("id").get<std::int64_t>());
        const bool more = batch.at("more").get<bool>();
        referrer = batch.at("url").get<std::string>();
        policy = batch.at("policy").get<std::string>();
        // The page transaction has already committed. All UI projection
        // needed during the callback is part of the event, so the Python
        // callback never has to re-enter the busy native IPC channel.
        if (request.value("stream_events", false)) {
            nlohmann::ordered_json dates = nlohmann::ordered_json::object();
            for (const auto& row : batch.at("releases")) {
                const auto id = row.at("id").get<std::int64_t>();
                const auto stored = document(db, "SELECT listing FROM releases WHERE id=?", id);
                if (!stored.is_object()) throw std::runtime_error("Committed search listing missing");
                dates[std::to_string(id)] = ui_date::choose(stored).at("date");
            }
            report(nlohmann::ordered_json{{"kind", "search_page"}, {"page", page - first_page + 1}, {"batch", batch},
                        {"ui_dates", std::move(dates)}});
        }
        steps.push_back(std::move(batch));
        if (!more) break;
    }
    return {{"pages", std::move(steps)}, {"late_error", std::move(late_error)}};
}

template<typename Fetch>
nlohmann::ordered_json search_job(sqlite3* db, sqlite3_int64 now, const nlohmann::ordered_json& request, Fetch fetch) {
    return search_job(db, now, request, fetch, [](const nlohmann::ordered_json&) {});
}

template<typename Fetch>
nlohmann::ordered_json chart_page(sqlite3* db, sqlite3_int64 now, bool persist, Fetch fetch) {
    const std::string url(guides);
    auto page = charts(fetch(url));
    if (persist) {
        auto seeds = nlohmann::ordered_json::array();
        std::map<std::int64_t, std::size_t> by_id;
        for (const auto period : {"month", "all"}) {
            for (nlohmann::ordered_json row : page["charts"][period]) {
                const auto id = row.at("id").get<std::int64_t>();
                row.erase("chart_rank");
                row.erase("chart_downloads");
                const auto [at, inserted] = by_id.try_emplace(id, seeds.size());
                if (inserted) seeds.push_back(std::move(row));
                else seeds[at->second] = std::move(row);
            }
        }
        Transaction transaction(db);
        save_page(db, {{"url", url}, {"page", page}, {"now", now}, {"checkpoint", nullptr}, {"seeds", std::move(seeds)}});
        transaction.commit();
    }
    return page;
}
}
