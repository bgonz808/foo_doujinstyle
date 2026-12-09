#pragma once

// Most specific first: embedded, the track's folder, folders above it, then the release page.
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace doujin::art_policy {

inline constexpr std::uint32_t floor_px = 500;

// The longer side of a JPEG or PNG, from its header; nullopt when it cannot be read.
inline std::optional<std::uint32_t> long_side(std::string_view bytes) {
    const auto at = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])); };
    if (bytes.size() >= 24 && bytes.starts_with("\x89PNG\r\n\x1a\n") && bytes.substr(12, 4) == "IHDR") {
        const auto width = at(16) << 24 | at(17) << 16 | at(18) << 8 | at(19);
        const auto height = at(20) << 24 | at(21) << 16 | at(22) << 8 | at(23);
        return width && height ? std::optional(width > height ? width : height) : std::nullopt;
    }
    if (bytes.size() < 4 || at(0) != 0xff || at(1) != 0xd8) return std::nullopt;
    for (std::size_t i = 2; i + 9 < bytes.size();) {
        if (at(i) != 0xff) return std::nullopt;
        const auto marker = at(i + 1);
        if (marker == 0xff) {
            ++i;  // fill byte
            continue;
        }
        if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
            i += 2;
            continue;
        }
        const auto length = at(i + 2) << 8 | at(i + 3);
        const bool frame = (marker >= 0xc0 && marker <= 0xcf) && marker != 0xc4 && marker != 0xc8 && marker != 0xcc;
        if (frame) {
            const auto height = at(i + 5) << 8 | at(i + 6);
            const auto width = at(i + 7) << 8 | at(i + 8);
            return width && height ? std::optional(width > height ? width : height) : std::nullopt;
        }
        if (length < 2) return std::nullopt;
        i += 2 + length;
    }
    return std::nullopt;
}

// Whether a less specific picture takes the place of the current, more specific one.
inline bool replaces(std::optional<std::uint32_t> current, std::optional<std::uint32_t> candidate) {
    return current && candidate && *current < floor_px && *candidate >= 2 * *current;
}

// Lookups that found no picture, so the same question is not put to the archive again while it is remembered.
class Misses {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds none_for{300}, failed_for{30};

    void remember(const std::string& key, bool failed, Clock::time_point now = Clock::now()) {
        if (key.empty()) return;
        const std::lock_guard lock(mutex_);
        if (until_.size() >= 4096) until_.clear();
        until_[key] = now + (failed ? failed_for : none_for);
    }
    bool known(const std::string& key, Clock::time_point now = Clock::now()) {
        const std::lock_guard lock(mutex_);
        const auto found = until_.find(key);
        if (found == until_.end()) return false;
        if (found->second <= now) {
            until_.erase(found);
            return false;
        }
        ++answered_;
        return true;
    }
    std::uint64_t answered() const {
        const std::lock_guard lock(mutex_);
        return answered_;
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Clock::time_point> until_;
    std::uint64_t answered_ = 0;
};
}  // namespace doujin::art_policy
