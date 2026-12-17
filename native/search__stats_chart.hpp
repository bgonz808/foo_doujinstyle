#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// The preferences page's session histogram (owner requests 2026-12-04): time to first audio or to
// a seek's first audio, stacked by what was known beforehand, drawn from every start's exact time
// (stats_view.hpp computes every position). The first view fits the data's decades; the scroll
// wheel zooms around the pointer (re-binning up to 80 per decade), dragging pans, double-click
// toggles fitted/full; with the chart focused, + and - zoom, 0 resets, Ctrl+Left/Right pan.
// Colours: the dataviz reference palette's first four slots, validated for both surfaces (adjacent
// CVD dE >= 11; light contrast relieved by the legend's labels and the summary line); high
// contrast uses system colours and hatching, so a category never depends on colour alone.
class StatsChart {
public:
    enum class What {
        first_audio, file_starts, cue_starts, stages, seeks, seek_cursor, next_chunk, requests, headroom, cursor, paint,
        first_byte, throughput, window, unused, refetched, saved, outcome, start_cache, prewarm, prewarm_used,
        archive_cursor, caches, live
    };
    What what = What::first_audio;
    doujin::stats::Slice slice{};
    bool dark = false;
    HWND summary = nullptr;

    static HWND create(HWND parent, int id, StatsChart* self) {
        static const ATOM atom = [] {
            WNDCLASSW type{};
            type.style = CS_DBLCLKS;
            type.lpfnWndProc = procedure;
            type.hInstance = core_api::get_my_instance();
            type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            type.lpszClassName = L"DoujinStyleStatsChart";
            return RegisterClassW(&type);
        }();
        if (!atom) return nullptr;
        return CreateWindowExW(0, L"DoujinStyleStatsChart", L"Time to first audio histogram",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0, parent,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), core_api::get_my_instance(), self);
    }

    // Next chunks and requests live in the read log; starts and seeks in the start log.
    bool reads() const {
        return what == What::next_chunk || what == What::requests || what == What::headroom || what == What::cursor ||
               what == What::first_byte || what == What::throughput || what == What::window || what == What::unused ||
               what == What::refetched || what == What::saved || what == What::outcome || what == What::start_cache ||
               what == What::prewarm || what == What::prewarm_used || what == What::archive_cursor;
    }
    // Cursors are bytes; everything else is time.
    const doujin::charts::Axis& axis() const {
        return doujin::stats::measures_rate(kind()) ? doujin::charts::rate_axis
             : doujin::stats::measures_bytes(kind()) ? doujin::charts::bytes_axis : doujin::charts::time_axis;
    }
    doujin::stats::StartLog& log() const {
        return what == What::paint ? doujin::paint_log : reads() ? doujin::read_log : doujin::start_log;
    }
    doujin::stats::Kind kind() const {
        using doujin::stats::Kind;
        return what == What::stages ? Kind::stage : what == What::seeks ? Kind::seek
             : what == What::seek_cursor ? Kind::seek_cursor : what == What::next_chunk ? Kind::chunk
             : what == What::requests ? Kind::request : what == What::headroom ? Kind::headroom
             : what == What::cursor ? Kind::cursor : what == What::paint ? Kind::paint
             : what == What::first_byte ? Kind::first_byte : what == What::throughput ? Kind::throughput
             : what == What::window ? Kind::window : what == What::unused ? Kind::unused
             : what == What::refetched ? Kind::refetched : what == What::saved ? Kind::saved
             : what == What::outcome ? Kind::outcome
             : what == What::start_cache ? Kind::start_cache : what == What::archive_cursor ? Kind::archive_cursor
             : what == What::prewarm ? Kind::prewarm : what == What::prewarm_used ? Kind::prewarm_used
             : what == What::cue_starts ? Kind::cue_track : Kind::file_start;
    }
    std::wstring noun() const {
        return what == What::seeks || what == What::seek_cursor ? L" seeks" : what == What::next_chunk ? L" waited reads"
             : what == What::requests ? L" requests" : what == What::headroom ? L" waited decodes"
             : what == What::cursor || what == What::window ? L" fetches" : what == What::paint ? L" repaints"
             : what == What::first_byte || what == What::throughput ? L" requests"
             : what == What::unused ? L" streams" : what == What::refetched || what == What::outcome ? L" requests"
             : what == What::saved ? L" reader samples" : what == What::archive_cursor ? L" distant reads"
             : what == What::prewarm ? L" files warmed" : L" starts";
    }
    // Paints count only while they are shown (the chart's own repaints are then not recorded).
    std::uint64_t generation() const {
        if (page_shown()) {  // a snapshot, redrawn when any cache's memory changes
            std::uint64_t generation = 0;
            for (const auto& group : page_groups(std::chrono::steady_clock::now()))
                for (const auto& row : group.rows) generation += row.used + row.reads + row.writes;
            return generation;
        }
        return doujin::start_log.generation() + doujin::read_log.generation() +
               (what == What::paint ? doujin::paint_log.generation() : 0);
    }

    doujin::stats::Binned query() const {
        using doujin::stats::Kind;
        auto filter = slice;
        const auto one = [&](Kind kind) {
            filter.kind = kind;
            return log().binned(filter);
        };
        if (reads() || what == What::stages || what == What::paint) return one(kind());
        if (what == What::seeks) return one(Kind::seek);
        if (what == What::file_starts) return one(Kind::file_start);
        if (what == What::cue_starts) return one(Kind::cue_track);
        auto both = one(Kind::file_start);
        both.merge(one(Kind::cue_track));
        return both;
    }

    // How many samples a view holds under a slice; none for the pages that are not sample counts.
    std::optional<std::uint64_t> entries(What view, const doujin::stats::Slice& under) {
        if (view == What::caches || view == What::live) return std::nullopt;
        const auto shown = what;
        const auto filtered = slice;
        what = view;
        slice = under;
        const auto count = query().total();
        what = shown;
        slice = filtered;
        return count;
    }

    // A filter changed: the next paint re-reads the data and fits it.
    void filters_changed() {
        data_generation_.reset();
        reset_view();
    }

    // The view goes back to fitting the data.
    void reset_view() {
        view_.reset();
        full_ = false;
        selected_bar_ = -1;
    }

    // The summary line: the whole slice (the chart's text alternative). Hover details go to a tooltip.
    void describe() {
        if (!summary) return;
        if (page_shown()) {
            const auto groups = page_groups(std::chrono::steady_clock::now());
            const auto text = what == What::live ? "Live: " + doujin::count_of(groups.front().rows.size(), "host") +
                                                       " \xc2\xb7 this session's reads"
                                                 : doujin::cache_text::total(groups);
            SetWindowTextW(summary, wide(text).c_str());
            return;
        }
        refresh_data();
        const auto& all = series_[doujin::stats::priors];
        const auto cancelled = cancelled_all_.total();
        const auto failed = failed_starts_;
        const std::wstring noun = this->noun();
        std::wstring text;
        if (!all.total() && !cancelled && !failed) {
            text = L"No" + noun + L" yet this session";
        } else {
            text = std::to_wstring(all.total()) + noun;
            if (all.total()) {
                text += L" \x00b7 median " + value(*all.quantile(0.5));  // NOLINT(bugprone-unchecked-optional-access): samples are never NaN
                // Kaplan-Meier: cancellations as "at least this long" (owner decision 2026-12-04).
                if (cancelled) {
                    const auto corrected = doujin::stats::km_quantile(all, cancelled_all_, 0.5);
                    text += L" (" + (corrected ? value(*corrected) : std::wstring(L"\x2014")) + L" \x00b7 " +
                            std::to_wstring(cancelled) + L" cancelled)";
                }
                text += L" \x00b7 p95 " + value(*all.quantile(0.95));  // NOLINT(bugprone-unchecked-optional-access): samples are never NaN
            } else if (cancelled) {
                text += L" \x00b7 " + std::to_wstring(cancelled) + L" cancelled";
            }
            if (failed) text += L" \x00b7 " + std::to_wstring(failed) + L" failed";
            // Stages: how many starts kept to their golden path (start_path.hpp).
            if (what == What::stages && doujin::paths_checked.load())
                text += L" \x00b7 golden path " +
                        std::to_wstring(doujin::paths_checked.load() - doujin::paths_mismatched.load()) + L"/" +
                        std::to_wstring(doujin::paths_checked.load());
        }
        SetWindowTextW(summary, text.c_str());
    }

