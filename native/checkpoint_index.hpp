#pragma once

#include "checkpoint_cache_budget.hpp"
#include "deflate_stream.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "units.hpp"

namespace doujin {
inline constexpr std::uint64_t checkpoint_mib = units::mebi{1};

inline std::uint64_t normalize_checkpoint_mib(std::uint64_t spacing) {
    return std::bit_ceil(std::clamp<std::uint64_t>(spacing, 2, 32));
}

class CheckpointIndex {
public:
    CheckpointIndex(ZipMember entry, DeflateApi api, std::filesystem::path folder = {}, std::string temp_suffix = {},
                    CheckpointCacheBudget* budget = nullptr, std::uint64_t minimum_disk_spacing = 0) :
        entry_(entry), api_(api), folder_(std::move(folder)), temp_suffix_(std::move(temp_suffix)),
        spacing_(std::max<std::uint64_t>(units::mebi{2}, (std::uint64_t(entry_.size) + 127) / 128)),
        disk_stride_(std::bit_ceil(std::max<std::uint64_t>(1, (minimum_disk_spacing + spacing_ - 1) / spacing_))),
        budget_(budget) {}

    std::uint64_t next_after(std::uint64_t offset) const { return (offset / spacing_ + 1) * spacing_; }
    std::uint64_t disk_spacing() const { return spacing_ * disk_stride_; }
    bool can_persist() const { return !folder_.empty(); }

    void apply_retention() {
        if (retention_applied_ || folder_.empty()) return;
        retention_applied_ = true;
        const auto trim = [&] {
            std::error_code error;
            for (std::filesystem::directory_iterator it(folder_, error), end; !error && it != end; it.increment(error)) {
                const auto slot = checkpoint_slot(it->path().filename().native());
                if (slot && slot % disk_stride_ != 0 && std::filesystem::is_regular_file(it->symlink_status(error))) {
                    std::error_code removal_error;
                    std::filesystem::remove(it->path(), removal_error);
                }
            }
        };
        if (budget_) budget_->mutate(trim); else trim();
    }

    bool have_saved_at(std::uint64_t mark) {
        if (folder_.empty()) return false;
        const auto slot = mark / spacing_;
        if (load(slot)) return true;
        const auto point = points_.find(slot);
        if (point == points_.end() || !point->second) return false;
        save(slot, *point->second);  // NOLINT(bugprone-unchecked-optional-access): checked above
        return load(slot).has_value();
    }

    std::uint64_t next_missing_after(std::uint64_t mark) {
        if (!can_persist()) return entry_.size;
        const auto step = disk_spacing();
        for (auto candidate = (mark / step + 1) * step; candidate < entry_.size; candidate += step)
            if (!have_saved_at(candidate)) return candidate;
        return entry_.size;
    }

    const DeflateCheckpoint* at_or_before(std::uint64_t target) {
        load_slots();
        auto it = points_.upper_bound(target / spacing_);
        while (it != points_.begin()) {
            --it;
            if (!it->second) {
                it->second = load(it->first);
                if (it->second && it->second->output <= target) {
                    std::error_code error;
                    std::filesystem::last_write_time(filename(it->first), std::filesystem::file_time_type::clock::now(), error);
                }
            }
            if (it->second && it->second->output <= target) return &*it->second;
        }
        return nullptr;
    }

    void upsert(DeflateCheckpoint point) {
        if (!valid_checkpoint(point, entry_) || point.output < spacing_) return;
        load_slots();
        const auto slot = point.output / spacing_;
        auto& current = points_[slot];
        if (!current) current = load(slot);
        if (current && current->output <= point.output) return;
        current = std::move(point);
        save(slot, *current);
    }

private:
    using Bytes = std::vector<unsigned char>;
    static constexpr std::string_view magic = "DJTZCP01";
    static constexpr std::size_t fixed = 8 + 8 + 8 + 4 + 1 + 1 + 4;

