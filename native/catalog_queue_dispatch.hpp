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

// Where a site job's time went, in seconds.
struct Timing {
    bool page = false;       // a page read; otherwise a download-link lookup
    std::int64_t release = 0;
    double waited = 0;       // from being wanted to starting
    double allowance = 0;    // of that, held back by what may be asked of the site
    double ran = 0;          // the request itself, with what goes before and after it on its thread
    double saved = 0;        // committing what it brought
    double told = 0;         // reporting it
};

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
    std::function<void(const Timing&)> job_timed;  // told of each page read and lookup once it is done
    bool again = false;  // the listener asked for these releases again: what failed lately is tried again now
    double turn_wait = 2;  // seconds a turn is held for a request waiting on its allowance before the other kind goes
    std::function<bool()> site_paused;     // the site is not to be asked anything for now
    std::function<void()> site_refused;    // the site dropped `refusals` lookups in a row
    std::function<void()> site_limited;    // the site answered that too much was asked (429)
    int refusals = 3;
};

using Raise = std::pair<std::int64_t, index_queue::Rank>;

// `wanted()` is polled by the coordinator and returns releases whose rank was raised since the last poll.
// `report` receives {"kind": "page" | "offer" | "archive", "event": the committed event}.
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
    // Site lane: a release's page, then its download-link lookup. Host lane: a copy's archive.
    const auto page_key = [](std::int64_t release) { return release * 4; };
    const auto lookup_key = [](std::int64_t release) { return release * 4 + 2; };
    const auto host_key = [](std::int64_t copy) { return copy * 2 + 1; };
    const auto is_page = [](std::int64_t key) { return key % 4 == 0; };
    const auto is_lookup = [](std::int64_t key) { return key % 4 == 2; };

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

    std::map<std::int64_t, double> wanted_at, held_since;  // site jobs waiting: since when, and since when held by the allowance
    auto plan = index_plan::select(db, ids, now, true, options.again);
    for (const auto& item : plan.at("offers")) {
        const auto release = item.template get<std::int64_t>();
        const bool read_first = options.page_fetch && !(options.page_kept && options.page_kept(release));
        queue.add(read_first ? page_key(release) : lookup_key(release), Rank::listed, Lane::site, 0);
        wanted_at[read_first ? page_key(release) : lookup_key(release)] = 0;
    }
    plan_archives(plan.at("archives"), ids);

    struct Done {
        std::int64_t key;
        nlohmann::ordered_json reply;
        double ran = 0;  // seconds its thread took
    };
    struct Running {
        std::stop_source source;
        std::thread thread;
        bool asked = false;
        archive_dispatch::Task archive;
        std::int64_t release = 0;
        double waited = 0, allowance = 0;  // site jobs: from being wanted to starting, and how much of it was the allowance
    };
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Done> done;
    std::map<std::int64_t, Running> running;
    const auto finished = [&](std::int64_t key, nlohmann::ordered_json reply, std::chrono::steady_clock::time_point started) {
        const auto ran = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        {
            const std::lock_guard lock(mutex);
            done.push_back({key, std::move(reply), ran});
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
    auto page_events = nlohmann::ordered_json::array();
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
                queue.raise(page_key(release), kept);
                queue.raise(lookup_key(release), kept);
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
                // Of the page and the lookup that would go next, the one standing higher has the turn, the page
                // when they stand alike: a page read shows more. One kept waiting by its own allowance leaves the
                // turn to the other, unless the wait is short.
                std::optional<std::int64_t> turn[2]{queue.first(Lane::site, at, is_page), queue.first(Lane::site, at, is_lookup)};
                if (turn[0] && turn[1] && queue.standing(*turn[1], at) > queue.standing(*turn[0], at)) std::swap(turn[0], turn[1]);
                std::optional<std::int64_t> key;
                for (const auto& candidate : turn) {
                    if (!candidate) continue;
                    const bool play = queue.standing(*candidate, at) >= static_cast<int>(Rank::play);
                    const auto wait = is_page(*candidate) ? (options.page_wait ? options.page_wait() : 0.0)
                                                          : (options.lookup_wait ? options.lookup_wait(play) : 0.0);
                    if (wait > 0) {
                        held_since.try_emplace(*candidate, clock());
                        awaiting_allowance = true;
                        if (wait <= options.turn_wait) break;  // a short wait keeps the turn
                        continue;
                    }
                    key = candidate;
                    break;
                }
                if (!key || !queue.start(*key, at)) break;
                auto& job = running[*key];
                job.release = *key / 4;
                {
                    const auto starting = clock();
                    if (const auto since = wanted_at.find(*key); since != wanted_at.end()) job.waited = std::max(0.0, starting - since->second);
                    if (const auto held = held_since.find(*key); held != held_since.end())
                        job.allowance = std::min(job.waited, std::max(0.0, starting - held->second));
                    wanted_at.erase(*key);
                    held_since.erase(*key);
                }
                if (is_page(*key)) {
                    job.thread = std::thread([&, key = *key, release = job.release, token = job.source.get_token()] {
                        const auto started = std::chrono::steady_clock::now();
                        nlohmann::ordered_json reply;
                        try { reply = options.page_fetch(release, token); }
                        catch (const std::exception& error) { reply = failed(error); }
                        finished(key, std::move(reply), started);
                    });
                    continue;
                }
                const auto task = offer_executor::candidates(db, nlohmann::ordered_json::array({job.release})).at(0);
                job.thread = std::thread([&, key = *key, task, token = job.source.get_token()] {
                    const auto started = std::chrono::steady_clock::now();
                    nlohmann::ordered_json reply;
                    try { reply = offer_fetch(task, token); }
                    catch (const std::exception& error) { reply = failed(error); }
                    finished(key, std::move(reply), started);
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
                    finished(key, std::move(reply), std::chrono::steady_clock::now());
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
            const auto site_answered = [&](bool was_refused) {
                if (limited) {
                    if (!site_halted && options.site_limited) options.site_limited();
                    site_halted = rate_limited = true;
                }
                refused_in_a_row = was_refused ? refused_in_a_row + 1 : 0;
                if (refused_in_a_row >= options.refusals && !site_halted) {
                    site_halted = paused = true;
                    if (options.site_refused) options.site_refused();
                }
            };
            // A site job's time: what it took to save what it brought (with planning what follows it) and to tell of it.
            const auto timed = [&](bool page, double from, double saved_by, double told_by) {
                if (options.job_timed)
                    options.job_timed({page, job.release, job.waited, job.allowance, item.ran, saved_by - from, told_by - saved_by});
            };
            if (is_page(item.key)) {
                const auto from = clock();
                // What the page says is kept; the release's lookup is not marked as made.
                const auto observation = item.reply.is_object() ? item.reply.value("observation", nlohmann::ordered_json()) : nlohmann::ordered_json();
                if (observation.is_object()) {
                    Transaction transaction(db);
                    save_listing(db, combine_listing(db, observation), now);
                    transaction.commit();
                }
                nlohmann::ordered_json event{{"id", job.release}, {"had_observation", observation.is_object()},
                                             {"error", item.reply.is_object() ? item.reply.value("error", nlohmann::ordered_json()) : nlohmann::ordered_json()}};
                queue.finish(item.key);
                const auto saved_by = clock();
                report(nlohmann::ordered_json{{"kind", "page"}, {"event", event}});
                page_events.push_back(std::move(event));
                site_answered(refused(item.reply));
                queue.add(lookup_key(job.release), rank_of(job.release), Lane::site, clock());
                wanted_at[lookup_key(job.release)] = clock();
                timed(true, from, saved_by, clock());
            } else if (is_lookup(item.key)) {
                const auto from = clock();
                const bool was_refused = refused(item.reply);
                auto event = offer_executor::commit(db, {job.release, std::move(item.reply)}, now);
                queue.finish(item.key);
                const auto one = nlohmann::ordered_json::array({job.release});
                plan_archives(index_plan::select(db, one, now, false, options.again).at("archives"), one);
                const auto saved_by = clock();
                report(nlohmann::ordered_json{{"kind", "offer"}, {"event", event}});
                offer_events.push_back(std::move(event));
                site_answered(was_refused);
                timed(false, from, saved_by, clock());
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
    return {{"offers", std::move(offer_events)}, {"archives", std::move(archive_events)}, {"pages", std::move(page_events)},
            {"rate_limited", rate_limited}, {"cancelled", stop.stop_requested()}, {"moved_aside", moved_aside},
            {"paused", paused}, {"lookups_not_due", ids.size() - plan.at("offers").size()},
            {"unfinished", queue.waiting(index_queue::Lane::site) + queue.waiting(index_queue::Lane::host)}};
}

}  // namespace doujin::queue_dispatch
