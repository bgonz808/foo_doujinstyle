#pragma once

// One coordinator for a batch of releases. Download-link lookups (the site lane) and archive reads (the host lane)
// run side by side, each lane with its own slots, in the order index_queue.hpp gives. Fetch workers MUST NOT touch
// SQLite or report; an event is observable only after its commit, on the coordinating thread.
//
// Giving way happens in the host lane only: a lookup is short, and its POST must not be cut and replayed. An archive
// read asked to give way stops at its next request, keeps what it read (archive_progress.hpp) and waits again.
#include "catalog_archive_dispatch.hpp"
#include "catalog_index_dispatch.hpp"
#include "index_queue.hpp"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <stop_token>
#include <thread>
#include <utility>
#include <vector>

namespace doujin::queue_dispatch {

struct Options {
    index_queue::Settings queue;
    bool headers = true;
    bool cover = false;
    // What may be asked of the site (site_allowance.hpp), as the coordinator sees it. Each is optional.
    // Seconds until a lookup may start; zero means it may, and it is counted. Told whether the listener asked to
    // play the release, for which some of the allowance may be held back.
    std::function<double(bool)> lookup_wait;
    std::function<double()> page_wait;     // the same for reading a release's page
    // Reading a release's page ahead of its lookup: {"observation", "error"}. Unset, pages are not read ahead.
    std::function<nlohmann::ordered_json(std::int64_t, const std::stop_token&)> page_fetch;
    std::function<bool(std::int64_t)> page_kept;  // the release's page was read before and need not be again
    std::function<bool()> site_paused;     // the site is not to be asked anything for now
    std::function<void()> site_refused;    // the site dropped `refusals` lookups in a row
    int refusals = 3;
};

using Raise = std::pair<std::int64_t, index_queue::Rank>;

// `wanted()` is polled by the coordinator and returns releases whose rank was raised since the last poll.
// `report` receives {"kind": "offer" | "archive", "event": the committed event}.
template <class OfferFetch, class ArchiveFetch, class Report, class Wanted>
nlohmann::ordered_json run(sqlite3* db, const nlohmann::ordered_json& ids, std::int64_t now, const Options& options,
                           const OfferFetch& offer_fetch, const ArchiveFetch& archive_fetch, const Report& report,
                           const Wanted& wanted, const std::stop_token& stop = {}) {
    using index_queue::Lane;
    using index_queue::Rank;
    for (const auto& item : ids) {
        if (!item.is_number_integer() || item <= 0) throw std::runtime_error("Invalid foreground indexing release ID");
        auto present = query(db, "SELECT 1 FROM releases WHERE id=?", {item});
        if (!next(present.get())) throw std::runtime_error("Foreground indexing release not found");
    }
    const auto began = std::chrono::steady_clock::now();
    const auto clock = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); };
    const auto site_key = [](std::int64_t release) { return release * 2; };
    const auto host_key = [](std::int64_t copy) { return copy * 2 + 1; };

    index_queue::Queue queue(options.queue);
    std::map<std::int64_t, Rank> ranks;                        // by release
    std::map<std::int64_t, nlohmann::json> archives;           // by copy: the job as planned
    std::map<std::int64_t, std::set<std::int64_t>> served;     // by copy: the releases of this batch it serves
    const auto rank_of = [&](std::int64_t release) {
        const auto at = ranks.find(release);
        return at == ranks.end() ? Rank::listed : at->second;
    };
    const auto plan_archives = [&](const nlohmann::json& planned, const nlohmann::ordered_json& releases) {
        for (const auto& job : planned) {
            const auto copy = job.at("id").template get<std::int64_t>();
            archives.try_emplace(copy, job);
            auto rank = Rank::idle;
            auto links = query(db, "SELECT release_id FROM release_copies WHERE copy_id=? AND current=1", {copy});
            while (next(links.get())) {
                const auto release = sqlite3_column_int64(links.get(), 0);
                for (const auto& wanted_release : releases)
                    if (wanted_release == release) {
                        served[copy].insert(release);
                        rank = std::max(rank, rank_of(release));
                    }
            }
            queue.add(host_key(copy), std::max(rank, Rank::listed), Lane::host, clock());
        }
    };

    auto plan = index_plan::select(db, ids, now, true);
    for (const auto& release : plan.at("offers")) queue.add(site_key(release.template get<std::int64_t>()), Rank::listed, Lane::site, 0);
    plan_archives(plan.at("archives"), ids);

    struct Done {
        std::int64_t key;
        nlohmann::ordered_json reply;
    };
    struct Running {
        std::stop_source source;
        std::thread thread;
        bool asked = false;
        archive_dispatch::Task archive;
        std::int64_t release = 0;
    };
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Done> done;
    std::map<std::int64_t, Running> running;
    const auto finished = [&](std::int64_t key, nlohmann::ordered_json reply) {
        {
            const std::lock_guard lock(mutex);
            done.push_back({key, std::move(reply)});
        }
        changed.notify_one();
    };
    const auto failed = [](const std::exception& error) {
        const std::string reason = error.what();
        nlohmann::ordered_json reply{{"archive", nullptr}, {"offers", nlohmann::ordered_json::array()},
                                     {"observation", nullptr}, {"error", reason.substr(0, 2048)}};
        if (reason.find("HTTP 429") != reason.npos) reply["rate_limited"] = true;
        return reply;
    };

    auto offer_events = nlohmann::ordered_json::array(), archive_events = nlohmann::ordered_json::array();
    bool site_halted = false, host_halted = false, rate_limited = false, paused = false;
    std::size_t moved_aside = 0;
    int refused_in_a_row = 0;
    // A connection the site dropped or never answered, as the lookup reports it.
    const auto refused = [](const nlohmann::ordered_json& reply) {
        if (!reply.is_object() || !reply.value("error", nlohmann::ordered_json()).is_string()) return false;
        const auto& reason = reply.at("error").template get_ref<const std::string&>();
        for (const auto* code : {"(12029)", "(12030)", "(12031)", "(12002)", "(12152)"})
            if (reason.find(code) != reason.npos) return true;
        return false;
    };
    const auto join_all = [&] {
        for (auto& [key, job] : running) {
            (void)key;
            job.source.request_stop();
        }
        for (auto& [key, job] : running) {
            (void)key;
            if (job.thread.joinable()) job.thread.join();
        }
        running.clear();
    };
    try {
        for (;;) {
            if (stop.stop_requested()) break;
            for (const auto& [release, rank] : wanted()) {
                auto& kept = ranks[release];
                kept = std::max(rank_of(release), rank);
                queue.raise(site_key(release), kept);
                for (const auto& [copy, releases] : served)
                    if (releases.contains(release)) queue.raise(host_key(copy), kept);
            }
            const auto at = clock();
            bool awaiting_allowance = false;
            while (!site_halted && queue.can_take(Lane::site, at)) {
                if (options.site_paused && options.site_paused()) {
                    site_halted = paused = true;
                    break;
                }
                if (options.lookup_wait && options.lookup_wait(false) > 0) {
                    awaiting_allowance = true;
                    break;
                }
                const auto key = queue.take(Lane::site, at);
                if (!key) break;
                auto& job = running[*key];
                job.release = *key / 2;
                const auto task = offer_executor::candidates(db, nlohmann::ordered_json::array({job.release})).at(0);
                job.thread = std::thread([&, key = *key, task, token = job.source.get_token()] {
                    nlohmann::ordered_json reply;
                    try { reply = offer_fetch(task, token); }
                    catch (const std::exception& error) { reply = failed(error); }
                    finished(key, std::move(reply));
                });
            }
            while (!host_halted) {
                const auto key = queue.take(Lane::host, at);
                if (!key) break;
                const auto copy = *key / 2;
                auto allowed = nlohmann::ordered_json::array();
                for (const auto release : served[copy]) allowed.push_back(release);
                auto tasks = archive_dispatch::select(db, nlohmann::json::array({archives.at(copy)}), allowed,
                                                      options.headers, options.cover);
                if (tasks.empty()) {  // no longer wanted by the plan
                    queue.finish(*key);
                    continue;
                }
                auto& job = running[*key];
                job.archive = tasks.front();
                job.thread = std::thread([&, key = *key, task = job.archive, token = job.source.get_token()] {
                    nlohmann::ordered_json reply;
                    try { reply = archive_fetch(task, token); }
                    catch (const std::exception& error) { reply = failed(error); }
                    finished(key, std::move(reply));
                });
            }
            // Give way, host lane only.
            const auto ask = [&](std::int64_t key) {
                const auto job = running.find(key);
                if (job == running.end() || job->second.asked) return;
                job->second.asked = true;
                job->second.source.request_stop();
            };
            if (const auto victim = queue.move_aside(Lane::host, at)) ask(*victim);
            for (auto& [key, job] : running) {
                (void)job;
                if (key % 2 == 1 && queue.over_time(key, at)) ask(key);
            }
            if (running.empty()) {
                if (!awaiting_allowance) break;  // nothing running and nothing could be started
                std::unique_lock lock(mutex);    // a lookup is waiting for its turn under the allowance
                changed.wait_for(lock, std::chrono::milliseconds(20), [&] { return stop.stop_requested(); });
                continue;
            }

            Done item{};
            {
                std::unique_lock lock(mutex);
                changed.wait_for(lock, std::chrono::milliseconds(25), [&] { return !done.empty() || stop.stop_requested(); });
                if (done.empty()) continue;
                item = std::move(done.front());
                done.pop_front();
            }
            auto job = std::move(running.at(item.key));
            running.erase(item.key);
            job.thread.join();
            const bool limited = item.reply.is_object() && item.reply.value("rate_limited", false);
            if (item.key % 2 == 0) {
                const bool was_refused = refused(item.reply);
                auto event = offer_executor::commit(db, {job.release, std::move(item.reply)}, now);
                queue.finish(item.key);
                report(nlohmann::ordered_json{{"kind", "offer"}, {"event", event}});
                offer_events.push_back(std::move(event));
                if (limited) site_halted = rate_limited = true;
                refused_in_a_row = was_refused ? refused_in_a_row + 1 : 0;
                if (refused_in_a_row >= options.refusals && !site_halted) {
                    site_halted = paused = true;
                    if (options.site_refused) options.site_refused();
                }
                const auto one = nlohmann::ordered_json::array({job.release});
                plan_archives(index_plan::select(db, one, now, false).at("archives"), one);
            } else if (job.asked && (!item.reply.is_object() || item.reply.value("archive", nlohmann::ordered_json()).is_null()) && !limited) {
                queue.aside(item.key, clock());  // it stopped for another; nothing is committed against it
                ++moved_aside;
            } else {
                auto event = archive_dispatch::commit(db, {job.archive, nlohmann::json(std::move(item.reply))}, now);
                queue.finish(item.key);
                report(nlohmann::ordered_json{{"kind", "archive"}, {"event", nlohmann::ordered_json(event)}});
                event.erase("cover_payload");
                archive_events.push_back(nlohmann::ordered_json(std::move(event)));
                if (limited) host_halted = rate_limited = true;
            }
        }
    } catch (...) {
        join_all();
        throw;
    }
    join_all();
    return {{"offers", std::move(offer_events)}, {"archives", std::move(archive_events)},
            {"rate_limited", rate_limited}, {"cancelled", stop.stop_requested()}, {"moved_aside", moved_aside},
            {"paused", paused},
            {"unfinished", queue.waiting(index_queue::Lane::site) + queue.waiting(index_queue::Lane::host)}};
}

}  // namespace doujin::queue_dispatch