    static void append(Bytes& bytes, std::uint64_t value, unsigned length) {
        for (unsigned i = 0; i < length; ++i) bytes.push_back(static_cast<unsigned char>(value >> (8 * i)));
    }

    static std::uint64_t read(const Bytes& bytes, std::size_t offset, unsigned length) {
        std::uint64_t result = 0;
        for (unsigned i = 0; i < length; ++i) result |= std::uint64_t(bytes[offset + i]) << (8 * i);
        return result;
    }

    std::filesystem::path filename(std::uint64_t slot) const { return folder_ / (std::to_string(slot) + ".cp"); }

    void load_slots() {
        if (loaded_) return;
        loaded_ = true;
        if (folder_.empty() || entry_.size == 0) return;
        std::error_code error;
        for (std::filesystem::directory_iterator it(folder_, error), end; !error && it != end; it.increment(error)) {
            const auto slot = checkpoint_slot(it->path().filename().native());
            if (slot && slot <= (entry_.size - 1) / spacing_) points_.try_emplace(slot);
        }
    }

    std::optional<DeflateCheckpoint> load(std::uint64_t slot) const {
        if (folder_.empty()) return {};
        std::ifstream file(filename(slot), std::ios::binary | std::ios::ate);
        const auto length = file.tellg();
        if (!file || length < static_cast<std::streamoff>(fixed) ||
            length > static_cast<std::streamoff>(fixed + deflate_window)) return {};
        Bytes bytes(static_cast<std::size_t>(length));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
            !std::equal(magic.begin(), magic.end(), bytes.begin()) ||
            api_.checksum(0, bytes.data(), static_cast<uInt>(bytes.size() - 4)) != read(bytes, bytes.size() - 4, 4))
            return {};
        DeflateCheckpoint point{read(bytes, 8, 8), read(bytes, 16, 8), static_cast<std::uint32_t>(read(bytes, 24, 4)),
                                bytes[28], bytes[29], Bytes(bytes.begin() + 30, bytes.end() - 4)};
        if (!valid_checkpoint(point, entry_) || point.output / spacing_ != slot) return {};
        return point;
    }

    void save(std::uint64_t slot, const DeflateCheckpoint& point) const {
        if (folder_.empty() || slot % disk_stride_ != 0) return;
        if (budget_) {
            budget_->write(folder_.parent_path(), fixed + point.dictionary.size(), [&] { save_file(slot, point); });
        } else {
            save_file(slot, point);
        }
    }

    void save_file(std::uint64_t slot, const DeflateCheckpoint& point) const {
        std::error_code error;
        std::filesystem::create_directories(folder_, error);
        if (error) return;
        Bytes bytes(magic.begin(), magic.end());
        append(bytes, point.input, 8);
        append(bytes, point.output, 8);
        append(bytes, point.prefix_crc, 4);
        bytes.push_back(point.bit_count);
        bytes.push_back(point.bit_value);
        bytes.insert(bytes.end(), point.dictionary.begin(), point.dictionary.end());
        append(bytes, api_.checksum(0, bytes.data(), static_cast<uInt>(bytes.size())), 4);
        auto temp = filename(slot);
        temp += temp_suffix_ + ".tmp";
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        file.close();
        if (file) std::filesystem::rename(temp, filename(slot), error);
        if (error || !file) std::filesystem::remove(temp, error);
    }

    ZipMember entry_;
    DeflateApi api_;
    std::filesystem::path folder_;
    std::string temp_suffix_;
    std::uint64_t spacing_;
    std::uint64_t disk_stride_;
    CheckpointCacheBudget* budget_;
    bool loaded_ = false;
    bool retention_applied_ = false;
    std::map<std::uint64_t, std::optional<DeflateCheckpoint>> points_;
};

// A member's identity for its restore points: the archive's size and the member's offset, sizes and CRC32 from the
// archive directory, so any session of the same archive (whatever its download link) names it alike.
inline std::string member_key(std::uint64_t archive_size, const ZipMember& entry) {
    return std::to_string(archive_size) + ":" + std::to_string(entry.offset) + ":" + std::to_string(entry.packed_size) +
           ":" + std::to_string(entry.size) + ":" + std::to_string(entry.crc);
}

