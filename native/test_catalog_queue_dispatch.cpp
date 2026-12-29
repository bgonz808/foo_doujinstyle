#include "catalog_queue_dispatch.hpp"

#include <algorithm>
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
        assert(result.at("lookups_not_due") == 0);   // every one of the six needed its link looked up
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
        options.lookup_wait = [&](bool) {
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
        int told_limited = 0;
        auto options = slots(1, 1);
        options.site_limited = [&] { ++told_limited; };
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                if (++looked_up == 2) return nlohmann::ordered_json{{"observation", nullptr}, {"offers", nlohmann::ordered_json::array()},
                                                                   {"error", "HTTP 429"}, {"rate_limited", true}};
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised);
        assert(result.at("rate_limited") == true && looked_up == 2);
        assert(told_limited == 1);  // said once, so that it can be remembered past this run
        assert(result.at("archives").size() == 1 && result.at("unfinished") == 2);
    }

    // Pages first: with a way to read a release's page, every page is read before any download link is looked up,
    // so that everything that can be shown is shown early. A release whose page was kept before is not read again.
    {
        auto db = database(4);
        std::mutex guard;
        std::vector<std::string> order;
        std::vector<std::int64_t> pages;
        auto options = slots(1, 1);
        options.page_fetch = [&](std::int64_t release, const std::stop_token&) {
            const std::lock_guard lock(guard);
            pages.push_back(release);
            order.push_back("read " + std::to_string(release));
            return nlohmann::ordered_json{{"observation", nullptr}, {"error", nullptr}};
        };
        options.page_kept = [](std::int64_t release) { return release == 3; };
        std::vector<std::string> told;
        const auto result = doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3,4}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                const std::lock_guard lock(guard);
                order.push_back("look up " + std::to_string(task.id));
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [&](const nlohmann::ordered_json& event) {
                if (event.at("kind") == "page") told.push_back("page " + event.at("event").at("id").dump());
            }, nothing_raised);
        assert((pages == std::vector<std::int64_t>{1, 2, 4}));
        assert((told == std::vector<std::string>{"page 1", "page 2", "page 4"}));
        assert(result.at("pages").size() == 3 && result.at("offers").size() == 4 && result.at("archives").size() == 4);
        const auto last_read = std::find(order.begin(), order.end(), "read 4") - order.begin();
        for (const char* lookup : {"look up 1", "look up 2", "look up 4"})
            assert(std::find(order.begin(), order.end(), lookup) - order.begin() > last_read);
        auto checked = doujin::query(db.get(), "SELECT count(*) FROM releases WHERE offer_checked IS NOT NULL");
        assert(doujin::next(checked.get()) && sqlite3_column_int64(checked.get(), 0) == 4);
    }

    // What the listener asked to play is read and looked up before the other pages.
    {
        auto db = database(3);
        std::vector<std::string> order;
        std::mutex guard;
        auto options = slots(1, 1);
        options.page_fetch = [&](std::int64_t release, const std::stop_token&) {
            const std::lock_guard lock(guard);
            order.push_back("read " + std::to_string(release));
            return nlohmann::ordered_json{{"observation", nullptr}, {"error", nullptr}};
        };
        bool said = false;
        (void)doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                const std::lock_guard lock(guard);
                order.push_back("look up " + std::to_string(task.id));
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {},
            [&] {
                if (said) return std::vector<Raise>{};
                said = true;
                return std::vector<Raise>{{3, Rank::play}};
            });
        assert(order.size() == 6 && order[0] == "read 3" && order[1] == "look up 3");
    }

    // Each kind of request has its own allowance: with lookups used up, pages are still read; and a lookup the
    // listener asked to play is told so, so that what is held back for it can be used.
    {
        auto db = database(3);
        std::atomic<int> read{0}, looked_up{0}, read_at_first_lookup{-1};
        std::atomic<std::int64_t> first_lookup{0};
        auto options = slots(1, 1);
        options.page_fetch = [&](std::int64_t, const std::stop_token&) {
            ++read;
            return nlohmann::ordered_json{{"observation", nullptr}, {"error", nullptr}};
        };
        options.page_wait = [] { return 0.0; };
        options.lookup_wait = [&](bool play) {
            return play || read == 3 ? 0.0 : 1.0;   // nothing for the others until every page is read
        };
        bool said = false;
        (void)doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                if (looked_up++ == 0) {
                    first_lookup = task.id;
                    read_at_first_lookup = read.load();
                }
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {},
            [&] {
                if (said) return std::vector<Raise>{};
                said = true;
                return std::vector<Raise>{{2, Rank::play}};
            });
        assert(read == 3 && looked_up == 3);
        assert(first_lookup == 2 && read_at_first_lookup < 3);
    }

    // A page waiting only for its spacing keeps its turn: the pages still all go before the lookups. A page kept
    // waiting longer than the turn is held for (its allowance is used up) lets the lookups go meanwhile.
    for (const bool used_up : {false, true}) {
        auto db = database(3);
        std::mutex guard;
        std::string order;
        std::chrono::steady_clock::time_point last_page{};
        auto options = slots(1, 1);
        options.turn_wait = 0.5;
        options.page_fetch = [&](std::int64_t, const std::stop_token&) {
            const std::lock_guard lock(guard);
            order += 'P';
            last_page = std::chrono::steady_clock::now();
            return nlohmann::ordered_json{{"observation", nullptr}, {"error", nullptr}};
        };
        options.page_wait = [&] {
            const std::lock_guard lock(guard);
            if (order.find('P') == order.npos) return 0.0;
            if (used_up) return order.find('L') == order.npos || std::count(order.begin(), order.end(), 'L') < 1 ? 30.0 : 0.0;
            const auto since = std::chrono::duration<double>(std::chrono::steady_clock::now() - last_page).count();
            return since < 0.06 ? 0.06 - since : 0.0;
        };
        (void)doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2,3}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) {
                const std::lock_guard lock(guard);
                order += 'L';
                return found(task);
            },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) {}, nothing_raised);
        assert(order == (used_up ? "PLPPLL" : "PPPLLL"));
    }

    // Where each site job's time went is said once it is done: how long it waited for its turn, how much of that was
    // its allowance, how long the request took, and how long saving and telling of it took.
    {
        auto db = database(2);
        std::vector<doujin::queue_dispatch::Timing> timings;
        auto options = slots(1, 1);
        options.page_fetch = [&](std::int64_t, const std::stop_token&) {
            std::this_thread::sleep_for(20ms);
            return nlohmann::ordered_json{{"observation", nullptr}, {"error", nullptr}};
        };
        const auto began = std::chrono::steady_clock::now();
        options.lookup_wait = [&](bool) {   // nothing for the first 150 ms
            const auto since = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            return since < 0.15 ? 0.15 - since : 0.0;
        };
        options.job_timed = [&](const doujin::queue_dispatch::Timing& timing) { timings.push_back(timing); };
        (void)doujin::queue_dispatch::run(db.get(), nlohmann::ordered_json::array({1,2}), 1'000'000, options,
            [&](const OfferTask& task, const std::stop_token&) { std::this_thread::sleep_for(30ms); return found(task); },
            [&](const ArchiveTask&, const std::stop_token&) { return indexed(); },
            [](const nlohmann::ordered_json&) { std::this_thread::sleep_for(10ms); }, nothing_raised);
        assert(timings.size() == 4);
        assert(timings[0].page && timings[0].release == 1 && timings[1].page && timings[1].release == 2);
        assert(!timings[2].page && !timings[3].page);
        for (const auto& timing : timings) {
            assert(timing.waited >= 0 && timing.allowance >= 0 && timing.allowance <= timing.waited + 0.001);
            assert(timing.ran >= (timing.page ? 0.02 : 0.03) && timing.ran < 1);
            assert(timing.saved >= 0 && timing.told >= 0.01 && timing.told < 1);
        }
        assert(timings[2].allowance > 0.05);   // the first lookup was held back by its allowance
        assert(timings[1].waited >= timings[0].ran);   // the second page waited for the first
    }
}
