#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// The decoder's file during playback, through the start sets (start_sets.hpp): what earlier starts of this audio file
// read before first audio and just after is served from memory; the rest comes from the file underneath and is learned
// while the start is pending.
class StartSetFile : public file_readonly {
    struct Underneath {
        file::ptr file;
        abort_callback* abort = nullptr;
        void seek(std::uint64_t at) { file->seek(at, *abort); }
        std::size_t read(unsigned char* into, std::size_t size) { return file->read(into, size, *abort); }
    };

public:
    StartSetFile(file::ptr inner, std::string key, std::uint64_t size, std::string track) :
        reader_(Underneath{inner}, std::move(key), size, doujin::start_sets(), std::move(track)), inner_(std::move(inner)),
        size_(size) {}

    t_size read(void* buffer, t_size bytes, abort_callback& abort) override {
        abort.check();
        reader_.underneath().abort = &abort;
        const doujin::timeline::ReadTimer timer;
        const auto served = reader_.served();
        const auto got = reader_.read(static_cast<unsigned char*>(buffer), bytes);
        if (reader_.served() != served) {  // the file underneath counts its own reads
            timer.done(got, true);
            doujin::timeline::note_start_cache(got);
        }
        return got;
    }
    t_filesize get_size(abort_callback& abort) override { return inner_->get_size(abort); }
    t_filesize get_position(abort_callback&) override { return reader_.position(); }
    void seek(t_filesize at, abort_callback& abort) override {
        abort.check();
        if (!inner_->can_seek()) {
            inner_->seek(at, abort);  // the file underneath refuses, and records why
            throw exception_io_object_not_seekable();
        }
        if (at > size_) throw exception_io_seek_out_of_range();
        reader_.seek(at);
    }
    void reopen(abort_callback& abort) override { seek(0, abort); }
    bool can_seek() override { return inner_->can_seek(); }
    bool is_remote() override { return inner_->is_remote(); }
    bool get_content_type(pfc::string_base& type) override { return inner_->get_content_type(type); }
    t_filetimestamp get_timestamp(abort_callback& abort) override { return inner_->get_timestamp(abort); }
    void stop_learning() { reader_.stop_learning(); }
    std::uint64_t served() { return reader_.served(); }
    std::uint64_t below() { return reader_.below(); }

private:
    doujin::StartSetReader<Underneath> reader_;
    file::ptr inner_;
    std::uint64_t size_;
};
