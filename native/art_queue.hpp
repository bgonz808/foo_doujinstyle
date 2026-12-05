#pragma once

// The cover queue (owner, 2026-12-05). The worker once dropped every cover asked for while 64 were
// waiting, so searches streaming 20 results a page lost covers for good. Now nothing is dropped below
// an adversarial bound, each cover is asked for once, covers on screen go first, and a failed fetch is
// tried once more at the back. Not thread-safe: the artwork pool holds its own lock. Portable.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

namespace doujin::art_queue {

// Site art is taken as it is; this ceiling only stops a broken or hostile response from filling
// memory (owner, 2026-12-05: "Maybe upper bounds for adversarial things").
inline constexpr std::size_t art_ceiling = 32u * 1024 * 1024;

struct Task {
    std::int64_t id;
    std::string url;  // empty: the release's site thumbnail
};

class Queue {
public:
    static constexpr std::size_t most = 100'000;  // hostile input only; a real search is far below

    // False when the cover was asked for already (waiting, in flight, fetched or given up) or at the bound.
    bool push(std::int64_t id, std::string url) {
        if (state_.size() >= most || state_.contains(id)) return false;
        state_[id] = {State::waiting, 0, url};
        waiting_.push_back({id, std::move(url)});
        return true;
    }

    std::optional<Task> pop() {
        while (!waiting_.empty()) {
            auto task = std::move(waiting_.front());
            waiting_.pop_front();
            auto& entry = state_[task.id];
            if (entry.state != State::waiting) continue;  // promoted copy already taken
            entry.state = State::fetching;
            ++entry.attempts;
            return task;
        }
        return std::nullopt;
    }

    // Covers on screen first, in the order given; ids not waiting are ignored.
    void promote(std::span<const std::int64_t> ids) {
        for (auto at = ids.rbegin(); at != ids.rend(); ++at) {
            const auto found = state_.find(*at);
            if (found == state_.end() || found->second.state != State::waiting) continue;
            waiting_.push_front({*at, found->second.url});  // the later copy is skipped by pop()
        }
    }

    void finished(std::int64_t id, bool fetched) {
        const auto found = state_.find(id);
        if (found == state_.end()) return;
        auto& entry = found->second;
        if (fetched || entry.attempts >= 2) {
            entry.state = State::settled;
            return;
        }
        entry.state = State::waiting;
        waiting_.push_back({id, entry.url});
    }

    std::size_t size() const {
        std::size_t count = 0;
        for (const auto& [id, entry] : state_) count += entry.state == State::waiting;
        return count;
    }

private:
    enum class State : std::uint8_t { waiting, fetching, settled };
    struct Entry {
        State state;
        int attempts;
        std::string url;
    };
    std::deque<Task> waiting_;
    std::unordered_map<std::int64_t, Entry> state_;
};
}  // namespace doujin::art_queue
