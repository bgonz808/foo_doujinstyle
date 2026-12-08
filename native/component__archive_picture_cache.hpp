#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class ArchivePictureCache {
public:
    album_art_data_ptr lookup(const std::string& key) {
        if (key.empty()) return {};
        std::lock_guard lock(mutex_);
        const auto now = PlaybackClock::now();
        std::erase_if(entries_, [&](const auto& entry) {
            if (entry.expires > now) return false;
            bytes_ -= entry.picture->size();
            return true;
        });
        const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const auto& entry) {
            return entry.key == key;
        });
        if (found == entries_.end()) return {};
        entries_.splice(entries_.begin(), entries_, found);
        return entries_.front().picture;
    }

    album_art_data_ptr remember(const std::string& key, album_art_data_ptr picture) {
        if (key.empty()) return picture;
        std::lock_guard lock(mutex_);
        std::erase_if(entries_, [&](const auto& entry) {
            if (entry.key != key) return false;
            bytes_ -= entry.picture->size();
            return true;
        });
        constexpr std::size_t byte_limit = units::mebi{24};
        while (!entries_.empty() && (entries_.size() >= 96 || bytes_ + picture->size() > byte_limit)) {
            bytes_ -= entries_.back().picture->size();
            entries_.pop_back();
        }
        entries_.push_front({key, picture, PlaybackClock::now() + std::chrono::minutes(30)});
        bytes_ += picture->size();
        return picture;
    }

private:
    struct Entry {
        std::string key;
        album_art_data_ptr picture;
        PlaybackClock::time_point expires;
    };
    std::mutex mutex_;
    std::list<Entry> entries_;
    std::size_t bytes_ = 0;
};