// Grid spacing for a host: what its throughput (bytes a second) moves in half a second less its first-byte time (so a
// restore and its refetch fit), rounded up to a power of two, never below `floor`; the floor while the throughput is
// unknown, since cursors not taken cannot be had later.
inline std::uint64_t grid_spacing_for(std::optional<double> throughput, std::optional<double> first_byte = std::nullopt,
                                      double seconds = 0.5, std::uint64_t floor = units::kibi{512}) {
    if (!throughput || !(*throughput > 0)) return floor;
    const auto left = seconds - (first_byte && *first_byte > 0 ? *first_byte : 0.0);
    if (!(left > 0)) return floor;
    const auto bytes = static_cast<std::uint64_t>(*throughput * left);
    return std::max(floor, std::bit_ceil(std::max<std::uint64_t>(bytes, 1)));
}

// The archive cursor cache: restore points kept for the process by member identity, within one byte budget, in two
// tiers. Sticky points, where decoders jump at open (track starts), are kept as taken. Grid points, one per slot of
// the member's spacing, are taken while inflating through anyway. Over budget: any member's grid with two or more
// points thins (keeps every other slot, its spacing doubling), the least recently used first, since some cursor beats
// none; then grids' last points go, least recently used first; sticky points go last. Lookups return the nearest point
// at or before a target, from either tier. Thread-safe.
class ArchiveCursors {
public:
    static constexpr std::uint64_t margin = units::kibi{128};  // a sticky point's distance before its jump
    // Sticky points are starts (track starts, jumps into the body) or tails (metadata at a member's end); grid points
    // are spaced evenly.
    enum class Tier : std::uint8_t { start, tail, grid };

    // The output offset to take a sticky point at, for a lane that inflates from `from` to a read at `at`.
    static std::optional<std::uint64_t> plan(std::uint64_t from, std::uint64_t at) {
        if (at <= from || at - from <= 2 * margin) return {};
        return at - margin;
    }

    ArchiveCursors() : ArchiveCursors(units::mebi{32}) {}
    explicit ArchiveCursors(std::size_t budget) : budget_(budget) {}

    // A sticky point (a start or a tail); one within the margin after another of the member's is not kept.
    void remember(const std::string& member, DeflateCheckpoint point, Tier tier = Tier::start) {
        const std::lock_guard lock(mutex_);
        auto& entry = touch(member);
        auto after = entry.sticky.upper_bound(point.output);
        if (after != entry.sticky.begin() && point.output - std::prev(after)->first < margin) return;
        bytes_ += point.dictionary.size();
        ++writes_;
        const auto output = point.output;
        entry.sticky.emplace(output, Kept{std::move(point), tier == Tier::grid ? Tier::start : tier});
        shed();
    }

    // A grid point at `spacing` (the host's); a member's grid finer than that is thinned to it first. The first point
    // in a slot stays.
    void remember_grid(const std::string& member, DeflateCheckpoint point, std::uint64_t spacing) {
        const std::lock_guard lock(mutex_);
        auto& entry = touch(member);
        if (!entry.spacing) entry.spacing = std::max<std::uint64_t>(spacing, 1);
        while (entry.spacing < spacing) thin(entry);
        const auto slot = point.output / entry.spacing;
        if (!slot || entry.grid.contains(slot)) return;
        bytes_ += point.dictionary.size();
        ++writes_;
        entry.grid.emplace(slot, Kept{std::move(point), Tier::grid});
        shed();
    }

