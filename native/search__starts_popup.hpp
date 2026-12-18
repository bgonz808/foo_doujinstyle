#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// The starts in a picked bin (owner decision 2026-12-04): one row each - time, what was known,
// host, archive, format, kind, release > track, requests, bytes. Ctrl+C copies the selected rows
// (all when none are selected) as tab-separated text for bug reports; Enter or a double-click
// shows the track in its playlist; "Open release page" opens it on DoujinStyle. One window,
// refilled by each pick. It looks like the search window: the site icon, foobar2000's colours and
// fonts (the list themed by hand, as the search window's are - the core's dark-mode hooks would
// swap a report ListView for their own list control, losing its header colours and our rows).
class StartsPopup : private message_filter, private ui_config_callback {
public:
    static StartsPopup& get() {
        static StartsPopup popup;
        return popup;
    }

    void show(HWND owner, const std::wstring& title, std::vector<doujin::stats::Detail> rows) {
        rows_ = std::move(rows);
        shown_.clear();
        for (const auto& row : rows_) shown_.push_back(look_up(row.path));
        if (!window_) {
            const DialogTemplate spec{{WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | DS_CENTER | DS_SETFONT,
                                       0, 0, 0, 0, 470, 280}};
            if (!CreateDialogIndirectParamW(core_api::get_my_instance(), &spec.dialog, owner, dispatch,
                                            reinterpret_cast<LPARAM>(this)) || !window_)
                return;
            message_loop::get()->add_message_filter(this);
        }
        SetWindowTextW(window_, title.c_str());
        fill();
        ShowWindow(window_, SW_SHOWNORMAL);
        SetForegroundWindow(window_);
        SetFocus(GetDlgItem(window_, list_id));
    }

private:
    static constexpr int list_id = 201, show_id = 202, release_id = 203, copy_id = 204, status_id = 205,
                         select_all_id = 206, timeline_id = 207;

    static INT_PTR CALLBACK dispatch(HWND window, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto* self = reinterpret_cast<StartsPopup*>(GetWindowLongPtrW(window, DWLP_USER));
        if (msg == WM_INITDIALOG) {
            self = reinterpret_cast<StartsPopup*>(lp);
            SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
            self->window_ = window;
        }
        if (!self) return FALSE;
        try {
            switch (msg) {
            case WM_INITDIALOG: self->create(); return TRUE;
            case WM_SIZE: self->layout(); return TRUE;
            case WM_COMMAND:
                if (LOWORD(wp) == IDCANCEL) DestroyWindow(window);
                if (LOWORD(wp) == show_id) self->show_in_playlist();
                if (LOWORD(wp) == release_id) self->open_release();
                if (LOWORD(wp) == copy_id) self->copy();
                return TRUE;
            case WM_NOTIFY: {
                const auto* header = reinterpret_cast<const NMHDR*>(lp);
                if (header->idFrom == list_id && header->code == LVN_ITEMCHANGED) {
                    const auto* change = reinterpret_cast<const NMLISTVIEW*>(lp);
                    if ((change->uChanged & LVIF_STATE) && ((change->uNewState ^ change->uOldState) & LVIS_FOCUSED))
                        self->show_timeline();
                    return FALSE;
                }
                if (header->idFrom != list_id || (header->code != NM_DBLCLK && header->code != NM_RETURN)) return FALSE;
                self->show_in_playlist();
                return TRUE;
            }
            case WM_CONTEXTMENU:
                if (reinterpret_cast<HWND>(wp) != GetDlgItem(window, list_id)) return FALSE;
                self->context_menu(lp);
                return TRUE;
            case WM_NCDESTROY:
                message_loop::get()->remove_message_filter(self);
                if (self->ui_) self->ui_->remove_callback(self);
                self->ui_.release();
                self->window_ = nullptr;
                self->hooks_.reset();
                return FALSE;
            default: return FALSE;
            }
        } catch (...) {
            return FALSE;
        }
    }

