#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// Seek points learned while a CUE track plays, from the frames in bytes playback reads anyway
// (no extra requests), merged into the image's saved map when the track closes. The frame
// holding the track's end is where the next track starts, so starting it needs no search.
class SeekLearning {
public:
    SeekLearning(const doujin::flac::Metadata& meta, std::filesystem::path file, std::size_t capacity,
                 std::uint64_t spacing, std::vector<std::uint64_t> targets, SeekMapSaved saved = {}) :
        meta_(meta), file_(std::move(file)), capacity_(capacity), learner_(meta, spacing, std::move(targets)),
        saved_(std::move(saved)) {}
    ~SeekLearning() {
        try {
            save();
        } catch (...) {}
    }
    SeekLearning(const SeekLearning&) = delete;
    SeekLearning& operator=(const SeekLearning&) = delete;

    void observe(std::uint64_t member_offset, std::span<const std::uint8_t> bytes) {
        std::lock_guard lock(mutex_);
        learner_.observe(member_offset, bytes);
    }

private:
    void save() {
        std::lock_guard lock(mutex_);
        const auto learned = learner_.points();
        if (learned.empty()) return;
        const auto known = load_seek_map(file_, meta_);  // another track may have saved since
        const auto merged = doujin::flac::merge_points(known, learned, capacity_);
        if (merged == known) return;
        save_seek_map(file_, meta_, merged);
        console::print(("DoujinStyle: CUE seek points learned during playback | " + std::to_string(merged.size()) +
                        " saved for this image").c_str());
        if (saved_) saved_(file_, merged.size());
    }

    doujin::flac::Metadata meta_;
    std::filesystem::path file_;
    std::size_t capacity_;
    std::mutex mutex_;
    doujin::flac::PassiveLearner learner_;
    SeekMapSaved saved_;
};