    // A copy of the nearest point at or before `target`; `tier`, when given, tells which tier it came from. With
    // `beyond`, only a point past it answers (the caller already has one there), so counts hold only answers used.
    std::optional<DeflateCheckpoint> at_or_before(const std::string& member, std::uint64_t target, Tier* tier = nullptr,
                                                  std::optional<std::uint64_t> beyond = std::nullopt) {
        const std::lock_guard lock(mutex_);
        const auto found = members_.find(member);
        if (found == members_.end()) return std::nullopt;
        auto* best = nearest(found->second, target);
        if (!best || (beyond && best->point.output <= *beyond)) return std::nullopt;
        best->used = true;
        ++hits_[static_cast<std::size_t>(best->tier)];
        last_hit_ = std::chrono::steady_clock::now();
        if (tier) *tier = best->tier;
        auto point = best->point;
        touch(member);
        return point;
    }

    // Where the nearest point at or before `target` is, without counting a use.
    std::optional<std::uint64_t> nearest_output(const std::string& member, std::uint64_t target) {
        const std::lock_guard lock(mutex_);
        const auto found = members_.find(member);
        if (found == members_.end()) return std::nullopt;
        if (const auto* best = nearest(found->second, target)) return best->point.output;
        return std::nullopt;
    }

    // How far a member has ever been inflated (kept across shedding and Clear): a read below it without a cursor
    // missed one that could have been kept; above it, it is the first pass.
    void note_inflated(const std::string& member, std::uint64_t output) {
        const std::lock_guard lock(mutex_);
        auto& until = inflated_[member];
        until = std::max(until, output);
    }
    std::uint64_t inflated_until(const std::string& member) const {
        const std::lock_guard lock(mutex_);
        const auto found = inflated_.find(member);
        return found == inflated_.end() ? 0 : found->second;
    }

    // Bytes a restore did not have to inflate thanks to a point of this cache.
    void saved(std::uint64_t bytes) {
        const std::lock_guard lock(mutex_);
        not_inflated_ += bytes;
    }

    void set_budget(std::size_t budget) {
        const std::lock_guard lock(mutex_);
        budget_ = budget;
        shed();
    }
    void clear() {
        const std::lock_guard lock(mutex_);
        members_.clear();
        recent_.clear();
        bytes_ = 0;
    }

    std::size_t sticky(const std::string& member) const { return count(member, &Entry::sticky); }
    std::size_t grid(const std::string& member) const { return count(member, &Entry::grid); }
    std::uint64_t spacing(const std::string& member) const {
        const std::lock_guard lock(mutex_);
        const auto found = members_.find(member);
        return found == members_.end() ? 0 : found->second.spacing;
    }
    std::size_t bytes() const {
        const std::lock_guard lock(mutex_);
        return bytes_;
    }

    // What the cache holds and how it is used, for the Caches page. Arrays are by tier (start, tail, grid).
    struct Summary {
        std::size_t members = 0, starts = 0, tails = 0, grid = 0, budget = 0;
        std::map<std::uint64_t, std::size_t> spacing;  // grid spacing -> members at it
        std::array<std::uint64_t, 3> hits{};            // lookups answered
        std::array<std::size_t, 3> used{};              // points held that have answered one
        std::uint64_t not_inflated = 0, writes = 0;
        std::chrono::steady_clock::time_point last_hit{};
    };
    Summary summary() const {
        const std::lock_guard lock(mutex_);
        Summary held;
        held.members = members_.size();
        held.budget = budget_;
        held.hits = hits_;
        held.not_inflated = not_inflated_;
        held.writes = writes_;
        held.last_hit = last_hit_;
        for (const auto& [member, entry] : members_) {
            for (const auto& [output, kept] : entry.sticky) {
                ++(kept.tier == Tier::tail ? held.tails : held.starts);
                if (kept.used) ++held.used[static_cast<std::size_t>(kept.tier)];
            }
            held.grid += entry.grid.size();
            for (const auto& [slot, kept] : entry.grid)
                if (kept.used) ++held.used[static_cast<std::size_t>(Tier::grid)];
            if (!entry.grid.empty()) ++held.spacing[entry.spacing];
        }
        return held;
    }

private:
    struct Kept {
        DeflateCheckpoint point;
        Tier tier;
        bool used = false;
    };
    using Points = std::map<std::uint64_t, Kept>;
    struct Entry {
        Points sticky;  // by output
        Points grid;    // by slot of `spacing`
        std::uint64_t spacing = 0;
        std::list<std::string>::iterator recent;
    };

