#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// The one cursor over a decoded member, whatever its packing: each read is timed and fetched with its class here
// once. What it shares with the cursor over a stored member is in CursorFront.
class MemberCursor : public file_readonly {
public:
    explicit MemberCursor(std::shared_ptr<MemberReader> member, doujin::ReaderRole role = doujin::ReaderRole::playback) :
        member_(std::move(member)), role_(role), front_(member_->follow(), role, 0, member_->size()) {}
    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        const doujin::timeline::Following following(front_.started_by());
        const doujin::timeline::ReadTimer timer;
        auto klass = role_ == doujin::ReaderRole::background ? doujin::ReadClass::background
            : role_ == doujin::ReaderRole::bulk ? doujin::ReadClass::bulk
            : role_ == doujin::ReaderRole::metadata ? doujin::ReadClass::metadata
            : (coalescing_ && sequential_ ? doujin::ReadClass::streaming : doujin::ReadClass::interactive);
        if (const auto behind = front_.behind_playback(position_, position_ + bytes, abort)) klass = *behind;
        bool from_memory = false;
        const auto done = member_->read(position_, buffer, bytes, abort, {klass, coalescing_, sequential_}, from_memory);
        timer.done(done, from_memory);
        if (done) front_.played(position_, position_ + done);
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
    CursorFront front_;  // after member_: leaves playback's place before the member is released
};
using DeflateCursor = MemberCursor;
