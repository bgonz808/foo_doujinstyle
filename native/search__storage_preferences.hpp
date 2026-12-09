#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

class StoragePreferences : public preferences_page_instance {
public:
    explicit StoragePreferences(preferences_page_callback::ptr callback) : callback_(std::move(callback)) {}

    void open(HWND parent) {
        const DialogTemplate spec{{WS_CHILD | DS_CONTROL | DS_SETFONT, WS_EX_CONTROLPARENT, 0, 0, 0,
                                   nominal_width, nominal_height}};
        HWND window = CreateDialogIndirectParamW(core_api::get_my_instance(), &spec.dialog, parent,
                                                 dispatch, reinterpret_cast<LPARAM>(this));
        if (!window || failed_) {
            if (window) DestroyWindow(window);
            throw std::runtime_error("Could not create DoujinStyle preferences.");
        }
    }

    HWND get_wnd() override { return window_; }

    t_uint32 get_state() override {
        auto state = preferences_state::resettable | preferences_state::dark_mode_supported;
        if (window_ && (!doujin::paths::same_path(typed_path(text_of(window_, id_cache)).wstring(),
                                                  configured_path(cache_path, default_catalog).wstring()) ||
                        !doujin::paths::same_path(typed_path(text_of(window_, id_output)).wstring(),
                                                  configured_path(export_path, default_output).wstring()) ||
                        (IsDlgButtonChecked(window_, id_bangumi) == BST_CHECKED) != join_bangumi.get() ||
                        text_of(window_, id_pref_order) != catalog_order_text()))
            state |= preferences_state::changed;
        return state;
    }

