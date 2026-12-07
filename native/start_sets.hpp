#pragma once

// What starts read before first audio, kept in memory per audio file (a key naming the file and its revision) and
// served to the next start of that file. Ranges merge where they touch; each file keeps at most its cap; the store
// keeps its budget, dropping the least recently used file whole.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <set>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "units.hpp"

namespace doujin {

// A byte range of an audio file.
struct Extent {
    std::uint64_t at, size;
};

class StartSets {
public:
    struct Limits {
        std::size_t budget = units::mebi{64};
        std::size_t per_file = units::mebi{8};  // a CUE image's tracks share one file's start set
    };

    // Who learned bytes: a playback start, or pre-warm predicting a sibling's.
    enum class Source { played, warmed };

    StartSets() : StartSets(Limits{}) {}
    explicit StartSets(Limits limits) : limits_(limits) {}

    // Bytes a start read at `at` of `file` (for `track`, when named); kept unless the file is at its cap.
    void learn(const std::string& file, std::uint64_t at, std::span<const unsigned char> bytes,
               Source source = Source::played, std::string_view track = {}) {
        if (bytes.empty()) return;
        const std::lock_guard lock(mutex_);
        auto& entry = touch(file);
        if (!track.empty()) entry.tracks.emplace(track);
        const auto end = at + bytes.size();
        auto from = entry.ranges.upper_bound(at);
        if (from != entry.ranges.begin() && std::prev(from)->first + std::prev(from)->second.size() >= at) --from;
        auto to = from;
        std::uint64_t first = at, last = end, held = 0;
        for (; to != entry.ranges.end() && to->first <= end; ++to) {
            first = std::min(first, to->first);
            last = std::max<std::uint64_t>(last, to->first + to->second.size());
            held += to->second.size();
        }
        const auto growth = static_cast<std::size_t>(last - first - held);
        if (entry.bytes + growth > limits_.per_file) {
            if (entry.ranges.empty()) drop(file);
            return;
        }
        std::vector<unsigned char> merged(static_cast<std::size_t>(last - first));
        for (auto range = from; range != to; ++range)
            std::memcpy(merged.data() + (range->first - first), range->second.data(), range->second.size());
        std::memcpy(merged.data() + (at - first), bytes.data(), bytes.size());
        entry.ranges.erase(from, to);
        entry.ranges.emplace(first, std::move(merged));
        entry.bytes += growth;
        total_ += growth;
        if (growth) {
            ++writes_;
            (source == Source::warmed ? entry.warmed : entry.played) += growth;
        }
        while (total_ > limits_.budget && lru_.size() > 1) drop(lru_.back() == file ? *std::prev(lru_.end(), 2) : lru_.back());
    }

    // Copies [at, at + size) of `file` into `out` when it is held whole.
    bool serve(const std::string& file, std::uint64_t at, unsigned char* out, std::size_t size) {
        const std::lock_guard lock(mutex_);
        const auto found = files_.find(file);
        if (found == files_.end()) return false;
        auto range = found->second.ranges.upper_bound(at);
        if (range == found->second.ranges.begin()) return false;
        --range;
        if (range->first + range->second.size() < at + size) return false;
        std::memcpy(out, range->second.data() + (at - range->first), size);
        touch(file);
        ++served_reads_;
        served_bytes_ += size;
        last_hit_ = std::chrono::steady_clock::now();
        return true;
    }

    void forget(const std::string& file) {
        const std::lock_guard lock(mutex_);
        if (files_.contains(file)) drop(file);
    }
    // Where one file's held bytes came from.
    struct Held {
        std::size_t played = 0, warmed = 0;
    };
    Held held(const std::string& file) const {
        const std::lock_guard lock(mutex_);
        const auto found = files_.find(file);
        return found == files_.end() ? Held{} : Held{found->second.played, found->second.warmed};
    }

    void clear() {
        const std::lock_guard lock(mutex_);
        files_.clear();
        lru_.clear();
        total_ = 0;
    }

    // The file's held ranges, in order.
    std::vector<Extent> extents(const std::string& file) const {
        const std::lock_guard lock(mutex_);
        std::vector<Extent> held;
        if (const auto found = files_.find(file); found != files_.end())
            for (const auto& [at, bytes] : found->second.ranges) held.push_back({at, bytes.size()});
        return held;
    }

    std::size_t ranges(const std::string& file) const {
        const std::lock_guard lock(mutex_);
        const auto found = files_.find(file);
        return found == files_.end() ? 0 : found->second.ranges.size();
    }
    std::size_t bytes() const {
        const std::lock_guard lock(mutex_);
        return total_;
    }
    std::size_t files() const {
        const std::lock_guard lock(mutex_);
        return files_.size();
    }
    std::size_t budget() const {
        const std::lock_guard lock(mutex_);
        return limits_.budget;
    }

    // What the cache holds and how it is used, for the Caches page.
    struct Summary {
        std::size_t files = 0, tracks = 0, bytes = 0, budget = 0, played_bytes = 0, warmed_bytes = 0;
        std::uint64_t served_reads = 0, served_bytes = 0, writes = 0;
        std::chrono::steady_clock::time_point last_hit{};
    };
    Summary summary() const {
        const std::lock_guard lock(mutex_);
        Summary held{files_.size(), 0, total_, limits_.budget, 0, 0, served_reads_, served_bytes_, writes_, last_hit_};
        for (const auto& [file, entry] : files_) {
            held.tracks += entry.tracks.size();
            held.played_bytes += entry.played;
            held.warmed_bytes += entry.warmed;
        }
        return held;
    }

private:
    struct Entry {
        std::map<std::uint64_t, std::vector<unsigned char>> ranges;
        std::size_t bytes = 0, played = 0, warmed = 0;
        std::set<std::string, std::less<>> tracks;
        std::list<std::string>::iterator recent;
    };