    bool pretranslate_message(MSG* msg) override {
        if (!window_ || (msg->hwnd != window_ && !IsChild(window_, msg->hwnd))) return false;
        if (msg->hwnd == GetDlgItem(window_, timeline_id) && msg->message == WM_KEYDOWN &&
            GetKeyState(VK_CONTROL) < 0 && (msg->wParam == 'A' || msg->wParam == 'C')) {
            if (msg->wParam == 'A') SendMessageW(msg->hwnd, EM_SETSEL, 0, -1);
            else SendMessageW(msg->hwnd, WM_COPY, 0, 0);
            return true;
        }
        if (msg->message == WM_KEYDOWN && msg->wParam == 'C' && GetKeyState(VK_CONTROL) < 0) {
            copy();
            return true;
        }
        if (msg->message == WM_KEYDOWN && msg->wParam == 'A' && GetKeyState(VK_CONTROL) < 0 &&
            msg->hwnd == GetDlgItem(window_, list_id)) {
            ListView_SetItemState(msg->hwnd, -1, LVIS_SELECTED, LVIS_SELECTED);
            return true;
        }
        return IsDialogMessageW(window_, msg) != FALSE;
    }

    // The header's text in the window's text colour (the dark header theme leaves it dark).
    static LRESULT CALLBACK list_input(HWND list, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) noexcept {
        const auto* self = reinterpret_cast<const StartsPopup*>(data);
        if (msg == WM_NOTIFY && lp) {
            auto* draw = reinterpret_cast<NMCUSTOMDRAW*>(lp);
            if (draw->hdr.code == NM_CUSTOMDRAW && draw->hdr.hwndFrom == ListView_GetHeader(list)) {
                if (draw->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (draw->dwDrawStage == CDDS_ITEMPREPAINT) {
                    SetTextColor(draw->hdc, self->text_);
                    return CDRF_DODEFAULT;
                }
            }
        }
        if (msg == WM_NCDESTROY) RemoveWindowSubclass(list, list_input, 1);
        return DefSubclassProc(list, msg, wp, lp);
    }

    void ui_colors_changed() override { if (window_) apply_palette(); }
    void ui_fonts_changed() override { if (window_) apply_fonts(); }

    void apply_palette() {
        const auto colors = host_colors(ui_);
        text_ = colors.text;
        const auto list = GetDlgItem(window_, list_id);
        SetWindowTheme(list, colors.dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        if (const auto header = ListView_GetHeader(list))
            SetWindowTheme(header, colors.dark ? L"DarkMode_ItemsView" : nullptr, nullptr);
        ListView_SetBkColor(list, colors.surface);
        ListView_SetTextBkColor(list, CLR_NONE);
        ListView_SetTextColor(list, colors.text);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_FRAME);
    }

    // foobar2000's fonts: its list font for the list, its default font for the rest.
    void apply_fonts() {
        const auto standard = reinterpret_cast<HFONT>(SendMessageW(window_, WM_GETFONT, 0, 0));
        const auto configured = ui_ ? ui_->query_font(ui_font_default) : nullptr;
        const auto listed = ui_ ? ui_->query_font(ui_font_lists) : nullptr;
        const auto body = configured ? configured : standard;
        for (const int id : {status_id, show_id, release_id, copy_id, static_cast<int>(IDCANCEL), timeline_id})
            SendDlgItemMessageW(window_, id, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
        SendDlgItemMessageW(window_, list_id, WM_SETFONT, reinterpret_cast<WPARAM>(listed ? listed : body), TRUE);
        autosize();
    }

    void autosize() {
        const auto list = GetDlgItem(window_, list_id);
        for (int column = 0; column < 10; ++column) ListView_SetColumnWidth(list, column, LVSCW_AUTOSIZE_USEHEADER);
    }

    // Right-click (or the menu key): the same actions as the buttons and keys.
    void context_menu(LPARAM at) {
        const auto list = GetDlgItem(window_, list_id);
        POINT point{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
        if (at == -1) {
            RECT row{};
            const int focused = current();
            if (focused < 0 || !ListView_GetItemRect(list, focused, &row, LVIR_BOUNDS)) GetClientRect(list, &row);
            point = {row.left + 8, row.bottom};
            ClientToScreen(list, &point);
        }
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        const UINT row_state = current() >= 0 ? MF_STRING : MF_GRAYED;
        AppendMenuW(menu, row_state, show_id, L"&Show in playlist\tEnter");
        AppendMenuW(menu, row_state, release_id, L"Open &release page");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, rows_.empty() ? MF_GRAYED : MF_STRING, copy_id, L"&Copy\tCtrl+C");
        AppendMenuW(menu, rows_.empty() ? MF_GRAYED : MF_STRING, select_all_id, L"Select &all\tCtrl+A");
        const auto chosen = static_cast<int>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr));
        DestroyMenu(menu);
        if (chosen == select_all_id) {
            ListView_SetItemState(list, -1, LVIS_SELECTED, LVIS_SELECTED);  // a block macro: keep the braces
        } else if (chosen) {
            SendMessageW(window_, WM_COMMAND, static_cast<WPARAM>(chosen), 0);
        }
    }

