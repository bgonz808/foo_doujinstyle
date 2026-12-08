#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class RangeCursor : public file_readonly {
public:
    using Overlay = std::optional<std::pair<std::uint64_t, std::vector<std::uint8_t>>>;  // member-relative
    // Sees each read's member bytes (member-relative offset) as fetched, before any overlay.
    using Observer = std::function<void(std::uint64_t, std::span<const std::uint8_t>)>;
    RangeCursor(std::shared_ptr<RangeObject> resource, std::uint64_t start, std::uint64_t length,
                doujin::SingleMemberZip envelope = {}, Overlay overlay = std::nullopt,
                doujin::ReaderRole role = doujin::ReaderRole::playback, Observer observer = {}) :
        resource_(std::move(resource)), start_(start), length_(length), envelope_(std::move(envelope)),
        overlay_(std::move(overlay)), role_(role), observer_(std::move(observer)) {
        if (role_ == doujin::ReaderRole::playback)
            membership_.emplace(resource_->follow(), start_, start_ + length_);
        if (resource_) resource_->reader_opened();
    }
    ~RangeCursor() {
        if (!resource_) return;
        resource_->reader_closed();
        resource_->end_stream(this);
        resource_->record_saved(tally_);
    }
    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        abort.check();
        const doujin::timeline::Following following(started_by_);
        const doujin::timeline::ReadTimer timer;
        auto* output = static_cast<unsigned char*>(buffer);
        const auto wanted = std::min<std::uint64_t>(bytes, get_size(abort) - position_);
        const auto header = envelope_.header.size();
        const auto trailer_at = header + length_;
        t_size written = 0;
        std::uint64_t uncached = 0;  // bytes that came from a fetch rather than memory
        while (written < wanted) {
            const auto remaining = static_cast<std::size_t>(wanted - written);
            std::size_t count;
            if (position_ < header) {
                // The selected chunk cannot exceed size_t-sized `remaining`, even on Win32.
                count = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, header - position_));
                std::memcpy(output + written, envelope_.header.data() + position_, count);
            } else if (position_ < trailer_at) {
                count = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, trailer_at - position_));
                // Exact demand at startup and after seeks; growing windows while reads stay sequential.
                const auto at = start_ + position_ - header;
                const auto sequential = tracker_.sequential(at);
                auto klass = doujin::read_class(role_, sequential);
                // A background reader of a member being played reads behind playback (+ an 8 MiB
                // lead) with playback's streaming class, since playback consumes those bytes; once
                // the playback it followed has left, its reads are cancelled.
                if (role_ == doujin::ReaderRole::background) {
                    const auto decision = resource_->follow().wait(at, at + count, [&] { abort.check(); }, follower_);
                    if (decision == doujin::PlaybackFollow::Decision::orphaned) cancel_orphan();
                    klass = doujin::follower_class(decision);
                }
                // Cursor move: 0 sequential, 1 forward, 2 backward, 3 new.
                const int move = !last_end_ ? 3 : at == *last_end_ ? 0 : at > *last_end_ ? 1 : 2;
                const auto distance = !last_end_ ? 0 : at > *last_end_ ? at - *last_end_ : *last_end_ - at;
                const auto window = static_cast<std::size_t>(doujin::class_read_ahead(klass, sequential));
                if (role_ == doujin::ReaderRole::playback || role_ == doujin::ReaderRole::bulk)
                    resource_->stream_reader(this, at, sequential, klass, start_ + length_, 0, count);
                const auto before = g_read_tally;
                const auto got = resource_->read_at(at, output + written, count, abort, window,
                                                    start_ + length_, stream_block_size, klass);
                tally_.cached += g_read_tally.cached - before.cached;
                tally_.joined += g_read_tally.joined - before.joined;
                tally_.total += g_read_tally.total - before.total;
                tally_.reads += g_read_tally.reads - before.reads;
                uncached += count - std::min<std::uint64_t>(count, g_read_tally.cached - before.cached);
                if (got != count) throw exception_io_data("Short read from remote ZIP member");
                if (role_ == doujin::ReaderRole::playback && g_read_effort >= 2)
                    resource_->record_cursor(move, window ? window : count, distance);
                last_end_ = at + count;
                tracker_.consumed(at, count);
                if (membership_) membership_->played(at, at + count);
                if (observer_) observer_(at - start_, std::span<const std::uint8_t>(output + written, count));
                if (overlay_)
                    doujin::flac::apply_overlay(at - start_, std::span(output + written, count), overlay_->first,
                                                overlay_->second);
            } else {
                count = remaining;
                std::memcpy(output + written, envelope_.trailer.data() + position_ - trailer_at, count);
            }
            written += count;
            position_ += count;
        }
        timer.done(written, uncached == 0);
        return written;
    }
    t_filesize get_size(abort_callback&) override { return envelope_.header.size() + length_ + envelope_.trailer.size(); }
    t_filesize get_position(abort_callback&) override { return position_; }
    void seek(t_filesize at, abort_callback& abort) override {
        abort.check();
        if (at > get_size(abort)) throw exception_io_seek_out_of_range();
        position_ = at;
    }
    void reopen(abort_callback& abort) override { seek(0, abort); }
    bool can_seek() override { return true; }
    bool is_remote() override { return true; }
    bool get_content_type(pfc::string_base&) override { return false; }

private:
    std::shared_ptr<RangeObject> resource_;
    ReadTally tally_{};
    std::uint64_t start_, length_;
    doujin::SingleMemberZip envelope_;
    t_filesize position_ = 0;
    doujin::StoredReadTracker tracker_;
    std::optional<std::uint64_t> last_end_;  // where the previous read ended (cursor statistics)
    [[noreturn]] void cancel_orphan() {
        if (!reported_)
            console::print("DoujinStyle: background reader cancelled (the playback it followed moved on)");
        reported_ = true;
        throw exception_aborted();
    }

    Overlay overlay_;
    doujin::ReaderRole role_;
    Observer observer_;
    doujin::PlaybackFollow::Follower follower_;
    bool reported_ = false;
    std::optional<FollowMembership> membership_;  // after resource_: leaves before it is released
    std::shared_ptr<doujin::timeline::Tally> started_by_ = doujin::timeline::started_by();
};
