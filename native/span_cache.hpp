#pragma once
// Fetched byte spans of one remote object, shared by all of its readers: most recently used
// first, bounded in span count and bytes. Bytes that arrived before a request was interrupted
// (Stop, a dropped connection) are kept like any other span, so nothing received is fetched
// twice. Not thread-safe; the owner serializes access.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <list>
#include <utility>
#include <vector>

namespace doujin {

class SpanCache {
public:
    using Bytes = std::vector<unsigned char>;
    struct Span {
        std::uint64_t first;
        Bytes data;
    };

    SpanCache(std::size_t max_spans, std::size_t max_bytes) : max_spans_(max_spans), max_bytes_(max_bytes) {}

    // Copies cached bytes starting at `at` (up to the end of the span holding it); 0 on a miss.
    std::size_t copy(std::uint64_t at, unsigned char* out, std::size_t wanted) {
        for (auto span = spans_.begin(); span != spans_.end(); ++span) {
            if (at < span->first || at - span->first >= span->data.size()) continue;
            const auto offset = static_cast<std::size_t>(at - span->first);
            const auto count = std::min(span->data.size() - offset, wanted);
            std::memcpy(out, span->data.data() + offset, count);
            spans_.splice(spans_.begin(), spans_, span);
            return count;
        }
        return 0;
    }

    // Narrows a fetch [start, end] for a read at `at` (start <= at <= end): it starts after
    // cached bytes that end at or before `at` and stops before a cached span beyond `at`.
    std::pair<std::uint64_t, std::uint64_t> trim(std::uint64_t at, std::uint64_t start, std::uint64_t end) const {
        for (const auto& span : spans_) {
            const auto after = span.first + span.data.size();
            if (after <= at) start = std::max(start, after);
            if (span.first > at) end = std::min(end, span.first - 1);
        }
        return {start, end};
    }

    void insert(std::uint64_t first, Bytes data) {
        if (data.empty()) return;
        bytes_ += data.size();
        spans_.push_front({first, std::move(data)});
        while (spans_.size() > max_spans_ || bytes_ > max_bytes_) {
            bytes_ -= spans_.back().data.size();
            spans_.pop_back();
        }
    }

    std::size_t size() const { return spans_.size(); }
    std::size_t bytes() const { return bytes_; }

private:
    std::size_t max_spans_;
    std::size_t max_bytes_;
    std::list<Span> spans_;
    std::size_t bytes_ = 0;
};

}  // namespace doujin
