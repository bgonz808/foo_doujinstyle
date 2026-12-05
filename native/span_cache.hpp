#pragma once
// Fetched byte spans of one remote object, shared by all of its readers, kept by value as well
// as recency inside one total budget:
// - run starts (a track start, a seek target) live in a small protected segment, so a stream
//   or a background scan cannot push them out before playback starts;
// - spans playback has read to their end leave before older unread ones;
// - otherwise most recently used first.
// Bytes that arrived before a request was interrupted (Stop, a dropped connection) are kept like
// any other span, so nothing received is fetched twice. Not thread-safe; the owner serializes.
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
    enum class Retention { normal, start };

    // `start_bytes` of `max_bytes` are reserved for run starts (0: plain LRU).
    SpanCache(std::size_t max_spans, std::size_t max_bytes, std::size_t start_bytes = 0) :
        max_spans_(max_spans), max_bytes_(max_bytes), start_budget_(std::min(start_bytes, max_bytes)) {}

    // Copies cached bytes starting at `at` (up to the end of the span holding it); 0 on a miss.
    // `consumed`: the reader is playback streaming; a span read to its end goes to the back.
    std::size_t copy(std::uint64_t at, unsigned char* out, std::size_t wanted, bool consumed = false) {
        for (auto* segment : {&starts_, &spans_}) {
            for (auto span = segment->begin(); span != segment->end(); ++span) {
                if (at < span->first || at - span->first >= span->data.size()) continue;
                const auto offset = static_cast<std::size_t>(at - span->first);
                const auto count = std::min(span->data.size() - offset, wanted);
                std::memcpy(out, span->data.data() + offset, count);
                const bool finished = consumed && offset + count == span->data.size();
                if (finished && segment == &spans_) segment->splice(segment->end(), *segment, span);
                else segment->splice(segment->begin(), *segment, span);
                return count;
            }
        }
        return 0;
    }

    // Narrows a fetch [start, end] for a read at `at` (start <= at <= end): it starts after
    // cached bytes that end at or before `at` and stops before a cached span beyond `at`.
    std::pair<std::uint64_t, std::uint64_t> trim(std::uint64_t at, std::uint64_t start, std::uint64_t end) const {
        for (const auto* segment : {&starts_, &spans_}) {
            for (const auto& span : *segment) {
                const auto after = span.first + span.data.size();
                if (after <= at) start = std::max(start, after);
                if (span.first > at) end = std::min(end, span.first - 1);
            }
        }
        return {start, end};
    }

    // Where the cached bytes starting at `at` end (`at` itself when it is not cached).
    std::uint64_t covered_until(std::uint64_t at) const {
        for (bool grew = true; grew;) {
            grew = false;
            for (const auto* segment : {&starts_, &spans_})
                for (const auto& span : *segment)
                    if (span.first <= at && at - span.first < span.data.size()) {
                        at = span.first + span.data.size();
                        grew = true;
                    }
        }
        return at;
    }

    void insert(std::uint64_t first, Bytes data, Retention retention = Retention::normal) {
        if (data.empty()) return;
        if (retention == Retention::start && data.size() <= start_budget_) {
            start_bytes_ += data.size();
            starts_.push_front({first, std::move(data)});
            while (start_bytes_ > start_budget_) {
                start_bytes_ -= starts_.back().data.size();
                starts_.pop_back();
            }
            return;
        }
        bytes_ += data.size();
        spans_.push_front({first, std::move(data)});
        while (spans_.size() > max_spans_ || bytes_ > max_bytes_ - start_budget_) {
            bytes_ -= spans_.back().data.size();
            spans_.pop_back();
        }
    }

    // A session no longer in use keeps only its run starts.
    void thin() {
        spans_.clear();
        bytes_ = 0;
    }

    std::size_t size() const { return spans_.size() + starts_.size(); }
    std::size_t bytes() const { return bytes_ + start_bytes_; }

private:
    std::size_t max_spans_;
    std::size_t max_bytes_;
    std::size_t start_budget_;
    std::list<Span> spans_;
    std::list<Span> starts_;
    std::size_t bytes_ = 0;
    std::size_t start_bytes_ = 0;
};

}  // namespace doujin
