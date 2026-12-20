#pragma once
// What a running worker is told from outside: which releases are wanted sooner.
#include "index_queue.hpp"

#include <array>
#include <charconv>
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

struct Search {
    std::string page, query;
    bool operator==(const Search&) const = default;
};
inline std::optional<Search> parse_search(std::string_view) { return {}; }
class Searches {
public:
    void post(Search) {}
    void close() {}
    std::optional<Search> next(const std::stop_token&) { return {}; }
};

// The one mailbox of a worker process.
inline Mailbox& mailbox() {
    static Mailbox mail;
    return mail;
}

}  // namespace doujin::worker_control