    void apply() override {
        const auto cache = typed_path(text_of(window_, id_cache)), tracks = typed_path(text_of(window_, id_output));
        if (!cache.is_absolute() || !tracks.is_absolute()) {
            MessageBoxW(window_, L"Enter full paths for the catalog and track folder.",
                        L"DoujinStyle", MB_OK | MB_ICONWARNING);
            return;
        }
        // An empty file is a new SQLite database; the worker adds its tables.
        std::error_code error;
        if (!doujin::paths::same_path(cache.wstring(), default_catalog().wstring()) && !fs::exists(cache, error)) {
            const auto question = L"No catalog exists at\n" + shown_path(cache) + L"\n\nStart a new, empty catalog there?";
            if (MessageBoxW(window_, question.c_str(), L"DoujinStyle", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
            fs::create_directories(cache.parent_path(), error);
            if (!std::ofstream(cache, std::ios::binary | std::ios::app)) {
                MessageBoxW(window_, (L"Could not create " + shown_path(cache) + L".").c_str(), L"DoujinStyle",
                            MB_OK | MB_ICONWARNING);
                return;
            }
        }
        cache_path = setting_for(cache, default_catalog()).c_str();
        export_path = setting_for(tracks, default_output()).c_str();
        SetDlgItemTextW(window_, id_cache, shown_path(cache).c_str());
        SetDlgItemTextW(window_, id_output, shown_path(tracks).c_str());
        join_bangumi = IsDlgButtonChecked(window_, id_bangumi) == BST_CHECKED;
        if (const auto entry = catalog_order_entry(); entry.is_valid())
            entry->set_state(utf8(text_of(window_, id_pref_order)).c_str());
        configure_catalog_queue();
        callback_->on_state_changed();
    }

    void reset() override {
        SetDlgItemTextW(window_, id_cache, shown_path(default_catalog()).c_str());
        SetDlgItemTextW(window_, id_output, shown_path(default_output()).c_str());
        CheckDlgButton(window_, id_bangumi, BST_UNCHECKED);
        SetDlgItemTextW(window_, id_pref_order, wide(catalog_priority_default).c_str());
        callback_->on_state_changed();
    }

private:
    static INT_PTR CALLBACK dispatch(HWND window, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto self = reinterpret_cast<StoragePreferences*>(GetWindowLongPtrW(window, DWLP_USER));
        if (msg == WM_INITDIALOG) {
            self = reinterpret_cast<StoragePreferences*>(lp);
            SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
            self->window_ = window;
        }
        if (!self) return FALSE;
        const preferences_page_instance::ptr keep_alive(self);
        try {
            if (msg == WM_INITDIALOG) self->init();
            if (msg == WM_SIZE && self->ready_) self->layout();
            if (msg == WM_COMMAND && self->ready_) {
                const auto id = LOWORD(wp);
                if (id == id_cache_browse) self->browse(id_cache);
                if (id == id_tracks_browse) self->browse(id_output);
                if (id == id_catalog_folder) self->open_folder(id_cache);
                if (id == id_tracks_folder) self->open_folder(id_output);
                if (id == id_pref_status) open_index_status(GetAncestor(window, GA_ROOT));
                if (id == id_pref_http) HttpVersionsWindow::get().show(GetAncestor(window, GA_ROOT));
                if ((id == id_cache || id == id_output || id == id_pref_order) && HIWORD(wp) == EN_CHANGE)
                    self->callback_->on_state_changed();
                if (id == id_bangumi && HIWORD(wp) == BN_CLICKED) self->callback_->on_state_changed();
                if (is_list(id) && HIWORD(wp) == CBN_SELCHANGE) self->refilter();
                if (is_list(id) && HIWORD(wp) == CBN_DROPDOWN) self->look(id, true);
            }
            if (msg == WM_DRAWITEM && lp && is_list(static_cast<int>(wp))) {
                self->draw_entry(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            }
            if (msg == WM_TIMER && wp == stats_timer && self->ready_) self->look_at_open_lists();
            if (msg == WM_TIMER && wp == stats_timer && self->ready_) self->refresh();
            if (msg == WM_DESTROY) KillTimer(window, stats_timer);
            if (msg == WM_DESTROY && self->folder_icon_) {
                DestroyIcon(self->folder_icon_);
                self->folder_icon_ = nullptr;
            }
            if (msg == WM_DESTROY && self->filter_font_) {
                DeleteObject(self->filter_font_);
                self->filter_font_ = nullptr;
            }
            if (msg == WM_NCDESTROY) self->window_ = nullptr;
        } catch (const std::exception&) {
            if (msg == WM_INITDIALOG) self->failed_ = true;
            else MessageBoxW(window, L"Could not open the selected location.", L"DoujinStyle", MB_OK | MB_ICONWARNING);
        }
        return FALSE;
    }

    // Every control and the layout slot that places it (prefs_layout.hpp), for creation and resizing.
    struct Placed {
        doujin::prefs_layout::Slot slot;
        int id;
    };
    static constexpr std::array placed{
        Placed{doujin::prefs_layout::catalog_title, id_pref_catalog_title},
        Placed{doujin::prefs_layout::catalog_path, id_cache},
        Placed{doujin::prefs_layout::catalog_browse, id_cache_browse},
        Placed{doujin::prefs_layout::catalog_open, id_catalog_folder},
        Placed{doujin::prefs_layout::tracks_title, id_pref_tracks_title},
        Placed{doujin::prefs_layout::tracks_path, id_output},
        Placed{doujin::prefs_layout::tracks_browse, id_tracks_browse},
        Placed{doujin::prefs_layout::tracks_open, id_tracks_folder},
        Placed{doujin::prefs_layout::tracks_hint, id_pref_tracks_hint},
        Placed{doujin::prefs_layout::order_title, id_pref_order_title},
        Placed{doujin::prefs_layout::order_edit, id_pref_order},
        Placed{doujin::prefs_layout::index_status, id_pref_status},
        Placed{doujin::prefs_layout::http_versions, id_pref_http},
        Placed{doujin::prefs_layout::bangumi, id_bangumi},
        Placed{doujin::prefs_layout::stats_title, id_stats_title},
        Placed{doujin::prefs_layout::stats_summary, id_stats_summary},
        Placed{doujin::prefs_layout::stats_kind, id_stats_kind},
        Placed{doujin::prefs_layout::stats_host, id_stats_host},
        Placed{doujin::prefs_layout::stats_storage, id_stats_storage},
        Placed{doujin::prefs_layout::stats_format, id_stats_format},
        Placed{doujin::prefs_layout::stats_window, id_stats_window},
        Placed{doujin::prefs_layout::stats_plot, id_stats_chart},
    };
    // Drop-down lists are created taller than their row: the extra is the opened list.
    static constexpr int list_extra = 96;
    static constexpr std::array list_ids{id_stats_kind, id_stats_host, id_stats_storage, id_stats_format, id_stats_window};
    static std::size_t list_slot(int id) {
        const auto found = std::ranges::find(list_ids, id);
        return found == list_ids.end() ? 0 : static_cast<std::size_t>(found - list_ids.begin());
    }
    static bool is_list(int id) {
        return id == id_stats_kind || id == id_stats_host || id == id_stats_storage || id == id_stats_format ||
               id == id_stats_window;
    }

    void init() {
        const auto catalog = configured_path(cache_path, default_catalog), tracks = configured_path(export_path, default_output);
        const auto boxes = doujin::prefs_layout::place(nominal_width, nominal_height);
        const auto add = [&](const wchar_t* type, const wchar_t* label, DWORD style, int id, doujin::prefs_layout::Slot slot,
                             DWORD ex = 0) {
            const auto& box = boxes[slot];
            const auto child = make_control(window_, type, label, style, id, {box.left, box.top, box.right, box.bottom}, ex);
            SendMessageW(child, WM_SETFONT, SendMessageW(window_, WM_GETFONT, 0, 0), TRUE);
            return child;
        };
        using namespace doujin::prefs_layout;
        add(L"STATIC", L"SQLite &catalog", 0, id_pref_catalog_title, catalog_title);
        add(L"EDIT", shown_path(catalog).c_str(), WS_TABSTOP | ES_AUTOHSCROLL, id_cache, catalog_path, WS_EX_CLIENTEDGE);
        add(L"BUTTON", L"&Browse…", WS_TABSTOP, id_cache_browse, catalog_browse);
        // The folder buttons show the shell's folder icon; their text stays their accessible name.
        const auto catalog_folder = add(L"BUTTON", L"Open catalog folder", WS_TABSTOP | BS_ICON, id_catalog_folder, catalog_open);
        add(L"STATIC", L"Published &tracks", 0, id_pref_tracks_title, tracks_title);
        add(L"EDIT", shown_path(tracks).c_str(), WS_TABSTOP | ES_AUTOHSCROLL, id_output, tracks_path, WS_EX_CLIENTEDGE);
        add(L"BUTTON", L"Bro&wse…", WS_TABSTOP, id_tracks_browse, tracks_browse);
        const auto tracks_folder = add(L"BUTTON", L"Open tracks folder", WS_TABSTOP | BS_ICON, id_tracks_folder, tracks_open);
        add(L"STATIC", L"Use a folder watched by the Media Library.", SS_NOPREFIX, id_pref_tracks_hint, tracks_hint);
        add(L"STATIC", L"Catalog &Number source order", 0, id_pref_order_title, order_title);
        const auto order = add(L"EDIT", catalog_order_text().c_str(), WS_TABSTOP | ES_AUTOHSCROLL, id_pref_order,
                               order_edit, WS_EX_CLIENTEDGE);
        const auto status = add(L"BUTTON", L"&Index status…", WS_TABSTOP, id_pref_status, index_status);
        const auto http = add(L"BUTTON", L"&HTTP versions…", WS_TABSTOP, id_pref_http, http_versions);
        add(L"BUTTON", L"Look up release metadata in Bangumi", WS_TABSTOP | BS_AUTOCHECKBOX, id_bangumi, bangumi);
        CheckDlgButton(window_, id_bangumi, join_bangumi.get() ? BST_CHECKED : BST_UNCHECKED);
        SHSTOCKICONINFO folder{};
        folder.cbSize = sizeof folder;
        if (SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON | SHGSI_SMALLICON, &folder))) {
            folder_icon_ = folder.hIcon;
            SendMessageW(catalog_folder, BM_SETIMAGE, IMAGE_ICON, reinterpret_cast<LPARAM>(folder_icon_));
            SendMessageW(tracks_folder, BM_SETIMAGE, IMAGE_ICON, reinterpret_cast<LPARAM>(folder_icon_));
        }
        tips_ = CreateWindowExW(0, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, window_, nullptr,
                                core_api::get_my_instance(), nullptr);
        const auto tip = [&](HWND control, const wchar_t* text) {
            if (!tips_) return;
            TTTOOLINFOW info{};
            info.cbSize = sizeof info;
            info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            info.hwnd = window_;
            info.uId = reinterpret_cast<UINT_PTR>(control);
            info.lpszText = const_cast<wchar_t*>(text);
            SendMessageW(tips_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
        };
        tip(catalog_folder, L"Open catalog folder");
        tip(tracks_folder, L"Open tracks folder");
        tip(status, L"Index coverage and idle backfill");
        tip(http, L"Highest HTTP version, globally and per site, and what each site used");
        tip(order, L"First available source wins: track, release, lookup, album");
        // Session statistics: what to chart, then filters; the summary is the chart's text.
        add(L"STATIC", L"Session statistics", SS_NOPREFIX, id_stats_title, stats_title);
        chart_.summary = add(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, id_stats_summary, stats_summary);
        const auto list = [&](int id, doujin::prefs_layout::Slot slot, std::initializer_list<const wchar_t*> items) {
            auto box = boxes[slot];
            box.bottom += list_extra;
            const auto child = make_control(window_, L"COMBOBOX", L"",
                                            WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS, id,
                                            {box.left, box.top, box.right, box.bottom});
            SendMessageW(child, WM_SETFONT, SendMessageW(window_, WM_GETFONT, 0, 0), TRUE);
            for (const auto* item : items) SendMessageW(child, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
            SendMessageW(child, CB_SETCURSEL, 0, 0);
        };
        list(id_stats_kind, stats_kind, {L"First audio", L"\x2013 whole files", L"\x2013 CUE tracks",
                                         L"\x2013 stages", L"Seeks", L"\x2013 by cursor", L"Next chunk", L"Requests",
                                         L"Buffer headroom", L"Cursor", L"Paint", L"First byte", L"Throughput",
                                         L"Window", L"Unused stream bytes", L"Refetched bytes",
                                         L"Saved bytes", L"Request outcomes", L"Start cache", L"\x2013 pre-warm",
                                         L"\x2013 pre-warm used", L"Archive cursor",
                                         L"Caches", L"Live"});
        list(id_stats_host, stats_host, {L"Any host", L"MediaFire", L"MEGA", L"Direct"});
        list(id_stats_storage, stats_storage, {L"Any archive", L"ZIP stored", L"ZIP deflated", L"RAR", L"No archive"});
        list(id_stats_format, stats_format, {L"Any format", L"FLAC", L"MP3", L"WAV", L"Other"});
        list(id_stats_window, stats_window, {L"Session", L"Recent"});
        // The five filters one size smaller than the page (owner 2026-12-07, a trial).
        if (const auto base = reinterpret_cast<HFONT>(SendMessageW(window_, WM_GETFONT, 0, 0))) {
            LOGFONTW spec{};
            if (GetObjectW(base, sizeof spec, &spec) == sizeof spec) {
                spec.lfHeight = MulDiv(spec.lfHeight, 92, 100);
                filter_font_ = CreateFontIndirectW(&spec);
            }
        }
        if (filter_font_)
            for (const int id : {id_stats_kind, id_stats_host, id_stats_storage, id_stats_format, id_stats_window})
                SendDlgItemMessageW(window_, id, WM_SETFONT, reinterpret_cast<WPARAM>(filter_font_), FALSE);
        match_list_heights();
        StatsChart::create(window_, id_stats_chart, &chart_);
        hooks_.AddDialogWithControls(window_);
        chart_.dark = static_cast<bool>(hooks_);
        chart_.describe();
        seen_generation_ = chart_.generation();
        SetTimer(window_, stats_timer, 1000, nullptr);
        ready_ = true;
        layout();
    }

    // A filter changed: read every list into the chart's slice.
    void refilter() {
        const auto pick = [&](int id) { return static_cast<int>(SendDlgItemMessageW(window_, id, CB_GETCURSEL, 0, 0)); };
        using namespace doujin::stats;
        chart_.what = static_cast<StatsChart::What>(std::clamp(pick(id_stats_kind), 0, 23));
        // Filters a page does not use are greyed: Caches and Live use none; Paint has no host, archive or format.
        const bool rows = chart_.what == StatsChart::What::caches || chart_.what == StatsChart::What::live;
        const bool paint = chart_.what == StatsChart::What::paint;
        for (const int id : {id_stats_storage, id_stats_format}) EnableWindow(GetDlgItem(window_, id), !rows && !paint);
        EnableWindow(GetDlgItem(window_, id_stats_host),
                     chart_.what == StatsChart::What::live || (!rows && !paint));  // Live: narrows its hosts
        EnableWindow(GetDlgItem(window_, id_stats_window), !rows);
        const auto host = pick(id_stats_host), storage = pick(id_stats_storage), format = pick(id_stats_format);
        chart_.slice.host = host > 0 ? std::optional<Host>(static_cast<Host>(host - 1)) : std::nullopt;
        chart_.slice.storage = storage > 0 ? std::optional<Storage>(static_cast<Storage>(storage - 1)) : std::nullopt;
        chart_.slice.format = format > 0 ? std::optional<Format>(static_cast<Format>(format - 1)) : std::nullopt;
        chart_.slice.recent_only = pick(id_stats_window) == 1;
        chart_.filters_changed();  // a new slice: re-read and fit its data
        InvalidateRect(GetDlgItem(window_, id_stats_chart), nullptr, FALSE);
        chart_.describe();
    }

    // The lists draw their own entries; their row heights are a system list's with the same font.
    void match_list_heights() {
        const auto probe = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | CBS_DROPDOWNLIST, 0, 0, 10, 100, window_, nullptr,
                                           core_api::get_my_instance(), nullptr);
        if (!probe) return;
        SendMessageW(probe, WM_SETFONT, SendDlgItemMessageW(window_, id_stats_kind, WM_GETFONT, 0, 0), FALSE);
        const auto field = SendMessageW(probe, CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0);
        const auto row = SendMessageW(probe, CB_GETITEMHEIGHT, 0, 0);
        DestroyWindow(probe);
        for (const int id : list_ids) {
            if (field != CB_ERR) SendDlgItemMessageW(window_, id, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), field);
            if (row != CB_ERR) SendDlgItemMessageW(window_, id, CB_SETITEMHEIGHT, 0, row);
        }
    }

    // What each entry of a list would show under the other lists' choices.
    std::vector<std::optional<std::uint64_t>> count_entries(int id) {
        using namespace doujin::stats;
        const auto items = SendDlgItemMessageW(window_, id, CB_GETCOUNT, 0, 0);
        std::vector<std::optional<std::uint64_t>> counts(items > 0 ? static_cast<std::size_t>(items) : 0);
        for (std::size_t item = 0; item < counts.size(); ++item) {
            auto view = chart_.what;
            auto slice = chart_.slice;
            const auto choice = static_cast<int>(item);
            if (id == id_stats_kind) view = static_cast<StatsChart::What>(choice);
            if (id == id_stats_host) slice.host = choice > 0 ? std::optional<Host>(static_cast<Host>(choice - 1)) : std::nullopt;
            if (id == id_stats_storage)
                slice.storage = choice > 0 ? std::optional<Storage>(static_cast<Storage>(choice - 1)) : std::nullopt;
            if (id == id_stats_format)
                slice.format = choice > 0 ? std::optional<Format>(static_cast<Format>(choice - 1)) : std::nullopt;
            if (id == id_stats_window) slice.recent_only = choice == 1;
            counts[item] = chart_.entries(view, slice);
        }
        return counts;
    }

    // A look at a list's counts: entries with nothing are dimmed, entries that grew since the last look highlighted.
    void look(int id, bool opened) {
        auto& list = lists_[list_slot(id)];
        if (opened) list.counts.clear();
        auto counts = count_entries(id);
        auto marks = doujin::prefs_layout::mark_entries(list.counts, counts);
        const bool changed = !std::ranges::equal(marks, list.marks, [](const auto& a, const auto& b) {
            return a.empty == b.empty && a.grew == b.grew;
        });
        list.counts = std::move(counts);
        list.marks = std::move(marks);
        COMBOBOXINFO info{};
        info.cbSize = sizeof info;
        if (changed && !opened && GetComboBoxInfo(GetDlgItem(window_, id), &info) && info.hwndList)
            InvalidateRect(info.hwndList, nullptr, FALSE);
    }

    void look_at_open_lists() {
        for (const int id : list_ids)
            if (SendDlgItemMessageW(window_, id, CB_GETDROPPEDSTATE, 0, 0)) look(id, false);
    }

    void draw_entry(const DRAWITEMSTRUCT& item) {
        if (item.itemID == static_cast<UINT>(-1)) return;
        std::wstring text(static_cast<std::size_t>(std::max<LRESULT>(0, SendMessageW(item.hwndItem, CB_GETLBTEXTLEN, item.itemID, 0))) + 1,
                          L'\0');
        const auto length = SendMessageW(item.hwndItem, CB_GETLBTEXT, item.itemID, reinterpret_cast<LPARAM>(text.data()));
        text.resize(length > 0 ? static_cast<std::size_t>(length) : 0);
        // The host's colours for a list, as it answers for this control.
        SendMessageW(window_, WM_CTLCOLORLISTBOX, reinterpret_cast<WPARAM>(item.hDC), reinterpret_cast<LPARAM>(item.hwndItem));
        auto ink = GetTextColor(item.hDC), behind = GetBkColor(item.hDC);
        const auto mix = [](COLORREF from, COLORREF to, int percent) {
            using doujin::prefs_layout::blend;
            return RGB(blend(GetRValue(from), GetRValue(to), percent), blend(GetGValue(from), GetGValue(to), percent),
                       blend(GetBValue(from), GetBValue(to), percent));
        };
        const bool field = (item.itemState & ODS_COMBOBOXEDIT) != 0;
        const bool selected = !field && (item.itemState & ODS_SELECTED) != 0;
        const auto& marks = lists_[list_slot(static_cast<int>(item.CtlID))].marks;
        const auto mark = !field && item.itemID < marks.size() ? marks[item.itemID] : doujin::prefs_layout::EntryMark{};
        if (selected) {
            behind = GetSysColor(COLOR_HIGHLIGHT);
            ink = GetSysColor(COLOR_HIGHLIGHTTEXT);
        } else {
            if (mark.grew) behind = mix(behind, chart_.accent(), 35);
            if (mark.empty || (item.itemState & ODS_DISABLED)) ink = mix(ink, behind, 55);
        }
        if (const auto brush = CreateSolidBrush(behind)) {
            FillRect(item.hDC, &item.rcItem, brush);
            DeleteObject(brush);
        }
        SetBkMode(item.hDC, TRANSPARENT);
        SetTextColor(item.hDC, ink);
        RECT box = item.rcItem;
        box.left += 3;
        DrawTextW(item.hDC, text.c_str(), static_cast<int>(text.size()), &box,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        if (item.itemState & ODS_FOCUS) DrawFocusRect(item.hDC, &item.rcItem);
    }

    // Once a second: redraw only when a start was recorded (or the theme changed).
    void refresh() {
        const auto generation = chart_.generation();
        const bool dark = static_cast<bool>(hooks_);
        if (generation == seen_generation_ && dark == chart_.dark) return;
        seen_generation_ = generation;
        chart_.dark = dark;
        InvalidateRect(GetDlgItem(window_, id_stats_chart), nullptr, FALSE);
        chart_.describe();
    }

    void layout() {
        RECT client{}, units{0, 0, 4, 8};
        if (!GetClientRect(window_, &client) || !MapDialogRect(window_, &units) || !units.right || !units.bottom) return;
        const auto boxes = doujin::prefs_layout::place(static_cast<int>(client.right * 4 / units.right),
                                                       static_cast<int>(client.bottom * 8 / units.bottom));
        for (const auto& [slot, id] : placed) {
            const auto& box = boxes[slot];
            RECT bounds{box.left, box.top, box.right, box.bottom + (is_list(id) ? list_extra : 0)};
            MapDialogRect(window_, &bounds);
            MoveWindow(GetDlgItem(window_, id), bounds.left, bounds.top,
                       std::max<LONG>(0, bounds.right - bounds.left), bounds.bottom - bounds.top, TRUE);
        }
    }

    static fs::path existing_ancestor(fs::path path) {
        while (!path.empty()) {
            std::error_code error;
            if (fs::is_directory(path, error)) return path;
            const auto parent = path.parent_path();
            if (parent == path) break;
            path = parent;
        }
        return {};
    }

    void browse(int field) {
        const bool choose_catalog = field == id_cache;
        pfc::com_ptr_t<IFileOpenDialog> picker;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IFileOpenDialog, reinterpret_cast<void**>(picker.receive_ptr()))))
            throw std::runtime_error("Location picker unavailable.");
        picker->SetOptions((choose_catalog ? FOS_FILEMUSTEXIST : FOS_PICKFOLDERS) |
            FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_DONTADDTORECENT);
        const auto current = typed_path(text_of(window_, field));
        if (choose_catalog) {
            const COMDLG_FILTERSPEC types[]{{L"SQLite catalogs", L"*.sqlite;*.sqlite3;*.db"},
                                            {L"All files", L"*.*"}};
            picker->SetFileTypes(static_cast<UINT>(std::size(types)), types);
            if (!current.filename().empty()) picker->SetFileName(current.filename().c_str());
        }
        const auto start = existing_ancestor(choose_catalog ? current.parent_path() : current);
        pfc::com_ptr_t<IShellItem> location;
        if (!start.empty() && SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr,
                IID_IShellItem, reinterpret_cast<void**>(location.receive_ptr()))))
            picker->SetFolder(location.get_ptr());
        if (FAILED(picker->Show(window_)) || !window_) return;
        pfc::com_ptr_t<IShellItem> selected;
        PWSTR native = nullptr;
        if (SUCCEEDED(picker->GetResult(selected.receive_ptr())) &&
            SUCCEEDED(selected->GetDisplayName(SIGDN_FILESYSPATH, &native))) {
            SetDlgItemTextW(window_, field, shown_path(native).c_str());
            CoTaskMemFree(native);
        }
    }

    void open_folder(int field) {
        const auto current = typed_path(text_of(window_, field));
        const auto folder = field == id_cache ? current.parent_path() : current;
        if (folder.empty() || !folder.is_absolute() || !fs::is_directory(folder) ||
            reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            throw std::runtime_error("Folder unavailable.");
    }

    static constexpr short nominal_width = 300, nominal_height = 208;
    static constexpr UINT_PTR stats_timer = 1;
    StatsChart chart_;
    std::uint64_t seen_generation_ = 0;
    HWND window_ = nullptr;
    HWND tips_ = nullptr;
    HICON folder_icon_ = nullptr;
    HFONT filter_font_ = nullptr;  // the statistics filters' smaller font
    struct ListLook {
        std::vector<std::optional<std::uint64_t>> counts;
        std::vector<doujin::prefs_layout::EntryMark> marks;
    };
    std::array<ListLook, 5> lists_;
    bool ready_ = false, failed_ = false;
    preferences_page_callback::ptr callback_;
    fb2k::CCoreDarkModeHooks hooks_;
};
