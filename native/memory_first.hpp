#pragma once

// Bytes appended in order and read back anywhere: in memory up to a cap, then in a spill store opened only once the
// cap is passed. Spill: default-constructed when first needed; write(at, data, size) and read(at, data, size), with
// offsets counted from the cap.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>
#include "units.hpp"

namespace doujin {

template <class Spill>
class MemoryFirst {
public:
    static constexpr std::size_t chunk = units::kibi{64};

    explicit MemoryFirst(std::size_t cap) : cap_(cap) {}

    void append(const unsigned char* data, std::size_t size) {
        while (size && in_memory_ < cap_) {
            if (chunks_.empty() || last_used_ == last_capacity_) {
                last_capacity_ = std::min(chunk, cap_ - in_memory_);
                chunks_.push_back(std::make_unique<unsigned char[]>(last_capacity_));
                allocated_ += last_capacity_;
                last_used_ = 0;
            }
            const auto count = std::min(size, last_capacity_ - last_used_);
            std::memcpy(chunks_.back().get() + last_used_, data, count);
            last_used_ += count;
            in_memory_ += count;
            data += count;
            size -= count;
        }
        if (!size) return;
        if (!spill_) spill_.emplace();
        spill_->write(spilled_, data, size);
        spilled_ += size;
    }

    void read(std::uint64_t at, unsigned char* data, std::size_t size) {
        if (at > this->size() || size > this->size() - at) throw std::out_of_range("Read past the stored bytes");
        while (size && at < in_memory_) {
            const auto offset = static_cast<std::size_t>(at % chunk);
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>({size, chunk - offset, in_memory_ - at}));
            std::memcpy(data, chunks_[static_cast<std::size_t>(at / chunk)].get() + offset, count);
            at += count;
            data += count;
            size -= count;
        }
        if (size) spill_->read(at - in_memory_, data, size);  // NOLINT(bugprone-unchecked-optional-access): bytes past memory were spilled
    }

    std::uint64_t size() const { return in_memory_ + spilled_; }
    bool spilled() const { return spill_.has_value(); }
    std::size_t memory_bytes() const { return allocated_; }

private:
    std::size_t cap_;
    std::vector<std::unique_ptr<unsigned char[]>> chunks_;
    std::size_t last_capacity_ = 0, last_used_ = 0, allocated_ = 0;
    std::size_t in_memory_ = 0;  // never past cap_
    std::uint64_t spilled_ = 0;
    std::optional<Spill> spill_;
};
}  // namespace doujin
