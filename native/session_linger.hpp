#pragma once
// Keeps recently used archive sessions alive between tracks, bounded. The session in use stays
// whole until it has been idle `active_for`; then it is thinned (its run starts and header kept)
// and kept `thinned_for`. A session superseded by another archive is thinned at once. At most
// `max_thinned` thinned sessions are kept, oldest released first. Reopening a kept session makes
// it active again. A Session provides last_used() and thin(); the caller drives sweep() from a
// timer at next_deadline().
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <list>
#include <memory>
#include <optional>
#include <string>

namespace doujin {

template <class Session>
class SessionLinger {
public:
    using Clock = std::chrono::steady_clock;

    SessionLinger(Clock::duration active_for, Clock::duration thinned_for, std::size_t max_thinned) :
        active_for_(active_for), thinned_for_(thinned_for), max_thinned_(max_thinned) {}

    void retain(const std::string& key, std::shared_ptr<Session> session, Clock::time_point now) {
        if (active_ && active_->key == key) {
            active_->session = std::move(session);
            return;
        }
        std::erase_if(thinned_, [&](const Held& held) { return held.key == key; });
        if (active_) demote(std::move(*active_), now);
        active_ = Held{key, std::move(session), {}};
    }

    void sweep(Clock::time_point now) {
        if (active_ && now - active_->session->last_used() > active_for_) {
            auto held = std::move(*active_);
            active_.reset();
            demote(std::move(held), now);
        }
        std::erase_if(thinned_, [&](const Held& held) { return now >= held.until; });
    }

    std::optional<Clock::time_point> next_deadline() const {
        std::optional<Clock::time_point> next;
        if (active_) next = active_->session->last_used() + active_for_;
        for (const auto& held : thinned_)
            if (!next || held.until < *next) next = held.until;
        return next;
    }

    // Releases every held session (shutdown).
    void clear() {
        active_.reset();
        thinned_.clear();
    }

    std::size_t held() const { return thinned_.size() + (active_ ? 1 : 0); }

    // Every held session, and whether it is the active one.
    template <class Visit>
    void each(Visit visit) const {
        if (active_) visit(*active_->session, true);
        for (const auto& held : thinned_) visit(*held.session, false);
    }

private:
    struct Held {
        std::string key;
        std::shared_ptr<Session> session;
        Clock::time_point until;
    };

    void demote(Held held, Clock::time_point now) {
        held.session->thin();
        held.until = now + thinned_for_;
        thinned_.push_front(std::move(held));
        while (thinned_.size() > max_thinned_) thinned_.pop_back();
    }

    Clock::duration active_for_;
    Clock::duration thinned_for_;
    std::size_t max_thinned_;
    std::optional<Held> active_;
    std::list<Held> thinned_;  // newest first
};

}  // namespace doujin
