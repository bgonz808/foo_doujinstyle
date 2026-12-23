#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// What every cursor over a member keeps, whatever the member's packing: whose reader it is, the trace its reads
// belong to, and playback's place over the member, which playback reports and background readers keep behind.
class CursorFront {
public:
    // `begin`, `end`: the member's extent in the offsets `follow` is kept in.
    CursorFront(doujin::PlaybackFollow& follow, doujin::ReaderRole role, std::uint64_t begin, std::uint64_t end) :
        follow_(&follow), role_(role) {
        if (role_ == doujin::ReaderRole::playback) membership_.emplace(follow, begin, end);
    }
    doujin::ReaderRole role() const { return role_; }
    // The trace this cursor was opened under: each of its reads is made within it.
    const std::shared_ptr<doujin::timeline::Tally>& started_by() const { return started_by_; }

    // A background reader keeps behind the playback it follows: the class to read [at, end) with, or nothing for a
    // reader of any other role. Once that playback has left, its reads are cancelled.
    std::optional<doujin::ReadClass> behind_playback(std::uint64_t at, std::uint64_t end, abort_callback& abort) {
        if (role_ != doujin::ReaderRole::background) return std::nullopt;
        const auto decision = follow_->wait(at, end, [&] { abort.check(); }, follower_);
        if (decision == doujin::PlaybackFollow::Decision::orphaned) {
            if (!reported_)
                console::print("DoujinStyle: background reader cancelled (the playback it followed moved on)");
            reported_ = true;
            throw exception_aborted();
        }
        return doujin::follower_class(decision);
    }
    // Playback read [at, end).
    void played(std::uint64_t at, std::uint64_t end) {
        if (membership_) membership_->played(at, end);
    }

private:
    doujin::PlaybackFollow* follow_;
    doujin::ReaderRole role_;
    doujin::PlaybackFollow::Follower follower_;
    bool reported_ = false;
    std::optional<FollowMembership> membership_;
    std::shared_ptr<doujin::timeline::Tally> started_by_ = doujin::timeline::started_by();
};
