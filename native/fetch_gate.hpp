#pragma once
// One archive session owns one transport, so its range requests run one at a time. This gate
// decides who goes next: by reader class (playback start/seek, playback streaming, metadata,
// background), FIFO within a class. Background requests are also capped in size, so a playback
// waiter waits behind at most one small request; only playback windows grow. Whatever any reader
// fetched stays in the shared span cache, so a waiter re-checks the cache before fetching.
#include "archive_range_policy.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <utility>
#include "units.hpp"

namespace doujin {

// Queued in this order (lower first). Bulk is never paced by nor cancelled with playback.
enum class ReadClass : std::uint8_t { interactive = 0, streaming = 1, metadata = 2, bulk = 3, background = 4 };
enum class ReaderRole : std::uint8_t { playback, metadata, background, bulk };

// After a playback start/seek request, background requests wait until the session has been
// quiet this long: a start is a chain of small requests, and a background request slipped into
// each gap would delay every link of it.
inline constexpr std::chrono::milliseconds startup_quiet{1000};

inline constexpr unsigned archive_lanes = 3;  // requests in flight per archive

// One read at a playback start or seek, instead of several exact decoder-sized ones.
inline constexpr std::uint64_t start_window = units::kibi{256};

// Largest request a background reader (waveform/analysis decoders, scanners) may make.
inline constexpr std::uint64_t background_window = units::kibi{256};

inline ReadClass read_class(ReaderRole role, std::uint64_t sequential_bytes) {
    switch (role) {
    case ReaderRole::playback: return stored_read_ahead(sequential_bytes) ? ReadClass::streaming : ReadClass::interactive;
    case ReaderRole::metadata: return ReadClass::metadata;
    case ReaderRole::bulk: return ReadClass::bulk;
    default: return ReadClass::background;
    }
}

inline const char* read_class_name(ReadClass klass) {
    switch (klass) {
    case ReadClass::interactive: return "playback start/seek";
    case ReadClass::streaming: return "playback";
    case ReadClass::metadata: return "metadata";
    case ReadClass::bulk: return "bulk decode";
    default: return "background";
    }
}

inline std::uint64_t class_read_ahead(ReadClass klass, std::uint64_t sequential_bytes) {
    switch (klass) {
    case ReadClass::streaming: return stored_read_ahead(sequential_bytes);
    case ReadClass::background: return std::min(stored_read_ahead(sequential_bytes), background_window);
    case ReadClass::interactive: return start_window;
    case ReadClass::bulk: return std::max(stored_read_ahead(sequential_bytes), start_window);
    default: return 0;  // metadata requests exactly what it needs
    }
}

// Playback and conversion reads reach past what they ask (link::reach); metadata and background
// reads stay as asked.
inline bool reaches(ReadClass klass) {
    return klass == ReadClass::interactive || klass == ReadClass::streaming || klass == ReadClass::bulk;
}

// Where a windowed fetch begins. A start/seek read begins exactly at the start position (aligning
// down would spend the window on bytes before the track); streaming and background windows
// align down to the cache block while that stays within the window; exact reads never move.
inline std::uint64_t fetch_start(std::uint64_t at, std::uint64_t read_ahead, ReadClass klass, std::uint64_t block) {
    if (!read_ahead || klass == ReadClass::interactive || !block) return at;
    const auto aligned = at / block * block;
    return at - aligned < read_ahead ? aligned : at;
}

// A read that jumped back and lands just before bytes already held is a decoder closing in on a place from beyond
// it: its next step is likely a smaller one, further back still. The request then begins as far before the read as
// the gap it fills is long, at most `step_back_most`, and never before `floor` (the file's or member's first byte),
// so that the next step back is already held. `held_from`: the first byte held after the read.
inline constexpr std::uint64_t step_back_most = 524'288;  // 512 KiB
inline std::uint64_t step_back_start(std::uint64_t at, std::uint64_t held_from, std::uint64_t floor) {
    if (held_from <= at || at <= floor) return at;
    const auto back = std::min({held_from - at, step_back_most, at - floor});
    return at - back;
}

class FetchGate {
public:
    using Ticket = std::uint64_t;
    using Clock = std::chrono::steady_clock;

