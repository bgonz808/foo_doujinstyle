#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// A compressed RAR member being read: decoded front to back on its own thread as its packed bytes arrive, and
// kept whole while a reader holds it, so that every position already decoded is read from memory. A position not
// decoded yet waits for the decoding to reach it.
class RarMember {
public:
    RarMember(std::shared_ptr<RangeObject> resource, const doujin::ZipMember& entry)
        : resource_(std::move(resource)), entry_(entry) {
        resource_->reader_opened();
    }
    ~RarMember() {
        stop_.abort();
        if (thread_.joinable()) thread_.join();
        resource_->reader_closed();
        resource_->end_stream(this);
    }
    RarMember(const RarMember&) = delete;
    RarMember& operator=(const RarMember&) = delete;

    std::uint64_t size() const { return entry_.size; }

    std::size_t read_at(std::uint64_t at, void* to, std::size_t bytes, abort_callback& abort) {
        std::call_once(started_, [this] { thread_ = std::thread([this] { decode(); }); });
        std::unique_lock lock(mutex_);
        for (;;) {
            if (at < decoded_.size()) {
                const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes, decoded_.size() - at));
                std::memcpy(to, decoded_.data() + at, count);
                return count;
            }
            if (failed_) throw exception_io_data("The RAR member could not be decoded");
            if (finished_ || at >= entry_.size) return 0;
            arrived_.wait_for(lock, std::chrono::milliseconds(50));
            lock.unlock();
            abort.check();
            lock.lock();
        }
    }

private:
    void decode() noexcept {
        bool good = false;
        try {
            {
                const std::lock_guard lock(mutex_);
                decoded_.reserve(entry_.size);
            }
            std::uint64_t taken = 0;
            const auto end = entry_.offset + entry_.packed_size;
            const auto outcome = doujin::rar::unpack_stream(
                doujin::rar_algorithm(entry_), doujin::rar_window(entry_), entry_.size,
                [&](char* to, std::size_t room) -> std::size_t {
                    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(room, entry_.packed_size - taken));
                    if (count == 0 || stop_.is_aborting()) return 0;
                    // What the decoder's next run needs, in one request.
                    const auto run = static_cast<std::size_t>(doujin::decoded_member_window(entry_.packed_size, taken));
                    const auto got = resource_->read_at(entry_.offset + taken, to, count, stop_, run, end, run,
                                                        doujin::ReadClass::streaming);
                    taken += got;
                    return got;
                },
                [&](std::string_view piece) {
                    {
                        const std::lock_guard lock(mutex_);
                        decoded_.append(piece);
                    }
                    arrived_.notify_all();
                    return !stop_.is_aborting();
                });
            const std::lock_guard lock(mutex_);
            good = outcome == doujin::rar::Unpacked::complete && doujin::rar::crc32(decoded_) == entry_.crc;
        } catch (...) {
        }
        {
            const std::lock_guard lock(mutex_);
            finished_ = good;
            failed_ = !good;
        }
        arrived_.notify_all();
    }

    std::shared_ptr<RangeObject> resource_;
    doujin::ZipMember entry_;
    std::mutex mutex_;
    std::condition_variable arrived_;
    std::string decoded_;
    bool finished_ = false, failed_ = false;
    abort_callback_impl stop_;
    std::once_flag started_;
    std::thread thread_;
};

struct RarMembers {
    std::mutex mutex;
    std::map<std::pair<RangeObject*, std::uint64_t>, std::weak_ptr<RarMember>> members;
};
RarMembers& rar_members() {
    static RarMembers held;
    return held;
}

// One decoding of a member for all who read it at once.
std::shared_ptr<RarMember> shared_rar_member(const std::shared_ptr<RangeObject>& resource, const doujin::ZipMember& entry) {
    auto& held = rar_members();
    const std::lock_guard lock(held.mutex);
    std::erase_if(held.members, [](const auto& member) { return member.second.expired(); });
    auto& slot = held.members[{resource.get(), entry.offset}];
    if (auto running = slot.lock()) return running;
    auto member = std::make_shared<RarMember>(resource, entry);
    slot = member;
    return member;
}

class RarCursor : public file_readonly {
public:
    explicit RarCursor(std::shared_ptr<RarMember> member) : member_(std::move(member)) {}
    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        abort.check();
        const auto done = as_io([&] { return member_->read_at(position_, buffer, bytes, abort); });
        position_ += done;
        return done;
    }
    t_filesize get_size(abort_callback&) override { return member_->size(); }
    t_filesize get_position(abort_callback&) override { return position_; }
    void seek(t_filesize at, abort_callback& abort) override {
        abort.check();
        if (at > member_->size()) throw exception_io_seek_out_of_range();
        position_ = at;
    }
    void reopen(abort_callback& abort) override { seek(0, abort); }
    bool can_seek() override { return true; }
    bool is_remote() override { return true; }
    bool get_content_type(pfc::string_base&) override { return false; }

private:
    std::shared_ptr<RarMember> member_;
    t_filesize position_ = 0;
};