private:
    // The kind's four category names (start_stats.hpp), for the legend, rows and tooltips.
    std::array<std::wstring, doujin::stats::priors> names() const {
        std::array<std::wstring, doujin::stats::priors> out;
        const auto& source = doujin::stats::category_names(kind());
        for (std::size_t at = 0; at < out.size(); ++at) out[at] = wide(source[at]);
        return out;
    }
    using Series = std::array<doujin::stats::Bins, doujin::stats::priors + 1>;
    struct Row {
        int top, bottom, series;  // series: a prior, or priors for all shown
        int low, high;            // its box, whiskers included
    };
    struct Colors {
        COLORREF surface, text, muted, grid;
        std::array<COLORREF, doujin::stats::priors> series;
        bool hatch;
    };

    static std::wstring time(double us) { return wide(doujin::trace_duration(us / 1e6)); }
    // A sample value as the kind measures it: a time, or bytes in IEC units.
    std::wstring value(double sample) const {
        if (doujin::stats::measures_rate(kind())) return wide(doujin::iec_label(sample) + "/s");
        return doujin::stats::measures_bytes(kind()) ? wide(doujin::iec_label(sample)) : time(sample);
    }

    // Re-read only when the log or a filter changed.
    void refresh_data() {
        const auto generation = this->generation();
        if (data_generation_ == generation) return;
        data_generation_ = generation;
        binned_ = query();
        for (std::size_t prior = 0; prior < doujin::stats::priors; ++prior) series_[prior] = binned_.completed[prior];
        series_[doujin::stats::priors] = doujin::charts::all_priors(binned_.completed);
        cancelled_all_ = doujin::charts::all_priors(binned_.cancelled);
        failed_starts_ = doujin::charts::all_priors(binned_.failed).total();
        fitted_ = doujin::charts::fit_view(binned_, axis());
        layout_key_.reset();
    }

    doujin::charts::View current() const {
        if (view_) return *view_;
        return full_ ? doujin::charts::full_view(axis()) : fitted_;
    }

    // What the pointer is over, several lines: a box-and-whisker row's quantiles, or a bar's range
    // and its count per category. Empty over nothing.
    std::wstring hover_text() const {
        if (page_shown())
            return hover_cache_ >= 0 && hover_cache_ < static_cast<int>(cache_hits_.size())
                       ? cache_hits_[static_cast<std::size_t>(hover_cache_)].tip
                       : std::wstring{};
        if (hover_row_ >= 0 && hover_row_ < static_cast<int>(series_.size())) {
            const auto& values = series_[static_cast<std::size_t>(hover_row_)];
            if (!values.total()) return {};
            const auto quantile = [&](double q) { return *values.quantile(q); };  // NOLINT(clang-analyzer-core.uninitialized.UndefReturn,bugprone-unchecked-optional-access): samples are never NaN
            const bool category = hover_row_ < static_cast<int>(doujin::stats::priors);
            return (category ? names()[static_cast<std::size_t>(hover_row_)] : std::wstring(L"All shown")) +
                   L" (" + std::to_wstring(values.total()) + L")\nmedian " + value(quantile(0.5)) +
                   L"\nmiddle half " + value(quantile(0.25)) + L"\x2013" + value(quantile(0.75)) +
                   L"\np5\x2013p95 " + value(quantile(0.05)) + L"\x2013" + value(quantile(0.95));
        }
        if (hover_end_ > 0) {
            const auto& counts = hover_end_ == 1 ? plot_.cancelled : plot_.failed;
            std::uint64_t total = 0;
            for (const auto count : counts) total += count;
            std::wstring text = std::wstring(what == What::headroom ? L"Underruns (the wait outlasted the headroom): "
                                             : reads() ? L"Failed: "
                                             : hover_end_ == 1 ? L"Cancelled before first audio: "
                                                               : L"Failed before first audio: ") +
                                std::to_wstring(total);
            for (std::size_t prior = 0; prior < counts.size(); ++prior)
                if (counts[prior]) text += L"\n" + names()[prior] + L" " + std::to_wstring(counts[prior]);
            return text;
        }
        if (hover_ < 0 || hover_ >= static_cast<int>(plot_.bars.size())) return {};
        const auto& bar = plot_.bars[static_cast<std::size_t>(hover_)];
        std::uint64_t total = 0;
        std::uint64_t censored = 0;
        for (const auto count : bar.counts) total += count;
        for (const auto count : bar.censored) censored += count;
        if (!total && !censored) return {};
        std::wstring text = value(bar.low_us) + L"\x2013" + value(bar.high_us) + L": " + std::to_wstring(total) + noun();
        for (std::size_t prior = 0; prior < bar.counts.size(); ++prior)
            if (bar.counts[prior]) text += L"\n" + names()[prior] + L" " + std::to_wstring(bar.counts[prior]);
        if (censored) text += L"\n" + std::to_wstring(censored) + L" cancelled at this time";
        return text;
    }

public:
    COLORREF accent() const { return colors().series[0]; }