    // Under mutex_: the file's entry, made the most recently used.
    Entry& touch(const std::string& file) {
        auto [found, added] = files_.try_emplace(file);
        if (!added) lru_.erase(found->second.recent);
        lru_.push_front(file);
        found->second.recent = lru_.begin();
        return found->second;
    }

    // Under mutex_.
    void drop(const std::string& file) {
        const auto found = files_.find(file);
        total_ -= found->second.bytes;
        lru_.erase(found->second.recent);
        files_.erase(found);
    }

    Limits limits_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> files_;
    std::list<std::string> lru_;  // most recently used first
    std::size_t total_ = 0;
    std::uint64_t served_reads_ = 0, served_bytes_ = 0, writes_ = 0;
    std::chrono::steady_clock::time_point last_hit_{};
};

// What a sibling of a played file (same release: usually the same format, encoder and layout) is predicted to read
// before first audio, from the played file's learned ranges: its head as is, its tail scaled by size with a quarter
// more, both clipped to the sibling and merged. Ranges in the middle need format knowledge and are left out.
inline std::vector<Extent> predict_sibling(std::span<const Extent> learned, std::uint64_t learned_size,
                                           std::uint64_t sibling_size) {
    std::vector<Extent> predicted;
    if (learned.empty() || !learned_size || !sibling_size) return predicted;
    if (learned.front().at == 0) predicted.push_back({0, std::min(learned.front().size, sibling_size)});
    const auto& last = learned.back();
    if (last.at + last.size == learned_size && last.at > 0) {
        const auto scaled = static_cast<std::uint64_t>(
            static_cast<double>(last.size) * static_cast<double>(sibling_size) / static_cast<double>(learned_size) * 1.25 + 0.5);
        const auto size = std::min(scaled, sibling_size);
        const Extent tail{sibling_size - size, size};
        if (!predicted.empty() && tail.at <= predicted.back().at + predicted.back().size)
            predicted.back() = {0, sibling_size};
        else
            predicted.push_back(tail);
    }
    return predicted;
}

// The siblings a played track pre-warms, in order: the archive's other members (only those in the played member's
// folder when more than `whole_archive` others), the ones after it by name first, then the ones before; at most
// `most`, each once.
inline std::vector<std::string> prewarm_order(std::string_view played, std::vector<std::string> members,
                                              std::size_t whole_archive = 24, std::size_t most = 12) {
    std::ranges::sort(members);
    const auto [first, last] = std::ranges::unique(members);
    members.erase(first, last);
    std::erase(members, played);
    if (members.size() > whole_archive) {
        const auto folder = played.substr(0, played.rfind('/') + 1);
        std::erase_if(members, [&](const std::string& member) {
            return member.substr(0, member.rfind('/') + 1) != folder;
        });
    }
    const auto later = std::ranges::upper_bound(members, played, std::less<>{});
    std::ranges::rotate(members, later);
    if (members.size() > most) members.resize(most);
    return members;
}

// A decoder's reads through the start sets: served from memory when held whole; otherwise read from the file
// underneath (sought only when its position differs) and learned while the start is pending. Reads are clamped at
// the file's `size`. Underneath: void seek(std::uint64_t); std::size_t read(unsigned char*, std::size_t).
template <class Underneath>
class StartSetReader {
public:
    StartSetReader(Underneath underneath, std::string file, std::uint64_t size, StartSets& sets, std::string track = {}) :
        underneath_(std::move(underneath)), file_(std::move(file)), track_(std::move(track)), size_(size), sets_(&sets) {}

    std::size_t read(unsigned char* into, std::size_t wanted) {
        const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(wanted, size_ > position_ ? size_ - position_ : 0));
        if (!size) return 0;
        if (sets_->serve(file_, position_, into, size)) {
            position_ += size;
            served_ += size;
            return size;
        }
        if (below_ != position_) {
            underneath_.seek(position_);
            below_ = position_;
        }
        const auto got = underneath_.read(into, size);
        if (learning_) sets_->learn(file_, position_, std::span<const unsigned char>(into, got), StartSets::Source::played, track_);
        position_ += got;
        below_ += got;
        read_below_ += got;
        return got;
    }

    void seek(std::uint64_t at) { position_ = at; }
    std::uint64_t position() const { return position_; }
    void stop_learning() { learning_ = false; }
    bool learning() const { return learning_; }
    std::uint64_t served() const { return served_; }     // bytes served from the start sets
    std::uint64_t below() const { return read_below_; }  // bytes read from the file underneath
    Underneath& underneath() { return underneath_; }

private:
    Underneath underneath_;
    std::string file_, track_;  // the audio file, and the track whose start this is
    std::uint64_t size_;
    StartSets* sets_;
    std::uint64_t position_ = 0, below_ = 0, served_ = 0, read_below_ = 0;  // below_: where the file underneath is
    bool learning_ = true;
};

// The plugin's start sets; never destroyed, like the chunk pool.
inline StartSets& start_sets() {
    static auto& sets = *new StartSets;
    return sets;
}
}  // namespace doujin
