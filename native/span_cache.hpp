#pragma once
// Fetched bytes of one remote file, shared by all of its readers, kept in fixed blocks within one
// byte budget:
// - each block holds one run of bytes; pieces that touch or overlap it merge, a piece apart from
//   it replaces it;
// - run starts (a track start, a seek target) live in a protected area of the budget, so a
//   stream or a background scan cannot push them out before playback starts;
// - blocks playback has read to their end leave before older unread ones;
// - otherwise least recently used first.
// Bytes that arrived before a request was interrupted are kept like any other. Not thread-safe;
// the owner serializes.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace doujin {

class SpanCache {
public:
    using Bytes = std::vector<unsigned char>;
    enum class Retention { normal, start };

    // `start_bytes` of `max_bytes` are kept for run starts (0: plain LRU).
    SpanCache(std::size_t block_size, std::size_t max_bytes, std::size_t start_bytes = 0) :
        block_(std::max<std::size_t>(block_size, 1)), max_bytes_(max_bytes),
        start_budget_(std::min(start_bytes, max_bytes)) {}

    // Copies cached bytes starting at `at`, up to the end of its block's run; 0 on a miss.
    // `consumed`: the reader is playback streaming; a run read to its end leaves first.
    std::size_t copy(std::uint64_t at, unsigned char* out, std::size_t wanted, bool consumed = false) {
        const auto found = blocks_.find(at / block_);
        if (found == blocks_.end() || !found->second.holds(at)) return 0;
        auto& block = found->second;
        const auto offset = static_cast<std::size_t>(at - block.first);
        const auto count = std::min(block.data.size() - offset, wanted);
        std::memcpy(out, block.data.data() + offset, count);
        block.tick = ++tick_;
        if (consumed && block.retention == Retention::normal && offset + count == block.data.size()) block.consumed = true;
        return count;
    }

    // Narrows a fetch [start, end] for a read at `at` (start <= at <= end): it starts after cached
    // bytes that end at or before `at` and stops before cached bytes beyond `at`.
    std::pair<std::uint64_t, std::uint64_t> trim(std::uint64_t at, std::uint64_t start, std::uint64_t end) const {
        for (auto it = blocks_.lower_bound(start / block_); it != blocks_.end() && it->first <= end / block_; ++it) {
            const auto first = it->second.first, after = it->second.first + it->second.data.size();
            if (after <= at) start = std::max(start, after);
            if (first > at) end = std::min(end, first - 1);
        }
        return {start, end};
    }

    // Where the cached bytes starting at `at` end (`at` itself when it is not cached).
    std::uint64_t covered_until(std::uint64_t at) const {
        for (;;) {
            const auto found = blocks_.find(at / block_);
            if (found == blocks_.end() || !found->second.holds(at)) return at;
            at = found->second.first + found->second.data.size();
        }
    }

    // `consumed`: a reader already read these bytes (they leave first).
    void insert(std::uint64_t first, Bytes data, Retention retention = Retention::normal, bool consumed = false) {
        if (retention == Retention::start && start_budget_ == 0) retention = Retention::normal;
        std::size_t offset = 0;
        while (offset < data.size()) {
            const auto at = first + offset;
            const auto block_end = (at / block_ + 1) * block_;
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(data.size() - offset, block_end - at));
            put(at, data.data() + offset, count, retention, consumed);
            offset += count;
        }
        evict();
    }

    // A session no longer in use keeps only its run starts.
    void thin() {
        for (auto it = blocks_.begin(); it != blocks_.end();)
            it = it->second.retention == Retention::start ? std::next(it) : blocks_.erase(it);
        normal_bytes_ = 0;
    }

    // Growing keeps what is held; shrinking evicts down to the new budget.
    void set_budget(std::size_t max_bytes) {
        max_bytes_ = std::max(max_bytes, start_budget_);
        evict();
    }

    std::size_t size() const { return blocks_.size(); }
    std::size_t bytes() const { return normal_bytes_ + start_bytes_; }

private:
    struct Block {
        std::uint64_t first = 0;  // where its run begins
        Bytes data;
        Retention retention = Retention::normal;
        bool consumed = false;
        std::uint64_t tick = 0;
        bool holds(std::uint64_t at) const { return at >= first && at - first < data.size(); }
    };

    std::size_t& bytes_of(Retention retention) { return retention == Retention::start ? start_bytes_ : normal_bytes_; }

    void put(std::uint64_t at, const unsigned char* bytes, std::size_t count, Retention retention, bool consumed) {
        auto& block = blocks_[at / block_];
        const auto end = at + count;
        const bool merges = !block.data.empty() && at <= block.first + block.data.size() && end >= block.first;
        if (consumed && !merges && !block.data.empty() && !block.consumed) return;  // keep the unread run
        bytes_of(block.retention) -= block.data.size();
        const bool read = consumed && (!merges || block.consumed);
        if (merges) {
            const auto first = std::min(block.first, at);
            const auto last = std::max<std::uint64_t>(block.first + block.data.size(), end);
            Bytes merged(static_cast<std::size_t>(last - first));
            std::memcpy(merged.data() + (block.first - first), block.data.data(), block.data.size());
            std::memcpy(merged.data() + (at - first), bytes, count);
            block.first = first;
            block.data = std::move(merged);
        } else {
            block.first = at;
            block.data.assign(bytes, bytes + count);
        }
        if (retention == Retention::start) block.retention = Retention::start;
        block.consumed = read;
        block.tick = ++tick_;
        bytes_of(block.retention) += block.data.size();
    }

    void evict() {
        while (start_bytes_ > start_budget_) drop(Retention::start);
        while (normal_bytes_ > max_bytes_ - start_budget_) drop(Retention::normal);
    }

    // The least recently used block of a class, consumed blocks first.
    void drop(Retention retention) {
        auto victim = blocks_.end();
        for (auto it = blocks_.begin(); it != blocks_.end(); ++it) {
            if (it->second.retention != retention) continue;
            if (victim == blocks_.end() || std::pair(!it->second.consumed, it->second.tick) <
                                               std::pair(!victim->second.consumed, victim->second.tick))
                victim = it;
        }
        if (victim == blocks_.end()) return;
        bytes_of(retention) -= victim->second.data.size();
        blocks_.erase(victim);
    }

    std::size_t block_;
    std::size_t max_bytes_;
    std::size_t start_budget_;
    std::map<std::uint64_t, Block> blocks_;  // by block index
    std::size_t normal_bytes_ = 0;
    std::size_t start_bytes_ = 0;
    std::uint64_t tick_ = 0;
};

}  // namespace doujin
