#pragma once

// A sparse, log-spaced histogram (owner decisions 2026-12-04), in the spirit of DDSketch and the
// OpenTelemetry exponential / Prometheus native histograms:
// - bins are powers of ten split `per_decade` ways (80 by default: a bin is 2.9% wide, so any
//   quantile is within a bin), decades exactly on edges, so 80/40/20/10 per decade nest;
// - counters exist only as one contiguous run between the lowest and highest bin seen;
// - exact special bins, never mixed with the others: below the range (zero included), at or above
//   it, and invalid values (NaN);
// - what a full counter does is chosen at compile time, and an unused choice costs nothing:
//   WhenFull::exact goes on in a small exact overflow table, ::saturate stops and says so, ::none
//   counts plainly (counters of 32 bits or more only, and then the object carries no store at all);
// - pairs of bins merge to halve the resolution (downscale), never split; an optional budget of
//   counters downscales until the run fits.
// km_quantile reads a completed and a censored histogram as a life table (Kaplan-Meier on bins).
// Portable: no drawing, no platform headers.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

namespace doujin::stats {

enum class WhenFull : std::uint8_t {
    exact,     // a full counter goes on in an exact overflow table (the default)
    saturate,  // a full counter stops; saturated() says so (totals stay exact)
    none,      // plain counting, for counters of 32 bits or more
};

namespace detail {
inline int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// 10^(k / per_decade), exact at whole decades (10^n is exact in a double up to 10^22).
inline double power_of_ten(int k, int per_decade) {
    const int whole = floor_div(k, per_decade);
    const int rest = k - whole * per_decade;
    double decade = 1;
    for (int i = 0; i < std::abs(whole); ++i) decade *= 10;
    if (whole < 0) decade = 1 / decade;
    return rest ? decade * std::pow(10.0, static_cast<double>(rest) / per_decade) : decade;
}

// What a full counter needs, by policy: one base class, empty when nothing is needed (so the
// empty-base optimisation removes it, on MSVC too).
template <WhenFull> struct FullStore {};
template <> struct FullStore<WhenFull::exact> {
    std::vector<std::pair<int, std::uint64_t>> extra;  // (bin, count beyond its counter), by bin
};
template <> struct FullStore<WhenFull::saturate> {
    bool filled = false;  // a counter stopped at its maximum
};
}  // namespace detail

template <class Count = std::uint16_t, WhenFull when_full = WhenFull::exact>
class LogHistogram : private detail::FullStore<when_full> {
    static_assert(std::is_integral_v<Count> && std::is_unsigned_v<Count>, "counters are unsigned integers");
    static_assert(when_full != WhenFull::none || sizeof(Count) >= 4,
                  "plain counting needs a counter of 32 bits or more: use WhenFull::exact or ::saturate");
    static constexpr std::uint64_t full = std::numeric_limits<Count>::max();

public:
    // 80 per decade over [1, 10^10); values outside go to the exact below/above bins.
    LogHistogram() = default;
    // Values in [low, high) are binned (0 < low < high); others go to the exact below/above bins.
    // `max_bins` > 0: halve the resolution while the run of counters is longer than that.
    explicit LogHistogram(int per_decade, double low = 1, double high = 1e10, std::size_t max_bins = 0)
        : per_decade_(per_decade), low_(low), high_(high), max_bins_(max_bins) {}

    int per_decade() const { return per_decade_; }
    double low() const { return low_; }
    double high() const { return high_; }

    // The bin a (positive) value falls in, and a bin's lower edge.
    int index_of(double value) const {
        auto k = static_cast<int>(std::floor(std::log10(value) * per_decade_));
        while (value < lower_edge(k)) --k;
        while (value >= lower_edge(k + 1)) ++k;
        return k;
    }
    double lower_edge(int k) const { return detail::power_of_ten(k, per_decade_); }