    explicit FetchGate(unsigned lanes = 1) : FetchGate([] { return Clock::now(); }, lanes) {}
    explicit FetchGate(std::function<Clock::time_point()> clock, unsigned lanes = 1)
        : clock_(std::move(clock)), lanes_(lanes ? lanes : 1) {}

    Ticket enqueue(ReadClass klass) {
        std::lock_guard lock(mutex_);
        const auto ticket = next_++;
        waiting_.emplace(std::pair{static_cast<std::uint8_t>(klass), ticket}, ticket);
        return ticket;
    }

    // The best waiting ticket begins when a lane is free; only a start or seek takes the last one.
    bool try_begin(Ticket ticket) {
        std::lock_guard lock(mutex_);
        if (waiting_.empty() || waiting_.begin()->second != ticket || holders_.size() >= lanes_) return false;
        const auto klass = static_cast<ReadClass>(waiting_.begin()->first.first);
        if (klass != ReadClass::interactive && lanes_ > 1 && holders_.size() + 1 >= lanes_) return false;
        if ((klass == ReadClass::background || klass == ReadClass::bulk) && last_start_ &&
            clock_() - *last_start_ < startup_quiet)
            return false;
        waiting_.erase(waiting_.begin());
        holders_.emplace(ticket, klass);
        return true;
    }

    void end(Ticket ticket) {
        {
            std::lock_guard lock(mutex_);
            if (const auto found = holders_.find(ticket); found != holders_.end()) {
                if (found->second == ReadClass::interactive) last_start_ = clock_();
                holders_.erase(found);
            }
        }
        changed_.notify_all();
    }

    void cancel(Ticket ticket) {
        {
            std::lock_guard lock(mutex_);
            std::erase_if(waiting_, [ticket](const auto& item) { return item.second == ticket; });
        }
        changed_.notify_all();
    }

    // Blocks until `ticket` may start; `check` runs between short waits and may throw (abort),
    // in which case the ticket is withdrawn before the exception propagates.
    template <class Check>
    void wait(Ticket ticket, Check&& check) {
        while (!try_begin(ticket)) {
            try {
                check();
            } catch (...) {
                cancel(ticket);
                throw;
            }
            std::unique_lock lock(mutex_);
            changed_.wait_for(lock, std::chrono::milliseconds(25));
        }
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::pair<std::uint8_t, Ticket>, Ticket> waiting_;  // ordered by class, then arrival
    std::map<Ticket, ReadClass> holders_;
    std::optional<Clock::time_point> last_start_;  // end of the last start/seek request
    std::function<Clock::time_point()> clock_;
    unsigned lanes_ = 1;
    Ticket next_ = 1;
};

// Background readers of a member being played (waveform seekbars, analysis) follow the
// playback reader instead of racing ahead of it: nothing before playback's own first read,
// then what playback has fetched plus a short lead; they wait for the rest, so the bytes are
// fetched once and reused from the shared cache. Reads outside every playback run are
// "unfollowed" (no playback to follow). A follower whose playback reader leaves (track changed
// or stopped) is "orphaned": its reason to read is gone and its reads are cancelled.
// Coordinates are those of the owner: archive offsets for stored members, uncompressed member
// offsets for a shared inflater.
class PlaybackFollow {
public:
    // Half the 16 MiB session cache: bytes a follower fetches ahead survive until playback uses them.
    static constexpr std::uint64_t lead = 4 * coalesced_range_window;
    enum class Decision { allow, wait, unfollowed, orphaned };
    using Reader = std::uint64_t;
    // Per background reader: the playback reader it followed, if any.
    struct Follower {
        std::optional<Reader> leader;
        bool orphaned = false;
    };

    // A playback reader over [begin, end) (its member).
    Reader join(std::uint64_t begin, std::uint64_t end) {
        std::lock_guard lock(mutex_);
        const auto id = next_++;
        readers_.emplace(id, Run{begin, end, begin, begin, false});
        ++version_;
        return id;
    }

    void leave(Reader id) {
        {
            std::lock_guard lock(mutex_);
            readers_.erase(id);
            ++version_;
        }
        changed_.notify_all();
    }