    std::size_t count(const std::string& member, Points Entry::* tier) const {
        const std::lock_guard lock(mutex_);
        const auto found = members_.find(member);
        return found == members_.end() ? 0 : (found->second.*tier).size();
    }

    // Under mutex_: the member's entry, made the most recently used.
    Entry& touch(const std::string& member) {
        auto [found, added] = members_.try_emplace(member);
        if (!added) recent_.erase(found->second.recent);
        recent_.push_front(member);
        found->second.recent = recent_.begin();
        return found->second;
    }

    // Under mutex_: the nearest point at or before `target`, from either tier.
    Kept* nearest(Entry& entry, std::uint64_t target) {
        Kept* best = nullptr;
        if (auto after = entry.sticky.upper_bound(target); after != entry.sticky.begin()) best = &std::prev(after)->second;
        if (entry.spacing) {
            auto after = entry.grid.upper_bound(target / entry.spacing);
            while (after != entry.grid.begin()) {
                auto& kept = std::prev(after)->second;
                if (kept.point.output <= target) {
                    if (!best || kept.point.output > best->point.output) best = &kept;
                    break;
                }
                --after;
            }
        }
        return best;
    }

    // Under mutex_: keeps every other slot (the even ones) and doubles the spacing; the last point stays if none would.
    void thin(Entry& entry) {
        Points kept;
        for (auto& [slot, held] : entry.grid) {
            if (slot % 2 == 0) kept.emplace(slot / 2, std::move(held));
            else bytes_ -= held.point.dictionary.size();
        }
        entry.spacing *= 2;
        if (kept.empty() && !entry.grid.empty()) {
            auto last = std::move(std::prev(entry.grid.end())->second);
            bytes_ += last.point.dictionary.size();
            const auto slot = last.point.output / entry.spacing;
            kept.emplace(slot, std::move(last));
        }
        entry.grid = std::move(kept);
    }

    // Under mutex_: brings the cache within its budget.
    void shed() {
        while (bytes_ > budget_) {
            if (auto* entry = least_recent([](const Entry& candidate) { return candidate.grid.size() > 1; })) {
                thin(*entry);
                continue;
            }
            if (auto* entry = least_recent([](const Entry& candidate) { return !candidate.grid.empty(); })) {
                for (const auto& [slot, held] : entry->grid) bytes_ -= held.point.dictionary.size();
                entry->grid.clear();
                forget_if_empty(*entry);
                continue;
            }
            if (auto* entry = least_recent([](const Entry& candidate) { return !candidate.sticky.empty(); })) {
                bytes_ -= entry->sticky.begin()->second.point.dictionary.size();
                entry->sticky.erase(entry->sticky.begin());
                forget_if_empty(*entry);
                continue;
            }
            break;
        }
    }

    template <class Wanted>
    Entry* least_recent(Wanted wanted) {
        for (auto it = recent_.rbegin(); it != recent_.rend(); ++it)
            if (auto& entry = members_.at(*it); wanted(entry)) return &entry;
        return nullptr;
    }

    void forget_if_empty(Entry& entry) {
        if (!entry.sticky.empty() || !entry.grid.empty()) return;
        const auto member = *entry.recent;
        recent_.erase(entry.recent);
        members_.erase(member);
    }

    std::size_t budget_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> members_;
    std::list<std::string> recent_;  // most recently used first
    std::unordered_map<std::string, std::uint64_t> inflated_;  // how far each member has been inflated
    std::size_t bytes_ = 0;
    std::array<std::uint64_t, 3> hits_{};
    std::uint64_t not_inflated_ = 0, writes_ = 0;
    std::chrono::steady_clock::time_point last_hit_{};
};

// The plugin's archive cursor cache; never destroyed, like the start sets.
inline ArchiveCursors& archive_cursors() {
    static auto& cursors = *new ArchiveCursors;
    return cursors;
}
}
