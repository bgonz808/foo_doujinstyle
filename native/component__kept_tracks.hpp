#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// The open-track tier (open_tracks.hpp): the archive ranges of members open for playback, the sessions holding
// them, and each session's share of the tier's budget. Closed tracks keep theirs for the grace period.
class KeptTracks {
public:
    void open(const std::string& key, const std::shared_ptr<RangeObject>& session, std::uint64_t first, std::uint64_t size) {
        if (!session || !size) return;
        {
            const std::lock_guard lock(mutex_);
            members_[key] = {session, first, first + size - 1};
        }
        tracks_.open(key, size);
        rebalance();
    }

    void close(const std::string& key) {
        const auto now = std::chrono::steady_clock::now();
        tracks_.close(key, now);
        rebalance();
        if (const auto expiry = tracks_.next_expiry()) {
            const auto wait = std::chrono::duration<double>(*expiry - now).count() + 0.5;
            fb2k::inMainThread([this, wait] { fb2k::callLater(wait, [this] { rebalance(); }); });
        }
    }

    // Each session gets the ranges of its tracks that hold a share and the sum of their shares; tracks past their
    // grace period are forgotten.
    void rebalance() {
        const auto grants = tracks_.grants(std::chrono::steady_clock::now());
        struct Share {
            std::shared_ptr<RangeObject> session;
            std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
            std::size_t budget = 0;
        };
        std::map<RangeObject*, Share> shares;
        {
            const std::lock_guard lock(mutex_);
            for (auto it = members_.begin(); it != members_.end();) {
                auto session = it->second.session.lock();
                const auto grant = std::find_if(grants.begin(), grants.end(),
                                                [&](const auto& candidate) { return candidate.key == it->first; });
                if (session) {
                    auto& share = shares[session.get()];
                    share.session = session;
                    if (grant != grants.end() && grant->bytes) {
                        share.ranges.emplace_back(it->second.first, it->second.last);
                        share.budget += static_cast<std::size_t>(grant->bytes);
                    }
                }
                it = !session || grant == grants.end() ? members_.erase(it) : std::next(it);
            }
        }
        for (auto& [raw, share] : shares) share.session->keep(std::move(share.ranges), share.budget);
    }

    // What the tier holds now, for the Caches page.
    struct Usage {
        std::uint64_t open = 0, closed = 0, open_tracks = 0, closed_tracks = 0, budget = 0;
    };
    Usage usage() {
        Usage out;
        out.budget = tracks_.budget();
        const auto grants = tracks_.grants(std::chrono::steady_clock::now());
        const std::lock_guard lock(mutex_);
        for (const auto& grant : grants) {
            ++(grant.open ? out.open_tracks : out.closed_tracks);
            const auto found = members_.find(grant.key);
            if (found == members_.end()) continue;
            if (const auto session = found->second.session.lock())
                (grant.open ? out.open : out.closed) += session->kept_within(found->second.first, found->second.last);
        }
        return out;
    }

private:
    struct Member {
        std::weak_ptr<RangeObject> session;
        std::uint64_t first = 0, last = 0;  // inclusive archive range
    };
    doujin::OpenTracks tracks_;
    std::mutex mutex_;
    std::unordered_map<std::string, Member> members_;
};