    // Playback read [at, end): continues the current run when contiguous with it, else starts a
    // new run there (a seek).
    void played(Reader id, std::uint64_t at, std::uint64_t end) {
        {
            std::lock_guard lock(mutex_);
            const auto found = readers_.find(id);
            if (found == readers_.end()) return;
            auto& run = found->second;
            if (run.started && at >= run.start && at <= run.high) {
                run.high = std::max(run.high, end);
            } else {
                run.start = at;
                run.high = end;
                run.started = true;
            }
            ++version_;
        }
        changed_.notify_all();
    }

    Decision decide(std::uint64_t at, std::uint64_t end) const {
        std::lock_guard lock(mutex_);
        return decide_locked(at, end, nullptr);
    }

    Decision decide(std::uint64_t at, std::uint64_t end, Follower& follower) const {
        std::lock_guard lock(mutex_);
        return decide_locked(at, end, &follower);
    }

    // Blocks while the decision is `wait`; `check` runs between short waits and may throw.
    template <class Check>
    Decision wait(std::uint64_t at, std::uint64_t end, Check&& check) {
        return wait_for(at, end, std::forward<Check>(check), nullptr);
    }

    template <class Check>
    Decision wait(std::uint64_t at, std::uint64_t end, Check&& check, Follower& follower) {
        return wait_for(at, end, std::forward<Check>(check), &follower);
    }

private:
    template <class Check>
    Decision wait_for(std::uint64_t at, std::uint64_t end, Check&& check, Follower* follower) {
        for (;;) {
            std::uint64_t seen = 0;
            {
                std::lock_guard lock(mutex_);
                const auto decision = decide_locked(at, end, follower);
                if (decision != Decision::wait) return decision;
                seen = version_;
            }
            check();
            std::unique_lock lock(mutex_);
            changed_.wait_for(lock, std::chrono::milliseconds(25), [&] { return version_ != seen; });
        }
    }

    struct Run {
        std::uint64_t begin, end;  // the playback reader's member
        std::uint64_t start, high; // current contiguous run of playback reads
        bool started;              // no frontier until playback's own first read
    };

    Decision decide_locked(std::uint64_t at, std::uint64_t end, Follower* follower) const {
        if (follower) {
            if (follower->leader && !readers_.contains(*follower->leader)) follower->orphaned = true;
            if (follower->orphaned) return Decision::orphaned;
        }
        auto decision = Decision::unfollowed;
        std::optional<Reader> waited_on;
        for (const auto& item : readers_) {
            const auto& run = item.second;
            if (at < run.begin || at >= run.end) continue;
            if (!run.started) {  // playback has not fetched yet: let it go first
                decision = Decision::wait;
                if (!waited_on) waited_on = item.first;
                continue;
            }
            if (at < run.start) continue;
            if (end <= run.high + lead) {
                if (follower) follower->leader = item.first;
                return Decision::allow;
            }
            decision = Decision::wait;
            if (!waited_on) waited_on = item.first;
        }
        if (follower && waited_on) follower->leader = waited_on;
        return decision;
    }

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::map<Reader, Run> readers_;
    Reader next_ = 1;
    std::uint64_t version_ = 0;
};

// A follower's read the follow rule allows fetches bytes playback will consume, so it is fetched
// with playback's streaming class (not held after starts); other background reads stay background.
inline ReadClass follower_class(PlaybackFollow::Decision decision) {
    return decision == PlaybackFollow::Decision::allow ? ReadClass::streaming : ReadClass::background;
}

// Scoped holder of the gate for one request.
class FetchTurn {
public:
    template <class Check>
    FetchTurn(FetchGate& gate, ReadClass klass, Check&& check) : gate_(gate), ticket_(gate.enqueue(klass)) {
        gate_.wait(ticket_, std::forward<Check>(check));
    }
    ~FetchTurn() { gate_.end(ticket_); }
    FetchTurn(const FetchTurn&) = delete;
    FetchTurn& operator=(const FetchTurn&) = delete;

private:
    FetchGate& gate_;
    FetchGate::Ticket ticket_;
};

}  // namespace doujin
