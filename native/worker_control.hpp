#pragma once
// What a running worker is told from outside: which releases are wanted sooner.
#include "index_queue.hpp"

#include <array>
#include <charconv>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace doujin::worker_control {

using Raise = std::pair<std::int64_t, index_queue::Rank>;

// "raise <release> <rank>", the rank by name. Anything else is not a request.
inline std::optional<Raise> parse(std::string_view line) {
    if (line.ends_with('\r')) line.remove_suffix(1);
    constexpr std::string_view verb = "raise ";
    if (!line.starts_with(verb)) return {};
    line.remove_prefix(verb.size());
    const auto space = line.find(' ');
    if (space == line.npos) return {};
    const auto digits = line.substr(0, space), name = line.substr(space + 1);
    std::int64_t release = 0;
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), release);
    if (error != std::errc{} || end != digits.data() + digits.size() || release <= 0) return {};
    using index_queue::Rank;
    constexpr std::array<std::pair<std::string_view, Rank>, 5> ranks{{
        {"idle", Rank::idle}, {"listed", Rank::listed}, {"nearby", Rank::nearby}, {"queued", Rank::queued}, {"play", Rank::play}}};
    for (const auto& [word, rank] : ranks)
        if (name == word) return Raise{release, rank};
    return {};
}

// Requests posted from one thread and taken, in order and once, by the coordinator.
class Mailbox {
public:
    void post(Raise raise) {
        const std::lock_guard lock(guard_);
        waiting_.push_back(raise);
    }
    std::vector<Raise> take() {
        const std::lock_guard lock(guard_);
        return std::exchange(waiting_, {});
    }

private:
    std::mutex guard_;
    std::vector<Raise> waiting_;
};

// A further search for a worker asked to stay: the page already in hand for it (empty: none), and the address.
struct Search {
    std::string page, query;
    bool again = false;  // the listener asked for it again: what failed lately is tried again
    bool operator==(const Search&) const = default;
};

// "search <page>\t<query>", or "again <page>\t<query>" for one the listener asked for again. Anything else is not a search.
inline std::optional<Search> parse_search(std::string_view line) {
    if (line.ends_with('\r')) line.remove_suffix(1);
    constexpr std::string_view verb = "search ", verb_again = "again ";
    const bool again = line.starts_with(verb_again);
    if (!again && !line.starts_with(verb)) return {};
    line.remove_prefix(again ? verb_again.size() : verb.size());
    const auto tab = line.find('\t');
    if (tab == line.npos || line.find('\t', tab + 1) != line.npos || tab + 1 == line.size()) return {};
    return Search{std::string(line.substr(0, tab)), std::string(line.substr(tab + 1)), again};
}

// Searches posted from the thread reading the worker's input, taken one at a time when the worker is ready.
class Searches {
public:
    void post(Search search) {
        {
            const std::lock_guard lock(guard_);
            waiting_.push_back(std::move(search));
        }
        changed_.notify_all();
    }
    // The input ended: nothing more will come.
    void close() {
        {
            const std::lock_guard lock(guard_);
            closed_ = true;
        }
        changed_.notify_all();
    }
    // The next search, waiting for one; nothing when the input ended or a stop was asked for.
    std::optional<Search> next(const std::stop_token& stop) {
        std::unique_lock lock(guard_);
        changed_.wait(lock, stop, [&] { return closed_ || !waiting_.empty(); });
        if (waiting_.empty()) return {};
        auto search = std::move(waiting_.front());
        waiting_.erase(waiting_.begin());
        return search;
    }

private:
    std::mutex guard_;
    std::condition_variable_any changed_;
    std::vector<Search> waiting_;
    bool closed_ = false;
};

inline Searches& searches() {
    static Searches kept;
    return kept;
}

// The one mailbox of a worker process.
inline Mailbox& mailbox() {
    static Mailbox mail;
    return mail;
}

}  // namespace doujin::worker_control
