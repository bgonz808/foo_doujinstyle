#include "catalog_queue_dispatch.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

using doujin::index_queue::Rank;
using doujin::queue_dispatch::Raise;
using ArchiveTask = doujin::archive_dispatch::Task;
using OfferTask = doujin::offer_executor::Task;

static auto database(int releases) {
    auto db = doujin::connect(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    doujin::execute(db.get(), R"SQL(
        CREATE TABLE releases(id INTEGER PRIMARY KEY, listing TEXT NOT NULL,
            offer_checked INTEGER, offer_error TEXT);
        CREATE TABLE copies(id INTEGER PRIMARY KEY, destination TEXT UNIQUE NOT NULL,
            share_url TEXT, host TEXT, offer TEXT,
            archive_checked INTEGER, archive_error TEXT, archive TEXT);
        CREATE TABLE release_copies(release_id INTEGER, copy_id INTEGER, source TEXT,
            first_seen INTEGER, last_seen INTEGER, current INTEGER,
            PRIMARY KEY(release_id,copy_id,source));
    )SQL");
    for (int id = 1; id <= releases; ++id)
        doujin::write(db.get(), "INSERT INTO releases(id,listing) VALUES (?,?)",
            {id, nlohmann::ordered_json{{"id", id}, {"url", doujin::discovery::release_url(id)}}.dump()});
    return db;
}

// Each release's lookup finds its own archive on MediaFire.
static nlohmann::ordered_json found(const OfferTask& task) {
    return {{"observation", nullptr}, {"offers", nlohmann::ordered_json::array({nlohmann::ordered_json::array({
        "doujinstyle", nlohmann::ordered_json{{"host","www.mediafire.com"},{"filename","album.zip"},{"format_hint","zip"}},
        "https://www.mediafire.com/file/FILE" + std::to_string(task.id) + "/album.zip"})})},
        {"error", nullptr}};
}
static nlohmann::ordered_json indexed() {
    return {{"archive", {{"format","zip"}, {"audio_members", 3}, {"inventory", nlohmann::ordered_json::array()},
                         {"archive_http", {{"body_bytes", 123}}}}}, {"error", nullptr}};
}
static std::int64_t release_of(const ArchiveTask& task) { return task.ids.at(0).get<std::int64_t>(); }
static const auto nothing_raised = [] { return std::vector<Raise>{}; };
static doujin::queue_dispatch::Options slots(int site, int host) {
    doujin::queue_dispatch::Options options;
    options.queue.site_slots = site;
    options.queue.host_slots = host;
    return options;
}

int main() {
    using namespace std::chrono_literals;

    // Lookups and archive reads run side by side: an archive is indexed while later lookups are still to come.
    {
        auto db = database(6);
        std::mutex guard;
        std::vector<std::string> order;
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4,5,6}), 1'000'000, slots(1, 2),
            [&](const OfferTask& task, const std::stop_token&) { std::this_thread::sleep_for(15ms); return found(task); },
            [&](const ArchiveTask&, const std::stop_token&) { std::this_thread::sleep_for(5ms); return indexed(); },
            [&](const nlohmann::ordered_json& event) {
                const std::lock_guard lock(guard);
                order.push_back(event.at("kind").get<std::string>());
            }, nothing_raised);
        assert(result.at("offers").size() == 6 && result.at("archives").size() == 6);
        assert(result.at("unfinished") == 0 && result.at("cancelled") == false && result.at("rate_limited") == false);
        const auto first_archive = std::find(order.begin(), order.end(), "archive") - order.begin();
        const auto last_offer = static_cast<std::ptrdiff_t>(order.size()) - 1 -
                                (std::find(order.rbegin(), order.rend(), "offer") - order.rbegin());
        assert(first_archive < last_offer);
        auto left = doujin::query(db.get(), "SELECT count(*) FROM copies WHERE archive IS NULL");
        assert(doujin::next(left.get()) && sqlite3_column_int64(left.get(), 0) == 0);
    }

    // What the listener asked for goes first.
    {
        auto db = database(4);
        std::vector<std::int64_t> looked_up;
        bool told = false;
        (void)doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4}), 1'000'000, slots(1, 1),
            [&](const OfferTask& task, const std::stop_token&) { looked_up.push_back(task.id); return found(task); },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {},
            [&] {
                if (told) return std::vector<Raise>{};
                told = true;
                return std::vector<Raise>{{4, Rank::play}};
            });
        assert(looked_up.size() == 4 && looked_up.front() == 4);
    }

    // Play with the one host slot busy: the archive being read gives way, the wanted one is read, and the first is
    // taken up again. Nothing is recorded against the one that gave way.
    {
        auto db = database(2);
        std::mutex guard;
        std::vector<std::int64_t> reads;
        std::atomic<bool> first_reading{false}, second_looked_up{false};
        bool told = false;
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2}), 1'000'000, slots(1, 1),
            [&](const OfferTask& task, const std::stop_token&) {
                if (task.id == 2) {
                    while (!first_reading) std::this_thread::sleep_for(1ms);   // release 1's archive is being read
                    second_looked_up = true;
                }
                return found(task);
            },
            [&](const ArchiveTask& task, const std::stop_token& stop) {
                bool again = false;
                {
                    const std::lock_guard lock(guard);
                    again = std::count(reads.begin(), reads.end(), release_of(task)) > 0;
                    reads.push_back(release_of(task));
                }
                if (release_of(task) == 1 && !again) {
                    first_reading = true;
                    while (!stop.stop_requested()) std::this_thread::sleep_for(1ms);
                    throw std::runtime_error("Archive job cancelled");
                }
                return indexed();
            },
            [](const nlohmann::ordered_json&) {},
            [&] {
                if (told || !second_looked_up) return std::vector<Raise>{};
                told = true;
                return std::vector<Raise>{{2, Rank::play}};
            });
        assert((reads == std::vector<std::int64_t>{1, 2, 1}));
        assert(result.at("moved_aside") == 1 && result.at("archives").size() == 2 && result.at("unfinished") == 0);
        auto failed = doujin::query(db.get(), "SELECT count(*) FROM copies WHERE archive IS NULL OR archive_error IS NOT NULL");
        assert(doujin::next(failed.get()) && sqlite3_column_int64(failed.get(), 0) == 0);
    }

    // Asked to stop: what is running is told, and the batch ends without the rest.
    {
        auto db = database(5);
        std::stop_source source;
        std::atomic<int> looked_up{0};
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4,5}), 1'000'000, slots(1, 1),
            [&](const OfferTask& task, const std::stop_token& stop) {
                if (++looked_up == 2) {
                    source.request_stop();
                    while (!stop.stop_requested()) std::this_thread::sleep_for(1ms);
                }
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised, source.get_token());
        assert(result.at("cancelled") == true && looked_up <= 3);
    }

    // Lookups start only as the allowance grants them, however many site slots are free.
    {
        auto db = database(4);
        std::mutex guard;
        std::vector<std::chrono::steady_clock::time_point> started;
        auto options = slots(3, 2);
        auto next_grant = std::chrono::steady_clock::now();
        options.lookup_wait = [&] {
            const auto now = std::chrono::steady_clock::now();
            if (now < next_grant) return std::chrono::duration<double>(next_grant - now).count();
            next_grant = now + 40ms;
            return 0.0;
        };
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                { const std::lock_guard lock(guard); started.push_back(std::chrono::steady_clock::now()); }
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised);
        assert(started.size() == 4 && result.at("unfinished") == 0 && result.at("paused") == false);
        for (std::size_t at = 1; at < started.size(); ++at) assert(started[at] - started[at - 1] >= 35ms);
    }

    // The site is not to be asked anything: no lookups are made, and the batch says so.
    {
        auto db = database(3);
        std::atomic<int> looked_up{0};
        auto options = slots(2, 2);
        options.site_paused = [] { return true; };
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) { ++looked_up; return found(task); },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised);
        assert(looked_up == 0 && result.at("paused") == true && result.at("unfinished") == 3);
    }

    // The site drops three lookups in a row: that is reported once, and nothing more is asked of it.
    {
        auto db = database(8);
        std::atomic<int> looked_up{0};
        int reported = 0;
        auto options = slots(1, 1);
        options.site_refused = [&] { ++reported; };
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4,5,6,7,8}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                if (++looked_up == 1) return found(task);   // one answer, then nothing but dropped connections
                return nlohmann::ordered_json{{"observation", nullptr}, {"offers", nlohmann::ordered_json::array()},
                                              {"error", "connection - WinHTTP response failed (12030)"}};
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised);
        assert(looked_up == 4 && reported == 1 && result.at("paused") == true && result.at("unfinished") == 4);
        assert(result.at("archives").size() == 1);
    }

    // The site says slow down: no more lookups, while archives already known are still read.
    {
        auto db = database(4);
        std::atomic<int> looked_up{0};
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4}), 1'000'000, slots(1, 1),
            [&](const OfferTask& task, const std::stop_token&) {
                if (++looked_up == 2) return nlohmann::ordered_json{{"observation", nullptr}, {"offers", nlohmann::ordered_json::array()},
                                                                   {"error", "HTTP 429"}, {"rate_limited", true}};
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised);
        assert(result.at("rate_limited") == true && looked_up == 2);
        assert(result.at("archives").size() == 1 && result.at("unfinished") == 2);
    }
}