    void add(double value, std::uint64_t n = 1) {
        if (!n) return;
        total_ += n;
        if (std::isnan(value)) {
            invalid_ += n;
            return;
        }
        if (value < low_) {
            below_ += n;
            return;
        }
        if (value >= high_) {
            above_ += n;
            return;
        }
        put(index_of(value), n);
        fit_budget();
    }

    // The bins held: [first(), last()); a bin outside holds nothing.
    int first() const { return first_; }
    int last() const { return first_ + static_cast<int>(counts_.size()); }
    std::size_t bins_held() const { return counts_.size(); }
    std::uint64_t count(int k) const {
        std::uint64_t n = k >= first_ && k < last() ? counts_[static_cast<std::size_t>(k - first_)] : 0;
        if constexpr (when_full == WhenFull::exact) n += extra_at(k);
        return n;
    }

    std::uint64_t total() const { return total_; }
    std::uint64_t below() const { return below_; }
    std::uint64_t above() const { return above_; }
    std::uint64_t invalid() const { return invalid_; }
    std::uint64_t in_range() const { return total_ - below_ - above_ - invalid_; }
    std::size_t overflowed_bins() const requires(when_full == WhenFull::exact) { return this->extra.size(); }
    bool saturated() const requires(when_full == WhenFull::saturate) { return this->filled; }

    // The value below which a share `q` (0..1) of the valid values fall: geometric interpolation
    // inside its bin; the below and above bins report the range's ends.
    std::optional<double> quantile(double q) const {
        const auto valid = total_ - invalid_;
        if (!valid) return std::nullopt;
        const auto target = std::clamp(q, 0.0, 1.0) * static_cast<double>(valid);
        auto below = static_cast<double>(below_);
        if (below_ && target <= below) return low_;
        for (int k = first(); k < last(); ++k) {
            const auto here = static_cast<double>(count(k));
            if (here == 0 || below + here < target) {
                below += here;
                continue;
            }
            const auto share = std::clamp((target - below) / here, 0.0, 1.0);
            const auto from = std::max(lower_edge(k), low_), to = std::min(lower_edge(k + 1), high_);
            return from * std::pow(to / from, share);
        }
        return high_;
    }

    // Adds another histogram of the same range (at the coarser of the two resolutions).
    void merge(const LogHistogram& other) {
        if (other.per_decade_ != per_decade_) {
            auto copy = other;
            while (copy.per_decade_ > per_decade_ && copy.per_decade_ % 2 == 0) copy.downscale();
            while (per_decade_ > copy.per_decade_ && per_decade_ % 2 == 0) downscale();
            if (copy.per_decade_ == per_decade_) merge(copy);
            return;
        }
        total_ += other.total_;
        below_ += other.below_;
        above_ += other.above_;
        invalid_ += other.invalid_;
        for (int k = other.first(); k < other.last(); ++k)
            if (const auto n = other.count(k)) put(k, n);
        fit_budget();
    }

    // Half the resolution: each pair of bins becomes one, exactly (only from an even per_decade).
    void downscale() {
        if (per_decade_ % 2) return;
        std::vector<std::pair<int, std::uint64_t>> pairs;
        for (int k = first(); k < last(); ++k)
            if (const auto n = count(k)) pairs.emplace_back(detail::floor_div(k, 2), n);
        counts_.clear();
        first_ = 0;
        if constexpr (when_full == WhenFull::exact) this->extra.clear();
        per_decade_ /= 2;
        for (const auto& [k, n] : pairs) put(k, n);
    }

private:
    void reach(int k) {
        if (counts_.empty()) {
            first_ = k;
            counts_.assign(1, Count{0});
        } else if (k < first_) {
            counts_.insert(counts_.begin(), static_cast<std::size_t>(first_ - k), Count{0});
            first_ = k;
        } else if (k >= last()) {
            counts_.resize(static_cast<std::size_t>(k - first_ + 1), Count{0});
        }
    }

