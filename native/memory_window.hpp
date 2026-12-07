#pragma once

// A DEFLATE lane's inflated output, in memory only: at least the latest `keep` bytes, in whole chunks. Older bytes
// are rebuilt from a restore point when read again. The inflater writes straight into the window (reserve, then
// commit); chunks are not zero-filled.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include "units.hpp"

namespace doujin {

class MemoryWindow {
public:
    static constexpr std::size_t chunk = units::kibi{64};

    explicit MemoryWindow(std::size_t keep) : keep_(keep) {}

    // Space at the end for up to `size` more bytes (at most the rest of a chunk); valid until commit().
    std::span<unsigned char> reserve(std::size_t size) {
        if (chunks_.empty() || last_used_ == chunk) {
            chunks_.push_back(std::make_unique_for_overwrite<unsigned char[]>(chunk));
            last_used_ = 0;
        }
        return {chunks_.back().get() + last_used_, std::min(size, chunk - last_used_)};
    }

    // Keeps the first `size` bytes written into the last reserve().
    void commit(std::size_t size) {
        last_used_ += size;
        size_ += size;
        while (chunks_.size() > 1 && size_ - first_kept_ - chunk >= keep_) {
            chunks_.pop_front();
            first_kept_ += chunk;
        }
    }

    void append(const unsigned char* data, std::size_t size) {
        while (size) {
            const auto space = reserve(size);
            std::memcpy(space.data(), data, space.size());
            commit(space.size());
            data += space.size();
            size -= space.size();
        }
    }

    // `at` counts from the lane's first byte; only kept bytes can be read.
    void read(std::uint64_t at, unsigned char* data, std::size_t size) const {
        if (at < first_kept_ || at > size_ || size > size_ - at) throw std::out_of_range("Read outside the kept bytes");
        while (size) {
            const auto offset = static_cast<std::size_t>((at - first_kept_) % chunk);
            const auto count = std::min(size, chunk - offset);
            std::memcpy(data, chunks_[static_cast<std::size_t>((at - first_kept_) / chunk)].get() + offset, count);
            at += count;
            data += count;
            size -= count;
        }
    }

    std::uint64_t size() const { return size_; }
    std::uint64_t first_kept() const { return first_kept_; }
    std::size_t memory_bytes() const { return chunks_.size() * chunk; }

private:
    std::size_t keep_;
    std::deque<std::unique_ptr<unsigned char[]>> chunks_;
    std::size_t last_used_ = 0;
    std::uint64_t size_ = 0, first_kept_ = 0;
};

// Where a lane keeps output from (member offset) and how far it has inflated.
struct LaneSpan {
    std::uint64_t kept_first, ready;
};
enum class LaneChoice { prefix, resumed, rebuild };

// Which lane serves a read at `at`: one that keeps it or can inflate forward to it, the further along when both can;
// else a lane rebuilt from a restore point.
inline LaneChoice choose_lane(std::uint64_t at, LaneSpan prefix, std::optional<LaneSpan> resumed) {
    const bool prefix_can = prefix.kept_first <= at;
    const bool resumed_can = resumed && resumed->kept_first <= at;
    if (resumed_can && (!prefix_can || resumed->ready > prefix.ready)) return LaneChoice::resumed;
    if (prefix_can) return LaneChoice::prefix;
    return LaneChoice::rebuild;
}
}  // namespace doujin