    void create() {
        const auto add = [&](const wchar_t* klass, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
            const auto child = make_control(window_, klass, text, style, id, {0, 0, 10, 10}, ex);
            SendMessageW(child, WM_SETFONT, SendMessageW(window_, WM_GETFONT, 0, 0), TRUE);
            return child;
        };
        const auto list = add(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, list_id, WS_EX_CLIENTEDGE);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        constexpr std::array<const wchar_t*, 10> columns{L"Time", L"Category", L"Host", L"Archive", L"Format",
                                                        L"Kind", L"Release \x203a track", L"Requests", L"Bytes",
                                                        L"Stages"};
        for (int column = 0; column < static_cast<int>(columns.size()); ++column) {
            LVCOLUMNW spec{};
            spec.mask = LVCF_TEXT | LVCF_FMT;
            spec.fmt = column == 0 || column == 7 || column == 8 ? LVCFMT_RIGHT : LVCFMT_LEFT;  // numbers right
            spec.pszText = const_cast<wchar_t*>(columns[static_cast<std::size_t>(column)]);
            ListView_InsertColumn(list, column, &spec);
        }
        add(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, status_id);
        // The focused start's timeline: selectable and copyable text.
        const auto timeline = add(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY |
                                  ES_AUTOVSCROLL | ES_AUTOHSCROLL, timeline_id, WS_EX_CLIENTEDGE);
        const std::array<int, 2> stops{44, 84};
        SendMessageW(timeline, EM_SETTABSTOPS, stops.size(), reinterpret_cast<LPARAM>(stops.data()));
        add(L"BUTTON", L"&Show in playlist", WS_TABSTOP | BS_DEFPUSHBUTTON, show_id);
        add(L"BUTTON", L"Open &release page", WS_TABSTOP, release_id);
        add(L"BUTTON", L"&Copy", WS_TABSTOP, copy_id);
        add(L"BUTTON", L"Close", WS_TABSTOP, IDCANCEL);
        // The dialog and its buttons through the core's dark-mode hooks; the list by hand (above).
        hooks_ = std::make_unique<fb2k::CCoreDarkModeHooks>();
        hooks_->AddDialog(window_);
        for (const int id : {status_id, show_id, release_id, copy_id, static_cast<int>(IDCANCEL), timeline_id})
            hooks_->AddCtrlAuto(GetDlgItem(window_, id));
        SetWindowSubclass(list, list_input, 1, reinterpret_cast<DWORD_PTR>(this));
        ui_ = ui_config_manager::tryGet();
        if (ui_) ui_->add_callback(this);
        if (const auto icon = site_icon()) SendMessageW(window_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
        apply_fonts();
        apply_palette();
        layout();
    }

    void layout() {
        RECT client{}, units{0, 0, 4, 8};
        if (!GetClientRect(window_, &client) || !MapDialogRect(window_, &units) || !units.right) return;
        const auto w = static_cast<int>(client.right * 4 / units.right), h = static_cast<int>(client.bottom * 8 / units.bottom);
        const auto place = [&](int id, int left, int top, int right, int bottom) {
            RECT box{left, top, right, bottom};
            MapDialogRect(window_, &box);
            MoveWindow(GetDlgItem(window_, id), box.left, box.top, std::max<LONG>(0, box.right - box.left),
                       std::max<LONG>(0, box.bottom - box.top), TRUE);
        };
        const int row = h - 6 - 14;
        const int split = 6 + (row - 10) * 11 / 20;  // the list above, the focused start's timeline below
        place(list_id, 6, 6, w - 6, split);
        place(timeline_id, 6, split + 4, w - 6, row - 4);
        place(IDCANCEL, w - 6 - 40, row, w - 6, row + 14);
        place(copy_id, w - 6 - 84, row, w - 6 - 44, row + 14);
        place(release_id, w - 6 - 160, row, w - 6 - 88, row + 14);
        place(show_id, w - 6 - 228, row, w - 6 - 164, row + 14);
        place(status_id, 6, row + 3, std::max(6, w - 6 - 232), row + 14);
    }

    void fill() {
        const auto list = GetDlgItem(window_, list_id);
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list);
        const auto name = [](const auto& names, auto value) { return wide(names[static_cast<std::size_t>(value)]); };
        for (int index = 0; index < static_cast<int>(rows_.size()); ++index) {
            const auto& row = rows_[static_cast<std::size_t>(index)];
            const auto& about = shown_[static_cast<std::size_t>(index)];
            const std::wstring what = wide(about.album.empty() ? about.title : about.album + " \xe2\x80\xba " + about.title);
            // The start's waterfall in words: each stage that ran, with its own time.
            // Archive cursor rows begin with the reader that asked and use the kind's own stage names.
            std::wstring stages = wide(doujin::stats::reader_names[static_cast<std::size_t>(row.reader)]);
            const auto& stage_names = doujin::stats::stage_names_of(row.kind);
            for (std::size_t at = 0; at < row.stages.size(); ++at)
                if (row.stages[at])
                    stages += (stages.empty() ? L"" : L"  \x00b7  ") + wide(stage_names[at]) + L" " +
                              wide(doujin::trace_duration(static_cast<double>(row.stages[at]) / 1e6));
            // A cursor sample's value is its fetch window in bytes; everything else is a time.
            const std::array<std::wstring, 10> cells{doujin::stats::measures_bytes(row.kind)
                    ? wide(doujin::iec_label(static_cast<double>(row.us)))
                    : wide(doujin::trace_duration(static_cast<double>(row.us) / 1e6)),
                name(doujin::stats::category_names(row.kind), row.prior), name(doujin::stats::host_names, row.host),
                name(doujin::stats::storage_names, row.storage), wide(doujin::stats::format_name(row.format)),
                name(doujin::stats::kind_names, row.kind), what, std::to_wstring(row.requests), std::to_wstring(row.bytes),
                stages};
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = index;
            item.pszText = const_cast<wchar_t*>(cells[0].c_str());
            ListView_InsertItem(list, &item);
            for (int column = 1; column < static_cast<int>(cells.size()); ++column)
                ListView_SetItemText(list, index, column, const_cast<wchar_t*>(cells[static_cast<std::size_t>(column)].c_str()));
        }
        autosize();
        if (!rows_.empty()) ListView_SetItemState(list, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        status(std::to_wstring(rows_.size()) + (rows_.size() == 1 ? L" start" : L" starts"));
    }

    void status(const std::wstring& text) { SetDlgItemTextW(window_, status_id, text.c_str()); }

    int current() const {
        return ListView_GetNextItem(GetDlgItem(window_, list_id), -1, LVNI_FOCUSED);
    }

    // A row's timeline as the edit control's text (CRLF lines); empty when none was kept.
    std::wstring timeline_text(int index) const {
        if (index < 0 || static_cast<std::size_t>(index) >= rows_.size()) return {};
        const auto id = rows_[static_cast<std::size_t>(index)].timeline;
        const auto trace = id ? doujin::timeline::book().find(id) : std::nullopt;
        if (!trace) return {};
        std::wstring text;
        for (const auto c : wide(trace->text())) {
            if (c == L'\n') text += L'\r';
            text += c;
        }
        return text;
    }

    void show_timeline() {
        const auto text = timeline_text(current());
        SetDlgItemTextW(window_, timeline_id, !text.empty() ? text.c_str()
            : current() < 0 ? L""
            : L"No timeline for this row: starts, seeks and distant reads keep one (the latest 64 of each this session).");
    }

    void show_in_playlist() {
        const auto index = current();
        if (index < 0 || index >= static_cast<int>(rows_.size())) return;
        const auto& wanted = rows_[static_cast<std::size_t>(index)].path;
        const auto manager = playlist_manager::get();
        const auto count = manager->get_playlist_count();
        const auto active = manager->get_active_playlist();
        // The active playlist first, then the others.
        for (t_size step = 0; step < count; ++step) {
            const auto playlist = active < count ? (active + step) % count : step;
            const auto items = manager->playlist_get_item_count(playlist);
            for (t_size item = 0; item < items; ++item) {
                const auto handle = manager->playlist_get_item_handle(playlist, item);
                if (!handle.is_valid() || pfc::stricmp_ascii(handle->get_path(), wanted.c_str()) != 0) continue;
                manager->set_active_playlist(playlist);
                manager->playlist_clear_selection(playlist);
                manager->playlist_set_selection_single(playlist, item, true);
                manager->playlist_set_focus_item(playlist, item);
                manager->playlist_ensure_visible(playlist, item);
                status(L"Shown in playlist");
                return;
            }
        }
        status(L"Not in any playlist");
    }

    void open_release() {
        const auto index = current();
        if (index < 0 || index >= static_cast<int>(rows_.size())) return;
        const auto& id = shown_[static_cast<std::size_t>(index)].release;
        if (id.empty() || id.find_first_not_of("0123456789") != std::string::npos) {
            status(L"No release page for this track");
            return;
        }
        const auto url = wide(doujin::discovery::release_url(std::string_view(id)));
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            status(L"Could not open the release page");
    }

    void copy() {
        const auto list = GetDlgItem(window_, list_id);
        std::wstring text = L"Time\tCategory\tHost\tArchive\tFormat\tKind\tRelease \x203a track\tRequests\tBytes\tReference\r\n";
        std::size_t copied = 0;
        const bool any_selected = ListView_GetSelectedCount(list) > 0;
        for (int index = 0; index < static_cast<int>(rows_.size()); ++index) {
            if (any_selected && !(ListView_GetItemState(list, index, LVIS_SELECTED) & LVIS_SELECTED)) continue;
            const auto& about = shown_[static_cast<std::size_t>(index)];
            text += wide(doujin::stats::row_text(rows_[static_cast<std::size_t>(index)], about.title, about.album)) + L"\r\n";
            ++copied;
        }
        if (copied == 1 && any_selected) {
            const auto shown = timeline_text(ListView_GetNextItem(list, -1, LVNI_SELECTED));
            if (!shown.empty()) text += L"\r\nTimeline\r\n" + shown;
        }
        if (!put_on_clipboard(window_, text)) return;
        status(L"Copied " + std::to_wstring(copied) + (copied == 1 ? L" row" : L" rows"));
    }

    HWND window_ = nullptr;
    // Looked up when the list fills; the file name when untitled.
    struct About {
        std::string title, album, release;
    };
    static About look_up(const std::string& path) {
        About about;
        if (path.empty()) return about;
        about.release = doujin::release_id_from_reference_path(path);
        try {
            metadb_info_container::ptr info;
            if (const auto handle = metadb::get()->handle_create(path.c_str(), 0); handle->get_info_ref(info)) {
                if (const char* title = info->info().meta_get("TITLE", 0)) about.title = title;
                if (const char* album = info->info().meta_get("ALBUM", 0)) about.album = album;
            }
        } catch (...) {
        }
        if (about.title.empty()) about.title = utf8(fs::path(wide(path)).filename().wstring());
        return about;
    }

    std::vector<doujin::stats::Detail> rows_;
    std::vector<About> shown_;  // per row
    std::unique_ptr<fb2k::CCoreDarkModeHooks> hooks_;  // fresh for each window
    ui_config_manager::ptr ui_;
    COLORREF text_ = 0;
};
