#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// HTTP versions… (preferences page): the highest version requests may use, globally and per site, beside what
// each site offered and used this session and ever (latched). A limit the server negotiates within, never forced.
class HttpVersionsWindow : private message_filter, private ui_config_callback {
public:
    static HttpVersionsWindow& get() {
        static HttpVersionsWindow window;
        return window;
    }

    void show(HWND owner) {
        if (!window_) {
            const DialogTemplate spec{{WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | DS_CENTER | DS_SETFONT,
                                       0, 0, 0, 0, 380, 220}};
            if (!CreateDialogIndirectParamW(core_api::get_my_instance(), &spec.dialog, owner, dispatch,
                                            reinterpret_cast<LPARAM>(this)) || !window_)
                return;
            message_loop::get()->add_message_filter(this);
        }
        SetWindowTextW(window_, L"DoujinStyle HTTP versions");
        fill();
        ShowWindow(window_, SW_SHOWNORMAL);
        SetForegroundWindow(window_);
        SetFocus(GetDlgItem(window_, list_id));
    }

private:
    static constexpr int list_id = 301, global_label_id = 302, global_id = 303, site_label_id = 304, site_id = 305,
                         refresh_id = 306, copy_id = 307, status_id = 308, select_all_id = 309;
    // Combo positions: the global limit lists HTTP/1.1..HTTP/3; a site's limit first offers the global one.
    static constexpr std::array<doujin::http3::Version, 3> versions{
        doujin::http3::Version::http1_1, doujin::http3::Version::http2, doujin::http3::Version::http3};

