#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// Sampled on the main thread every 100 ms while a DoujinStyle decoder plays.
class PlayingSampler {
public:
    static PlayingSampler& get() {
        static PlayingSampler sampler;
        return sampler;
    }
    void decoder_started() {
        if (active_.fetch_add(1) == 0) fb2k::inMainThread([this] {
            if (!running_) {
                running_ = true;
                sample();
            }
        });
    }
    void decoder_stopped() { active_.fetch_sub(1); }
    std::optional<doujin::Playing> playing(const std::string& path) const {
        std::lock_guard lock(mutex_);
        if (!valid_) return std::nullopt;
        return doujin::Playing{path == path_, position_, length_};
    }

private:
    void sample() {  // main thread
        if (active_.load() <= 0) {
            std::lock_guard lock(mutex_);
            valid_ = running_ = false;
            return;
        }
        const auto control = playback_control::get();
        metadb_handle_ptr now;
        const bool playing = control->get_now_playing(now) && now.is_valid();
        {
            std::lock_guard lock(mutex_);
            valid_ = playing && !control->is_paused();
            if (playing) {
                path_ = now->get_path();
                position_ = control->playback_get_position();
                length_ = now->get_length();
            }
        }
        fb2k::callLater(0.1, [this] { sample(); });
    }

    std::atomic<int> active_{0};
    bool running_ = false;  // main thread only
    mutable std::mutex mutex_;
    std::string path_;
    double position_ = 0, length_ = 0;
    bool valid_ = false;
};
