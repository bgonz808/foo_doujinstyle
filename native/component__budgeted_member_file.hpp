#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// Bounded decoder startup over any archive member and any audio format: compressed members
// read through the shared inflater (compressed input counted), stored members through an
// exact-range cursor (a far seek is one small request). Limits follow the member's storage.
class BudgetedMemberFile : public file_readonly {
public:
    BudgetedMemberFile(std::shared_ptr<RangeObject> resource, const doujin::ZipMember& entry,
                       std::shared_ptr<DeflatedMember> member, bool seekable) :
        resource_(std::move(resource)), entry_(entry), member_(std::move(member)),
        seekable_(seekable), budget_(doujin::startup_limits(storage())) {}

    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        abort.check();
        const doujin::timeline::Following following(started_by_);
        if (buffered_.is_valid()) return buffered_->read(buffer, bytes, abort);
        const doujin::timeline::ReadTimer timer;
        const auto requested = static_cast<t_size>(std::min<std::uint64_t>(bytes, entry_.size - position_));
        if (!budget_.allow_read(position_, requested)) {
            console::print(("DoujinStyle: decoder startup blocked read at member byte " + std::to_string(position_) +
                " | requested " + std::to_string(requested) + " bytes").c_str());
            throw IoBudgetExceeded("Decoder startup read limit reached");
        }
        t_size done = 0;
        if (member_) {
            bool from_memory = false;
            done = member_->read_at(position_, buffer, requested, abort, &budget_, false, false,
                                    doujin::ReadClass::interactive, &from_memory);
            timer.done(done, from_memory);
        } else {
            if (!stored_.is_valid()) stored_ = open_member_cursor(resource_, entry_, abort);
            stored_->seek(position_, abort);
            done = stored_->read(buffer, requested, abort);  // the stored cursor counts this read
        }
        position_ += done;
        return done;
    }

    t_filesize get_size(abort_callback&) override { return seekable_ ? entry_.size : filesize_invalid; }
    t_filesize get_position(abort_callback& abort) override {
        return buffered_.is_valid() ? buffered_->get_position(abort) : position_;
    }

    void seek(t_filesize at, abort_callback& abort) override {
        abort.check();
        if (!seekable_) {
            budget_.refuse_stream_seek();
            throw exception_io_object_not_seekable();
        }
        if (at > entry_.size) throw exception_io_seek_out_of_range();
        if (!budget_.allow_seek(at)) {
            console::print(("DoujinStyle: decoder startup blocked seek to member byte " + std::to_string(at)).c_str());
            throw IoBudgetExceeded("Decoder startup sought outside the prefix");
        }
        if (buffered_.is_valid()) buffered_->seek(at, abort);
        else position_ = at;
    }

    void reopen(abort_callback& abort) override {
        abort.check();
        if (buffered_.is_valid()) buffered_->reopen(abort);
        else position_ = 0;
    }

    bool can_seek() override { return seekable_; }
    bool is_remote() override { return true; }
    bool get_content_type(pfc::string_base&) override { return false; }
    bool rejected() const { return budget_.rejected(); }
    void permit_playback_reads() { budget_.finish(); }
    // The decoder's metadata query after first audio gets a fresh allowance of the same kind.
    void arm_metadata_query() { budget_.rearm(doujin::startup_limits(storage())); }

    void install_buffering(abort_callback& abort) {
        if (const auto buffering = foobar2000_io::read_ahead_tools::tryGet()) {
            // The typed cursor stays in this scope while `source` is used (as before 424): the
            // strict analyzer cannot follow the SDK's reference count across an inner scope.
            service_ptr_t<DeflateCursor> cursor;
            if (member_) {
                cursor = fb2k::service_new<DeflateCursor>(member_);
                cursor->start_coalescing();
            }
            file::ptr source = cursor.is_valid() ? file::ptr(cursor)
                : stored_.is_valid() ? stored_ : open_member_cursor(resource_, entry_, abort);
            source->seek(position_, abort);
            buffering->open_file_helper(source, nullptr, abort);
            if (source.is_valid() && source->get_position(abort) == position_) {
                buffered_ = std::move(source);
                console::print("DoujinStyle: bounded decoder running with foobar2000 playback buffering");
            }
        }
    }

private:
    doujin::MemberStorage storage() const {
        return member_ ? doujin::MemberStorage::compressed : doujin::MemberStorage::stored;
    }

    std::shared_ptr<RangeObject> resource_;
    doujin::ZipMember entry_;
    std::shared_ptr<DeflatedMember> member_;  // null for stored members
    file::ptr stored_;
    bool seekable_;
    t_filesize position_ = 0;
    file::ptr buffered_;
    doujin::DecoderIoBudget budget_;
    std::shared_ptr<doujin::timeline::Tally> started_by_ = doujin::timeline::started_by();
};
