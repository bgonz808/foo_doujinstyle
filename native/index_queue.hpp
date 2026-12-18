#pragma once
// Which release is indexed next, and which running one gives way.
#include <cstdint>
#include <optional>

namespace doujin::index_queue {

enum class Lane { site, host };
enum class Rank { idle, listed, near, queued, play };

struct Settings {
    int site_slots = 3;
    int host_slots = 3;
    double age_step = 30;
    double budget = 20;
};

class Queue {
public:
    explicit Queue(Settings) {}
    bool add(std::int64_t, Rank, Lane, double) { return false; }
    bool raise(std::int64_t, Rank) { return false; }
    std::optional<std::int64_t> take(Lane, double) { return {}; }
    void advance(std::int64_t, double) {}
    void finish(std::int64_t) {}
    std::optional<std::int64_t> move_aside(Lane, double) const { return {}; }
    bool over_time(std::int64_t, double) const { return false; }
    void aside(std::int64_t, double) {}
    bool idle() const { return true; }
    std::size_t waiting(Lane) const { return 0; }
    std::size_t running(Lane) const { return 0; }
};

}  // namespace doujin::index_queue
