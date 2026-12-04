#pragma once
// Reusing resolved download links, per hosting provider. Some hosts hand out a short-lived direct
// link after a page or API step (MediaFire: share page -> CDN link); reusing it for the next open of
// the same archive skips that step. The fast way is the default; when a reused link fails, the open
// falls back to resolving again at once, and that host's fast way rests for a cool-down (10 min,
// doubling per consecutive failure up to 60 min) before one more try. A success resets it.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <optional>

namespace doujin::links {

enum class Host : std::size_t { mediafire, mega, direct, count };

struct Policy {
    bool reusable;
    std::chrono::seconds lifetime;
};

inline Policy policy(Host host) {
    switch (host) {
    case Host::mediafire: return {true, std::chrono::minutes(5)};
    default: return {false, std::chrono::seconds(0)};  // MEGA: not implemented; direct: nothing resolved
    }
}

class LinkBreaker {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::minutes base_cooldown{10}, max_cooldown{60};

    bool try_fast(Host host, Clock::time_point now) const {
        const auto& state = states_[static_cast<std::size_t>(host)];
        return !state.resting_until || now >= *state.resting_until;
    }

    void failed(Host host, Clock::time_point now) {
        auto& state = states_[static_cast<std::size_t>(host)];
        auto cooldown = Clock::duration(base_cooldown);
        for (unsigned i = 0; i < state.failures && cooldown < max_cooldown; ++i) cooldown *= 2;
        cooldown = std::min<Clock::duration>(cooldown, max_cooldown);
        state.resting_until = now + cooldown;
        ++state.failures;
    }

    void succeeded(Host host) { states_[static_cast<std::size_t>(host)] = {}; }

private:
    struct State {
        unsigned failures = 0;
        std::optional<Clock::time_point> resting_until;
    };
    std::array<State, static_cast<std::size_t>(Host::count)> states_{};
};

}  // namespace doujin::links