    static INT_PTR CALLBACK dispatch(HWND window, UINT msg, WPARAM wp, LPARAM lp) noexcept {
        auto* self = reinterpret_cast<HttpVersionsWindow*>(GetWindowLongPtrW(window, DWLP_USER));
        if (msg == WM_INITDIALOG) {
            self = reinterpret_cast<HttpVersionsWindow*>(lp);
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
                if (LOWORD(wp) == refresh_id) self->fill();
                if (LOWORD(wp) == copy_id) self->copy();
                if (LOWORD(wp) == global_id && HIWORD(wp) == CBN_SELCHANGE) self->apply_global();
                if (LOWORD(wp) == site_id && HIWORD(wp) == CBN_SELCHANGE) self->apply_site();
                return TRUE;
            case WM_NOTIFY: {
                const auto* header = reinterpret_cast<const NMHDR*>(lp);
                if (header->idFrom == list_id && header->code == LVN_ITEMCHANGED) {
                    const auto* change = reinterpret_cast<const NMLISTVIEW*>(lp);
                    if ((change->uChanged & LVIF_STATE) && ((change->uNewState ^ change->uOldState) & LVIS_FOCUSED))
                        self->show_site_limit();
                }
                return FALSE;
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
        const auto* self = reinterpret_cast<const HttpVersionsWindow*>(data);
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
        for (const int id : {global_label_id, global_id, site_label_id, site_id, refresh_id, copy_id, status_id,
                             static_cast<int>(IDCANCEL)})
            SendDlgItemMessageW(window_, id, WM_SETFONT, reinterpret_cast<WPARAM>(body), TRUE);
        SendDlgItemMessageW(window_, list_id, WM_SETFONT, reinterpret_cast<WPARAM>(listed ? listed : body), TRUE);
        autosize();
    }

    void autosize() {
        const auto list = GetDlgItem(window_, list_id);
        for (int column = 0; column < 4; ++column) ListView_SetColumnWidth(list, column, LVSCW_AUTOSIZE_USEHEADER);
    }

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
        constexpr int limit_base = 400;  // 400: the global limit; 401..403: HTTP/1.1..HTTP/3
        AppendMenuW(menu, row_state, limit_base, L"Site limit: &global");
        AppendMenuW(menu, row_state, limit_base + 1, L"Site limit: HTTP/&1.1");
        AppendMenuW(menu, row_state, limit_base + 2, L"Site limit: HTTP/&2");
        AppendMenuW(menu, row_state, limit_base + 3, L"Site limit: HTTP/&3");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, rows_.empty() ? MF_GRAYED : MF_STRING, copy_id, L"&Copy\tCtrl+C");
        AppendMenuW(menu, rows_.empty() ? MF_GRAYED : MF_STRING, select_all_id, L"Select &all\tCtrl+A");
        AppendMenuW(menu, MF_STRING, refresh_id, L"&Refresh");
        const auto chosen = static_cast<int>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr));
        DestroyMenu(menu);
        if (chosen >= limit_base && chosen <= limit_base + 3) {
            SendDlgItemMessageW(window_, site_id, CB_SETCURSEL, static_cast<WPARAM>(chosen - limit_base), 0);
            apply_site();
        } else if (chosen == select_all_id) {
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
        add(L"STATIC", L"Highest HTTP &version", 0, global_label_id);
        const auto global = add(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, global_id);
        for (const auto version : versions)
            SendMessageW(global, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide(doujin::http3::label(version)).c_str()));
        const auto list = add(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS, list_id, WS_EX_CLIENTEDGE);
        ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        constexpr std::array<const wchar_t*, 4> columns{L"Site", L"Limit", L"This session", L"Ever"};
        for (int column = 0; column < static_cast<int>(columns.size()); ++column) {
            LVCOLUMNW spec{};
            spec.mask = LVCF_TEXT | LVCF_FMT;
            spec.fmt = LVCFMT_LEFT;
            spec.pszText = const_cast<wchar_t*>(columns[static_cast<std::size_t>(column)]);
            ListView_InsertColumn(list, column, &spec);
        }
        add(L"STATIC", L"&Selected site's limit", 0, site_label_id);
        const auto site = add(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL, site_id);
        SendMessageW(site, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Global"));
        for (const auto version : versions)
            SendMessageW(site, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide(doujin::http3::label(version)).c_str()));
        add(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, status_id);
        add(L"BUTTON", L"&Refresh", WS_TABSTOP, refresh_id);
        add(L"BUTTON", L"&Copy", WS_TABSTOP, copy_id);
        add(L"BUTTON", L"Close", WS_TABSTOP, IDCANCEL);
        // The dialog and its buttons through the core's dark-mode hooks; the list by hand (above).
        hooks_ = std::make_unique<fb2k::CCoreDarkModeHooks>();
        hooks_->AddDialog(window_);
        for (const int id : {global_label_id, global_id, site_label_id, site_id, refresh_id, copy_id, status_id,
                             static_cast<int>(IDCANCEL)})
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
        place(global_label_id, 6, 9, 86, 17);
        place(global_id, 88, 6, 148, 6 + 14 + 60);
        const int row = h - 6 - 14;
        const int site_row = row - 4 - 14;
        place(list_id, 6, 24, w - 6, site_row - 4);
        place(site_label_id, 6, site_row + 3, 86, site_row + 11);
        place(site_id, 88, site_row, 148, site_row + 14 + 60);
        place(IDCANCEL, w - 6 - 40, row, w - 6, row + 14);
        place(copy_id, w - 6 - 84, row, w - 6 - 44, row + 14);
        place(refresh_id, w - 6 - 128, row, w - 6 - 88, row + 14);
        place(status_id, 6, row + 3, std::max(6, w - 6 - 132), row + 14);
    }

    static std::wstring seen_text(const std::optional<doujin::http3::Seen>& seen, bool with_date) {
        if (!seen) return L"\x2014";
        auto text = wide(doujin::http3::label(seen->used));
        if (seen->offered_h3 && seen->used != doujin::http3::Version::http3) text += L" \x00b7 HTTP/3 offered";
        if (with_date && seen->last > 0) {
            const auto when = static_cast<std::time_t>(seen->last);
            std::tm local{};
            if (localtime_s(&local, &when) == 0) {
                wchar_t date[16]{};
                if (std::wcsftime(date, std::size(date), L"%Y-%m-%d", &local)) text += L" \x00b7 last " + std::wstring(date);
            }
        }
        return text;
    }

    void fill() {
        const auto global = doujin::http3::registry().global();
        SendDlgItemMessageW(window_, global_id, CB_SETCURSEL, static_cast<WPARAM>(static_cast<int>(global) - 1), 0);
        const auto list = GetDlgItem(window_, list_id);
        const int focused = current();
        const auto kept = focused >= 0 && focused < static_cast<int>(rows_.size()) ? rows_[static_cast<std::size_t>(focused)].site
                                                                                     : std::string();
        rows_ = doujin::http3::registry().rows();
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list);
        const auto global_text = L"global (" + wide(doujin::http3::label(global)) + L")";
        for (int index = 0; index < static_cast<int>(rows_.size()); ++index) {
            const auto& row = rows_[static_cast<std::size_t>(index)];
            const std::array<std::wstring, 4> cells{
                wide(row.site), row.limit ? wide(doujin::http3::label(*row.limit)) : global_text,
                seen_text(row.session, false), seen_text(row.ever, true)};
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = index;
            item.pszText = const_cast<wchar_t*>(cells[0].c_str());
            ListView_InsertItem(list, &item);
            for (int column = 1; column < 4; ++column)
                ListView_SetItemText(list, index, column, const_cast<wchar_t*>(cells[static_cast<std::size_t>(column)].c_str()));
            if (row.site == kept) ListView_SetItemState(list, index, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        }
        autosize();
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        show_site_limit();
        SetDlgItemTextW(window_, status_id, (std::to_wstring(rows_.size()) + (rows_.size() == 1 ? L" site" : L" sites") +
                                             L" \x00b7 limits apply to new connections").c_str());
    }

    int current() const { return ListView_GetNextItem(GetDlgItem(window_, list_id), -1, LVNI_FOCUSED); }

    void show_site_limit() {
        const int focused = current();
        const bool any = focused >= 0 && focused < static_cast<int>(rows_.size());
        EnableWindow(GetDlgItem(window_, site_id), any);
        const auto& limit = any ? rows_[static_cast<std::size_t>(focused)].limit : std::optional<doujin::http3::Version>{};
        SendDlgItemMessageW(window_, site_id, CB_SETCURSEL, limit ? static_cast<WPARAM>(static_cast<int>(*limit)) : 0, 0);
    }

    void apply_global() {
        const auto chosen = SendDlgItemMessageW(window_, global_id, CB_GETCURSEL, 0, 0);
        if (chosen < 0 || chosen >= static_cast<LRESULT>(versions.size())) return;
        doujin::http_settings::save_limits(versions[static_cast<std::size_t>(chosen)]);
        fill();
    }

    // The chosen limit for every selected site (Global clears it).
    void apply_site() {
        const auto chosen = SendDlgItemMessageW(window_, site_id, CB_GETCURSEL, 0, 0);
        if (chosen < 0 || chosen > static_cast<LRESULT>(versions.size())) return;
        const auto list = GetDlgItem(window_, list_id);
        for (int index = ListView_GetNextItem(list, -1, LVNI_SELECTED); index >= 0;
             index = ListView_GetNextItem(list, index, LVNI_SELECTED))
            if (index < static_cast<int>(rows_.size()))
                doujin::http3::registry().set_limit(rows_[static_cast<std::size_t>(index)].site,
                    chosen == 0 ? std::nullopt : std::optional(versions[static_cast<std::size_t>(chosen - 1)]));
        doujin::http_settings::save_limits(doujin::http3::registry().global());
        fill();
    }

    // The selected rows (or all) as tab-separated text.
    void copy() {
        const auto list = GetDlgItem(window_, list_id);
        const bool any = ListView_GetNextItem(list, -1, LVNI_SELECTED) >= 0;
        std::wstring text = L"Site\tLimit\tThis session\tEver\r\n";
        for (int index = 0; index < static_cast<int>(rows_.size()); ++index) {
            if (any && !(ListView_GetItemState(list, index, LVIS_SELECTED) & LVIS_SELECTED)) continue;
            for (int column = 0; column < 4; ++column) {
                wchar_t cell[256]{};
                ListView_GetItemText(list, index, column, cell, static_cast<int>(std::size(cell)));
                text += cell;
                text += column == 3 ? L"\r\n" : L"\t";
            }
        }
        if (!put_on_clipboard(window_, text)) return;
    }

    HWND window_ = nullptr;
    std::vector<doujin::http3::SiteRow> rows_;
    std::unique_ptr<fb2k::CCoreDarkModeHooks> hooks_;
    ui_config_manager::ptr ui_;
    COLORREF text_ = 0;
};