private:
    Colors colors() const {
        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof contrast;
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
            const auto text = GetSysColor(COLOR_WINDOWTEXT);
            return {GetSysColor(COLOR_WINDOW), text, text, text, {text, text, text, text, text, text, text, text}, true};
        }
        if (dark)
            return {RGB(0x20, 0x20, 0x20), RGB(0xef, 0xef, 0xef), RGB(0x9c, 0x9c, 0x9c), RGB(0x3a, 0x3a, 0x3a),
                    {RGB(0x33, 0x8c, 0xed), RGB(0xe7, 0x66, 0x24), RGB(0x00, 0xa8, 0x88), RGB(0xd2, 0x8e, 0x05),
                     RGB(0xe2, 0x4d, 0x8b), RGB(0x0a, 0xac, 0x23), RGB(0x98, 0x87, 0xef), RGB(0xeb, 0x62, 0x63)}, false};
        return {GetSysColor(COLOR_BTNFACE), GetSysColor(COLOR_WINDOWTEXT), RGB(0x66, 0x66, 0x66), RGB(0xd9, 0xd9, 0xd9),
                {RGB(0x25, 0x7d, 0xe0), RGB(0xf4, 0x72, 0x30), RGB(0x00, 0xb8, 0x94), RGB(0xf2, 0xa6, 0x00),
                 RGB(0xee, 0x7f, 0xac), RGB(0x00, 0x8a, 0x17), RGB(0x6a, 0x4c, 0xe2), RGB(0xec, 0x46, 0x47)}, false};
    }

    // What a click at (x, y) picks: an end bin, or a bar (and the segment under the pointer).
    bool pick(int x, int y) {
        selected_prior_.reset();
        for (int which = 0; which < 2; ++which)
            if (x >= end_left_[which] && x < end_left_[which] + end_width) {
                selected_end_ = which + 1;
                selected_bar_ = -1;
                return true;
            }
        for (std::size_t index = 0; index < plot_.bars.size(); ++index) {
            const auto& bar = plot_.bars[index];
            if (x < bar.left || x >= bar.right + 2) continue;
            std::uint64_t total = 0;
            for (const auto count : bar.counts) total += count;
            if (!total) return false;
            int top = plot_bottom_;
            for (std::size_t prior = 0; prior < bar.heights.size(); ++prior) {
                const int height = bar.heights[prior];
                if (height && y < top && y >= top - height) selected_prior_ = prior;
                top -= height;
            }
            selected_bar_ = static_cast<int>(index);
            selected_end_ = 0;
            return true;
        }
        return false;
    }

    // Left/Right: the previous or next bar that has starts.
    void step_selection(HWND window, int direction) {
        const auto count = static_cast<int>(plot_.bars.size());
        int at = selected_bar_ >= 0 ? selected_bar_ : (direction > 0 ? -1 : count);
        for (at += direction; at >= 0 && at < count; at += direction) {
            std::uint64_t total = 0;
            for (const auto value : plot_.bars[static_cast<std::size_t>(at)].counts) total += value;
            if (!total) continue;
            selected_bar_ = at;
            selected_end_ = 0;
            selected_prior_.reset();
            InvalidateRect(window, nullptr, FALSE);
            return;
        }
    }

    // The picked starts in the popup list (owner decision 2026-12-04).
    void open_selected(HWND window) {
        using namespace doujin::stats;
        if (!from_playback(kind())) return;  // Paint: nothing to list
        Pick wanted;
        wanted.prior = selected_prior_ ? std::optional<Prior>(static_cast<Prior>(*selected_prior_)) : std::nullopt;
        std::wstring title;
        if (selected_end_ > 0) {
            wanted.outcome = selected_end_ == 1 ? Outcome::cancelled : Outcome::failed;
            title = what == What::headroom ? std::wstring(L"Underruns")
                  : reads() ? std::wstring(L"Failed") + noun()
                  : selected_end_ == 1 ? L"Cancelled before first audio" : L"Failed before first audio";
        } else if (selected_bar_ >= 0 && selected_bar_ < static_cast<int>(plot_.bars.size())) {
            const auto& bar = plot_.bars[static_cast<std::size_t>(selected_bar_)];
            wanted.low_us = bar.low_us;
            wanted.high_us = bar.high_us;
            title = value(bar.low_us) + L"\x2013" + value(bar.high_us);
        } else {
            return;
        }
        if (wanted.prior) title += L" \x00b7 " + names()[static_cast<std::size_t>(*wanted.prior)];
        auto filter = slice;
        const auto one = [&](Kind kind) {
            filter.kind = kind;
            return log().details(filter, wanted);
        };
        std::vector<Detail> rows;
        if (reads()) rows = one(this->kind());
        else if (what == What::stages) {
            const auto low = wanted.low_us, high = wanted.high_us;
            const auto stage = wanted.prior;
            wanted = Pick{};
            for (const auto kind : {Kind::file_start, Kind::cue_track})
                for (auto& row : one(kind)) {
                    bool in = false;
                    for (std::size_t at = 0; at < row.stages.size(); ++at)
                        if ((!stage || static_cast<std::size_t>(*stage) == at) && row.stages[at] &&
                            row.stages[at] >= low && row.stages[at] < high) in = true;
                    if (in) rows.push_back(std::move(row));
                }
        }
        else if (what == What::seeks) rows = one(Kind::seek);
        else if (what == What::file_starts) rows = one(Kind::file_start);
        else if (what == What::cue_starts) rows = one(Kind::cue_track);
        else {
            rows = one(Kind::file_start);
            const auto cue = one(Kind::cue_track);
            rows.insert(rows.end(), cue.begin(), cue.end());
        }
        StartsPopup::get().show(GetAncestor(window, GA_ROOT), title, std::move(rows));
    }

    void change_view(HWND window, doujin::charts::View next) {
        view_ = next;
        selected_bar_ = -1;
        InvalidateRect(window, nullptr, FALSE);
    }

    static LRESULT CALLBACK procedure(HWND window, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        if (msg == WM_NCCREATE) {
            const auto create = reinterpret_cast<CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<StatsChart*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        try {
            if (self && self->handle(window, msg, wp, lp)) return 0;
        } catch (...) {
        }
        if (msg == WM_ERASEBKGND) return 1;
        if (msg == WM_GETDLGCODE) {
            const auto* key = reinterpret_cast<const MSG*>(lp);
            const bool selected = self && (self->selected_bar_ >= 0 || self->selected_end_ > 0);
            const bool wanted = key && key->message == WM_KEYDOWN &&
                                (key->wParam == VK_RETURN || (key->wParam == VK_ESCAPE && selected));
            return DLGC_WANTARROWS | DLGC_WANTCHARS | (wanted ? DLGC_WANTMESSAGE : 0);
        }
        return DefWindowProcW(window, msg, wp, lp);
    }

    // The Caches page's input: the wheel and arrow keys scroll, hovering shows a cache's details, Ctrl+C and the
    // right-click menu copy them all, and the menu clears a cache; its timer lights the read and write dots.
    bool handle_caches(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        const auto copy = [&] {
            put_on_clipboard(window, wide(doujin::cache_report(
                                         page_groups(std::chrono::steady_clock::now()), what == What::caches)));
        };
        switch (msg) {
        case WM_TIMER: {
            if (wp != caches_timer) return false;
            const auto now = std::chrono::steady_clock::now();
            if (note_activity(page_groups(now), now)) InvalidateRect(window, nullptr, FALSE);
            return true;
        }
        case WM_MOUSEWHEEL:
            scroll_caches(window, -GET_WHEEL_DELTA_WPARAM(wp) * cache_line_ * 3 / WHEEL_DELTA);
            return true;
        case WM_KEYDOWN: {
            RECT client{};
            GetClientRect(window, &client);
            const int page = std::max(static_cast<int>(client.bottom) - cache_line_, cache_line_);
            if (wp == VK_UP || wp == VK_DOWN) scroll_caches(window, wp == VK_UP ? -cache_line_ : cache_line_);
            else if (wp == VK_PRIOR || wp == VK_NEXT) scroll_caches(window, wp == VK_PRIOR ? -page : page);
            else if (wp == VK_HOME || wp == VK_END) scroll_caches(window, wp == VK_HOME ? -cache_height_ : cache_height_);
            else if (wp == 'C' && GetKeyState(VK_CONTROL) < 0) copy();
            else return false;
            return true;
        }
        case WM_LBUTTONDOWN: SetFocus(window); return true;
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK: return true;
        case WM_MOUSEMOVE: {
            const int x = static_cast<short>(LOWORD(lp)), y = static_cast<short>(HIWORD(lp));
            int hovered = -1;  // the last band that holds the pointer: a dot over its row
            for (std::size_t index = 0; index < cache_hits_.size(); ++index) {
                const auto& hit = cache_hits_[index];
                if (y >= hit.top && y < hit.bottom && x >= hit.left && x < hit.right) hovered = static_cast<int>(index);
            }
            if (hovered != hover_cache_) {
                hover_cache_ = hovered;
                TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, window, 0};
                TrackMouseEvent(&track);
                update_tip(window);
            }
            move_tip(window, static_cast<short>(LOWORD(lp)), y);
            return true;
        }
        case WM_CONTEXTMENU: {
            POINT point{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
            if (point.x == -1 && point.y == -1) {  // from the keyboard: at the page
                RECT box{};
                GetWindowRect(window, &box);
                point = {box.left + 8, box.top + 8};
            }
            const auto menu = CreatePopupMenu();
            if (!menu) return true;
            AppendMenuW(menu, MF_STRING, 1, L"Copy\tCtrl+C");
            if (what == What::caches) {
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(menu, MF_STRING, 2, L"Clear start cache");
                AppendMenuW(menu, MF_STRING, 3, L"Clear archive cursor cache");
            }
            const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
            DestroyMenu(menu);
            if (choice == 1) copy();
            if (choice == 2) doujin::clear_start_cache();
            if (choice == 3) doujin::clear_archive_cursor_cache();
            if (choice > 1) {
                InvalidateRect(window, nullptr, FALSE);
                describe();
            }
            return true;
        }
        default: return false;
        }
    }

    void scroll_caches(HWND window, int by) {
        RECT client{};
        GetClientRect(window, &client);
        const int next = std::clamp(cache_scroll_ + by, 0, std::max(cache_height_ - static_cast<int>(client.bottom), 0));
        if (next == cache_scroll_) return;
        cache_scroll_ = next;
        InvalidateRect(window, nullptr, FALSE);
    }

    static bool lit(std::chrono::steady_clock::time_point at, std::chrono::steady_clock::time_point now) {
        return at != std::chrono::steady_clock::time_point{} && now - at < std::chrono::milliseconds(200);
    }

    // The Caches and Live pages: rows, not a histogram.
    bool page_shown() const { return what == What::caches || what == What::live; }
    std::vector<doujin::CacheGroup> page_groups(std::chrono::steady_clock::time_point now) const {
        if (what == What::live) return doujin::live_groups(doujin::live_snapshot(), slice.host);
        return doujin::cache_groups(doujin::cache_snapshot(), now);
    }

    // Lights a row's dot when its read or write count moved; true when something drawn would change.
    bool note_activity(const std::vector<doujin::CacheGroup>& groups, std::chrono::steady_clock::time_point now) {
        if (activity_what_ != what) {  // another page's rows
            activity_.clear();
            activity_what_ = what;
        }
        bool changed = false;
        std::size_t index = 0;
        for (const auto& group : groups)
            for (const auto& row : group.rows) {
                if (index == activity_.size()) activity_.push_back({row.reads, row.writes, row.used});
                auto& seen = activity_[index++];
                if (row.reads != seen.reads) seen.read_at = now;
                if (row.writes != seen.writes) seen.write_at = now;
                changed = changed || row.used != seen.used || lit(seen.read_at, now) != seen.read_lit ||
                          lit(seen.write_at, now) != seen.write_lit;
                seen.reads = row.reads;
                seen.writes = row.writes;
                seen.used = row.used;
            }
        return changed;
    }

    // True when handled.
    bool handle(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
        using namespace doujin::charts;
        const int width = std::max(right_ - left_, 1);
        const auto at = [&](int x) { return std::clamp(static_cast<double>(x - left_) / width, 0.0, 1.0); };
        if (page_shown() && handle_caches(window, msg, wp, lp)) return true;
        switch (msg) {
        case WM_CREATE: make_tip(window); return false;
        case WM_DESTROY:
            KillTimer(window, caches_timer);
            if (tip_) DestroyWindow(tip_);
            if (font_) DeleteObject(font_);
            if (small_font_) DeleteObject(small_font_);
            tip_ = nullptr;
            font_ = nullptr;
            small_font_ = nullptr;
            return false;
        case WM_PAINT: {
            const auto began = std::chrono::steady_clock::now();
            paint(window);
            if (what != What::paint && !page_shown()) doujin::record_paint(2, std::chrono::steady_clock::now() - began);
            return true;
        }
        case WM_TIMER:
            if (wp != caches_timer) return false;
            KillTimer(window, caches_timer);  // the Caches page is no longer shown
            caches_timer_on_ = false;
            return true;
        case WM_SETFOCUS:
        case WM_KILLFOCUS: InvalidateRect(window, nullptr, FALSE); return false;
        case WM_MOUSEWHEEL: {
            POINT point{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
            ScreenToClient(window, &point);
            const auto notches = static_cast<double>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
            change_view(window, zoom(current(), at(point.x), std::pow(0.8, notches), axis()));
            return true;
        }
        case WM_LBUTTONDOWN:
            SetFocus(window);
            SetCapture(window);
            dragging_ = true;
            moved_ = false;
            drag_x_ = static_cast<short>(LOWORD(lp));
            drag_view_ = current();
            return true;
        case WM_LBUTTONUP: {
            const bool clicked = dragging_ && !moved_;
            if (dragging_) ReleaseCapture();
            dragging_ = false;
            if (clicked && pick(static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)))) {
                InvalidateRect(window, nullptr, FALSE);
                open_selected(window);
            }
            return true;
        }
        case WM_CAPTURECHANGED: dragging_ = false; return false;
        case WM_CONTEXTMENU: {
            POINT point{static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp))};
            if (point.x == -1 && point.y == -1) {  // from the keyboard: at the chart
                RECT box{};
                GetWindowRect(window, &box);
                point = {box.left + 8, box.top + 8};
            }
            const auto menu = CreatePopupMenu();
            if (!menu) return true;
            AppendMenuW(menu, MF_STRING | (cancelled_at_time_ ? MF_CHECKED : 0U), 1,
                        L"Show cancelled at their cancel time");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, 2, L"Fit to data\t0");
            AppendMenuW(menu, MF_STRING, 3, L"Full axis (100 \x00b5s\x2013" L"100 s)");
            const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window, nullptr);
            DestroyMenu(menu);
            if (choice == 1) cancelled_at_time_ = !cancelled_at_time_;
            if (choice == 2) reset_view();
            if (choice == 3) {
                view_.reset();
                full_ = true;
            }
            if (choice) InvalidateRect(window, nullptr, FALSE);
            return true;
        }
        case WM_LBUTTONDBLCLK:
            // Back to the fitted view; from the fitted view, the full axis (and back).
            if (view_) reset_view();
            else full_ = !full_;
            InvalidateRect(window, nullptr, FALSE);
            return true;
        case WM_KEYDOWN: {
            const bool control = GetKeyState(VK_CONTROL) < 0;
            if (wp == VK_ADD || wp == VK_OEM_PLUS) change_view(window, zoom(current(), 0.5, 0.8, axis()));
            else if (wp == VK_SUBTRACT || wp == VK_OEM_MINUS) change_view(window, zoom(current(), 0.5, 1.25, axis()));
            else if (wp == '0' || wp == VK_NUMPAD0) { reset_view(); InvalidateRect(window, nullptr, FALSE); }
            else if (control && (wp == VK_LEFT || wp == VK_RIGHT))
                change_view(window, pan(current(), wp == VK_LEFT ? -0.1 : 0.1, axis()));
            else if (wp == VK_LEFT || wp == VK_RIGHT) step_selection(window, wp == VK_LEFT ? -1 : 1);
            else if (wp == VK_RETURN && (selected_bar_ >= 0 || selected_end_ > 0)) open_selected(window);
            else if (wp == VK_ESCAPE && (selected_bar_ >= 0 || selected_end_ > 0)) {
                selected_bar_ = -1;
                selected_end_ = 0;
                selected_prior_.reset();
                InvalidateRect(window, nullptr, FALSE);
            }
            else return false;
            return true;
        }
        case WM_MOUSEMOVE: {
            const int x = static_cast<short>(LOWORD(lp)), y = static_cast<short>(HIWORD(lp));
            if (dragging_) {
                if (std::abs(x - drag_x_) > 2) moved_ = true;
                if (moved_) change_view(window, pan(drag_view_, -static_cast<double>(x - drag_x_) / width, axis()));
            }
            int row = -1;
            for (const auto& band : rows_)
                if (y >= band.top - 1 && y <= band.bottom + 1 && x >= band.low - 3 && x <= band.high + 3)
                    row = band.series;
            int bar = -1, end = 0;
            if (row < 0) {
                for (std::size_t i = 0; i < plot_.bars.size(); ++i)
                    if (x >= plot_.bars[i].left && x < plot_.bars[i].right + 2) bar = static_cast<int>(i);
                for (int which = 0; which < 2; ++which)
                    if (x >= end_left_[which] && x < end_left_[which] + end_width) end = which + 1;
            }
            if (bar != hover_ || row != hover_row_ || end != hover_end_) {
                hover_ = bar;
                hover_row_ = row;
                hover_end_ = end;
                TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, window, 0};
                TrackMouseEvent(&track);
                InvalidateRect(window, nullptr, FALSE);
                update_tip(window);
            }
            move_tip(window, x, y);
            return true;
        }
        case WM_MOUSELEAVE:
            hover_ = hover_row_ = hover_cache_ = -1;
            hover_end_ = 0;
            InvalidateRect(window, nullptr, FALSE);
            update_tip(window);
            return true;
        default: return false;
        }
    }

    void paint(HWND window) {
        PAINTSTRUCT ps{};
        const auto target = BeginPaint(window, &ps);
        RECT client{};
        GetClientRect(window, &client);
        const auto canvas = CreateCompatibleDC(target);
        const auto bitmap = CreateCompatibleBitmap(target, std::max<LONG>(client.right, 1), std::max<LONG>(client.bottom, 1));
        const auto old_bitmap = SelectObject(canvas, bitmap);
        const auto font = chart_font(window);
        const auto old_font = font ? SelectObject(canvas, font) : nullptr;
        const auto palette = colors();
        const auto fill = [&](RECT box, COLORREF color, int hatch = -1) {
            const auto brush = hatch >= 0 ? CreateHatchBrush(hatch, color) : CreateSolidBrush(color);
            FillRect(canvas, &box, brush);
            DeleteObject(brush);
        };
        const auto line = [&](int x0, int y0, int x1, int y1, COLORREF color, int style = PS_SOLID) {
            const auto pen = CreatePen(style, 1, color);
            const auto old = SelectObject(canvas, pen);
            MoveToEx(canvas, x0, y0, nullptr);
            LineTo(canvas, x1, y1);
            SelectObject(canvas, old);
            DeleteObject(pen);
        };
        const auto outline = [&](int l, int t, int r, int b, COLORREF color) {
            const auto pen = CreatePen(PS_SOLID, 1, color);
            const auto old_pen = SelectObject(canvas, pen);
            const auto old_brush = SelectObject(canvas, GetStockObject(NULL_BRUSH));
            Rectangle(canvas, l, t, r, b);
            SelectObject(canvas, old_brush);
            SelectObject(canvas, old_pen);
            DeleteObject(pen);
        };
        const auto extent = [&](const std::wstring& text) {
            SIZE size{};
            GetTextExtentPoint32W(canvas, text.c_str(), static_cast<int>(text.size()), &size);
            return size;
        };
        const auto write = [&](int x, int y, const std::wstring& text, COLORREF color) {
            SetTextColor(canvas, color);
            TextOutW(canvas, x, y, text.c_str(), static_cast<int>(text.size()));
        };
        fill(client, palette.surface);
        SetBkMode(canvas, TRANSPARENT);
        if (page_shown()) {
            // Resource usage (cache_usage.hpp): every cache's memory on one shared scale, then each cache under its
            // lifetime: its name, what it holds (left) and its limit (right) above its bar, its parts (in use solid,
            // reserve hatched), its summary, and dots that light for 200 ms when it serves a read (blue, left) or
            // keeps something (red, right).
            plot_ = {};
            if (!caches_timer_on_) caches_timer_on_ = SetTimer(window, caches_timer, 50, nullptr) != 0;
            const auto now = std::chrono::steady_clock::now();
            const auto groups = page_groups(now);
            note_activity(groups, now);
            const auto label_font = small_font(window);
            const auto in_small = [&](auto&& draw) {
                const auto previous = label_font ? SelectObject(canvas, label_font) : nullptr;
                draw();
                if (previous) SelectObject(canvas, previous);
            };
            int hs = 0;
            in_small([&] { hs = extent(L"0").cy; });
            const int h = extent(L"0").cy, radius = std::max(h / 3, 4), gap = std::max(h / 4, 2);
            cache_line_ = h;
            cache_scroll_ = std::clamp(cache_scroll_, 0, std::max(cache_height_ - static_cast<int>(client.bottom), 0));
            const int dots_left = static_cast<int>(client.right) - 5 - 4 * radius - 6;  // 5: the scroll thumb's
            int name_width = extent(L"All caches").cx;
            for (const auto& group : groups)
                for (const auto& row : group.rows) name_width = std::max<int>(name_width, extent(wide(row.name)).cx);
            const int bar_left = std::min(h / 2 + name_width + h, dots_left - 60), bar_right = dots_left - 3;
            const int bar_height = h + 2;
            const auto row_color = [&](std::size_t index) {
                return palette.series[std::min<std::size_t>(2 + index, palette.series.size() - 1)];
            };
            struct Part {
                std::uint64_t bytes;
                COLORREF color;
                bool reserve;
            };
            // Parts left to right over `bound`, 2 px apart, inside a track; reserve parts hatched. The solid parts'
            // spans are kept for the labels drawn over them.
            std::vector<std::pair<std::pair<int, int>, COLORREF>> solid;
            const auto draw_bar = [&](int top, std::uint64_t bound, const std::vector<Part>& parts) {
                solid.clear();
                outline(bar_left, top, bar_right, top + bar_height, palette.grid);
                if (!bound) return;
                const double scale = static_cast<double>(bar_right - bar_left - 2) / static_cast<double>(bound);
                int x = bar_left + 1;
                for (const auto& part : parts) {
                    if (!part.bytes || x >= bar_right - 1) continue;
                    const int end = std::min(x + std::max(2, static_cast<int>(static_cast<double>(part.bytes) * scale)),
                                             bar_right - 1);
                    fill({x, top + 1, end, top + bar_height - 1}, part.color, part.reserve ? HS_BDIAGONAL : -1);
                    if (part.reserve) outline(x, top + 1, end, top + bar_height - 1, part.color);
                    else solid.push_back({{x, end}, part.color});
                    x = end + 2;
                }
            };
            // What it holds inside the bar's left end, its limit inside the right end: dark or light ink, whichever
            // contrasts more with what is behind the label's middle, with a one-pixel halo of that colour so it still
            // reads where a part ends under it. High contrast keeps the system's colours.
            const auto luminance = [](COLORREF color) {
                const auto channel = [](BYTE value) {
                    const double s = value / 255.0;
                    return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
                };
                return 0.2126 * channel(GetRValue(color)) + 0.7152 * channel(GetGValue(color)) +
                       0.0722 * channel(GetBValue(color));
            };
            const auto contrast = [&](COLORREF a, COLORREF b) {
                const auto la = luminance(a), lb = luminance(b);
                return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
            };
            const auto bar_labels = [&](int top, const std::wstring& used, const std::wstring& bound) {
                in_small([&] {
                    const int y = top + (bar_height - hs) / 2;
                    const auto haloed = [&](int x, const std::wstring& label) {
                        const int middle = x + extent(label).cx / 2;
                        COLORREF behind = palette.surface;
                        for (const auto& [span, color] : solid)
                            if (middle >= span.first && middle < span.second) behind = color;
                        COLORREF ink = palette.text, halo = palette.surface;
                        if (!palette.hatch) {
                            constexpr COLORREF dark = RGB(0x14, 0x14, 0x14), light = RGB(0xf5, 0xf5, 0xf5);
                            ink = contrast(dark, behind) >= contrast(light, behind) ? dark : light;
                            halo = behind;
                        }
                        for (int dx = -1; dx <= 1; ++dx)
                            for (int dy = -1; dy <= 1; ++dy)
                                if (dx || dy) write(x + dx, y + dy, label, halo);
                        write(x, y, label, ink);
                    };
                    if (!used.empty()) haloed(bar_left + 4, used);
                    if (!bound.empty()) haloed(bar_right - 4 - extent(bound).cx, bound);
                });
            };
            const auto dot = [&](int x, int y, COLORREF color, bool on) {
                const auto pen = CreatePen(PS_SOLID, 1, on ? color : palette.grid);
                const auto brush = on ? CreateSolidBrush(color) : nullptr;
                const auto old_pen = SelectObject(canvas, pen);
                const auto old_brush = SelectObject(canvas, brush ? static_cast<HGDIOBJ>(brush) : GetStockObject(NULL_BRUSH));
                Ellipse(canvas, x - radius, y - radius, x + radius + 1, y + radius + 1);
                SelectObject(canvas, old_brush);
                SelectObject(canvas, old_pen);
                DeleteObject(pen);
                if (brush) DeleteObject(brush);
            };
            const auto size = [](std::uint64_t bytes) { return wide(doujin::cache_text::size(bytes)); };
            cache_hits_.clear();
            int y = 2 - cache_scroll_;
            if (what == What::caches) {
                // Every cache on one scale, and what solid and hatched mean.
                const auto sum = doujin::cache_total(groups);
                std::vector<Part> shares;
                std::size_t index = 0;
                for (const auto& group : groups)
                    for (const auto& row : group.rows) shares.push_back({row.used, row_color(index++), false});
                const int top = y;
                write(0, y + (bar_height - h) / 2, L"All caches", palette.text);
                draw_bar(y, sum.bound, shares);
                bar_labels(y, size(sum.used), size(sum.bound));
                y += bar_height + 1;
                in_small([&] {
                    const int swatch = std::max(hs - 4, 6), swatch_top = y + (hs - swatch) / 2;
                    int x = bar_left;
                    fill({x, swatch_top, x + swatch, swatch_top + swatch}, palette.muted);
                    x += swatch + 4;
                    write(x, y, L"in use", palette.muted);
                    x += extent(L"in use").cx + 12;
                    fill({x, swatch_top, x + swatch, swatch_top + swatch}, palette.muted, HS_BDIAGONAL);
                    outline(x, swatch_top, x + swatch, swatch_top + swatch, palette.muted);
                    x += swatch + 4;
                    write(x, y, L"reserve, goes first", palette.muted);
                });
                y += hs + gap;
                cache_hits_.push_back({top, y, wide(doujin::cache_strip_tip(groups))});
            }
            std::size_t index = 0;
            for (const auto& group : groups) {
                write(0, y, wide(group.heading), palette.muted);
                y += h;
                for (const auto& row : group.rows) {
                    const int top = y;
                    write(h / 2, y + (bar_height - h) / 2, wide(row.name), palette.text);
                    if (row.used || row.bound) {  // rows of text only (Live's hosts) have no bar
                        std::vector<Part> pieces;
                        pieces.reserve(row.segments.size());
                        for (const auto& segment : row.segments)
                            pieces.push_back({segment.bytes,
                                              segment.color >= 0 ? palette.series[std::min<std::size_t>(
                                                                       static_cast<std::size_t>(segment.color), palette.series.size() - 1)]
                                                                 : row_color(index),
                                              segment.reserve});
                        draw_bar(y, row.bound ? row.bound : row.used, pieces);
                    }
                    bar_labels(y, wide(row.held), wide(row.limit));
                    const int dot_y = y + bar_height / 2;
                    y += bar_height + 1;
                    auto& seen = activity_[index];
                    seen.read_lit = lit(seen.read_at, now);
                    seen.write_lit = lit(seen.write_at, now);
                    // Each dot: what it counts, the total, how long since it last moved (seen while this page is open).
                    const auto dot_tip = [&](const std::string& label, std::uint64_t count,
                                             std::chrono::steady_clock::time_point at) {
                        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now - at).count();
                        return wide(row.name + "\n" + label + ": " + doujin::timeline::grouped(count) + "\n" +
                                    (at == std::chrono::steady_clock::time_point{}
                                         ? std::string("no change seen while this page is open")
                                         : "last changed " + doujin::trace_duration(static_cast<double>(seconds)) + " ago"));
                    };
                    const int read_x = dots_left + radius + 1, write_x = dots_left + 3 * radius + 5;
                    if (!row.read_label.empty()) dot(read_x, dot_y, palette.series[0], seen.read_lit);
                    if (!row.write_label.empty()) dot(write_x, dot_y, palette.series[7], seen.write_lit);
                    in_small([&] {
                        // The line in the room it has: whole, else compact, else whole parts dropped (cache_usage.hpp).
                        const int room = static_cast<int>(client.right) - 5 - h / 2;
                        const auto fits = [&](const std::string& text) { return extent(wide(text)).cx <= room; };
                        write(h / 2, y, wide(doujin::cache_text::fit_line(row.summary, row.tighter, fits)), palette.muted);
                    });
                    y += hs + gap;
                    cache_hits_.push_back({top, y, wide(doujin::cache_tip(row))});
                    if (!row.read_label.empty())
                        cache_hits_.push_back({dot_y - radius - 2, dot_y + radius + 2, dot_tip(row.read_label, row.reads, seen.read_at),
                                               read_x - radius - 2, read_x + radius + 2});
                    if (!row.write_label.empty())
                        cache_hits_.push_back({dot_y - radius - 2, dot_y + radius + 2,
                                               dot_tip(row.write_label, row.writes, seen.write_at), write_x - radius - 2,
                                               write_x + radius + 2});
                    ++index;
                }
            }
            cache_height_ = y + cache_scroll_;
            if (cache_height_ > client.bottom) {  // a scroll thumb at the right edge
                const int view = static_cast<int>(client.bottom);
                const int thumb = std::max(view * view / cache_height_, 8);
                const int at = (view - thumb) * cache_scroll_ / std::max(cache_height_ - view, 1);
                fill({client.right - 3, at, client.right, at + thumb}, palette.muted);
            }
            if (GetFocus() == window) DrawFocusRect(canvas, &client);
            finish(window, target, ps, canvas, bitmap, old_bitmap, old_font, client);
            return;
        }
        refresh_data();
        const int text_height = extent(L"0").cy;
        constexpr std::array<int, doujin::stats::priors> hatches{HS_BDIAGONAL, HS_FDIAGONAL, HS_CROSS, -1,
                                                                 HS_DIAGCROSS, HS_HORIZONTAL, HS_VERTICAL, -1};
        // Legend: entries wrap, never cut off; a series with no starts is dimmed.
        int x = 0, legend_top = 0;
        const auto category_names = names();
        for (std::size_t prior = 0; prior < doujin::stats::category_count(kind()); ++prior) {
            const auto& values = series_[prior];
            auto label = category_names[prior] + L" " + std::to_wstring(values.total());
            if (what == What::stages && binned_.skipped[prior])
                label += L" \x00b7 skipped " + std::to_wstring(binned_.skipped[prior]);
            if (values.total()) label += L" \x00b7 " + value(*values.quantile(0.5));  // NOLINT(bugprone-unchecked-optional-access): samples are never NaN
            const int swatch = std::max(text_height - 4, 6);
            const int width = swatch + 4 + extent(label).cx;
            if (x > 0 && x + width > client.right) {
                x = 0;
                legend_top += text_height + 1;
            }
            const int swatch_top = legend_top + (text_height - swatch) / 2;
            if (values.total()) {
                fill({x, swatch_top, x + swatch, swatch_top + swatch}, palette.series[prior],
                     palette.hatch ? hatches[prior] : -1);
                write(x + swatch + 4, legend_top, label, palette.text);
            } else {
                outline(x, swatch_top, x + swatch, swatch_top + swatch, palette.series[prior]);
                write(x + swatch + 4, legend_top, label, palette.muted);
            }
            x += width + 12;
        }
        // Cancelled and failed starts get their own outlined bins at the right edge, when present.
        const std::uint64_t unfinished[2]{cancelled_all_.total(), failed_starts_};
        const int ends = (unfinished[0] ? 1 : 0) + (unfinished[1] ? 1 : 0);
        left_ = 0;
        right_ = client.right - ends * (end_width + 4) - (ends ? 4 : 0);
        end_left_[0] = end_left_[1] = -1000;
        const int row_height = std::max(text_height / 4, 3);  // a slim box (owner request)
        const auto view = current();
        const auto measure = [&](std::string_view label) { return extent(wide(label)).cx; };
        const auto boxes = doujin::charts::lay_out(binned_, view, left_, right_, 0, 100, measure, 6,
                                                   cancelled_at_time_, axis()).boxes;
        std::vector<std::pair<int, int>> spans;
        std::vector<std::size_t> spanned;
        for (std::size_t series = 0; series < boxes.size(); ++series)
            if (boxes[series]) {
                spans.push_back({boxes[series]->low, boxes[series]->high});  // NOLINT(bugprone-unchecked-optional-access): checked above
                spanned.push_back(series);
            }
        const auto packed = doujin::charts::pack_rows(spans, 4);
        std::array<int, doujin::stats::priors + 1> box_row{};
        int rows = 0;
        for (std::size_t i = 0; i < packed.size(); ++i) {
            box_row[spanned[i]] = packed[i];
            rows = std::max(rows, packed[i] + 1);
        }
        const int band_top = legend_top + text_height + 4;
        const int top = band_top + rows * (row_height + 2) + 2, bottom = client.bottom - text_height - 3;
        rows_.clear();
        if (bottom - top < 8 || right_ - left_ < 60) {
            plot_ = {};
            layout_key_.reset();
            finish(window, target, ps, canvas, bitmap, old_bitmap, old_font, client);
            return;
        }
        plot_bottom_ = bottom;
        const LayoutKey key{view.low, view.high, left_, right_, top, bottom, text_height, cancelled_at_time_};
        if (layout_key_ != key) {  // hover and focus repaints reuse the last layout
            plot_ = doujin::charts::lay_out(binned_, view, left_, right_, top, bottom, measure, 6,
                                            cancelled_at_time_, axis());
            layout_key_ = key;
        }
        // Box and whiskers on the same axis, packed into as few rows as their overlaps need.
        for (std::size_t series = 0; series < plot_.boxes.size(); ++series) {
            const auto& box = plot_.boxes[series];
            if (!box) continue;
            const int band = band_top + box_row[series] * (row_height + 2);
            const bool category = series < doujin::stats::priors;
            const auto color = category ? palette.series[series] : palette.text;
            const int mid = band + row_height / 2;
            line(box->low, mid, box->high, mid, color);
            line(box->low, band, box->low, band + row_height, palette.muted);
            line(box->high, band, box->high, band + row_height, palette.muted);
            if (category) fill({box->q1, band, std::max(box->q3, box->q1 + 2), band + row_height}, color,
                               palette.hatch ? hatches[series] : -1);
            else outline(box->q1, band, std::max(box->q3, box->q1 + 2) + 1, band + row_height + 1, palette.text);
            fill({box->median - 1, band - 1, box->median + 1, band + row_height + 1}, palette.text);
            if (static_cast<int>(series) == hover_row_)
                line(box->low, band + row_height + 1, box->high, band + row_height + 1, palette.grid);
            rows_.push_back({band, band + row_height, static_cast<int>(series), box->low, box->high});
        }
        for (const auto& mark : plot_.grid) {
            line(mark.x, top, mark.x, bottom, palette.grid);
            if (mark.label_left) write(*mark.label_left, bottom + 2, wide(mark.label), palette.muted);
        }
        line(left_, bottom, right_, bottom, palette.muted);
        for (int index = 0; index < static_cast<int>(plot_.bars.size()); ++index) {
            const auto& bar = plot_.bars[static_cast<std::size_t>(index)];
            int y = bottom;
            for (std::size_t prior = 0; prior < bar.heights.size(); ++prior) {
                const int height = bar.heights[prior];
                if (!height) continue;
                fill({bar.left, y - height, bar.right, y}, palette.series[prior], palette.hatch ? hatches[prior] : -1);
                y -= height;
                // A 1 px surface gap above a segment that has another on top of it.
                bool more = false;
                for (auto next = prior + 1; next < bar.heights.size(); ++next) more = more || bar.heights[next] > 0;
                if (more && height >= 3) line(bar.left, y, bar.right, y, palette.surface);
            }
            if (bar.censored_height) {  // cancelled at this time: hollow, dotted (incomplete)
                const auto pen = CreatePen(PS_DOT, 1, palette.text);
                const auto old_pen = SelectObject(canvas, pen);
                const auto old_brush = SelectObject(canvas, GetStockObject(NULL_BRUSH));
                Rectangle(canvas, bar.left, y - bar.censored_height, bar.right, y + 1);
                SelectObject(canvas, old_brush);
                SelectObject(canvas, old_pen);
                DeleteObject(pen);
                y -= bar.censored_height;
            }
            if (index == hover_ && y < bottom) outline(bar.left - 1, y - 1, bar.right + 1, bottom + 1, palette.text);
            if (index == selected_bar_ && y < bottom) {
                outline(bar.left - 2, y - 2, bar.right + 2, bottom + 2, palette.text);
                outline(bar.left - 1, y - 1, bar.right + 1, bottom + 1, palette.text);
            }
        }
        // The end bins: cancelled (x) then failed (!), outlined, stacked by prior, on the same scale.
        int end_x = right_ + 8;
        for (int which = 0; which < 2; ++which) {
            const auto& counts = which == 0 ? plot_.cancelled : plot_.failed;
            if (!unfinished[which]) continue;
            end_left_[which] = end_x;
            const auto peak = std::max<std::uint64_t>(plot_.peak, 1);
            int y = bottom;
            for (std::size_t prior = 0; prior < counts.size(); ++prior) {
                if (!counts[prior]) continue;
                const int height = std::clamp(static_cast<int>(std::lround(static_cast<double>(counts[prior]) *
                                                                            (bottom - top) / static_cast<double>(peak))),
                                              1, std::max(y - top, 1));
                outline(end_x, y - height, end_x + end_width, y + 1, palette.series[prior]);
                y -= height;
            }
            if (hover_end_ == which + 1 || selected_end_ == which + 1)
                outline(end_x - 1, y - 1, end_x + end_width + 1, bottom + 2, palette.text);
            if (selected_end_ == which + 1) outline(end_x - 2, y - 2, end_x + end_width + 2, bottom + 3, palette.text);
            const std::wstring mark = which == 0 ? L"\x00d7" : L"!";
            write(end_x + (end_width - extent(mark).cx) / 2, bottom + 2, mark, palette.text);
            end_x += end_width + 4;
        }
        if (plot_.median_x) line(*plot_.median_x, top, *plot_.median_x, bottom, palette.text);
        if (plot_.p95_x) line(*plot_.p95_x, top, *plot_.p95_x, bottom, palette.text, PS_DOT);
        if (plot_.peak) write(2, top, std::to_wstring(plot_.peak), palette.muted);
        // Starts outside the view (and the axis' faster/slower overflow): counted at its edges.
        if (plot_.before) write(2, bottom - text_height - 1, L"\x2039 " + std::to_wstring(plot_.before), palette.text);
        if (plot_.after) {
            const auto text = std::to_wstring(plot_.after) + L" \x203a";
            write(right_ - extent(text).cx - 2, bottom - text_height - 1, text, palette.text);
        }
        if (!series_[doujin::stats::priors].total() && !ends) {
            const std::wstring empty = L"No" + noun() + L" yet this session";
            const auto size = extent(empty);
            write((client.right - size.cx) / 2, top + (bottom - top - size.cy) / 2, empty, palette.muted);
        }
        if (GetFocus() == window) {
            RECT focus{left_, top, right_, bottom + 1};
            DrawFocusRect(canvas, &focus);
        }
        finish(window, target, ps, canvas, bitmap, old_bitmap, old_font, client);
    }

    // Hover details in a tracking tooltip beside the pointer (multi-line; dark when the page is).
    void make_tip(HWND window) {
        tip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr,
                               core_api::get_my_instance(), nullptr);
        if (!tip_) return;
        TTTOOLINFOW info{};
        info.cbSize = sizeof info;
        info.uFlags = TTF_TRACK | TTF_ABSOLUTE;
        info.hwnd = window;
        info.uId = 1;
        info.lpszText = tip_text_.data();
        SendMessageW(tip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
        SendMessageW(tip_, TTM_SETMAXTIPWIDTH, 0, 480);
    }

    void update_tip(HWND window) {
        if (!tip_) return;
        tip_text_ = hover_text();
        TTTOOLINFOW info{};
        info.cbSize = sizeof info;
        info.hwnd = window;
        info.uId = 1;
        info.lpszText = tip_text_.data();
        SetWindowTheme(tip_, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
        SendMessageW(tip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&info));
        SendMessageW(tip_, TTM_TRACKACTIVATE, !tip_text_.empty(), reinterpret_cast<LPARAM>(&info));
    }

    void move_tip(HWND window, int x, int y) const {
        if (!tip_ || tip_text_.empty()) return;
        POINT at{x + 16, y + 20};
        ClientToScreen(window, &at);
        SendMessageW(tip_, TTM_TRACKPOSITION, 0, MAKELPARAM(at.x, at.y));
    }

    // Legend and axis text a step smaller than the dialog's font (owner request 2026-12-04).
    // One size smaller than the chart's font (the Caches page's labels and summaries).
    HFONT small_font(HWND window) {
        if (small_font_) return small_font_;
        const auto base = reinterpret_cast<HFONT>(SendMessageW(GetParent(window), WM_GETFONT, 0, 0));
        LOGFONTW spec{};
        if (!base || GetObjectW(base, sizeof spec, &spec) != sizeof spec) return nullptr;
        spec.lfHeight = MulDiv(spec.lfHeight, 85, 100);
        small_font_ = CreateFontIndirectW(&spec);
        return small_font_;
    }

    HFONT chart_font(HWND window) {
        if (font_) return font_;
        const auto base = reinterpret_cast<HFONT>(SendMessageW(GetParent(window), WM_GETFONT, 0, 0));
        LOGFONTW spec{};
        if (!base || GetObjectW(base, sizeof spec, &spec) != sizeof spec) return base;
        spec.lfHeight = MulDiv(spec.lfHeight, 9, 10);
        font_ = CreateFontIndirectW(&spec);
        return font_ ? font_ : base;
    }

    static void finish(HWND window, HDC target, PAINTSTRUCT& ps, HDC canvas, HBITMAP bitmap, HGDIOBJ old_bitmap,
                       HGDIOBJ old_font, const RECT& client) {
        BitBlt(target, 0, 0, client.right, client.bottom, canvas, 0, 0, SRCCOPY);
        if (old_font) SelectObject(canvas, old_font);
        SelectObject(canvas, old_bitmap);
        DeleteObject(bitmap);
        DeleteDC(canvas);
        EndPaint(window, &ps);
    }

    static constexpr int end_width = 10;
    std::optional<doujin::charts::View> view_;  // set by zooming or panning
    bool cancelled_at_time_ = false;            // the context menu's toggle
    int end_left_[2]{-1000, -1000};             // the cancelled and failed bins' left edges
    int hover_end_ = 0;                         // 1: over the cancelled bin, 2: the failed bin
    int selected_bar_ = -1, selected_end_ = 0;  // the picked bar, or end bin (1 cancelled, 2 failed)
    std::optional<std::size_t> selected_prior_; // one coloured segment of it
    int plot_bottom_ = 0;
    bool full_ = false;                         // double-click: the full axis instead of the fitted view
    bool dragging_ = false, moved_ = false;
    int drag_x_ = 0;
    doujin::charts::View drag_view_{100, 1e8};
    doujin::stats::Binned binned_;              // the slice, as of data_generation_
    Series series_;                             // completed: each prior, then all shown
    doujin::stats::Bins cancelled_all_;
    std::uint64_t failed_starts_ = 0;
    doujin::charts::View fitted_ = doujin::charts::full_view();
    std::optional<std::uint64_t> data_generation_;  // the log generation the cache was read at
    struct LayoutKey {
        double low = 0, high = 0;
        int left = 0, right = 0, top = 0, bottom = 0, text_height = 0;
        bool cancelled_at_time = false;
        bool operator==(const LayoutKey&) const = default;
    };
    std::optional<LayoutKey> layout_key_;
    doujin::charts::ViewPlot plot_;
    int hover_ = -1, hover_row_ = -1, left_ = 0, right_ = 0;
    std::vector<Row> rows_;
    HWND tip_ = nullptr;
    HFONT font_ = nullptr, small_font_ = nullptr;
    std::wstring tip_text_;
    // The Caches page: rows' hover bands and tooltips, each row's read/write activity, scrolling.
    static constexpr UINT_PTR caches_timer = 1;
    struct CacheHit {
        int top, bottom;
        std::wstring tip;
        int left = 0, right = INT_MAX;  // a dot's band is narrow
    };
    std::vector<CacheHit> cache_hits_;
    struct Activity {
        std::uint64_t reads = 0, writes = 0, used = 0;
        std::chrono::steady_clock::time_point read_at{}, write_at{};
        bool read_lit = false, write_lit = false;  // as last drawn
    };
    std::vector<Activity> activity_;
    What activity_what_ = What::caches;  // the page activity_ describes
    int hover_cache_ = -1, cache_scroll_ = 0, cache_height_ = 0, cache_line_ = 16;
    bool caches_timer_on_ = false;
};
