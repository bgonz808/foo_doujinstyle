#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// The one cursor over a decoded member, whatever its packing: the timing of each read, the trace it belongs to,
// playback's place for background readers to follow and the class each read is fetched with are kept here once.
class MemberCursor : public file_readonly {
public:
    explicit MemberCursor(std::shared_ptr<MemberReader> member, doujin::ReaderRole role = doujin::ReaderRole::playback) :
        member_(std::move(member)), role_(role) {
        if (role_ == doujin::ReaderRole::playback) membership_.emplace(member_->follow(), 0, member_->size());
    }
    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        const doujin::timeline::Following following(started_by_);
        const doujin::timeline::ReadTimer timer;
        auto klass = role_ == doujin::ReaderRole::background ? doujin::ReadClass::background
            : role_ == doujin::ReaderRole::bulk ? doujin::ReadClass::bulk
            : role_ == doujin::ReaderRole::metadata ? doujin::ReadClass::metadata
            : (coalescing_ && sequential_ ? doujin::ReadClass::streaming : doujin::ReadClass::interactive);
        if (role_ == doujin::ReaderRole::background) {
            const auto decision = member_->follow().wait(position_, position_ + bytes, [&] { abort.check(); }, follower_);
            if (decision == doujin::PlaybackFollow::Decision::orphaned) {
                if (!reported_)
                    console::print("DoujinStyle: background reader cancelled (the playback it followed moved on)");
                reported_ = true;
                throw exception_aborted();
            }
            klass = doujin::follower_class(decision);
        }
        bool from_memory = false;
        const auto done = member_->read(position_, buffer, bytes, abort, {klass, coalescing_, sequential_}, from_memory);
        timer.done(done, from_memory);
        if (membership_ && done) membership_->played(position_, position_ + done);
        position_ += done;
        sequential_ = done != 0;
        return done;
    }
    t_filesize get_size(abort_callback&) override { return member_->size(); }
    t_filesize get_position(abort_callback&) override { return position_; }
    void seek(t_filesize at, abort_callback& abort) override {
        abort.check();
        if (at > member_->size()) throw exception_io_seek_out_of_range();
        position_ = at;
        sequential_ = false;
    }
    void reopen(abort_callback& abort) override { seek(0, abort); }
    bool can_seek() override { return true; }
    bool is_remote() override { return true; }
    bool get_content_type(pfc::string_base&) override { return false; }
    void start_coalescing() { coalescing_ = coalesce_deflate_ranges.get(); }

private:
    std::shared_ptr<MemberReader> member_;
    t_filesize position_ = 0;
    std::atomic<bool> coalescing_{false};
    bool sequential_ = false;
    doujin::ReaderRole role_;
    doujin::PlaybackFollow::Follower follower_;
    bool reported_ = false;
    std::optional<FollowMembership> membership_;  // after member_: leaves before it is released
    std::shared_ptr<doujin::timeline::Tally> started_by_ = doujin::timeline::started_by();
};
using DeflateCursor = MemberCursor;
