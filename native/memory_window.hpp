#pragma once

// A DEFLATE lane's inflated output, in memory only: at least the latest `keep` bytes, in whole chunks. Older bytes
// are rebuilt from a restore point when read again. The inflater writes straight into the window (reserve, then
// commit); chunks are not zero-filled.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>
#include "start_timeline.hpp"
#include "units.hpp"

namespace doujin {

// Spare 64 KiB chunks shared by windows, so a sliding window and the next track's lanes reuse warm memory instead of
// asking the allocator (and the system, for fresh pages) again. Keeps at most `most` spares; counts allocations.
class ChunkPool {
public:
    static constexpr std::size_t chunk = units::kibi{64};
    using Chunk = std::unique_ptr<unsigned char[]>;

    explicit ChunkPool(std::size_t most = 32) : most_(most) {}

    Chunk take() {
        {
            const std::lock_guard lock(mutex_);
            ++in_use_;
            ++taken_;
            if (!spares_.empty()) {
                auto spare = std::move(spares_.back());
                spares_.pop_back();
                return spare;
            }
            ++allocated_;
        }
        timeline::note_new_memory(chunk);
        return std::make_unique_for_overwrite<unsigned char[]>(chunk);
    }
    void give(Chunk spare) {
        const std::lock_guard lock(mutex_);
        --in_use_;
        ++given_;
        if (spares_.size() < most_) spares_.push_back(std::move(spare));
    }
    std::size_t in_use() const {
        const std::lock_guard lock(mutex_);
        return in_use_;
    }
    std::size_t cap() const { return most_; }
    std::uint64_t taken() const {
        const std::lock_guard lock(mutex_);
        return taken_;
    }
    std::uint64_t given() const {
        const std::lock_guard lock(mutex_);
        return given_;
    }
    std::size_t spares() const {
        const std::lock_guard lock(mutex_);
        return spares_.size();
    }
    std::uint64_t allocated() const {
        const std::lock_guard lock(mutex_);
        return allocated_;
    }

private:
    std::size_t most_;
    mutable std::mutex mutex_;
    std::vector<Chunk> spares_;
    std::uint64_t allocated_ = 0;
    std::size_t in_use_ = 0;  // chunks held by windows
    std::uint64_t taken_ = 0, given_ = 0;
};

// The plugin's pool; never destroyed, since windows can outlive static destruction at unload.
inline ChunkPool& chunk_pool() {
    static auto& pool = *new ChunkPool;
    return pool;
}

class MemoryWindow {
public:
    static constexpr std::size_t chunk = ChunkPool::chunk;

    explicit MemoryWindow(std::size_t keep, ChunkPool& pool = chunk_pool()) : keep_(keep), pool_(&pool) {}
    ~MemoryWindow() {
        for (auto& kept : chunks_) pool_->give(std::move(kept));
    }
    MemoryWindow(const MemoryWindow&) = delete;
    MemoryWindow& operator=(const MemoryWindow&) = delete;

    // Space at the end for up to `size` more bytes (at most the rest of a chunk); valid until commit().
    std::span<unsigned char> reserve(std::size_t size) {
        if (chunks_.empty() || last_used_ == chunk) {
            chunks_.push_back(pool_->take());
            last_used_ = 0;
        }
        return {chunks_.back().get() + last_used_, std::min(size, chunk - last_used_)};
    }

    // Keeps the first `size` bytes written into the last reserve().
    void commit(std::size_t size) {
        last_used_ += size;
        size_ += size;
        while (chunks_.size() > 1 && size_ - first_kept_ - chunk >= keep_) {
            pool_->give(std::move(chunks_.front()));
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
    ChunkPool* pool_;
    std::deque<ChunkPool::Chunk> chunks_;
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

// The most one read asks of a lane at a time. A lane keeps `window` bytes of its latest output, so a read longer
// than that is never held whole; in pieces of half a window each piece is, with room for the bytes before it.
inline std::size_t lane_read_piece(std::size_t wanted, std::size_t window) { return std::min(wanted, window / 2); }

// Of several resumed lanes, the one a read at `at` uses: the furthest along of those that keep it.
inline std::optional<std::size_t> best_resumed(std::uint64_t at, std::span<const std::optional<LaneSpan>> lanes) {
    std::optional<std::size_t> best;
    std::uint64_t best_ready = 0;
    for (std::size_t index = 0; index < lanes.size(); ++index) {
        const auto& lane = lanes[index];
        if (!lane || lane->kept_first > at || (best && lane->ready <= best_ready)) continue;
        best = index;
        best_ready = lane->ready;
    }
    return best;
}

// Where a rebuilt lane goes: in place of the lane its reader was on, else an empty place (last use 0), else the one
// used longest ago.
inline std::size_t lane_to_replace(std::optional<std::size_t> own, std::span<const std::uint64_t> last_used) {
    if (own) return *own;
    return static_cast<std::size_t>(std::min_element(last_used.begin(), last_used.end()) - last_used.begin());
}

// A member's first inflated bytes, kept for as long as the member is open.
class MemberHead {
public:
    explicit MemberHead(std::size_t limit) : limit_(limit) {}

    void inflated(std::uint64_t at, std::span<const unsigned char> bytes) {
        if (at != kept_.size() || kept_.size() >= limit_) return;
        const auto take = std::min(bytes.size(), limit_ - kept_.size());
        kept_.insert(kept_.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(take));
    }
    bool covers(std::uint64_t at, std::uint64_t end) const { return at <= end && end <= kept_.size(); }
    void read(std::uint64_t at, unsigned char* out, std::size_t size) const {
        std::memcpy(out, kept_.data() + at, size);
    }

private:
    std::size_t limit_;
    std::vector<unsigned char> kept_;
};
}  // namespace doujin
