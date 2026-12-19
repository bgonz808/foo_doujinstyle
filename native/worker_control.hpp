#pragma once
// What a running worker is told from outside: which releases are wanted sooner.
#include "index_queue.hpp"

#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace doujin::worker_control {

using Raise = std::pair<std::int64_t, index_queue::Rank>;

inline std::optional<Raise> parse(std::string_view) { return {}; }

class Mailbox {
public:
    void post(Raise) {}
    std::vector<Raise> take() { return {}; }
};

}  // namespace doujin::worker_control
