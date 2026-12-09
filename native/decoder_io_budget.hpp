#pragma once

#include <cstdint>
#include <optional>
#include "units.hpp"

namespace doujin {
// Counts logical requests and compressed input supplied, not physical HTTP bytes.
// Default limits preserve the legacy MP3 playback policy. Other operations can
// select a different position ceiling and independent byte allowances.
class DecoderIoBudget {
public:
    static constexpr std::uint64_t byte_limit = units::mebi{4};
    static constexpr std::uint64_t compressed_limit = units::mebi{5};

    struct Limits {
        std::uint64_t max_position;
        std::uint64_t logical_bytes;
        std::uint64_t compressed_bytes;
    };
    DecoderIoBudget() : DecoderIoBudget({byte_limit, byte_limit, compressed_limit}) {}
    explicit DecoderIoBudget(Limits limits)
        : max_position_(limits.max_position), remaining_(limits.logical_bytes),
          compressed_remaining_(limits.compressed_bytes) {}

    bool allow_seek(std::uint64_t position) {
        return active_ ? accept(position <= max_position_) : true;
    }

    bool allow_read(std::uint64_t position, std::uint64_t bytes) {
        if (!active_) return true;
        if (!accept(position <= max_position_ && bytes <= max_position_ - position && bytes <= remaining_))
            return false;
        remaining_ -= bytes;
        return true;
    }

    std::uint64_t compressed_available() const {
        return active_ ? compressed_remaining_ : UINT64_MAX;
    }

    void consumed_compressed(std::uint64_t bytes) {
        if (!active_) return;
        if (bytes > compressed_remaining_) {
            compressed_remaining_ = 0;
            reject();
            return;
        }
        compressed_remaining_ -= bytes;
    }

    // A fresh allowance after finish() (e.g. the decoder's metadata query after first audio).
    void rearm(Limits limits) {
        max_position_ = limits.max_position;
        remaining_ = limits.logical_bytes;
        compressed_remaining_ = limits.compressed_bytes;
        active_ = true;
        rejected_ = false;
    }

    void reject() { rejected_ = true; }
    // The decoder sought on a stream that cannot seek: this startup attempt does not fit it.
    void refuse_stream_seek() { reject(); }
    bool rejected() const { return rejected_; }
    void finish() { active_ = false; }

private:
    bool accept(bool within_limit) {
        if (!within_limit) reject();
        return within_limit && !rejected_;
    }

    bool active_ = true;
    bool rejected_ = false;
    std::uint64_t max_position_;
    std::uint64_t remaining_;
    std::uint64_t compressed_remaining_;
};

// Decoder startup (before first audio) is bounded for every audio format and every archive
// member; the limits follow how the member is stored, never its content kind.
enum class MemberStorage { stored, compressed };

inline DecoderIoBudget::Limits startup_limits(MemberStorage storage) {
    // Stored: a far seek is one exact range request, so seeks are free and bytes read count.
    // Compressed: reaching a position costs inflating everything before it.
    if (storage == MemberStorage::stored)
        return {UINT64_MAX, DecoderIoBudget::byte_limit, DecoderIoBudget::byte_limit};
    return {DecoderIoBudget::byte_limit, DecoderIoBudget::byte_limit, DecoderIoBudget::compressed_limit};
}

// A member whose whole transfer fits the allowance can never trip it.
inline bool startup_budget_needed(MemberStorage storage, std::uint64_t packed_size) {
    return packed_size > (storage == MemberStorage::stored ? DecoderIoBudget::byte_limit
                                                           : DecoderIoBudget::compressed_limit);
}

// Escalation when a startup trips its budget: a sequential (non-seekable) stream, then the
// ordinary unbounded open, so bounding never turns a playable track into an error.
enum class StartupMode { bounded, sequential, unbounded };

inline std::optional<StartupMode> next_startup_mode(StartupMode mode) {
    if (mode == StartupMode::bounded) return StartupMode::sequential;
    if (mode == StartupMode::sequential) return StartupMode::unbounded;
    return std::nullopt;
}
}
