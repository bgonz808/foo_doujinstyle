#pragma once
// Which release is indexed next, and which running one gives way.
//
// A release is one job however many places want it, at the highest rank any of them gave. It waits in the site
// lane (its page, its download-link lookup), then in the host lane (its archive); each lane has its own slots.
// Not thread-safe: the one coordinator that hands out work holds it.
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>

namespace doujin::index_queue {

enum class Lane { site, host };
// idle: background work. listed: a result or a dropped entry. nearby: close to what is playing or selected.
// (`nearby`, not `near`: windows.h defines that word.) queued: put in the playback queue. play: the listener asked for it now.
enum class Rank { idle, listed, nearby, queued, play };

struct Settings {
    int site_slots = 3;
    int host_slots = 3;
    double age_step = 30;  // seconds of waiting that count as one rank; never as far as play
    double budget = 20;    // seconds a job may run while others wait in its lane before it steps aside
    int asides = 2;        // times a job steps aside for being over time; play can always move it
};

class Queue {
public:
    explicit Queue(Settings settings) : settings_(settings) {}

    // False when the release was already wanted; its rank is then the higher of the two.
    bool add(std::int64_t release, Rank rank, Lane lane, double now) {
        const auto [at, fresh] = jobs_.try_emplace(release, Job{rank, lane, false, now, 0});
        if (!fresh) at->second.rank = std::max(at->second.rank, rank);
        return fresh;
    }

    // False for a release that is not wanted.
    bool raise(std::int64_t release, Rank rank) {
        const auto at = jobs_.find(release);
        if (at == jobs_.end()) return false;
        at->second.rank = std::max(at->second.rank, rank);
        return true;
    }

    // The next job for a free slot in the lane, now running; nothing when the lane is full or nothing waits.
    std::optional<std::int64_t> take(Lane lane, double now) {
        if (running(lane) >= slots(lane)) return {};
        const auto best = first_waiting(lane, now);
        if (!best) return {};
        auto& job = jobs_.at(*best);
        job.running = true;
        job.since = now;
        return best;
    }

    // True when take() would hand out a job for the lane.
    bool can_take(Lane lane, double now) const { return running(lane) < slots(lane) && first_waiting(lane, now).has_value(); }

    // Its site step is done: it leaves its site slot and waits for a host slot.
    void advance(std::int64_t release, double now) {
        if (const auto at = jobs_.find(release); at != jobs_.end()) at->second = {at->second.rank, Lane::host, false, now, 0};
    }

    void finish(std::int64_t release) { jobs_.erase(release); }

    // With no slot free and something waiting at play: the running job to stop for it, the lowest rank, among
    // equals the one started last. Nothing when every running job is itself at play.
    std::optional<std::int64_t> move_aside(Lane lane, double now) const {
        if (running(lane) < slots(lane)) return {};
        const auto wanted = first_waiting(lane, now);
        if (!wanted || jobs_.at(*wanted).rank != Rank::play) return {};
        std::optional<std::int64_t> victim;
        for (const auto& [release, job] : jobs_) {
            if (!job.running || job.lane != lane || job.rank == Rank::play) continue;
            if (!victim) { victim = release; continue; }
            const auto& chosen = jobs_.at(*victim);
            if (job.rank < chosen.rank || (job.rank == chosen.rank && job.since > chosen.since)) victim = release;
        }
        return victim;
    }

    // A running job that has had its time while others wait in its lane, and may still be asked to step aside.
    bool over_time(std::int64_t release, double now) const {
        const auto at = jobs_.find(release);
        if (at == jobs_.end() || !at->second.running || at->second.asides >= settings_.asides) return false;
        return now - at->second.since >= settings_.budget && waiting(at->second.lane) > 0;
    }

    // Its step stopped: it waits again in the same lane, behind those already waiting at its rank.
    void aside(std::int64_t release, double now) {
        const auto at = jobs_.find(release);
        if (at == jobs_.end()) return;
        at->second.running = false;
        at->second.since = now;
        ++at->second.asides;
    }

    // The job that would be handed out next in the lane among those `named` picks out; nothing when none waits.
    template <class Named>
    std::optional<std::int64_t> first(Lane lane, double now, const Named& named) const {
        std::optional<std::int64_t> best;
        for (const auto& [release, job] : jobs_) {
            if (job.running || job.lane != lane || !named(release)) continue;
            if (!best) { best = release; continue; }
            const auto& chosen = jobs_.at(*best);
            const auto mine = standing(job, now), theirs = standing(chosen, now);
            if (mine > theirs || (mine == theirs && job.since < chosen.since)) best = release;
        }
        return best;
    }
    // How a job stands now, its waiting counted in; below zero for one that is not wanted.
    int standing(std::int64_t release, double now) const {
        const auto at = jobs_.find(release);
        return at == jobs_.end() ? -1 : standing(at->second, now);
    }
    // That job, now running; false when it is not waiting or its lane is full.
    bool start(std::int64_t release, double now) {
        const auto at = jobs_.find(release);
        if (at == jobs_.end() || at->second.running || running(at->second.lane) >= slots(at->second.lane)) return false;
        at->second.running = true;
        at->second.since = now;
        return true;
    }

    bool idle() const { return jobs_.empty(); }
    std::size_t waiting(Lane lane) const { return count(lane, false); }
    std::size_t running(Lane lane) const { return count(lane, true); }

private:
    struct Job {
        Rank rank;
        Lane lane;
        bool running;
        double since;  // waiting: when it began to wait. running: when it was taken
        int asides;
    };

    std::size_t slots(Lane lane) const {
        return static_cast<std::size_t>(std::max(1, lane == Lane::site ? settings_.site_slots : settings_.host_slots));
    }
    std::size_t count(Lane lane, bool running) const {
        return static_cast<std::size_t>(std::count_if(jobs_.begin(), jobs_.end(), [&](const auto& item) {
            return item.second.lane == lane && item.second.running == running;
        }));
    }
    // Rank as waiting has raised it: one rank per age step, short of play.
    int standing(const Job& job, double now) const {
        if (job.rank == Rank::play) return static_cast<int>(Rank::play);
        const auto steps = settings_.age_step > 0 ? static_cast<int>(std::min(8.0, (now - job.since) / settings_.age_step)) : 0;
        return std::min(static_cast<int>(job.rank) + std::max(0, steps), static_cast<int>(Rank::queued));
    }
    std::optional<std::int64_t> first_waiting(Lane lane, double now) const {
        return first(lane, now, [](std::int64_t) { return true; });
    }

    Settings settings_;
    std::map<std::int64_t, Job> jobs_;
};

}  // namespace doujin::index_queue