    void put(int k, std::uint64_t n) {
        reach(k);
        auto& slot = counts_[static_cast<std::size_t>(k - first_)];
        if constexpr (when_full == WhenFull::none) {
            slot = static_cast<Count>(slot + n);
        } else {
            const auto room = full - slot;
            if (n <= room) {
                slot = static_cast<Count>(slot + n);
                return;
            }
            slot = static_cast<Count>(full);
            if constexpr (when_full == WhenFull::exact) add_extra(k, n - room);
            else this->filled = true;
        }
    }

    void add_extra(int k, std::uint64_t n) requires(when_full == WhenFull::exact) {
        auto& extra = this->extra;
        const auto at = std::lower_bound(extra.begin(), extra.end(), k,
                                         [](const auto& entry, int bin) { return entry.first < bin; });
        if (at != extra.end() && at->first == k) at->second += n;
        else extra.insert(at, {k, n});
    }

    std::uint64_t extra_at(int k) const requires(when_full == WhenFull::exact) {
        const auto& extra = this->extra;
        const auto at = std::lower_bound(extra.begin(), extra.end(), k,
                                         [](const auto& entry, int bin) { return entry.first < bin; });
        return at != extra.end() && at->first == k ? at->second : 0;
    }

    void fit_budget() {
        while (max_bins_ && counts_.size() > max_bins_ && per_decade_ % 2 == 0) downscale();
    }

    int per_decade_ = 80;
    double low_ = 1, high_ = 1e10;
    std::size_t max_bins_ = 0;
    std::vector<Count> counts_;
    int first_ = 0;
    std::uint64_t total_ = 0, below_ = 0, above_ = 0, invalid_ = 0;
};

// Kaplan-Meier on bins (a life table): `events` completed, `censored` ended early ("at least this
// long"; owner decision 2026-12-04). Each bin's censored starts are taken as spread through it, so
// half of them still count as at risk there (the actuarial rule). Both histograms must share their
// resolution and range. None while the curve has not yet fallen to 1 - q.
template <class C1, WhenFull W1, class C2, WhenFull W2>
std::optional<double> km_quantile(const LogHistogram<C1, W1>& events, const LogHistogram<C2, W2>& censored,
                                  double q) {
    if (events.per_decade() != censored.per_decade() || events.low() != censored.low() ||
        events.high() != censored.high())
        return std::nullopt;
    const auto valid = [](const auto& h) { return static_cast<double>(h.total() - h.invalid()); };
    if (valid(events) == 0) return std::nullopt;
    auto at_risk = valid(events) + valid(censored);
    const auto goal = 1.0 - std::clamp(q, 0.0, 1.0);
    double surviving = 1.0;
    // One interval [from, to): d completed, c censored; the quantile if the curve crosses it.
    const auto interval = [&](double d, double c, double from, double to) -> std::optional<double> {
        const auto exposed = at_risk - c / 2;
        if (d > 0 && exposed > 0) {
            const auto next = surviving * (1.0 - d / exposed);
            if (next <= goal + 1e-12) {
                const auto share = std::clamp((surviving - goal) / (surviving - next), 0.0, 1.0);
                return from * std::pow(to / from, share);
            }
            surviving = next;
        }
        at_risk -= d + c;
        return std::nullopt;
    };
    const auto low = events.low(), high = events.high();
    if (auto found = interval(static_cast<double>(events.below()), static_cast<double>(censored.below()), low, low))
        return found;
    const int first = std::min(events.first(), censored.first()), last = std::max(events.last(), censored.last());
    for (int k = first; k < last; ++k) {
        const auto from = std::max(events.lower_edge(k), low), to = std::min(events.lower_edge(k + 1), high);
        if (auto found = interval(static_cast<double>(events.count(k)), static_cast<double>(censored.count(k)), from, to))
            return found;
    }
    if (auto found = interval(static_cast<double>(events.above()), static_cast<double>(censored.above()), high, high))
        return found;
    return std::nullopt;
}
}  // namespace doujin::stats
