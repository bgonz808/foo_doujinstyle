#include <foobar2000/SDK/foobar2000.h>
#include <foobar2000/SDK/coreDarkMode.h>
#include <foobar2000/SDK/message_loop.h>
#include <foobar2000/SDK/ole_interaction.h>
#include "cache_usage.hpp"
#include "menu_label.hpp"
#include "live_view.hpp"
#include "http_settings.hpp"
#include "thread_name.hpp"
#include "job_accounting.hpp"
#include "archive_playback_stats.hpp"
#include "prefs_layout.hpp"
#include "search_layout.hpp"
#include "start_timeline.hpp"
#include "cover_fit.hpp"
#include "stats_view.hpp"
#include "trace_time.hpp"
#include "user_paths.hpp"
#include "doujin_settings.hpp"
#include "descriptor.hpp"
#include "sha256.hpp"
#include "heal_settle.hpp"
#include "host_zlib.hpp"
#include "result_projection.hpp"
#include "facet_sort.hpp"
#include "host_trace_etw.hpp"
#include "live_provider_trace.hpp"

#include <commdlg.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <uxtheme.h>
#include <wincodec.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <stdexcept>
#include <string>
#include <condition_variable>
#include <deque>
#include <set>
#include <thread>
#include <vector>

void doujin_heal_track_metadata(const std::vector<std::string>& paths, abort_callback& abort);

namespace {
#include "native_worker_identity.inc"

namespace fs = std::filesystem;
constexpr int id_query = 101, id_pages = 102, id_cache = 103, id_output = 104;
constexpr int id_log = 105, id_refresh = 106, id_stop = 107, id_cache_browse = 108;
constexpr int id_results = 109, id_results_label = 110, id_back = 111, id_activity = 112;
constexpr int id_release = 113, id_list_view = 114, id_idle = 115;
constexpr int id_index = 116, id_index_contents = 117;
constexpr int id_idle_layers = 118, first_layer = 119;
constexpr int id_tracks_browse = 125, id_catalog_folder = 126, id_tracks_folder = 127, id_pref_status = 128;
constexpr int id_search_view = 129, id_art_view = 130, id_query_label = 131, id_pages_label = 132;
constexpr int id_coverage_label = 134;
constexpr int id_bangumi = 135;
constexpr int id_grid = 136, id_month = 137, id_all_time = 138, id_forward = 139;
constexpr int id_sort = 140, id_tag_filter = 141, id_format_filter = 142, id_ready_filter = 143;
constexpr int id_sort_label = 144, id_tag_clear = 145, id_format_clear = 146;
constexpr int id_pref_catalog_title = 147, id_pref_tracks_title = 148, id_pref_tracks_hint = 149;
constexpr int id_pref_order_title = 150, id_pref_order = 151;
constexpr int id_stats_title = 152, id_stats_summary = 153, id_stats_kind = 154, id_stats_host = 155;
constexpr int id_stats_storage = 156, id_stats_format = 157, id_stats_window = 158, id_stats_chart = 159;
constexpr int id_play_now = 160, id_add_playlist = 161;
constexpr int id_pref_http = 162;
constexpr std::array layer_labels{L"Browse pages", L"Release details", L"Download links",
                                  L"ZIP directories", L"Track metadata", L"Covers"};
// These indices are persisted as a bitmask. The worker deepens the catalog before browsing.
constexpr std::array idle_layer_display_order{1, 2, 3, 4, 5, 0};
constexpr UINT_PTR poll_timer = 1, tags_timer = 2, index_timer = 3, charts_timer = 4;
constexpr UINT charts_start_delay = 2000, charts_poll_delay = 300, charts_recheck_delay = 15 * 60 * 1000;
constexpr std::size_t history_limit = 12, recent_limit = 24;
enum class SearchSource { query, month, all_time };
constexpr int list_view = 1, album_art_view = 2;
constexpr LONG dialog_width = 456, dialog_height = 364;

cfg_string cache_path({0xf5b5cf42,0x3354,0x43cd,{0xad,0x67,0x2b,0x0e,0xb2,0x81,0x4a,0x3e}}, "");
cfg_string export_path({0xcc02d9cf,0x8b66,0x45e8,{0x9d,0x10,0x91,0xd1,0x2c,0x57,0x09,0xfa}}, "");
cfg_string recent_queries({0x816e36ba,0xba3f,0x441f,{0x83,0xa6,0x5b,0xe8,0xe7,0x42,0x48,0x08}}, "");
cfg_int result_view({0x8cf54cae,0x7cdd,0x45c8,{0x93,0xf2,0xa0,0x96,0x48,0x0e,0x1f,0xda}}, -1);
cfg_int list_zoom({0xd8bc53de,0xbddf,0x47ac,{0x91,0xca,0xe7,0x16,0x95,0x64,0xd3,0x11}}, 100);
cfg_int album_zoom({0x887dc7aa,0xd4a8,0x43f6,{0xac,0xf5,0x37,0xcd,0x1c,0x9d,0x3f,0xe4}}, 100);
cfg_bool join_bangumi({0xde80255e,0x87fd,0x4d27,{0xbd,0x74,0x58,0x40,0xef,0x96,0xc3,0x2d}}, false);
cfg_int idle_layers({0x43ff58b4,0x9620,0x4316,{0x91,0xa6,0x2a,0x39,0x97,0x0c,0xb5,0x3e}}, 1);

struct Handle {
    explicit Handle(HANDLE handle = nullptr) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE value = nullptr;
    ~Handle() { reset(); }
    void reset(HANDLE next = nullptr) {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = next;
    }
};

COLORREF mix(COLORREF base, COLORREF tint, unsigned percent) {
    const auto part = [percent](unsigned a, unsigned b) { return (a * (100 - percent) + b * percent + 50) / 100; };
    return RGB(part(GetRValue(base), GetRValue(tint)), part(GetGValue(base), GetGValue(tint)),
               part(GetBValue(base), GetBValue(tint)));
}

double luminance(COLORREF color) {
    const auto linear = [](BYTE channel) {
        const double value = channel / 255.0;
        return value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4);
    };
    return .2126 * linear(GetRValue(color)) + .7152 * linear(GetGValue(color)) + .0722 * linear(GetBValue(color));
}

COLORREF legible(COLORREF preferred, COLORREF background, COLORREF fallback) {
    const auto light = luminance(preferred), dark = luminance(background);
    const auto ratio = (std::max(light, dark) + .05) / (std::min(light, dark) + .05);
    return ratio >= 4.5 ? preferred : fallback;
}

struct ReleaseRow {
    std::wstring id, title, artist, format, tags, date;
    std::wstring rank;
    std::vector<std::wstring> tracks{};
    std::shared_ptr<std::remove_pointer_t<HBITMAP>> cover{};
    // Scaled once to the row; redone on zoom or a new cover.
    mutable std::shared_ptr<std::remove_pointer_t<HBITMAP>> list_cover{};
    mutable LONG list_cover_size = 0;
    int tile_image = I_IMAGENONE;  // the album art view's image slot
    std::shared_ptr<std::remove_pointer_t<HBITMAP>> tile_cover{};
    int tile_cover_size = 0;
    int cover_rank = 0;  // 3 the release page's cover, 2 the site's thumbnail, 1 the archive's, 0 none
    std::vector<std::wstring> tag_values{};
    bool changed = true;
};
struct SearchLocation {
    SearchSource source = SearchSource::query;
    std::wstring query;
    LRESULT pages = 0;
    fs::path track_folder;
    bool operator==(const SearchLocation&) const = default;
};

struct ResultPosition {
    std::vector<std::wstring> selected;
    std::wstring focused, top;
};

struct SearchVisit {
    SearchLocation location;
    std::vector<ReleaseRow> rows;
    std::wstring log;
    doujin::ResultFilter filter;
    ResultPosition position;
};

std::wstring trim(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return {};
    return std::wstring(text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1));
}

int compare_text(std::wstring_view left, std::wstring_view right) {
    if (left.empty() || right.empty()) return left.empty() ? -!right.empty() : 1;
    const int order = CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                            static_cast<int>(right.size()), TRUE);
    return order ? order - CSTR_EQUAL : left.compare(right);
}

bool same_text(std::wstring_view left, std::wstring_view right) {
    return compare_text(left, right) == 0;
}

bool matches_prefix(std::wstring_view value, std::wstring_view prefix) {
    return value.size() >= prefix.size() && same_text(value.substr(0, prefix.size()), prefix);
}


enum Anchors { fixed = 0, right = 1, bottom = 2, grow_width = 4, grow_height = 8 };

struct PlacedControl {
    HWND window;
    int id;
    RECT units;
    unsigned anchors;
};

std::wstring wide(std::string_view text) {
    if (text.empty()) return {};
    int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string utf8(std::wstring_view text) {
    if (text.empty()) return {};
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring quote_command_arg(std::wstring_view argument) {
    std::wstring result(1, L'"');
    std::size_t slashes = 0;
    for (wchar_t c : argument) {
        if (c == L'\\') { ++slashes; continue; }
        result.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        result += c;
    }
    result.append(2 * slashes, L'\\');
    return result + L'"';
}

std::wstring text_of(HWND dialog, int id) {
    HWND control = GetDlgItem(dialog, id);
    const int size = GetWindowTextLengthW(control);
    std::wstring out(size + 1, L'\0');
    out.resize(GetWindowTextW(control, out.data(), size + 1));
    return out;
}

fs::path profile_folder() {
    return fs::path(wide(filesystem::g_get_native_path(core_api::get_profile_path()).c_str()));
}

fs::path profile_directory() { return profile_folder() / L"DoujinStyle"; }

fs::path default_output() {
    PWSTR music = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &music))) {
        fs::path folder(music);
        CoTaskMemFree(music);
        return folder / L"DoujinStyle";
    }
    return profile_directory() / L"Tracks";
}

fs::path default_catalog() { return profile_directory() / L"doujin.sqlite"; }

fs::path downloads_folder() {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Downloads, KF_FLAG_CREATE, nullptr, &value)))
        throw std::runtime_error("Could not find the Windows Downloads folder.");
    const auto path = fs::path(value);
    CoTaskMemFree(value);
    return path;
}

// The base foobar2000's relative paths resolve against.
pfc::string8 profile_base() {
    pfc::string8 base = core_api::get_profile_path();
    base << "\\DoujinStyle.cfg";
    return base;
}

// Empty is the default; a relative path lies under the profile folder.
fs::path configured_path(cfg_string& setting, fs::path (*default_path)()) {
    const auto value = setting.get();
    if (value.is_empty()) return default_path();
    fs::path stored(wide(value.c_str()));
    if (stored.is_absolute()) return stored;
    try {
        pfc::string8 parsed;
        if (filesystem::g_relative_path_parse(value.c_str(), profile_base().c_str(), parsed)) {
            const fs::path native(wide(filesystem::g_get_native_path(parsed.c_str()).c_str()));
            if (native.is_absolute()) return native;
        }
    } catch (...) {
    }
    return profile_folder() / stored;
}

// Relative only when the path never climbs out of the profile folder.
std::string setting_for(const fs::path& location, const fs::path& default_location) {
    if (doujin::paths::stored(location.wstring(), default_location.wstring()).empty()) return {};
    try {
        pfc::string8 canonical, relative;
        filesystem::g_get_canonical_path(utf8(location.wstring()).c_str(), canonical);
        if (filesystem::g_relative_path_create(canonical.c_str(), profile_base().c_str(), relative) &&
            !relative.is_empty()) {
            const std::string text = relative.c_str();
            if (!fs::path(wide(text)).is_absolute() && text.find("://") == std::string::npos &&
                !text.starts_with(".."))
                return text;
        }
    } catch (...) {
    }
    return utf8(location.wstring());
}

// The environment variable `name`, when set (for typed %VARS%).
std::optional<std::wstring> environment(std::wstring_view name) {
    const std::wstring key(name);
    const auto size = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
    if (!size) return std::nullopt;
    std::wstring value(size, L'\0');
    value.resize(GetEnvironmentVariableW(key.c_str(), value.data(), size));
    if (value.empty()) return std::nullopt;
    return value;
}

std::wstring shown_path(const fs::path& location) {
    std::vector<doujin::paths::Known> known;
    for (const auto* name : {L"USERPROFILE", L"APPDATA", L"LOCALAPPDATA"})
        if (auto folder = environment(name)) known.push_back({name, std::move(*folder)});
    return doujin::paths::shorthand(location.wstring(), known);
}

fs::path typed_path(const std::wstring& text) { return fs::path(doujin::paths::expand(text, environment)); }

struct alignas(DWORD) DialogTemplate {
    DLGTEMPLATE dialog;
    WORD menu = 0, window_class = 0, title = 0, point_size = 9;
    wchar_t face[9] = L"Segoe UI";
};

// List boxes animate each wheel step on the owning (main) thread; jump straight to the new top instead.
LRESULT CALLBACK steady_wheel(HWND list, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) noexcept {
    static constexpr wchar_t remainder_name[] = L"DoujinStyleWheel";
    if (msg == WM_MOUSEWHEEL && !(GET_KEYSTATE_WPARAM(wp) & (MK_CONTROL | MK_SHIFT))) {
        const auto delta = static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(list, remainder_name))) +
                           GET_WHEEL_DELTA_WPARAM(wp);
        const int steps = delta / WHEEL_DELTA;
        SetPropW(list, remainder_name, reinterpret_cast<HANDLE>(static_cast<INT_PTR>(delta % WHEEL_DELTA)));
        if (!steps) return 0;
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        const auto item = static_cast<int>(SendMessageW(list, LB_GETITEMHEIGHT, 0, 0));
        RECT client{};
        GetClientRect(list, &client);
        const int page = item > 0 ? std::max(1, static_cast<int>(client.bottom / item)) : 1;
        const int per_step = lines == WHEEL_PAGESCROLL ? page : static_cast<int>(lines);
        const auto count = static_cast<int>(SendMessageW(list, LB_GETCOUNT, 0, 0));
        const auto top = static_cast<int>(SendMessageW(list, LB_GETTOPINDEX, 0, 0));
        const auto next = std::clamp(top - steps * per_step, 0, std::max(0, count - page));
        if (next != top) {
            SendMessageW(list, WM_SETREDRAW, FALSE, 0);
            SendMessageW(list, LB_SETTOPINDEX, static_cast<WPARAM>(next), 0);
            SendMessageW(list, WM_SETREDRAW, TRUE, 0);
            RedrawWindow(list, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
        }
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        RemovePropW(list, remainder_name);
        RemoveWindowSubclass(list, steady_wheel, id);
    }
    return DefSubclassProc(list, msg, wp, lp);
}

HWND make_control(HWND window, const wchar_t* klass, const wchar_t* value, DWORD style, int id,
                  RECT bounds, DWORD ex = 0) {
    MapDialogRect(window, &bounds);
    HWND item = CreateWindowExW(ex, klass, value, WS_CHILD | WS_VISIBLE | style,
                                bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
                                window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                core_api::get_my_instance(), nullptr);
    if (!item) throw std::runtime_error("Could not create a DoujinStyle control.");
    constexpr UINT_PTR wheel_subclass = 0x5745;
    if (_wcsicmp(klass, L"LISTBOX") == 0) {
        SetWindowSubclass(item, steady_wheel, wheel_subclass, 0);
    } else if (_wcsicmp(klass, L"COMBOBOX") == 0) {
        COMBOBOXINFO info{};
        info.cbSize = sizeof info;
        if (GetComboBoxInfo(item, &info) && info.hwndList) SetWindowSubclass(info.hwndList, steady_wheel, wheel_subclass, 0);
    }
    return item;
}

// The Catalog Number source order is stored by its Advanced entry; the page edits that entry.
advconfig_entry_string::ptr catalog_order_entry() {
    advconfig_entry_string::ptr entry;
    advconfig_entry::g_find_t(entry, catalog_priority_guid);
    return entry;
}

std::wstring catalog_order_text() {
    pfc::string8 value;
    if (const auto entry = catalog_order_entry(); entry.is_valid()) entry->get_state(value);
    else value = catalog_priority_default;
    return wide(value.c_str());
}

void open_index_status(HWND owner);
void configure_catalog_queue();

// foobar2000's colours for our windows, as every DoujinStyle window uses them: the host's own
// colours (system colours in high contrast) and a field surface a step off the canvas.
struct HostColors {
    bool high_contrast = false, dark = false;
    COLORREF canvas = 0, text = 0, selection = 0, surface = 0;
};

HostColors host_colors(const ui_config_manager::ptr& ui) {
    HostColors colors;
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof contrast;
    colors.high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON);
    colors.dark = !colors.high_contrast && ui && ui->is_dark_mode();
    const auto from_host = [&](const GUID& id, COLORREF fallback) -> COLORREF {
        t_ui_color result;
        return !colors.high_contrast && ui && ui->query_color(id, result) ? result : fallback;
    };
    colors.canvas = from_host(ui_color_background, colors.dark ? RGB(31, 31, 31) : GetSysColor(COLOR_WINDOW));
    colors.text = from_host(ui_color_text, colors.dark ? RGB(235, 235, 235) : GetSysColor(COLOR_WINDOWTEXT));
    colors.selection = from_host(ui_color_selection, GetSysColor(COLOR_HIGHLIGHT));
    colors.surface = colors.high_contrast ? colors.canvas : mix(colors.canvas, colors.text, colors.dark ? 7 : 3);
    return colors;
}

using Bitmap = std::shared_ptr<std::remove_pointer_t<HBITMAP>>;

// A picture file scaled to size x size, 32-bit BGRA (WIC; `wic` is created on first use).
// Kept in shape and centred on `background`; Fant where high-quality cubic is unavailable.
Bitmap decode_image(pfc::com_ptr_t<IWICImagingFactory>& wic, const fs::path& path, UINT size,
                    COLORREF background = RGB(0, 0, 0)) {
    if (!wic.is_valid() && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                    __uuidof(IWICImagingFactory), wic.receive_void_ptr())))
        return {};
    pfc::com_ptr_t<IWICBitmapDecoder> decoder;
    pfc::com_ptr_t<IWICBitmapFrameDecode> frame;
    pfc::com_ptr_t<IWICBitmapScaler> scaler;
    pfc::com_ptr_t<IWICFormatConverter> pixels;
    UINT width = 0, height = 0;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                              decoder.receive_ptr())) ||
        FAILED(decoder->GetFrame(0, frame.receive_ptr())) || FAILED(frame->GetSize(&width, &height)) ||
        !doujin::cover_fit::acceptable(width, height))
        return {};
    const auto place = doujin::cover_fit::fit(width, height, static_cast<int>(size));
    if (!place.width || !place.height) return {};
    const auto w = static_cast<UINT>(place.width), h = static_cast<UINT>(place.height);
    if (FAILED(wic->CreateBitmapScaler(scaler.receive_ptr())) ||
        (FAILED(scaler->Initialize(frame.get_ptr(), w, h, WICBitmapInterpolationModeHighQualityCubic)) &&
         FAILED(scaler->Initialize(frame.get_ptr(), w, h, WICBitmapInterpolationModeFant))) ||
        FAILED(wic->CreateFormatConverter(pixels.receive_ptr())) ||
        FAILED(pixels->Initialize(scaler.get_ptr(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                  nullptr, 0, WICBitmapPaletteTypeCustom)))
        return {};
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = size;  // NOLINT(bugprone-narrowing-conversions): icon-sized
    info.bmiHeader.biHeight = -static_cast<LONG>(size);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* data = nullptr;
    auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (!bitmap) return {};
    std::shared_ptr<std::remove_pointer_t<HBITMAP>> image(bitmap, [](HBITMAP value) { DeleteObject(value); });
    // The margins (non-square covers) in the background colour, opaque; then the cover at its place.
    auto* square = static_cast<std::uint32_t*>(data);
    const std::uint32_t fill = 0xff000000u | (static_cast<std::uint32_t>(GetRValue(background)) << 16) |
                               (static_cast<std::uint32_t>(GetGValue(background)) << 8) | GetBValue(background);
    std::fill(square, square + static_cast<std::size_t>(size) * size, fill);
    auto* at = static_cast<BYTE*>(data) + (static_cast<std::size_t>(place.y) * size + place.x) * 4;
    const auto stride = size * 4;
    if (FAILED(pixels->CopyPixels(nullptr, stride, stride * (h - 1) + w * 4, at))) return {};
    return image;
}

// The DoujinStyle site icon (the cached favicon) for our windows' title bars: made once the favicon
// is on disk, then kept for the session.
HICON site_icon() {
    static HICON icon = nullptr;
    if (icon) return icon;
    pfc::com_ptr_t<IWICImagingFactory> wic;
    const auto size = static_cast<UINT>(std::max(16, GetSystemMetrics(SM_CXSMICON)));
    const auto bitmap = decode_image(wic, profile_directory() / L"Artwork" / L"site-icon.img", size);
    if (!bitmap) return nullptr;
    const auto stride = ((size + 15) / 16) * 2;
    std::vector<unsigned char> mask_bits(stride * size, 0);  // NOLINT(bugprone-implicit-widening-of-multiplication-result): icon-sized
    const auto mask = CreateBitmap(static_cast<int>(size), static_cast<int>(size), 1, 1, mask_bits.data());
    if (!mask) return nullptr;
    ICONINFO info{TRUE, 0, 0, mask, bitmap.get()};
    icon = CreateIconIndirect(&info);
    DeleteObject(mask);
    return icon;
}

// The site icon beside our menu entries. foobar2000 opens menus without owner notifications, so a hook on its UI
// thread sets the icon on our items as each menu window measures itself, before it shows.
HBITMAP menu_icon() {
    static Bitmap bitmap;
    if (bitmap) return bitmap.get();
    pfc::com_ptr_t<IWICImagingFactory> wic;
    const auto size = static_cast<UINT>(std::max(16, GetSystemMetrics(SM_CXSMICON)));
    auto decoded = decode_image(wic, profile_directory() / L"Artwork" / L"site-icon.img", size);
    DIBSECTION section{};
    if (!decoded || GetObjectW(decoded.get(), sizeof section, &section) != sizeof section || !section.dsBm.bmBits)
        return nullptr;
    auto* pixel = static_cast<std::uint8_t*>(section.dsBm.bmBits);
    for (UINT at = 0; at < size * size; ++at, pixel += 4) {  // menus draw premultiplied alpha
        const unsigned alpha = pixel[3];
        for (int channel = 0; channel < 3; ++channel)
            pixel[channel] = static_cast<std::uint8_t>(pixel[channel] * alpha / 255);
    }
    bitmap = std::move(decoded);
    return bitmap.get();
}

std::string menu_text(HMENU menu, int index) {
    wchar_t label[64]{};
    MENUITEMINFOW item{};
    item.cbSize = sizeof item;
    item.fMask = MIIM_STRING;
    item.dwTypeData = label;
    item.cch = static_cast<UINT>(std::size(label));
    if (!GetMenuItemInfoW(menu, static_cast<UINT>(index), TRUE, &item)) return {};
    return pfc::stringcvt::string_utf8_from_wide(label).get_ptr();
}

void mark_our_entries(HMENU menu) {
    const int count = GetMenuItemCount(menu);
    for (int index = 0; index < count; ++index) {
        MENUITEMINFOW item{};
        item.cbSize = sizeof item;
        item.fMask = MIIM_SUBMENU | MIIM_BITMAP;
        if (!GetMenuItemInfoW(menu, static_cast<UINT>(index), TRUE, &item) || item.hbmpItem) continue;
        const auto text = menu_text(menu, index);
        bool ours = false;
        if (!item.hSubMenu) {
            ours = doujin::menu_label::our_command(text);
        } else if (doujin::menu_label::shown(text) == doujin::menu_label::submenu) {
            std::vector<std::string> children;
            const int inside = GetMenuItemCount(item.hSubMenu);
            children.reserve(static_cast<std::size_t>(std::max(inside, 0)));
            for (int child = 0; child < inside; ++child) children.push_back(menu_text(item.hSubMenu, child));
            ours = doujin::menu_label::our_submenu(text, children);
        }
        if (!ours) continue;
        const auto bitmap = menu_icon();
        if (!bitmap) return;
        MENUITEMINFOW icon{};
        icon.cbSize = sizeof icon;
        icon.fMask = MIIM_BITMAP;
        icon.hbmpItem = bitmap;
        SetMenuItemInfoW(menu, static_cast<UINT>(index), TRUE, &icon);
    }
}

LRESULT CALLBACK menu_icon_hook(int code, WPARAM wp, LPARAM lp) {
    constexpr UINT size_window = 0x01E2;  // MN_SIZEWINDOW (undocumented): a menu window measuring itself
    if (const auto* sent = reinterpret_cast<const CWPSTRUCT*>(lp); code == HC_ACTION && sent->message == size_window) {
        try {
            wchar_t name[8]{};
            if (GetClassNameW(sent->hwnd, name, static_cast<int>(std::size(name))) && std::wstring_view(name) == L"#32768")
                mark_our_entries(reinterpret_cast<HMENU>(SendMessageW(sent->hwnd, MN_GETHMENU, 0, 0)));
        } catch (...) {
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

class MenuIcons : public initquit {
    void on_init() override {
        const doujin::StartupWork counted;
        hook_ = SetWindowsHookExW(WH_CALLWNDPROC, menu_icon_hook, core_api::get_my_instance(), GetCurrentThreadId());
    }
    void on_quit() override {
        if (hook_) UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    HHOOK hook_ = nullptr;
};
initquit_factory_t<MenuIcons> menu_icons;

// Puts text on the clipboard; false when the clipboard could not be opened.
bool put_on_clipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();
    const auto bytes = (text.size() + 1) * sizeof(wchar_t);
    if (const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (auto* target = static_cast<wchar_t*>(GlobalLock(memory))) {
            std::copy(text.c_str(), text.c_str() + text.size() + 1, target);
            GlobalUnlock(memory);
            if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
        } else {
            GlobalFree(memory);
        }
    }
    CloseClipboard();
    return true;
}

#include "search__starts_popup.hpp"

#include "search__http_versions_window.hpp"

#include "search__stats_chart.hpp"

#include "search__storage_preferences.hpp"

class DoujinPreferences : public preferences_page_v3 {
    const char* get_name() override { return "DoujinStyle"; }
    GUID get_guid() override {
        return {0xc21a29bd, 0x7937, 0x4134, {0x9d,0xcc,0xb5,0x1f,0x79,0x62,0x14,0xa2}};
    }
    GUID get_parent_guid() override { return guid_tools; }
    preferences_page_instance::ptr instantiate(HWND parent, preferences_page_callback::ptr callback) override {
        auto page = fb2k::service_new<StoragePreferences>(std::move(callback));
        page->open(parent);
        return page;
    }
};

preferences_page_factory_t<DoujinPreferences> doujin_preferences;

// The catalog worker ships beside this DLL (#179).
fs::path catalog_worker(const fs::path& profile) {
    fs::create_directories(profile);
    std::vector<wchar_t> module(32768);
    const auto length = GetModuleFileNameW(core_api::get_my_instance(), module.data(), static_cast<DWORD>(module.size()));
    if (!length || length >= module.size()) throw std::runtime_error("Could not find DoujinStyle's folder.");
    return fs::path(std::wstring(module.data(), length)).parent_path() / L"foo_doujinstyle_worker.exe";
}

// Opens the worker so it cannot be written or deleted until the handle closes, and checks its size and SHA-256
// against the ones this build carries.
void verify_worker(const fs::path& worker, Handle& held) {
    held.reset(CreateFileW(worker.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr));
    if (held.value == INVALID_HANDLE_VALUE)
        throw std::runtime_error("The catalog worker is missing beside DoujinStyle. Reinstall the component.");
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(held.value, &size) || static_cast<unsigned long long>(size.QuadPart) != native_worker_size)
        throw std::runtime_error("The catalog worker beside DoujinStyle is not this version's. Reinstall the component.");
    std::string bytes(static_cast<std::size_t>(native_worker_size), '\0');
    for (std::size_t done = 0; done < bytes.size();) {
        DWORD got = 0;
        const auto wanted = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1u << 20));
        if (!ReadFile(held.value, bytes.data() + done, wanted, &got, nullptr) || !got)
            throw std::runtime_error("Could not read the catalog worker beside DoujinStyle.");
        done += got;
    }
    const auto expected = doujin::encode_hex(std::string_view(reinterpret_cast<const char*>(native_worker_sha256),
                                                              sizeof native_worker_sha256));
    if (doujin::sha256_key(bytes) != expected)
        throw std::runtime_error("The catalog worker beside DoujinStyle is not this version's. Reinstall the component.");
}

void launch_process(const fs::path& launcher, const fs::path& profile, std::wstring command,
                    Handle& job, Handle& running, Handle& reader, bool background) {
    Handle held;  // the worker, unchangeable until it has started
    verify_worker(launcher, held);
    SECURITY_ATTRIBUTES inheritance{sizeof inheritance, nullptr, TRUE};
    Handle write, input;
    if (!CreatePipe(&reader.value, &write.value, &inheritance, 0) ||
        !SetHandleInformation(reader.value, HANDLE_FLAG_INHERIT, 0))
        throw std::runtime_error("Could not open the search output pipe.");
    input.reset(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            &inheritance, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (input.value == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Could not open the search worker's standard input.");
    job.reset(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        throw std::runtime_error("Could not set up search cancellation.");

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (!size) throw std::runtime_error("Could not set up the search worker handles.");
    std::vector<unsigned char> attributes(size);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size))
        throw std::runtime_error("Could not set up the search worker handles.");
    HANDLE inherited[]{write.value, input.value};
    const bool ready = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        inherited, sizeof inherited, nullptr, nullptr);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.value;
    startup.StartupInfo.hStdOutput = startup.StartupInfo.hStdError = write.value;
    PROCESS_INFORMATION process{};
    const DWORD creation = CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT |
        (background ? BELOW_NORMAL_PRIORITY_CLASS : 0);
    const bool started = ready && CreateProcessW(launcher.c_str(), command.data(), nullptr, nullptr, TRUE,
        creation, nullptr, profile.c_str(),
        &startup.StartupInfo, &process);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!started) throw std::runtime_error("Could not launch the DoujinStyle search worker.");
    Handle thread{process.hThread};
    running.reset(process.hProcess);
    if (!AssignProcessToJobObject(job.value, running.value)) {
        TerminateProcess(running.value, 1);
        throw std::runtime_error("Could not attach search cancellation to the worker.");
    }
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1))
        throw std::runtime_error("Could not start the DoujinStyle search worker.");
}

// Attribution step 1: this plugin's worker tree totals, read before the job (and with it the
// KILL_ON_JOB_CLOSE tree) is released. Best effort; never throws.
void report_job(const Handle& job, std::string_view role) noexcept {
    try {
        if (!job.value) return;
        JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION usage{};
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        if (!QueryInformationJobObject(job.value, JobObjectBasicAndIoAccountingInformation, &usage, sizeof usage, nullptr) ||
            !QueryInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits, nullptr))
            return;
        doujin::job_accounting::Counters counters;
        counters.user_100ns = static_cast<std::uint64_t>(usage.BasicInfo.TotalUserTime.QuadPart);
        counters.kernel_100ns = static_cast<std::uint64_t>(usage.BasicInfo.TotalKernelTime.QuadPart);
        counters.page_faults = usage.BasicInfo.TotalPageFaultCount;
        counters.processes = usage.BasicInfo.TotalProcesses;
        counters.peak_process_bytes = limits.PeakProcessMemoryUsed;
        counters.read_bytes = usage.IoInfo.ReadTransferCount;
        counters.read_ops = usage.IoInfo.ReadOperationCount;
        counters.write_bytes = usage.IoInfo.WriteTransferCount;
        counters.write_ops = usage.IoInfo.WriteOperationCount;
        console::print(doujin::job_accounting::summary(role, counters).c_str());
    } catch (...) {
    }
}

void launch_child(const fs::path& cache, const std::wstring& arguments, Handle& job, Handle& running,
                  Handle& reader, fs::path& worker, bool background = false) {
    // Only the default location is created on first use.
    std::error_code missing;
    if (!doujin::paths::same_path(cache.wstring(), default_catalog().wstring()) && !fs::exists(cache, missing))
        throw std::runtime_error(utf8(L"The catalog at " + shown_path(cache) +
                                      L" is missing. Choose it again in Preferences \x2192 Tools \x2192 DoujinStyle, "
                                      L"or use Reset page there for the default location."));
    // The entire idle job is a native executable, not a Python entrypoint.
    const bool native_idle = arguments.starts_with(L" --idle-backfill ");
    // Foreground callers construct these fixed prefixes; user-controlled paths
    // and queries must not select an execution mode by substring matching.
    const bool native_foreground = arguments.starts_with(L" --output ") ||
        arguments.starts_with(L" --prefetch-charts ");
    const bool native_archive = arguments.starts_with(L" --download-archive ") ||
        arguments.starts_with(L" --repair-release ");
    const bool native = native_idle || native_foreground || native_archive;
    if (!native) throw std::runtime_error("Unsupported catalog job");
    const auto profile = profile_directory();
    const auto writing = std::chrono::steady_clock::now();
    worker = catalog_worker(profile);
    const auto written = std::chrono::steady_clock::now();
    auto command = native_idle
        ? quote_command_arg(worker.wstring()) + L" --idle-backfill --cache " +
          quote_command_arg(cache.wstring()) + arguments.substr(std::wstring_view(L" --idle-backfill").size())
        : native_foreground
        ? quote_command_arg(worker.wstring()) + L" --foreground-search --cache " +
          quote_command_arg(cache.wstring()) + arguments
        : quote_command_arg(worker.wstring()) + L" --explicit-archive --cache " +
          quote_command_arg(cache.wstring()) + arguments;
    if (const auto zlib = doujin::foobar_zlib_path(); !zlib.empty())
        command += L" --host-zlib " + quote_command_arg(zlib.wstring());
    launch_process(worker, profile, std::move(command), job, running, reader, background);
    // What starting the worker costs the thread that asked (owner 2026-12-07): the first time a session, and any
    // slow time (an antivirus scan of the new executable is part of the start).
    static std::atomic<bool> told{false};
    const auto started = std::chrono::steady_clock::now();
    if (!told.exchange(true) || started - writing >= std::chrono::milliseconds(100)) {
        const auto seconds = [](std::chrono::steady_clock::duration span) {
            return doujin::trace_duration(std::chrono::duration<double>(span).count());
        };
        console::print(("DoujinStyle: catalog worker written in " + seconds(written - writing) + ", started in " +
                        seconds(started - written) + (core_api::is_main_thread() ? " (main thread)" : ""))
                           .c_str());
    }
}

std::string read_child_output(HANDLE pipe) {
    std::string output;
    std::array<char, 8192> buffer{};
    DWORD available = 0, read = 0;
    while (PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) && available &&
           ReadFile(pipe, buffer.data(), static_cast<DWORD>(std::min<std::size_t>(available, buffer.size())), &read, nullptr) && read)
        output.append(buffer.data(), read);
    return output;
}

// The component's catalog reads (Index status report, tag suggestions) run in the worker, which
// carries SQLite; the component only reads the printed lines. Nullopt on any failure or stop.
std::optional<std::vector<std::string>> worker_catalog_read(const fs::path& cache, std::wstring_view mode,
                                                            const std::stop_token& stop) {
    const auto profile = profile_directory();
    const auto worker = catalog_worker(profile);
    Handle job, running, reader;
    std::optional<std::vector<std::string>> result;
    try {
        launch_process(worker, profile, quote_command_arg(worker.wstring()) + L" " + std::wstring(mode) +
                       L" --cache " + quote_command_arg(cache.wstring()), job, running, reader, true);
        std::string output;
        while (!stop.stop_requested()) {
            output += read_child_output(reader.value);
            if (WaitForSingleObject(running.value, 25) != WAIT_OBJECT_0) continue;
            output += read_child_output(reader.value);
            DWORD code = 1;
            if (GetExitCodeProcess(running.value, &code) && code == 0) {
                std::vector<std::string> lines;
                std::string_view rest(output);
                while (!rest.empty()) {
                    const auto end = rest.find('\n');
                    auto line = rest.substr(0, end);
                    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                    lines.emplace_back(line);
                    if (end == rest.npos) break;
                    rest.remove_prefix(end + 1);
                }
                result = std::move(lines);
            }
            break;
        }
    } catch (const std::exception&) {
    }
    job.reset();  // closing the job ends the worker if it is still running
    if (running.value) WaitForSingleObject(running.value, 100);
    running.reset();
    reader.reset();
    return result;
}

#include "search__catalog_lookup_queue.hpp"

// Playback heals the reference library (owner direction 2026-12-04). When a disc image's saved
// seek map has points the catalog may not, the worker records them in the catalog and republishes
// that release (each CUE track then carries its own bitrate), and the references that changed are
// reloaded. Requests settle per image (one worker run per disc, not per learned point); one run at
// a time; a map is not sent again this session while its point count is what was last healed.
struct SeekHeal {
    std::string release;
    fs::path map;
    std::string url, member;
    std::uint32_t crc = 0;
    std::uint64_t size = 0;
    std::size_t points = 0;
};

#include "search__seek_heal_queue.hpp"

#include "search__release_heal_queue.hpp"

class CatalogPlaylistObserver : public playlist_callback_impl_base {
public:
    CatalogPlaylistObserver() : playlist_callback_impl_base(flag_on_items_added | flag_on_items_replaced) {}
    void on_items_added(t_size, t_size, metadb_handle_list_cref data, const bit_array&) override {
        try { for (const auto& track : data) CatalogLookupQueue::get().signal_track(track); } catch (...) {}
    }
    void on_items_replaced(t_size, const bit_array&, const pfc::list_base_const_t<t_on_items_replaced_entry>& data) override {
        try { for (const auto& item : data) CatalogLookupQueue::get().signal_track(item.m_new); } catch (...) {}
    }
};

void configure_catalog_queue() { CatalogLookupQueue::get().configure(); }

// Covers are decoded off the window's thread.
constexpr UINT cover_ready_message = WM_APP + 0x31;

#include "search__cover_decoder.hpp"

class SearchDialog : private ui_config_callback, private message_filter,
                     public std::enable_shared_from_this<SearchDialog> {
public:
    static INT_PTR CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) noexcept {
        auto* self = reinterpret_cast<SearchDialog*>(GetWindowLongPtrW(window, DWLP_USER));
        if (message == WM_INITDIALOG) {
            self = reinterpret_cast<SearchDialog*>(lp);
            SetWindowLongPtrW(window, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
            self->window_ = window;
        }
        if (!self) return FALSE;
        const auto keep_alive = self->weak_from_this().lock();
        if (!keep_alive) return FALSE;
        try { return self->message(message, wp, lp); }
        catch (const std::exception& e) { self->report_error(e.what()); }
        catch (...) { self->report_error("Could not start or read the DoujinStyle search."); }
        return TRUE;
    }

    void open(HWND owner = nullptr) {
        if (window_) {
            SetForegroundWindow(window_);
            return;
        }
        const DialogTemplate spec{{WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | DS_CENTER | DS_SETFONT,
                                   0, 0, 0, 0, dialog_width, dialog_height}};
        if (!CreateDialogIndirectParamW(core_api::get_my_instance(), &spec.dialog,
                                        owner ? owner : core_api::get_main_window(),
                                        dispatch, reinterpret_cast<LPARAM>(this)) || !window_)
            throw std::runtime_error("Could not open the DoujinStyle search dialog.");
        message_loop::get()->add_message_filter(this);
        filter_registered_ = true;
        ShowWindow(window_, SW_SHOWNORMAL);
        SetFocus(GetDlgItem(window_, id_query));
    }

    void open_status(HWND owner) {
        open(owner);
        if (!index_visible_) select_index();
        else refresh_index();
    }

    bool is_open() const { return window_ != nullptr; }
    void close() { if (window_) DestroyWindow(window_); }

    ~SearchDialog() {
        covers_.stop();
        if (theme_registered_) ui_config_->remove_callback(this);
        clear_worker();
        clear_charts_worker();
        clear_tags_worker();
        clear_index_worker();
        if (background_) DeleteObject(background_);
        if (surface_) DeleteObject(surface_);
        if (accent_brush_) DeleteObject(accent_brush_);
        if (bold_font_) DeleteObject(bold_font_);
        if (tiles_) ImageList_Destroy(tiles_);
    }

private:
    void control(const wchar_t* klass, const wchar_t* value, DWORD style, int id,
                 LONG x, LONG y, LONG width, LONG height, DWORD ex = 0, unsigned anchors = fixed) {
        const RECT units{x, y, x + width, y + height};
        HWND item = make_control(window_, klass, value, style, id, units, ex);
        controls_.push_back({item, id, units, anchors});
    }

    void init() {
        SetWindowTextW(window_, L"Search DoujinStyle");

        control(L"BUTTON", L"&Back", WS_TABSTOP, id_back, 12, 9, 39, 14);
        control(L"BUTTON", L"&Forward", WS_TABSTOP, id_forward, 55, 9, 47, 14);
        constexpr DWORD tab = WS_TABSTOP | BS_PUSHLIKE | BS_CHECKBOX;
        control(L"BUTTON", L"&Search", tab, id_search_view, 113, 9, 47, 14);
        control(L"BUTTON", L"This &Month", tab, id_month, 164, 9, 61, 14);
        control(L"BUTTON", L"All &Time", tab, id_all_time, 229, 9, 51, 14);
        control(L"BUTTON", L"&Index status", tab, id_index, 284, 9, 65, 14);
        control(L"BUTTON", L"Run idle &backfill", WS_TABSTOP, id_idle, 366, 35, 78, 14, 0, right);
        view_ = result_view.get() == album_art_view ? album_art_view : list_view;
        control(L"STATIC", L"&Query", 0, id_query_label, 12, 37, 34, 12);
        control(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWN | CBS_AUTOHSCROLL | CBS_HASSTRINGS,
                id_query, 49, 33, 203, 137, 0, grow_width);
        SendDlgItemMessageW(window_, id_query, CB_LIMITTEXT, 512, 0);
        COMBOBOXINFO query_info{};
        query_info.cbSize = sizeof query_info;
        if (GetComboBoxInfo(GetDlgItem(window_, id_query), &query_info)) query_edit_ = query_info.hwndItem;
        SendMessageW(query_edit_, EM_SETCUEBANNER, FALSE,
                     reinterpret_cast<LPARAM>(L"Artist, title, or tag: name"));
        load_recent();
        fill_suggestions();
        control(L"STATIC", L"Result &pages", 0, id_pages_label, 260, 37, 58, 12, 0, right);
        control(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, id_pages, 320, 32, 63, 66, 0, right);
        for (auto* option : {L"All", L"1 · 20 max", L"5 · 100 max", L"20 · 400 max"}) {
            SendDlgItemMessageW(window_, id_pages, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option));
        }
        SendDlgItemMessageW(window_, id_pages, CB_SETCURSEL, 0, 0);
        control(L"BUTTON", L"&Go", WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK, 394, 34, 50, 14, 0, right);
        control(L"STATIC", L"S&ort", 0, id_sort_label, 12, 54, 22, 11);
        constexpr DWORD filter_style = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST;
        control(L"COMBOBOX", L"", filter_style, id_sort, 37, 51, 77, 105);
        for (auto* label : {L"Site order", L"Title A–Z", L"Artist A–Z", L"Newest", L"Oldest", L"Ready first"})
            SendDlgItemMessageW(window_, id_sort, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendDlgItemMessageW(window_, id_sort, CB_SETCURSEL, 0, 0);
        // Keep a dedicated, keyboard-accessible clear button beside each
        // combo rather than a mouse-only custom drawing over the drop arrow.
        control(L"COMBOBOX", L"", filter_style, id_tag_filter, 119, 51, 78, 135);
        control(L"BUTTON", L"×", WS_TABSTOP | BS_PUSHBUTTON, id_tag_clear, 199, 51, 13, 14);
        control(L"COMBOBOX", L"", filter_style, id_format_filter, 218, 51, 55, 110);
        control(L"BUTTON", L"×", WS_TABSTOP | BS_PUSHBUTTON, id_format_clear, 275, 51, 13, 14);
        control(L"BUTTON", L"&Ready to drag", WS_TABSTOP | BS_AUTOCHECKBOX, id_ready_filter, 295, 51, 88, 14);
        update_filter_options();
        control(L"STATIC", L"Results", SS_NOPREFIX, id_results_label, 12, 74, 259, 11);
        control(L"BUTTON", L"&List", tab, id_list_view, 321, 70, 49, 14, 0, right);
        control(L"BUTTON", L"Album Ar&t", tab, id_art_view, 374, 70, 70, 14, 0, right);
        control(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_HASSTRINGS | LBS_OWNERDRAWFIXED |
                LBS_NOINTEGRALHEIGHT | LBS_EXTENDEDSEL, id_results, 12, 89, 432, 166, WS_EX_CLIENTEDGE,
                grow_width | grow_height);
        INITCOMMONCONTROLSEX commons{sizeof commons, ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&commons);
        control(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_ICON | LVS_AUTOARRANGE | LVS_SHAREIMAGELISTS | LVS_SHOWSELALWAYS |
                LVS_OWNERDATA,
                id_grid, 12, 89, 432, 166, WS_EX_CLIENTEDGE, grow_width | grow_height);
        const auto grid = GetDlgItem(window_, id_grid);
        ListView_SetExtendedListViewStyle(grid, LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
        const auto get_dpi = reinterpret_cast<UINT(WINAPI*)(HWND)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        dpi_ = get_dpi ? get_dpi(window_) : 96;  // NOLINT(bugprone-narrowing-conversions): a DPI
        cover_pixels_ = MulDiv(144, dpi_, 96);
        control(L"STATIC", L"Catalog coverage", SS_NOPREFIX, id_coverage_label, 12, 72, 210, 11);
        control(L"STATIC", L"Idle backfill (next run)", SS_NOPREFIX, id_idle_layers, 12, 36, 126, 12);
        constexpr std::array layer_widths{66, 68, 62, 67, 42, 66};
        LONG layer_left = 12;
        for (std::size_t column = 0; column < idle_layer_display_order.size(); ++column) {
            const int layer = idle_layer_display_order[column];
            const int id = first_layer + layer;
            control(L"BUTTON", layer_labels[layer], WS_TABSTOP | BS_AUTOCHECKBOX, id,
                    layer_left, 50, layer_widths[column], 14);
            CheckDlgButton(window_, id, (idle_layers.get() & (1ULL << layer)) ? BST_CHECKED : BST_UNCHECKED);
            layer_left += layer_widths[column];
        }
        control(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                id_index_contents, 12, 85, 432, 170, WS_EX_CLIENTEDGE, grow_width | grow_height);
        control(L"BUTTON", L"", WS_TABSTOP | BS_PUSHBUTTON | BS_LEFT, id_activity, 12, 263, 150, 14, 0, bottom);
        control(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                id_log, 12, 278, 432, 50, WS_EX_CLIENTEDGE, grow_width | bottom);
        SendDlgItemMessageW(window_, id_log, EM_SETLIMITTEXT, 524288, 0);
        control(L"BUTTON", L"Refresh cached pages", WS_TABSTOP | BS_AUTOCHECKBOX, id_refresh, 12, 340, 130, 16, 0, bottom);
        control(L"BUTTON", L"Pla&y", WS_TABSTOP, id_play_now, 206, 340, 30, 14);
        control(L"BUTTON", L"A&dd", WS_TABSTOP, id_add_playlist, 240, 340, 30, 14);
        control(L"BUTTON", L"&Open release", WS_TABSTOP, id_release, 274, 340, 62, 14, 0, right | bottom);
        control(L"BUTTON", L"Stop", WS_TABSTOP, id_stop, 340, 340, 50, 14, 0, right | bottom);
        ui_config_ = ui_config_manager::tryGet();
        if (ui_config_) {
            ui_config_->add_callback(this);
            theme_registered_ = true;
        }
        dark_hooks_.AddDialog(window_);
        for (int id : {id_query, id_pages, id_list_view, id_art_view, id_back, id_forward, id_month, id_all_time,
                       IDOK, id_log, id_search_view, id_index, id_index_contents, id_refresh, id_idle, id_release, id_stop,
                       id_sort, id_tag_filter, id_format_filter, id_tag_clear, id_format_clear, id_ready_filter, id_activity,
                       id_play_now, id_add_playlist})
            dark_hooks_.AddCtrlAuto(GetDlgItem(window_, id));
        for (std::size_t layer = 0; layer < layer_labels.size(); ++layer)
            dark_hooks_.AddCtrlAuto(GetDlgItem(window_, first_layer + static_cast<int>(layer)));
        if (!SetWindowSubclass(GetDlgItem(window_, id_results), result_input, 1, reinterpret_cast<DWORD_PTR>(this)))
            append(L"Drag and drop is unavailable for this window.");
        SetWindowSubclass(grid, result_input, 1, reinterpret_cast<DWORD_PTR>(this));
        apply_fonts();
        apply_palette();
        fit_work_area();
        layout();
        show_index(false);
        set_busy(false);
        enable_result_actions(FALSE);
        apply_site_icon();
        for (auto child : {query_edit_, GetDlgItem(window_, id_query), GetDlgItem(window_, id_pages),
                           GetDlgItem(window_, id_log), GetDlgItem(window_, id_index_contents)})
            if (child) SetWindowSubclass(child, history_input, 2, reinterpret_cast<DWORD_PTR>(window_));
        SetFocus(query_edit_);
        start_tag_suggestions();
        SetTimer(window_, charts_timer, charts_start_delay, nullptr);
    }

    HWND active_control(const PlacedControl& control) const {
        return control.id == -1 ? control.window : GetDlgItem(window_, control.id);
    }

    void fit_work_area() {
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        RECT bounds{};
        if (!GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor) ||
            !GetWindowRect(window_, &bounds))
            return;
        const RECT work = monitor.rcWork;
        const LONG width = std::min(bounds.right - bounds.left, work.right - work.left);
        const LONG height = std::min(bounds.bottom - bounds.top, work.bottom - work.top);
        const LONG x = std::clamp(bounds.left, work.left, work.right - width);
        const LONG y = std::clamp(bounds.top, work.top, work.bottom - height);
        SetWindowPos(window_, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
    }

    // Drop-down lists get their opened list's height.
    void layout() {
        namespace place = doujin::search_layout;
        RECT client{}, units{0, 0, 4, 8};
        if (!GetClientRect(window_, &client) || !MapDialogRect(window_, &units) || !units.right || !units.bottom) return;
        const auto width = static_cast<int>(client.right * 4 / units.right);
        const auto height = static_cast<int>(client.bottom * 8 / units.bottom);
        const auto mode = index_visible_ ? place::Mode::index
                        : source_ == SearchSource::query ? place::Mode::search : place::Mode::charts;
        const auto boxes = place::place(width, height, {mode, activity_open_, activity_height});
        struct Placement {
            place::Slot slot;
            int id, list;  // list: a drop-down's opened height
        };
        static constexpr Placement placements[]{
            {place::back, id_back, 0}, {place::forward, id_forward, 0}, {place::search_view, id_search_view, 0},
            {place::month, id_month, 0}, {place::all_time, id_all_time, 0}, {place::index, id_index, 0},
            {place::query_label, id_query_label, 0}, {place::query, id_query, 123}, {place::pages_label, id_pages_label, 0},
            {place::pages, id_pages, 52}, {place::go, IDOK, 0}, {place::sort_label, id_sort_label, 0},
            {place::sort, id_sort, 91}, {place::tag_filter, id_tag_filter, 121}, {place::tag_clear, id_tag_clear, 0},
            {place::format_filter, id_format_filter, 96}, {place::format_clear, id_format_clear, 0},
            {place::refresh, id_refresh, 0}, {place::results_label, id_results_label, 0},
            {place::ready_filter, id_ready_filter, 0}, {place::play_now, id_play_now, 0},
            {place::add_to_playlist, id_add_playlist, 0}, {place::release, id_release, 0},
            {place::list_view, id_list_view, 0}, {place::art_view, id_art_view, 0}, {place::results, id_results, 0},
            {place::results, id_grid, 0}, {place::idle_label, id_idle_layers, 0}, {place::idle, id_idle, 0},
            {place::coverage_label, id_coverage_label, 0}, {place::index_contents, id_index_contents, 0},
            {place::activity_label, id_activity, 0}, {place::stop, id_stop, 0}, {place::log, id_log, 0}};
        const auto put = [&](int id, const place::Box& box, int list) {
            RECT at{box.left, box.top, box.right, box.bottom + list};
            MapDialogRect(window_, &at);
            if (const auto child = GetDlgItem(window_, id))
                MoveWindow(child, at.left, at.top, std::max<LONG>(0, at.right - at.left), std::max<LONG>(0, at.bottom - at.top), TRUE);
        };
        for (const auto& placement : placements) put(placement.id, boxes[placement.slot], placement.list);
        for (int layer = 0; layer < place::layers; ++layer)
            put(first_layer + layer, boxes[place::first_layer_slot + layer], 0);
        ShowWindow(GetDlgItem(window_, id_log), activity_open_ ? SW_SHOW : SW_HIDE);
        if (view_ == album_art_view && !index_visible_) {
            rebuild_tiles();
            ListView_Arrange(GetDlgItem(window_, id_grid), LVA_DEFAULT);
        }
    }

    void apply_fonts() {
        const auto standard = reinterpret_cast<HFONT>(SendMessageW(window_, WM_GETFONT, 0, 0));
        const auto fallback = standard ? standard : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        const auto configured = ui_config_ ? ui_config_->query_font(ui_font_default) : nullptr;
        const auto list = ui_config_ ? ui_config_->query_font(ui_font_lists) : nullptr;
        body_font_ = configured ? configured : fallback;
        list_font_ = list ? list : body_font_;
        auto old_bold = bold_font_;
        LOGFONTW spec{};
        bold_font_ = nullptr;
        if (GetObjectW(list_font_, sizeof spec, &spec) == sizeof spec) {
            spec.lfWeight = std::max<LONG>(spec.lfWeight, FW_SEMIBOLD);
            bold_font_ = CreateFontIndirectW(&spec);
        }
        for (const auto& control : controls_) {
            auto font = body_font_;
            if ((control.id == id_results_label || control.id == id_activity ||
                 control.id == id_coverage_label) && bold_font_) font = bold_font_;
            if (control.id == id_results) font = list_font_;
            SendMessageW(active_control(control), WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
        if (old_bold) DeleteObject(old_bold);

        const auto hwnd = GetDlgItem(window_, id_results);
        if (auto dc = GetDC(hwnd)) {
            const auto previous = SelectObject(dc, list_font_);
            TEXTMETRICW metrics{};
            GetTextMetricsW(dc, &metrics);
            SelectObject(dc, previous);
            ReleaseDC(hwnd, dc);
            RECT padding{0, 0, 4, 8};
            MapDialogRect(window_, &padding);
            row_padding_ = padding.right;
            row_text_height_ = std::max<LONG>(metrics.tmHeight + metrics.tmExternalLeading, padding.bottom);
            update_row_height();
        }
    }

    // `source` (`from` pixels square) scaled to `to` pixels with HALFTONE, as a DIB section.
    static Bitmap scaled_cover(HBITMAP source, int from, LONG to) {
        if (to <= 0) return {};
        const auto screen = GetDC(nullptr);
        if (!screen) return {};
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = to;
        info.bmiHeader.biHeight = -to;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        Bitmap result;
        if (const auto target = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
            result.reset(target, [](HBITMAP value) { DeleteObject(value); });
            const auto from_dc = CreateCompatibleDC(screen), to_dc = CreateCompatibleDC(screen);
            if (from_dc && to_dc) {
                const auto old_from = SelectObject(from_dc, source), old_to = SelectObject(to_dc, target);
                SetStretchBltMode(to_dc, HALFTONE);
                SetBrushOrgEx(to_dc, 0, 0, nullptr);
                StretchBlt(to_dc, 0, 0, to, to, from_dc, 0, 0, from, from, SRCCOPY);
                SelectObject(from_dc, old_from);
                SelectObject(to_dc, old_to);
            }
            if (from_dc) DeleteDC(from_dc);
            if (to_dc) DeleteDC(to_dc);
        }
        ReleaseDC(nullptr, screen);
        return result;
    }

    // Covers, tiles and row copies in memory, with foobar2000's private bytes for scale.
    std::wstring cover_memory() const {
        std::size_t covers = 0, copies = 0;
        std::uint64_t copy_bytes = 0;
        for (const auto& row : rows_) {
            if (row.cover) ++covers;
            if (row.list_cover) {
                ++copies;
                copy_bytes += static_cast<std::uint64_t>(row.list_cover_size) * row.list_cover_size * 4;
            }
        }
        const auto cover_bytes = static_cast<std::uint64_t>(covers) * cover_pixels_ * cover_pixels_ * 4;
        const int tiles = tiles_ ? ImageList_GetImageCount(tiles_) : 0;
        const auto tile_bytes = static_cast<std::uint64_t>(std::max(tiles, 0)) * tile_pixels_ * tile_pixels_ * 4;
        const auto mib = [](std::uint64_t bytes) {
            wchar_t text[32];
            swprintf(text, std::size(text), L"%.1f MiB", static_cast<double>(bytes) / 1048576.0);
            return std::wstring(text);
        };
        std::wstring line = L"Covers in memory: " + std::to_wstring(covers) + L" decoded at " + std::to_wstring(cover_pixels_) +
                            L" px (" + mib(cover_bytes) + L") \x00b7 " + std::to_wstring(tiles) + L" album-art tiles at " +
                            std::to_wstring(tile_pixels_) + L" px (" + mib(tile_bytes) + L") \x00b7 " + std::to_wstring(copies) +
                            L" list copies (" + mib(copy_bytes) + L") for " + std::to_wstring(rows_.size()) + L" results";
        PROCESS_MEMORY_COUNTERS_EX counters{};
        counters.cb = sizeof counters;
        if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters))
            line += L" \x00b7 foobar2000 private bytes " + mib(counters.PrivateUsage);
        return line;
    }

    void update_row_height() {
        cover_size_ = MulDiv(row_text_height_ * 3, zoom_percent(list_zoom), 100);
        const LONG text = row_text_height_ * 2;
        SendDlgItemMessageW(window_, id_results, LB_SETITEMHEIGHT, 0,
                            std::max(text, cover_size_) + row_padding_ * 2 + 2);
        InvalidateRect(GetDlgItem(window_, id_results), nullptr, TRUE);
    }

    static int zoom_percent(cfg_int& setting) {
        return static_cast<int>(std::clamp<std::int64_t>(setting.get(), 55, 200));
    }

    void rebuild_tiles() {
        const auto grid = GetDlgItem(window_, id_grid);
        if (!grid) return;
        RECT viewport{};
        GetClientRect(grid, &viewport);
        auto width = viewport.right;
        if (!(GetWindowLongPtrW(grid, GWL_STYLE) & WS_VSCROLL)) width -= GetSystemMetrics(SM_CXVSCROLL);
        const int pixels = album_zoom.get() == 100 ?
            doujin::automatic_tile_edge(static_cast<int>(width), static_cast<int>(viewport.bottom), dpi_) :
            MulDiv(MulDiv(108, dpi_, 96), zoom_percent(album_zoom), 100);
        if (tiles_ && pixels == tile_pixels_) return;
        const auto next = ImageList_Create(pixels, pixels, ILC_COLOR32, 12, 12);
        if (!next) return;
        const auto focused = ListView_GetNextItem(grid, -1, LVNI_FOCUSED);
        const auto old = tiles_;
        tiles_ = next;
        tile_pixels_ = pixels;
        SendMessageW(grid, WM_SETREDRAW, FALSE, 0);
        ListView_SetImageList(grid, tiles_, LVSIL_NORMAL);
        ListView_SetIconSpacing(grid, pixels + MulDiv(26, dpi_, 96), pixels + MulDiv(38, dpi_, 96));
        for (auto& row : rows_) row.tile_image = I_IMAGENONE;
        slot_owner_.clear();
        slot_used_.clear();
        ListView_Arrange(grid, LVA_DEFAULT);
        if (focused >= 0) ListView_EnsureVisible(grid, focused, FALSE);
        SendMessageW(grid, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(grid, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE);
        if (old) ImageList_Destroy(old);
    }

    void zoom(int steps) {
        auto& setting = view_ == list_view ? list_zoom : album_zoom;
        // A first step away from automatic zoom starts from the size on screen.
        const int previous = view_ == album_art_view && setting.get() == 100 && tiles_
            ? MulDiv(tile_pixels_, 100, MulDiv(108, dpi_, 96)) : zoom_percent(setting);
        const int next = std::clamp(previous + 15 * steps, 55, 200);
        if (next == previous) return;
        setting = view_ == album_art_view && next == 100 ? 101 : next;
        if (view_ == list_view) update_row_height();
        else rebuild_tiles();
    }

    // Three wheel lines are one row of tiles; high-resolution wheels add up partial notches.
    bool scroll_tiles(HWND grid, int delta) {
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        RECT client{};
        const auto spacing = ListView_GetItemSpacing(grid, FALSE);
        const int row = HIWORD(spacing);
        if (!row || !GetClientRect(grid, &client)) return false;
        tile_wheel_ += delta;
        const int pixels_per_notch = lines == WHEEL_PAGESCROLL ? std::max<int>(row, client.bottom - row)
                                                               : MulDiv(row, static_cast<int>(lines), 3);
        const int pixels = MulDiv(tile_wheel_, pixels_per_notch, WHEEL_DELTA);
        if (!pixels) return true;
        tile_wheel_ -= MulDiv(pixels, WHEEL_DELTA, pixels_per_notch);
        ListView_Scroll(grid, 0, -pixels);
        return true;
    }

    bool consume_zoom(UINT message, WPARAM wp, LPARAM lp) {
        if (index_visible_) return false;
        if (message == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL)) {
            wheel_delta_ += GET_WHEEL_DELTA_WPARAM(wp);
            const int steps = wheel_delta_ / WHEEL_DELTA;
            wheel_delta_ %= WHEEL_DELTA;
            if (steps) zoom(steps);
            return true;
        }
        if (message == WM_GESTURE) {
            const auto handle = reinterpret_cast<HGESTUREINFO>(lp);
            GESTUREINFO info{};
            info.cbSize = sizeof info;
            if (!GetGestureInfo(handle, &info) || info.dwID != GID_ZOOM) return false;
            const auto distance = static_cast<double>(info.ullArguments);
            if ((info.dwFlags & GF_BEGIN) || pinch_distance_ <= 0) pinch_distance_ = distance;
            constexpr double step = 1.14;
            if (distance > 0 && pinch_distance_ > 0) {
                const auto steps = static_cast<int>(std::log(distance / pinch_distance_) / std::log(step));
                if (steps) {
                    zoom(steps);
                    pinch_distance_ *= std::pow(step, steps);
                }
            }
            if (info.dwFlags & GF_END) pinch_distance_ = 0;
            CloseGestureInfoHandle(handle);
            return true;
        }
        return false;
    }

    void apply_palette() {
        const auto host = host_colors(ui_config_);
        const bool high_contrast = host.high_contrast, dark = host.dark;
        canvas_ = host.canvas;
        text_ = host.text;
        selected_ = host.selection;
        selected_text_ = high_contrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) :
            (luminance(selected_) >= .179 ? RGB(0, 0, 0) : RGB(255, 255, 255));
        surface_color_ = host.surface;
        muted_ = legible(mix(text_, surface_color_, 23), surface_color_, text_);
        accent_ = high_contrast ? text_ :
            legible(mix(text_, dark ? RGB(114, 179, 195) : RGB(40, 68, 88), 64), canvas_, text_);
        if (high_contrast) muted_ = text_;
        const auto replace_brush = [](HBRUSH& brush, COLORREF color) {
            if (brush) DeleteObject(brush);
            brush = CreateSolidBrush(color);
        };
        replace_brush(background_, canvas_);
        replace_brush(surface_, surface_color_);
        replace_brush(accent_brush_, accent_);
        SetWindowTheme(GetDlgItem(window_, id_results), dark ? L"DarkMode_Explorer" : nullptr, nullptr);
        const auto grid = GetDlgItem(window_, id_grid);
        SetWindowTheme(grid, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
        ListView_SetBkColor(grid, surface_color_);
        ListView_SetTextBkColor(grid, CLR_NONE);
        ListView_SetTextColor(grid, text_);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

    void ui_colors_changed() override { if (window_) apply_palette(); }
    void ui_fonts_changed() override { if (window_) apply_fonts(); }

    INT_PTR control_colors(UINT message, HDC dc, HWND child) const {
        const int id = child == window_ ? 0 : GetDlgCtrlID(child);
        const bool field = message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX || id == id_log ||
                           id == id_index_contents;
        SetBkColor(dc, field ? surface_color_ : canvas_);
        SetTextColor(dc, text_);
        return reinterpret_cast<INT_PTR>(field ? surface_ : background_);
    }

    void draw_result(const DRAWITEMSTRUCT& draw) const {
        if (draw.itemID == static_cast<UINT>(-1)) return;
        const auto index = static_cast<std::size_t>(draw.itemID);
        if (index >= visible_.size()) return;
        const auto& row = visible_row(index);
        const RECT row_box = draw.rcItem;
        HDC dc = draw.hDC;
        const int saved = SaveDC(dc);
        if (!saved) return;
        const bool selection = (draw.itemState & ODS_SELECTED) != 0;
        const auto background = selection ? selected_ : surface_color_;
        SetDCBrushColor(dc, background);
        FillRect(dc, &row_box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        const RECT stripe{row_box.left, row_box.top, row_box.left + 2, row_box.bottom};
        if (accent_brush_) FillRect(dc, &stripe, accent_brush_);
        if (selection) {
            const RECT bottom{row_box.left, row_box.bottom - 1, row_box.right, row_box.bottom};
            FillRect(dc, &bottom, accent_brush_ ? accent_brush_ : static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        }
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, selection ? selected_text_ : text_);
        SelectObject(dc, bold_font_ ? bold_font_ : list_font_);
        constexpr UINT draw_flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
        const LONG row_middle = (row_box.top + row_box.bottom) / 2;
        LONG title_left = row_box.left + row_padding_ * 2;
        {
            RECT tile{title_left, row_middle - cover_size_ / 2,
                      title_left + cover_size_, row_middle - cover_size_ / 2 + cover_size_};
            if (row.cover) {
                // Scaled once; a repaint then only copies.
                if (!row.list_cover || row.list_cover_size != cover_size_) {
                    row.list_cover = scaled_cover(row.cover.get(), cover_pixels_, cover_size_);
                    row.list_cover_size = cover_size_;
                }
                if (auto memory = row.list_cover ? CreateCompatibleDC(dc) : nullptr) {
                    const auto old = SelectObject(memory, row.list_cover.get());
                    BitBlt(dc, tile.left, tile.top, cover_size_, cover_size_, memory, 0, 0, SRCCOPY);
                    SelectObject(memory, old);
                    DeleteDC(memory);
                }
            } else {
                SetDCBrushColor(dc, mix(background, selection ? selected_text_ : text_, 15));
                FillRect(dc, &tile, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            title_left += cover_size_ + row_padding_ * 2;
        }
        RECT title{title_left, row_middle - row_text_height_, row_box.right - row_padding_ * 2, row_middle};
        if (!row.format.empty()) {
            SIZE format_size{};
            GetTextExtentPoint32W(dc, row.format.c_str(), static_cast<int>(row.format.size()), &format_size);
            constexpr LONG maximum_chip_fraction = 4;
            const LONG chip_width = std::min<LONG>(format_size.cx + row_padding_ * 2,
                (title.right - title.left) / maximum_chip_fraction);
            RECT badge{title.right - chip_width, title.top, title.right, title.bottom};
            if (!selection) {
                SetDCBrushColor(dc, mix(surface_color_, accent_, 17));
                FillRect(dc, &badge, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                SetTextColor(dc, text_);
            }
            DrawTextW(dc, row.format.c_str(), -1, &badge, draw_flags | DT_CENTER);
            title.right -= chip_width + row_padding_;
        }
        DrawTextW(dc, row.title.c_str(), -1, &title, draw_flags);
        SelectObject(dc, list_font_);
        SetTextColor(dc, selection ? selected_text_ : muted_);
        RECT details{title.left, title.bottom, row_box.right - row_padding_ * 2, title.bottom + row_text_height_};
        std::wstring line = row.artist;
        if (!row.rank.empty()) {
            if (!line.empty()) line += L"  ·  ";
            line += row.rank;
        }
        if (!row.date.empty()) {
            if (!line.empty()) line += L"  ·  ";
            line += row.date;
        }
        if (!row.tracks.empty()) {
            if (!line.empty()) line += L"  ·  ";
            line += std::to_wstring(row.tracks.size()) + (row.tracks.size() == 1 ? L" track" : L" tracks");
        }
        if (!row.tags.empty()) {
            if (!line.empty()) line += L"  ·  ";
            line += row.tags;
        }
        if (doujin::match_result(row, result_filter_, search_running_, compare_text) == doujin::FilterMatch::pending) {
            if (!line.empty()) line += L"  ·  ";
            line += L"Checking";
        }
        DrawTextW(dc, line.c_str(), -1, &details, draw_flags);
        if (draw.itemState & ODS_FOCUS) {
            RECT focus = row_box;
            InflateRect(&focus, -1, -1);
            DrawFocusRect(dc, &focus);
        }
        RestoreDC(dc, saved);
    }

    // Open or closed is remembered for the session.
    void toggle_activity() {
        activity_open_ = !activity_open_;
        if (activity_open_) unseen_ = false;
        update_activity_toggle();
        layout();
    }

    void update_activity_toggle() {
        std::wstring text = activity_open_ ? L"\x25BE Indexing &activity" : L"\x25B8 Indexing &activity";
        text += busy_ ? L"  \x25CF working" : unseen_ ? L"  \x25CF new" : L"  \x25CB idle";
        SetDlgItemTextW(window_, id_activity, text.c_str());
    }

    void set_busy(bool busy) {
        busy_ = busy;
        EnableWindow(GetDlgItem(window_, id_stop), busy);
        update_activity_toggle();
    }

    void append(std::wstring_view line) {
        if (!activity_open_ && !unseen_) {
            unseen_ = true;
            update_activity_toggle();
        }
        HWND log = GetDlgItem(window_, id_log);
        auto text = std::wstring(line) + L"\r\n";
        const auto end = GetWindowTextLengthW(log);
        SendMessageW(log, EM_SETSEL, end, end);
        SendMessageW(log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
        SendMessageW(log, EM_SCROLLCARET, 0, 0);
    }

    static bool valid_id(std::string_view id) {
        return !id.empty() && id.size() <= 16 &&
            std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; });
    }

    auto find_row(const std::wstring& id) {
        return std::find_if(rows_.begin(), rows_.end(), [&](const auto& row) { return row.id == id; });
    }

    ReleaseRow& visible_row(std::size_t index) { return rows_[visible_[index]]; }
    const ReleaseRow& visible_row(std::size_t index) const { return rows_[visible_[index]]; }

    void repaint_row(std::size_t index) {
        RECT rect{};
        const auto list = GetDlgItem(window_, id_results);
        if (SendMessageW(list, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&rect)) != LB_ERR)
            InvalidateRect(list, &rect, FALSE);
    }

    Bitmap decode_bitmap(const fs::path& path, UINT size) { return decode_image(wic_, path, size, surface_color_); }

    void apply_site_icon() {
        if (!window_) return;
        if (const auto icon = site_icon()) SendMessageW(window_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    }

    Bitmap tile_bitmap(const ReleaseRow& row) const {
        if (row.tile_cover && row.tile_cover_size == tile_pixels_) return row.tile_cover;
        return scaled_cover(row.cover.get(), cover_pixels_, tile_pixels_);
    }

    void sync_tile(int index, bool insert = false) {
        auto& row = visible_row(index);
        (void)row;
        if (!insert) ListView_RedrawItems(GetDlgItem(window_, id_grid), index, index);
    }

    std::wstring tile_label(const ReleaseRow& row) const {
        auto label = row.rank.empty() ? row.title : row.rank.substr(0, row.rank.find(L' ')) + L" " + row.title;
        if (doujin::match_result(row, result_filter_, search_running_, compare_text) == doujin::FilterMatch::pending)
            label += L" · Checking";
        return label;
    }

    // A drawn tile's image slot; the least recently drawn slot is reused once all are taken.
    int tile_slot(ReleaseRow& row) {
        if (!tiles_ || !row.cover) return I_IMAGENONE;
        ++slot_clock_;
        if (row.tile_image >= 0 && static_cast<std::size_t>(row.tile_image) < slot_used_.size()) {
            slot_used_[static_cast<std::size_t>(row.tile_image)] = slot_clock_;
            return row.tile_image;
        }
        if (row.tile_cover_size != tile_pixels_ && row.cover_rank > 0 && !art_folder_.empty())
            covers_.ask(window_, {row.id, art_folder_, static_cast<UINT>(cover_pixels_), static_cast<UINT>(cover_size_),
                                  static_cast<UINT>(tile_pixels_), surface_color_, row.cover_rank - 1});
        const auto bitmap = tile_bitmap(row);
        if (!bitmap) return I_IMAGENONE;
        int slot = -1;
        if (slot_owner_.size() < tile_slots) {
            slot = ImageList_Add(tiles_, bitmap.get(), nullptr);
            if (slot < 0) return I_IMAGENONE;
            slot_owner_.resize(static_cast<std::size_t>(slot) + 1);
            slot_used_.resize(static_cast<std::size_t>(slot) + 1);
        } else {
            slot = static_cast<int>(std::min_element(slot_used_.begin(), slot_used_.end()) - slot_used_.begin());
            if (const auto owner = find_row(slot_owner_[static_cast<std::size_t>(slot)]); owner != rows_.end())
                owner->tile_image = I_IMAGENONE;
            ImageList_Replace(tiles_, slot, bitmap.get(), nullptr);
        }
        slot_owner_[static_cast<std::size_t>(slot)] = row.id;
        slot_used_[static_cast<std::size_t>(slot)] = slot_clock_;
        row.tile_image = slot;
        return slot;
    }

    void accept_cover(std::string_view id) {
        if (!valid_id(id)) return;
        auto row = find_row(wide(id));
        if (row == rows_.end() || art_folder_.empty() || row->cover_rank >= 3) return;
        covers_.ask(window_, {row->id, art_folder_, static_cast<UINT>(cover_pixels_), static_cast<UINT>(cover_size_),
                              static_cast<UINT>(tile_pixels_), surface_color_, row->cover_rank});
    }

    // Decoded covers: each updates only its own row and tile (a better one replaces a worse one).
    void take_covers() {
        for (auto& done : covers_.take()) {
            auto row = find_row(done.id);
            if (row == rows_.end()) continue;
            const bool resized = done.rank == row->cover_rank && done.tile && done.tile_size != static_cast<UINT>(row->tile_cover_size);
            if (done.rank <= row->cover_rank && !resized) continue;
            row->cover = std::move(done.cover);
            row->cover_rank = done.rank;
            row->list_cover = std::move(done.list);
            row->list_cover_size = row->list_cover ? static_cast<LONG>(done.list_size) : 0;
            row->tile_cover = std::move(done.tile);
            row->tile_cover_size = row->tile_cover ? static_cast<int>(done.tile_size) : 0;
            if (row->tile_image >= 0 && tiles_)
                if (const auto scaled = tile_bitmap(*row))
                    ImageList_Replace(tiles_, row->tile_image, scaled.get(), nullptr);
            const auto offset = static_cast<std::size_t>(row - rows_.begin());
            const auto shown = std::find(visible_.begin(), visible_.end(), offset);
            if (shown == visible_.end()) continue;
            const auto index = static_cast<std::size_t>(shown - visible_.begin());
            sync_tile(static_cast<int>(index));
            repaint_row(index);
        }
    }

    void accept_track(std::string_view line, bool updated = false) {
        const auto tab = line.find('\t');
        if (tab == line.npos || !valid_id(line.substr(0, tab))) return;
        const auto name = line.substr(tab + 1), id = line.substr(0, tab);
        if (doujin::release_id_from_reference_path(name) != id) return;
        auto value = wide(name);
        if (updated) {
            doujin::host_trace::emit("component.ui.search.track.updated");
            CatalogLookupQueue::get().signal(std::string(id), 3);
            updated_tracks_.push_back(std::move(value));
            return;
        }
        auto row = find_row(wide(id));
        if (row == rows_.end()) return;
        if (std::find(row->tracks.begin(), row->tracks.end(), value) == row->tracks.end()) {
            row->tracks.push_back(std::move(value));
            doujin::host_trace::emit("component.ui.search.track.projected");
            row->changed = true;
            projection_dirty_ = true;
        }
    }

    void accept_chart_ids(std::string_view ids) {
        std::vector<std::wstring> next;
        while (!ids.empty()) {
            const auto tab = ids.find('\t');
            const auto id = ids.substr(0, tab);
            if (!valid_id(id)) return;
            next.push_back(wide(id));
            if (tab == ids.npos) break;
            ids.remove_prefix(tab + 1);
        }
        next_chart_ids_ = std::move(next);
    }

    void accept_line(std::string_view line, bool existing_only = false) {
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line == "\x1b") {
            if (index_visible_) refresh_index();
            return;
        }
        if (line.starts_with('\x15')) { accept_chart_ids(line.substr(1)); return; }
        if (line.starts_with('\x1d')) { accept_cover(line.substr(1)); return; }
        if (line == "\x17") { apply_site_icon(); return; }
        if (line.starts_with('\x1a')) { CatalogLookupQueue::get().signal(std::string(line.substr(1)), 3); return; }
        if (line.starts_with('\x1c')) { accept_track(line.substr(1)); return; }
        if (line.starts_with('\x16')) { accept_page_progress(line.substr(1)); return; }
        if (line.starts_with('\x19')) { accept_track(line.substr(1), true); return; }
        if (!line.starts_with('\x1e')) {
            append(wide(line));
            return;
        }
        line.remove_prefix(1);
        std::array<std::string_view, 7> fields{};
        for (auto& field : fields) {
            const auto delimiter = line.find('\t');
            if (delimiter == line.npos) return;
            field = line.substr(0, delimiter);
            line.remove_prefix(delimiter + 1);
        }
        if (!valid_id(fields[0]) || fields[1].empty() || line.find('\t') != line.npos) return;
        ReleaseRow result{wide(fields[0]), wide(fields[1]), wide(fields[2]), wide(fields[3]), wide(fields[4]),
                          wide(fields[5]), wide(fields[6])};
        const auto previous = find_row(result.id);
        if (existing_only && previous == rows_.end()) return;
        CatalogLookupQueue::get().signal(std::string(fields[0]), 2);
        while (!line.empty()) {
            const auto separator = line.find('\x1f');
            if (separator != 0) result.tag_values.push_back(wide(line.substr(0, separator)));
            if (separator == line.npos) break;
            line.remove_prefix(separator + 1);
        }
        if (previous != rows_.end()) {
            if (existing_only) result.rank = std::move(previous->rank);
            result.tracks = std::move(previous->tracks);
            result.cover = std::move(previous->cover);
            result.cover_rank = previous->cover_rank;
            result.list_cover = std::move(previous->list_cover);
            result.list_cover_size = previous->list_cover_size;
            result.tile_cover = std::move(previous->tile_cover);
            result.tile_cover_size = previous->tile_cover_size;
            result.tile_image = previous->tile_image;
            *previous = std::move(result);
        } else rows_.push_back(std::move(result));
        projection_dirty_ = true;
        facets_dirty_ = true;
    }

    bool insert_result(int index) {
        const auto& row = visible_row(index);
        auto accessible_text = row.title;
        for (const auto* value : {&row.artist, &row.format, &row.tags, &row.date})
            if (!value->empty()) accessible_text += L" · " + *value;
        if (SendDlgItemMessageW(window_, id_results, LB_ADDSTRING, 0,
                               reinterpret_cast<LPARAM>(accessible_text.c_str())) < 0) return false;
        sync_tile(index, true);
        return true;
    }

    // "page, tab, pages expected" from the search front end while a search fetches its pages.
    void accept_page_progress(std::string_view text) {
        const auto tab = text.find('\t');
        if (tab == text.npos) return;
        std::size_t page = 0, pages = 0;
        const auto first = std::from_chars(text.data(), text.data() + tab, page);
        const auto second = std::from_chars(text.data() + tab + 1, text.data() + text.size(), pages);
        if (first.ec != std::errc{} || second.ec != std::errc{}) return;
        search_page_ = page;
        search_pages_ = pages;
        update_results_label();
    }

    void update_results_label() {
        std::wstring label = source_ == SearchSource::month ? L"This Month" :
                             source_ == SearchSource::all_time ? L"All Time" : L"Results";
        if (location_) {
            label += L" (" + std::to_wstring(visible_.size() - pending_results_);
            if (visible_.size() != rows_.size() || pending_results_) label += L"/" + std::to_wstring(rows_.size());
            label += L')';
            if (pending_results_) label += L"  ·  " + std::to_wstring(pending_results_) + L" checking";
            if (search_running_ && search_page_ && (!search_pages_ || search_page_ < search_pages_))
                label += L"  ·  page " + std::to_wstring(search_page_) +
                         (search_pages_ ? L" of " + std::to_wstring(search_pages_) : std::wstring{});
        }
        SetDlgItemTextW(window_, id_results_label, label.c_str());
    }

    void update_filter_clear_buttons() {
        // Hide rather than merely disable when no facet is selected.
        // This preserves the existing no-filter look and tab sequence.
        ShowWindow(GetDlgItem(window_, id_tag_clear),
                   !index_visible_ && !result_filter_.tag.empty() ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(window_, id_format_clear),
                   !index_visible_ && !result_filter_.format.empty() ? SW_SHOW : SW_HIDE);
    }

    void update_filter_options() {
        const auto populate = [&](int id, const wchar_t* any, const auto& picked, auto values) {
            const auto combo = GetDlgItem(window_, id);
            if (SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) return false;
            if (!picked.empty()) values.push_back(picked);
            std::stable_sort(values.begin(), values.end(), [](const auto& a, const auto& b) {
                return doujin::facet_sort::natural_compare(a, b, compare_text) < 0;
            });
            values.erase(std::unique(values.begin(), values.end(), same_text), values.end());
            SendMessageW(combo, CB_RESETCONTENT, 0, 0);
            SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(any));
            LRESULT selected = 0;
            for (const auto& value : values) {
                const auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value.c_str()));
                if (index >= 0 && same_text(value, picked)) selected = index;
            }
            SendMessageW(combo, CB_SETCURSEL, selected, 0);
            return true;
        };
        std::vector<std::wstring> tags, formats;
        for (const auto& row : rows_) {
            tags.insert(tags.end(), row.tag_values.begin(), row.tag_values.end());
            if (!row.format.empty()) formats.push_back(row.format);
        }
        const bool tags_updated = populate(id_tag_filter, L"Any tag", result_filter_.tag, std::move(tags));
        const bool formats_updated = populate(id_format_filter, L"Any format", result_filter_.format, std::move(formats));
        facets_dirty_ = !tags_updated || !formats_updated;
        if (!SendDlgItemMessageW(window_, id_sort, CB_GETDROPPEDSTATE, 0, 0))
            SendDlgItemMessageW(window_, id_sort, CB_SETCURSEL, static_cast<int>(result_filter_.sort), 0);
        CheckDlgButton(window_, id_ready_filter, result_filter_.ready ? BST_CHECKED : BST_UNCHECKED);
        update_filter_clear_buttons();
    }

    void apply_filters() {
        const auto picked = [&](int id) {
            return SendDlgItemMessageW(window_, id, CB_GETCURSEL, 0, 0) > 0 ? text_of(window_, id) : std::wstring{};
        };
        const auto sort = std::max<LRESULT>(0, SendDlgItemMessageW(window_, id_sort, CB_GETCURSEL, 0, 0));
        result_filter_ = {static_cast<doujin::ResultSort>(sort), picked(id_tag_filter), picked(id_format_filter),
                          IsDlgButtonChecked(window_, id_ready_filter) == BST_CHECKED};
        update_filter_clear_buttons();
        projection_dirty_ = true;
        apply_pending_results();
    }

    ResultPosition result_position() const {
        ResultPosition position;
        const auto id = [&](int index) -> std::wstring {
            return index >= 0 && static_cast<std::size_t>(index) < visible_.size()
                ? visible_row(index).id : std::wstring{};
        };
        for (const auto index : selection())
            if (auto selected = id(index); !selected.empty()) position.selected.push_back(std::move(selected));
        position.focused = id(focused_result());
        if (view_ == list_view) {
            position.top = id(static_cast<int>(SendDlgItemMessageW(window_, id_results, LB_GETTOPINDEX, 0, 0)));
        } else {
            const auto grid = GetDlgItem(window_, id_grid);
            for (int index = 0; index < static_cast<int>(visible_.size()); ++index) {
                RECT box{};
                if (ListView_GetItemRect(grid, index, &box, LVIR_BOUNDS) && box.bottom > 0) {
                    position.top = id(index);
                    break;
                }
            }
        }
        return position;
    }

    void project_results(std::optional<ResultPosition> restore = std::nullopt) {
        auto projection = doujin::project_results(rows_, result_filter_, search_running_, compare_text);
        const bool pending_changed = pending_results_ != projection.pending;
        // Only new rows at the end: append them and keep the views where they are.
        const bool appended = !restore && projection.indices.size() > visible_.size() &&
            std::equal(visible_.begin(), visible_.end(), projection.indices.begin());
        if (appended) {
            const auto first = visible_.size();
            visible_ = std::move(projection.indices);
            for (auto index = first; index < visible_.size(); ++index) {
                insert_result(static_cast<int>(index));
                visible_row(index).changed = false;
            }
            ListView_SetItemCountEx(GetDlgItem(window_, id_grid), static_cast<int>(visible_.size()),
                                    LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
            projection.indices = visible_;
        }
        if (restore || projection.indices != visible_) {
            const auto position = restore ? std::move(*restore) : result_position();
            const auto list = GetDlgItem(window_, id_results), grid = GetDlgItem(window_, id_grid);
            const auto active = !index_visible_ ? (view_ == list_view ? list : grid) : nullptr;
            if (active) SendMessageW(active, WM_SETREDRAW, FALSE, 0);
            if (list) SendMessageW(list, LB_RESETCONTENT, 0, 0);
            if (grid) ListView_SetItemCountEx(grid, 0, 0);
            visible_ = std::move(projection.indices);
            std::vector<int> selected;
            int focused = -1, top = -1;
            for (int index = 0; index < static_cast<int>(visible_.size()); ++index) {
                const auto& id = visible_row(index).id;
                if (std::find(position.selected.begin(), position.selected.end(), id) != position.selected.end())
                    selected.push_back(index);
                if (id == position.focused) focused = index;
                if (id == position.top) top = index;
                insert_result(index);
                visible_row(index).changed = false;
            }
            if (grid) {
                ListView_SetItemCountEx(grid, static_cast<int>(visible_.size()), 0);
                ListView_Arrange(grid, LVA_DEFAULT);
            }
            apply_selection(selected, focused, top);
            if (active) SendMessageW(active, WM_SETREDRAW, TRUE, 0);
            InvalidateRect(list, nullptr, TRUE);
            InvalidateRect(grid, nullptr, TRUE);
            enable_result_actions(!index_visible_ && !selected.empty());
        } else {
            for (std::size_t index = 0; index < visible_.size(); ++index) {
                if (!std::exchange(visible_row(index).changed, false) && !pending_changed) continue;
                sync_tile(static_cast<int>(index));
                repaint_row(index);
            }
        }
        pending_results_ = projection.pending;
        update_results_label();
        projection_dirty_ = false;
    }

    void apply_pending_results() {
        if (drag_armed_ || dragging_) return;
        std::optional<ResultPosition> position;
        if (!next_chart_ids_.empty()) {
            // The chart frame and its rows can span multiple reads from the pipe.
            if (!std::all_of(next_chart_ids_.begin(), next_chart_ids_.end(),
                             [&](const auto& id) { return find_row(id) != rows_.end(); })) return;
            position = result_position();
            std::vector<ReleaseRow> ordered;
            ordered.reserve(next_chart_ids_.size());
            for (const auto& id : next_chart_ids_)
                ordered.push_back(std::move(*find_row(id)));
            rows_ = std::move(ordered);
            next_chart_ids_.clear();
            projection_dirty_ = facets_dirty_ = true;
        }
        if (facets_dirty_) update_filter_options();
        if (projection_dirty_) project_results(std::move(position));
    }

    std::vector<int> selection() const {
        if (view_ == album_art_view) {
            std::vector<int> selected;
            const auto grid = GetDlgItem(window_, id_grid);
            for (int item = -1; (item = ListView_GetNextItem(grid, item, LVNI_SELECTED)) >= 0;)
                selected.push_back(item);
            return selected;
        }
        const auto list = GetDlgItem(window_, id_results);
        const auto count = SendMessageW(list, LB_GETSELCOUNT, 0, 0);
        if (count <= 0) return {};
        std::vector<int> indices(static_cast<std::size_t>(count));
        const auto read = SendMessageW(list, LB_GETSELITEMS, count, reinterpret_cast<LPARAM>(indices.data()));
        if (read < 0) return {};
        indices.resize(static_cast<std::size_t>(read));
        return indices;
    }

    void open_release() {
        const auto selected = selection();
        if (selected.empty()) return;
        auto index = view_ == album_art_view ? ListView_GetNextItem(GetDlgItem(window_, id_grid), -1, LVNI_FOCUSED) :
            SendDlgItemMessageW(window_, id_results, LB_GETCARETINDEX, 0, 0);
        if (std::find(selected.begin(), selected.end(), index) == selected.end()) index = selected.front();
        if (index < 0 || static_cast<std::size_t>(index) >= visible_.size()) return;
        doujin::host_trace::emit("component.ui.search.open_release");
        open_release_url(visible_row(index).id);
    }

    void open_release_url(const std::wstring& id) {
        const auto url = L"https://doujinstyle.com/?p=page&type=1&id=" + id;
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            append(L"Could not open the release in your browser.");
    }

    // Open release, Play now and Add to current playlist act on the selection: enabled together.
    void enable_result_actions(BOOL enabled) {
        for (const int id : {id_release, id_play_now, id_add_playlist}) EnableWindow(GetDlgItem(window_, id), enabled);
    }

    // The published tracks of the given result rows, as foobar2000 handles.
    metadb_handle_list tracks_of(const std::vector<int>& rows) {
        metadb_handle_list handles;
        for (int index : rows) {
            if (index < 0 || static_cast<std::size_t>(index) >= visible_.size()) continue;
            for (const auto& track : visible_row(index).tracks) {
                pfc::string8 path;
                filesystem::g_get_canonical_path(utf8((track_folder_ / track).wstring()).c_str(), path);
                handles.add_item(metadb::get()->handle_create(path.c_str(), 0));
            }
        }
        return handles;
    }

    // Play now runs the default action on the first added track, so the user's settings apply.
    // Releases without published tracks are indexed first; Play or Add then continues by release ID.
    void to_playlist(const std::vector<int>& rows, bool play, bool index_first = true) {
        std::vector<std::wstring> ids, unindexed;
        for (const int index : rows) {
            if (index < 0 || static_cast<std::size_t>(index) >= visible_.size()) continue;
            ids.push_back(visible_row(index).id);
            if (visible_row(index).tracks.empty()) unindexed.push_back(ids.back());
        }
        if (index_first && !unindexed.empty() && index_then_ids_.empty()) {
            index_then_ids_ = std::move(ids);
            index_then_play_ = play;
            index_queue_ = std::move(unindexed);
            if (process_.value && !idle_running_) {
                append(L"Indexing starts when the current job ends.");
                return;
            }
            if (idle_running_) finish();
            start_next_index();
            return;
        }
        const auto handles = tracks_of(rows);
        if (handles.get_count() == 0) {
            append(L"Selected releases have no playable tracks; the log above says why.");
            return;
        }
        const auto manager = playlist_manager::get();
        auto playlist = manager->get_active_playlist();
        if (playlist == pfc::infinite_size) {
            playlist = manager->get_playlist_count() ? 0 : manager->create_playlist("Default", pfc::infinite_size, pfc::infinite_size);
            manager->set_active_playlist(playlist);
        }
        const auto first = manager->playlist_get_item_count(playlist);
        manager->playlist_clear_selection(playlist);
        manager->playlist_add_items(playlist, handles, pfc::bit_array_true());
        if (play) manager->playlist_execute_default_action(playlist, first);
        else manager->playlist_ensure_visible(playlist, first);
    }

    void drag_tracks(HWND list) {
        doujin::host_trace::emit("component.ui.search.drag.request");
        const auto handles = tracks_of(drag_rows_);
        if (handles.get_count() == 0) {
            doujin::host_trace::emit("component.ui.search.drag.no_tracks");
            append(L"Selected releases have no published tracks yet.");
            return;
        }
        auto data = ole_interaction::get()->create_dataobject(handles);
        if (!data.is_valid()) return;
        SendMessageW(list, WM_CANCELMODE, 0, 0);
        DWORD effect = DROPEFFECT_NONE;
        doujin::host_trace::emit("component.ui.search.drag.has_tracks");
        dragging_ = true;
        SHDoDragDrop(list, data.get_ptr(), nullptr, DROPEFFECT_COPY, &effect);
        dragging_ = false;
        if (effect == DROPEFFECT_COPY) doujin::host_trace::emit("component.ui.search.drag.drop_accepted");
        if (window_) apply_pending_results();
    }

    // Share Qobuz's side-button semantics: dispatch once on release and also
    // support drivers that send WM_APPCOMMAND instead of mouse messages.
    static bool handle_history_mouse(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_XBUTTONDOWN || message == WM_XBUTTONDBLCLK)
            return GET_XBUTTON_WPARAM(wp) == XBUTTON1 || GET_XBUTTON_WPARAM(wp) == XBUTTON2;
        int command = 0;
        if (message == WM_XBUTTONUP) {
            if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) command = id_back;
            if (GET_XBUTTON_WPARAM(wp) == XBUTTON2) command = id_forward;
        } else if (message == WM_APPCOMMAND) {
            if (GET_APPCOMMAND_LPARAM(lp) == APPCOMMAND_BROWSER_BACKWARD) command = id_back;
            if (GET_APPCOMMAND_LPARAM(lp) == APPCOMMAND_BROWSER_FORWARD) command = id_forward;
        }
        if (!command) return false;
        SendMessageW(dialog, WM_COMMAND, command, 0);
        return true;
    }

    static LRESULT CALLBACK history_input(HWND child, UINT message, WPARAM wp, LPARAM lp,
                                          UINT_PTR subclass, DWORD_PTR parent) {
        if (message == WM_NCDESTROY) RemoveWindowSubclass(child, history_input, subclass);
        if (handle_history_mouse(reinterpret_cast<HWND>(parent), message, wp, lp)) return TRUE;
        return DefSubclassProc(child, message, wp, lp);
    }

    static LRESULT CALLBACK result_input(HWND list, UINT msg, WPARAM wp, LPARAM lp,
                                          UINT_PTR subclass, DWORD_PTR reference) noexcept {
        auto self = reinterpret_cast<SearchDialog*>(reference);
        const auto keep_alive = self->weak_from_this().lock();
        if (!keep_alive) return DefSubclassProc(list, msg, wp, lp);
        try {
            if (msg == WM_PAINT) {  // paint-time statistics
                const auto began = std::chrono::steady_clock::now();
                const auto result = DefSubclassProc(list, msg, wp, lp);
                doujin::record_paint(GetDlgCtrlID(list) == id_grid ? 1 : 0, std::chrono::steady_clock::now() - began);
                return result;
            }
            if (handle_history_mouse(self->window_, msg, wp, lp)) return TRUE;
            if (msg == WM_GESTURENOTIFY) {
                GESTURECONFIG config{GID_ZOOM, GC_ZOOM, 0};
                SetGestureConfig(list, 0, 1, &config, sizeof config);
            }
            if (self->consume_zoom(msg, wp, lp)) return 0;
            if (msg == WM_CONTEXTMENU) {
                self->result_menu(list, lp);
                return 0;
            }
            if (GetDlgCtrlID(list) == id_grid) {
                if (msg == WM_MOUSEWHEEL && self->scroll_tiles(list, GET_WHEEL_DELTA_WPARAM(wp))) return 0;
                if (msg == WM_NCDESTROY) RemoveWindowSubclass(list, result_input, subclass);
                return DefSubclassProc(list, msg, wp, lp);
            }
            if (msg == WM_LBUTTONDOWN) {
                const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, lp);
                self->drag_armed_ = HIWORD(hit) == 0 && LOWORD(hit) < self->visible_.size();
                self->drag_origin_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                auto selected = self->selection();
                if ((wp & (MK_CONTROL | MK_SHIFT)) != 0 ||
                    std::find(selected.begin(), selected.end(), LOWORD(hit)) == selected.end())
                    selected.clear();
                self->drag_rows_ = selected;
                if (self->drag_rows_.empty() && self->drag_armed_) self->drag_rows_.push_back(LOWORD(hit));
                const auto result = DefSubclassProc(list, msg, wp, lp);
                self->drag_rows_ = selected.empty() ? self->selection() : std::move(selected);
                return result;
            }
            if (msg == WM_MOUSEMOVE && self->drag_armed_ && (wp & MK_LBUTTON) &&
                (std::abs(GET_X_LPARAM(lp) - self->drag_origin_.x) >= GetSystemMetrics(SM_CXDRAG) ||
                 std::abs(GET_Y_LPARAM(lp) - self->drag_origin_.y) >= GetSystemMetrics(SM_CYDRAG))) {
                self->drag_armed_ = false;
                self->drag_tracks(list);
                return 0;
            }
            if (msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED) {
                self->drag_armed_ = false;
                const auto result = DefSubclassProc(list, msg, wp, lp);
                if (self->window_) self->apply_pending_results();
                return result;
            }
            if (msg == WM_NCDESTROY) RemoveWindowSubclass(list, result_input, subclass);
        } catch (const std::exception& error) {
            if (self->window_) self->append(wide(error.what()));
        }
        return DefSubclassProc(list, msg, wp, lp);
    }

    void result_menu(HWND list, LPARAM at) {
        POINT point{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
        LRESULT item = LB_ERR;
        if (GetDlgCtrlID(list) == id_grid) {
            if (point.x == -1 && point.y == -1) {
                item = ListView_GetNextItem(list, -1, LVNI_FOCUSED);
                RECT tile{};
                if (item < 0 || !ListView_GetItemRect(list, item, &tile, LVIR_BOUNDS)) return;
                point = {tile.left + 12, tile.bottom};
                ClientToScreen(list, &point);
            } else {
                LVHITTESTINFO hit{};
                hit.pt = point;
                ScreenToClient(list, &hit.pt);
                item = ListView_HitTest(list, &hit);
            }
        } else if (point.x == -1 && point.y == -1) {
            item = SendMessageW(list, LB_GETCARETINDEX, 0, 0);
            RECT row{};
            if (item == LB_ERR || SendMessageW(list, LB_GETITEMRECT, item, reinterpret_cast<LPARAM>(&row)) == LB_ERR)
                return;
            point = {row.left + 12, row.bottom};
            ClientToScreen(list, &point);
        } else {
            auto client = point;
            ScreenToClient(list, &client);
            const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, MAKELPARAM(client.x, client.y));
            if (HIWORD(hit)) return;
            item = LOWORD(hit);
        }
        if (item < 0 || static_cast<std::size_t>(item) >= visible_.size()) return;
        const auto id = visible_row(item).id;
        // The menu acts on the selection when the clicked row is in it, else on that row.
        auto rows = selection();
        if (std::find(rows.begin(), rows.end(), item) == rows.end()) rows = {static_cast<int>(item)};
        const auto menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, 4, L"&Play now\tEnter");
        AppendMenuW(menu, MF_STRING, 5, L"&Add to current playlist");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 1, L"&Download archive to Downloads");
        AppendMenuW(menu, MF_STRING, 2, L"&Open release\tCtrl+Enter");
        AppendMenuW(menu, (!process_.value || idle_running_) ? MF_STRING : MF_GRAYED, 3, L"&Repair track metadata");
        const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                             point.x, point.y, 0, window_, nullptr);
        DestroyMenu(menu);
        if (!window_) return;
        if (selected == 4 || selected == 5) to_playlist(rows, selected == 4);
        if (selected == 2) open_release_url(id);
        if (selected == 3 && (!process_.value || idle_running_)) {
            if (idle_running_) finish();
            start_repair(id);
        }
        if (selected != 1) return;
        if (idle_running_) finish();
        if (process_.value) {
            download_queue_.push_back(id);
            append(L"Archive download queued for release " + id + L".");
            return;
        }
        start_download(id);
    }

    void start_repair(const std::wstring& id, const std::wstring& announcement = {}) {
        const auto cache = configured_path(cache_path, default_catalog);
        track_folder_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !track_folder_.is_absolute())
            throw std::runtime_error("Set full paths in Preferences → Tools → DoujinStyle.");
        append(announcement.empty() ? L"Rechecking archive headers for release " + id + L"…" : announcement);
        auto arguments = L" --repair-release " + quote_command_arg(id) +
            L" --output " + quote_command_arg(track_folder_.wstring()) +
            L" --art-cache " + quote_command_arg((profile_directory() / L"Artwork").wstring());
        launch_worker(cache, arguments, false);
        repairing_release_ = id;
    }

    void start_next_index() {
        auto id = std::move(index_queue_.front());
        index_queue_.erase(index_queue_.begin());
        start_repair(id, L"Indexing release " + id + L" first…");
    }

    // After the last queued release is indexed, the Play or Add that queued them goes ahead.
    bool continue_index_then_play() {
        if (!index_queue_.empty()) {
            start_next_index();
            return true;
        }
        if (index_then_ids_.empty()) return false;
        const auto ids = std::exchange(index_then_ids_, {});
        std::vector<int> rows;
        for (std::size_t index = 0; index < visible_.size(); ++index)
            if (std::find(ids.begin(), ids.end(), visible_row(index).id) != ids.end()) rows.push_back(static_cast<int>(index));
        to_playlist(rows, index_then_play_, false);
        return false;
    }

    void start_download(const std::wstring& id) {
        const auto cache = configured_path(cache_path, default_catalog);
        if (!cache.is_absolute()) throw std::runtime_error("Set a full catalog path in Preferences → Tools → DoujinStyle.");
        append(L"Resolving archive for release " + id + L"…");
        launch_worker(cache, L" --download-archive " + quote_command_arg(id) +
                      L" --output " + quote_command_arg(downloads_folder().wstring()), false);
    }

    void show_index(bool visible) {
        index_visible_ = visible;
        for (const int id : {id_list_view, id_art_view, id_results_label, id_release, id_play_now, id_add_playlist, id_refresh,
                             id_sort, id_sort_label, id_tag_filter, id_format_filter, id_tag_clear, id_format_clear, id_ready_filter})
            ShowWindow(GetDlgItem(window_, id), visible ? SW_HIDE : SW_SHOW);
        for (const int id : {id_index_contents, id_coverage_label, id_idle_layers, id_idle})
            ShowWindow(GetDlgItem(window_, id), visible ? SW_SHOW : SW_HIDE);
        for (std::size_t layer = 0; layer < layer_labels.size(); ++layer)
            ShowWindow(GetDlgItem(window_, first_layer + static_cast<int>(layer)), visible ? SW_SHOW : SW_HIDE);
        configure_source();
        update_filter_clear_buttons();
        show_results();
        layout();
        update_history_buttons();
    }

    void show_results() {
        ShowWindow(GetDlgItem(window_, id_results), !index_visible_ && view_ == list_view ? SW_SHOW : SW_HIDE);
        ShowWindow(GetDlgItem(window_, id_grid), !index_visible_ && view_ == album_art_view ? SW_SHOW : SW_HIDE);
        CheckDlgButton(window_, id_list_view, view_ == list_view ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(window_, id_art_view, view_ == album_art_view ? BST_CHECKED : BST_UNCHECKED);
        enable_result_actions(!index_visible_ && !selection().empty());
    }

    void load_recent() {
        const auto stored = wide(recent_queries.get().c_str());
        std::wstring_view rest(stored);
        while (!rest.empty() && recent_.size() < recent_limit) {
            const auto newline = rest.find(L'\n');
            auto query = trim(rest.substr(0, newline));
            if (!query.empty()) recent_.push_back(std::move(query));
            if (newline == rest.npos) break;
            rest.remove_prefix(newline + 1);
        }
    }

    void remember_query(std::wstring query) {
        std::erase_if(recent_, [&](const auto& item) { return same_text(item, query); });
        recent_.insert(recent_.begin(), std::move(query));
        if (recent_.size() > recent_limit) recent_.pop_back();
        std::string stored;
        for (const auto& item : recent_) stored += utf8(item) + "\n";
        recent_queries = stored.c_str();
        fill_suggestions();
    }

    void fill_suggestions(bool opening = false) {
        const auto combo = GetDlgItem(window_, id_query);
        if (filling_suggestions_ || (!opening && SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0))) return;
        const auto value = text_of(window_, id_query);
        const auto prefix = trim(value);
        const auto tags_only = matches_prefix(prefix, L"tag:");
        const auto tag_prefix = tags_only ? trim(std::wstring_view(prefix).substr(4)) : prefix;
        DWORD first = 0, last = 0;
        SendMessageW(query_edit_, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
        filling_suggestions_ = true;
        SendMessageW(combo, CB_RESETCONTENT, 0, 0);
        for (const auto& query : recent_) {
            if (matches_prefix(query, prefix))
                SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(query.c_str()));
        }
        if (tags_only || tag_prefix.size() >= 2) {
            unsigned count = 0;
            for (const auto& tag : tags_) {
                if (!matches_prefix(tag, tag_prefix)) continue;
                const auto query = L"tag: " + tag;
                if (std::any_of(recent_.begin(), recent_.end(), [&](const auto& item) {
                        return matches_prefix(item, prefix) && same_text(item, query);
                    })) continue;
                SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(query.c_str()));
                if (++count == 16) break;
            }
        }
        SetWindowTextW(combo, value.c_str());
        SendMessageW(query_edit_, EM_SETSEL, first, last);
        filling_suggestions_ = false;
    }

    void start_tag_suggestions() {
        if (tags_thread_.joinable()) return;
        try {
            const auto cache = configured_path(cache_path, default_catalog);
            if (!cache.is_absolute() || !fs::is_regular_file(cache)) return;
            tags_ready_.store(false);
            tags_thread_ = std::jthread([this, cache](const std::stop_token& stop) {
                doujin::thread_name::set("catalog-tags");
                try { tags_native_ = worker_catalog_read(cache, L"--catalog-tags", stop); } catch (const std::exception&) {}
                tags_ready_.store(true);
            });
            if (!SetTimer(window_, tags_timer, 100, nullptr)) clear_tags_worker();
        } catch (const std::exception&) {
            clear_tags_worker();
        }
    }

    void poll_tags() {
        if (!tags_ready_.load()) return;
        tags_thread_.join();
        if (tags_native_) {
            tags_.clear();
            for (const auto& tag : *tags_native_)
                if (std::all_of(tag.begin(), tag.end(), [](unsigned char byte) { return byte >= 32; }))
                    tags_.push_back(wide(tag));
            fill_suggestions();
        }
        clear_tags_worker();
    }

    void clear_tags_worker() {
        if (window_) KillTimer(window_, tags_timer);
        if (tags_thread_.joinable()) {
            tags_thread_.request_stop();
            tags_thread_.join();
        }
        tags_native_.reset();
    }

    void configure_source() {
        const bool query = !index_visible_ && source_ == SearchSource::query;
        for (const int id : {id_query, id_query_label, id_pages, id_pages_label, IDOK})
            ShowWindow(GetDlgItem(window_, id), query ? SW_SHOW : SW_HIDE);
        CheckDlgButton(window_, id_search_view, query ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(window_, id_month, !index_visible_ && source_ == SearchSource::month ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(window_, id_all_time, !index_visible_ && source_ == SearchSource::all_time ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(window_, id_index, index_visible_ ? BST_CHECKED : BST_UNCHECKED);
        SendMessageW(window_, DM_SETDEFID, query ? IDOK : 0, 0);
    }

    void clear_results() {
        SendDlgItemMessageW(window_, id_results, LB_RESETCONTENT, 0, 0);
        ListView_SetItemCountEx(GetDlgItem(window_, id_grid), 0, 0);
        if (tiles_) ImageList_RemoveAll(tiles_);
        slot_owner_.clear();
        slot_used_.clear();
        rows_.clear();
        visible_.clear();
        pending_results_ = 0;
        search_page_ = search_pages_ = 0;
        projection_dirty_ = false;
        facets_dirty_ = true;
        next_chart_ids_.clear();
        update_filter_options();
        SetDlgItemTextW(window_, id_log, L"");
        enable_result_actions(FALSE);
    }

    void apply_selection(const std::vector<int>& selected, int focused, int top = -1) {
        const auto grid = GetDlgItem(window_, id_grid);
        const auto list = GetDlgItem(window_, id_results);
        if (view_ == album_art_view) {
            ListView_SetItemState(grid, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
            for (const auto item : selected) ListView_SetItemState(grid, item, LVIS_SELECTED, LVIS_SELECTED);
            if (focused >= 0) {
                ListView_SetSelectionMark(grid, focused);
                ListView_SetItemState(grid, focused, LVIS_FOCUSED, LVIS_FOCUSED);
            }
            const int anchor = top >= 0 ? top : focused;
            if (anchor >= 0) ListView_EnsureVisible(grid, anchor, FALSE);
        } else {
            SendMessageW(list, LB_SETSEL, FALSE, -1);
            for (const auto item : selected) SendMessageW(list, LB_SETSEL, TRUE, item);
            if (focused >= 0) SendMessageW(list, LB_SETCARETINDEX, focused, FALSE);
            if (top >= 0) SendMessageW(list, LB_SETTOPINDEX, top, 0);
        }
    }

    int focused_result() const {
        if (visible_.empty()) return -1;
        return view_ == album_art_view ? ListView_GetNextItem(GetDlgItem(window_, id_grid), -1, LVNI_FOCUSED) :
            static_cast<int>(SendDlgItemMessageW(window_, id_results, LB_GETCARETINDEX, 0, 0));
    }

    void update_history_buttons() {
        const bool busy = process_.value && !idle_running_;
        EnableWindow(GetDlgItem(window_, id_back), index_visible_ || (!busy && !back_.empty()));
        EnableWindow(GetDlgItem(window_, id_forward), !index_visible_ && !busy && !forward_.empty());
        for (const auto id : {id_month, id_all_time}) EnableWindow(GetDlgItem(window_, id), !busy);
    }

    void save_visit(std::vector<SearchVisit>& history) {
        if (!location_) return;
        if (history.size() == history_limit) history.erase(history.begin());
        auto position = result_position();
        history.push_back({*location_, rows_, text_of(window_, id_log), result_filter_, std::move(position)});
    }

    void restore_visit(SearchVisit entry) {
        clear_results();
        location_ = std::move(entry.location);
        source_ = location_->source;
        track_folder_ = location_->track_folder;
        SetDlgItemTextW(window_, id_query, location_->query.c_str());
        fill_suggestions();
        SendDlgItemMessageW(window_, id_pages, CB_SETCURSEL, location_->pages, 0);  // NOLINT(bugprone-unchecked-optional-access): restore_visit sets it
        rows_ = std::move(entry.rows);
        for (auto& row : rows_) row.tile_image = I_IMAGENONE;
        result_filter_ = std::move(entry.filter);
        update_filter_options();
        project_results(entry.position);
        SetDlgItemTextW(window_, id_log, entry.log.c_str());
        SendDlgItemMessageW(window_, id_log, EM_SETSEL, static_cast<WPARAM>(-1), -1);
        SendDlgItemMessageW(window_, id_log, EM_SCROLLCARET, 0, 0);
        update_results_label();
        show_index(false);
        show_results();
        SetFocus(GetDlgItem(window_, view_ == list_view ? id_results : id_grid));
    }

    void navigate(bool forward) {
        if (index_visible_) {
            if (!forward) { show_index(false); SetFocus(GetDlgItem(window_, id_search_view)); }
            return;
        }
        if (process_.value && !idle_running_) return;
        auto& from = forward ? forward_ : back_;
        if (from.empty()) return;
        save_visit(forward ? back_ : forward_);
        auto entry = std::move(from.back());
        from.pop_back();
        restore_visit(std::move(entry));
    }

    void select_search() {
        if (source_ != SearchSource::query && !(process_.value && !idle_running_)) {
            const auto previous = std::find_if(back_.rbegin(), back_.rend(), [](const auto& entry) {
                return entry.location.source == SearchSource::query;
            });
            if (previous != back_.rend()) {
                auto entry = *previous;
                save_visit(back_);
                forward_.clear();
                restore_visit(std::move(entry));
            } else {
                save_visit(back_);
                forward_.clear();
                clear_results();
                location_ = SearchLocation{SearchSource::query, text_of(window_, id_query),
                    SendDlgItemMessageW(window_, id_pages, CB_GETCURSEL, 0, 0), track_folder_};
                source_ = SearchSource::query;
                update_results_label();
            }
        }
        show_index(false);
        if (source_ == SearchSource::query) SetFocus(query_edit_);
    }

    void select_view(int next) {
        if (next == view_) return;
        const auto selected = selection();
        const int focused = focused_result();
        view_ = next;
        wheel_delta_ = 0;
        pinch_distance_ = 0;
        result_view = view_;
        show_results();
        if (view_ == album_art_view) rebuild_tiles();
        apply_selection(selected, focused);
        show_results();
    }

    void select_index() {
        if (index_visible_) return;
        show_index(true);
        refresh_index();
    }

    void refresh_index() {
        if (index_thread_.joinable()) {
            index_refresh_pending_ = true;
            return;
        }
        const auto cache = configured_path(cache_path, default_catalog);
        if (!cache.is_absolute()) throw std::runtime_error("Set a full catalog path in Preferences → Tools → DoujinStyle.");
        if (!fs::exists(cache)) {
            SetDlgItemTextW(window_, id_index_contents, L"No catalog cache yet.");
            return;
        }
        if (index_text_.empty()) SetDlgItemTextW(window_, id_index_contents, L"Reading catalog coverage…");
        index_ready_.store(false);
        index_thread_ = std::jthread([this, cache](const std::stop_token& stop) {
            doujin::thread_name::set("catalog-status");
            try { index_native_ = worker_catalog_read(cache, L"--catalog-status", stop); } catch (const std::exception&) {}
            index_ready_.store(true);
        });
        if (!SetTimer(window_, index_timer, 100, nullptr)) {
            clear_index_worker();
            SetDlgItemTextW(window_, id_index_contents, L"Could not monitor the catalog reader.");
        }
    }

    void poll_index() {
        if (!index_ready_.load()) return;
        index_thread_.join();
        std::wstring report;
        if (index_native_) {
            for (const auto& line : *index_native_) report += wide(line) + L"\r\n";
        }
        if (report.empty()) report = L"Catalog status unavailable.\r\n";
        report += L"\r\n";
        for (const auto& line : doujin::archive_playback_stats.report()) report += wide(line) + L"\r\n";
        clear_index_worker();
        index_text_ = report.empty() ? L"Catalog status unavailable." : std::move(report);
        SetDlgItemTextW(window_, id_index_contents, index_text_.c_str());
        const bool refresh = std::exchange(index_refresh_pending_, false);
        if (refresh && index_visible_) refresh_index();
    }

    void clear_index_worker() {
        if (window_) KillTimer(window_, index_timer);
        if (index_thread_.joinable()) {
            index_thread_.request_stop();
            index_thread_.join();
        }
        index_native_.reset();
    }

    void report_error(const char* error) {
        if (GetDlgItem(window_, id_log)) {
            append(wide(error));
            finish();
        } else {
            MessageBoxW(window_, wide(error).c_str(), L"Search DoujinStyle", MB_OK | MB_ICONERROR);
            close();
        }
    }

    void start(SearchSource source = SearchSource::query) {
        if (process_.value && idle_running_) finish();
        if (process_.value) return;
        if (source == SearchSource::query && (index_visible_ || source_ != SearchSource::query)) return;
        auto query = trim(text_of(window_, id_query));
        if (source == SearchSource::query && (query.empty() || same_text(query, L"tag:"))) {
            SetFocus(query_edit_);
            return;
        }
        const auto cache = configured_path(cache_path, default_catalog);
        const auto output = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output.is_absolute())
            throw std::runtime_error("Set full paths in Preferences → Tools → DoujinStyle.");
        const auto pages = std::max<LRESULT>(0, SendDlgItemMessageW(window_, id_pages, CB_GETCURSEL, 0, 0));
        SearchLocation next{source, query, pages, output};
        if (location_ != next) {
            save_visit(back_);
            forward_.clear();
        }
        location_ = std::move(next);
        source_ = source;
        track_folder_ = output;
        result_filter_ = {};
        clear_results();
        update_results_label();
        show_index(false);
        const bool chart = source_ != SearchSource::query;
        append(chart ? L"Reading DoujinStyle's popular downloads…" : L"Searching DoujinStyle…");
        art_folder_ = profile_directory() / L"Artwork";
        auto arguments = L" --output " + quote_command_arg(output.wstring()) +
            L" --art-cache " + quote_command_arg(art_folder_.wstring()) + L" --result-rows";
        if (chart) arguments += source_ == SearchSource::month ? L" --popular month" : L" --popular all";
        else arguments += L" " + quote_command_arg(L"--query=" + query) + L" --pages " + std::wstring(std::array{L"all", L"1", L"5", L"20"}[std::clamp<std::size_t>(static_cast<std::size_t>(pages), 0, 3)]);
        if (IsDlgButtonChecked(window_, id_refresh) == BST_CHECKED) arguments += L" --refresh";
        launch_worker(cache, arguments, false);
        search_running_ = true;
        if (!chart) remember_query(std::move(query));
    }

    void start_idle() {
        if (process_.value) return;
        const auto cache = configured_path(cache_path, default_catalog);
        const auto output = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output.is_absolute())
            throw std::runtime_error("Set full paths in Preferences → Tools → DoujinStyle.");
        if (idle_layers.get() == 0) {
            show_index(true);
            append(L"Select at least one idle backfill layer.");
            return;
        }
        show_index(true);
        append(L"Checking idle backfill availability…");
        track_folder_ = output;
        auto arguments = L" --idle-backfill --idle-layers " + std::to_wstring(idle_layers.get()) +
            L" --output " + quote_command_arg(output.wstring()) +
            L" --art-cache " + quote_command_arg((profile_directory() / L"Artwork").wstring());
        if (join_bangumi.get()) arguments += L" --idle-catalog-signals";
        launch_worker(cache, arguments, true);
    }

    void launch_worker(const fs::path& cache, const std::wstring& arguments, bool idle) {
        if (charts_process_.value) charts_due_ = 0;
        clear_charts_worker();
        KillTimer(window_, charts_timer);
        launch_child(cache, arguments, job_, process_, read_, worker_);
        doujin::host_trace::emit(idle ? "component.ui.idle.worker.started" : "component.ui.search.worker.started");
        idle_running_ = idle;
        update_history_buttons();
        EnableWindow(GetDlgItem(window_, IDOK), idle);
        EnableWindow(GetDlgItem(window_, id_idle), FALSE);
        set_busy(true);
        if (!idle) SetFocus(GetDlgItem(window_, id_stop));
        if (!SetTimer(window_, poll_timer, 100, nullptr))
            throw std::runtime_error("Could not monitor the DoujinStyle search.");
    }

    void clear_charts_worker() {
        report_job(charts_job_, "charts");
        charts_job_.reset();
        charts_process_.reset();
        charts_read_.reset();
        charts_worker_.clear();
        charts_pending_.clear();
    }

    void poll_charts() {
        if (process_.value) return;
        if (!charts_process_.value) {
            try {
                const auto cache = configured_path(cache_path, default_catalog);
                charts_catalog_ = cache;
                charts_output_ = configured_path(export_path, default_output);
                if (!cache.is_absolute() || !charts_output_.is_absolute()) {
                    KillTimer(window_, charts_timer);
                    return;
                }
                const auto artwork = profile_directory() / L"Artwork";
                const auto arguments = L" --prefetch-charts --result-rows --output " +
                    quote_command_arg(charts_output_.wstring()) + L" --art-cache " + quote_command_arg(artwork.wstring());
                launch_child(cache, arguments, charts_job_, charts_process_, charts_read_, charts_worker_, true);
                SetTimer(window_, charts_timer, charts_poll_delay, nullptr);
            } catch (const std::exception& error) {
                console::print((std::string("DoujinStyle chart prefetch: ") + error.what()).c_str());
                clear_charts_worker();
                SetTimer(window_, charts_timer, charts_recheck_delay, nullptr);
            }
            return;
        }
        charts_pending_ += read_child_output(charts_read_.value);
        std::size_t consumed = 0;
        for (auto newline = charts_pending_.find('\n'); newline != charts_pending_.npos;
             newline = charts_pending_.find('\n', consumed)) {
            auto line = std::string_view(charts_pending_).substr(consumed, newline - consumed);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (line == "\x17") apply_site_icon();
            if (charts_catalog_ == configured_path(cache_path, default_catalog) &&
                (line.starts_with('\x1e') || line.starts_with('\x1d'))) accept_line(line, true);
            if (line.starts_with('\x19') || line.starts_with('\x1c')) {
                const bool updated = line.front() == '\x19';
                line.remove_prefix(1);
                const auto tab = line.find('\t');
                if (tab != line.npos && valid_id(line.substr(0, tab)) &&
                    doujin::release_id_from_reference_path(line.substr(tab + 1)) == line.substr(0, tab)) {
                    if (updated) charts_updated_.push_back(wide(line.substr(tab + 1)));
                    if (charts_output_ == track_folder_) accept_track(line);
                }
            }
            if (line.starts_with("Search stopped:") || line.starts_with("Chart prefetch could not refresh"))
                console::print(("DoujinStyle chart prefetch: " + std::string(line)).c_str());
            consumed = newline + 1;
        }
        charts_pending_.erase(0, consumed);
        apply_pending_results();
        auto updated = std::move(charts_updated_);
        charts_updated_.clear();
        reload_updated_tracks(updated, charts_output_);
        if (WaitForSingleObject(charts_process_.value, 0) != WAIT_OBJECT_0) return;
        DWORD available = 0;
        if (PeekNamedPipe(charts_read_.value, nullptr, 0, nullptr, &available, nullptr) && available) return;
        clear_charts_worker();
        charts_due_ = GetTickCount64() + charts_recheck_delay;
        SetTimer(window_, charts_timer, charts_recheck_delay, nullptr);
    }

    void poll() {
        // Timed as Search updates in the Paint statistics.
        const auto began = std::chrono::steady_clock::now();
        pending_ += read_child_output(read_.value);
        std::size_t start = 0;
        for (auto next = pending_.find('\n', start); next != pending_.npos; next = pending_.find('\n', start)) {
            accept_line(std::string_view(pending_).substr(start, next - start));
            start = next + 1;
        }
        pending_.erase(0, start);
        apply_pending_results();
        if (start) doujin::record_paint(3, std::chrono::steady_clock::now() - began);
        bool exited = WaitForSingleObject(process_.value, 0) == WAIT_OBJECT_0;
        if (!exited) return;
        DWORD available = 0;
        if (PeekNamedPipe(read_.value, nullptr, 0, nullptr, &available, nullptr) && available) return;
        if (!pending_.empty()) accept_line(pending_);
        apply_pending_results();
        DWORD exit_code = 1;
        GetExitCodeProcess(process_.value, &exit_code);
        doujin::host_trace::emit("component.ui.search.worker.exited");
        const auto repaired = repairing_release_;
        const bool refresh_tags = idle_running_ || search_running_;
        auto updated = std::move(updated_tracks_);
        if (exit_code == 0 && !repaired.empty()) {
            const auto row = find_row(repaired);
            if (row != rows_.end()) updated.insert(updated.end(), row->tracks.begin(), row->tracks.end());
            CatalogLookupQueue::get().signal(utf8(repaired), 4);
        }
        finish();
        if (refresh_tags) start_tag_suggestions();
        if (index_visible_) refresh_index();
        reload_updated_tracks(updated);
        if (continue_index_then_play()) return;
        if (!download_queue_.empty()) {
            auto id = std::move(download_queue_.front());
            download_queue_.erase(download_queue_.begin());
            start_download(id);
            return;
        }
    }

    void clear_worker() {
        report_job(job_, "search");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 200);
        process_.reset();
        read_.reset();
        worker_.clear();
        pending_.clear();
        updated_tracks_.clear();
    }

    void finish() {
        const bool was_idle = idle_running_;
        idle_running_ = false;
        search_page_ = search_pages_ = 0;
        if (std::exchange(search_running_, false)) {
            next_chart_ids_.clear();
            projection_dirty_ = true;
            append(cover_memory());
        }
        apply_pending_results();
        repairing_release_.clear();
        KillTimer(window_, poll_timer);
        clear_worker();
        const auto now = GetTickCount64();
        const auto delay = charts_due_ > now ? static_cast<UINT>(charts_due_ - now) : charts_start_delay;
        SetTimer(window_, charts_timer, delay, nullptr);
        EnableWindow(GetDlgItem(window_, IDOK), TRUE);
        EnableWindow(GetDlgItem(window_, id_idle), TRUE);
        set_busy(false);
        update_history_buttons();
        if (!was_idle) SetFocus(index_visible_ ? GetDlgItem(window_, id_index) :
            source_ == SearchSource::query ? query_edit_ :
                GetDlgItem(window_, source_ == SearchSource::month ? id_month : id_all_time));
    }

    void reload_updated_tracks(std::vector<std::wstring>& names, const fs::path& root) {
        if (names.empty()) return;
        std::sort(names.begin(), names.end());
        names.erase(std::unique(names.begin(), names.end()), names.end());
        metadb_handle_list tracks;
        for (const auto& name : names) {
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((root / name).wstring()).c_str(), path);
            tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
        }
        metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, window_,
                                            metadb_io_v2::op_flag_silent, nullptr);
    }

    void reload_updated_tracks(std::vector<std::wstring>& names) {
        reload_updated_tracks(names, track_folder_);
    }

    bool pretranslate_message(MSG* msg) override {
        if (!window_ || (msg->hwnd != window_ && !IsChild(window_, msg->hwnd))) return false;
        // Ctrl+A selects everything where the focus is (owner, 2026-12-04: "We can't select all
        // inside of the search results"): every result row or tile, or all of a text field.
        if (msg->message == WM_KEYDOWN && msg->wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) &&
            !(GetKeyState(VK_MENU) & 0x8000) && !(GetKeyState(VK_SHIFT) & 0x8000)) {
            const auto results = GetDlgItem(window_, id_results), grid = GetDlgItem(window_, id_grid);
            if (msg->hwnd == results) {
                SendMessageW(results, LB_SETSEL, TRUE, -1);
                SendMessageW(window_, WM_COMMAND, MAKEWPARAM(id_results, LBN_SELCHANGE), reinterpret_cast<LPARAM>(results));
                return true;
            }
            if (msg->hwnd == grid) {
                ListView_SetItemState(grid, -1, LVIS_SELECTED, LVIS_SELECTED);
                return true;
            }
            if (msg->hwnd == query_edit_ || msg->hwnd == GetDlgItem(window_, id_log) ||
                msg->hwnd == GetDlgItem(window_, id_index_contents)) {
                SendMessageW(msg->hwnd, EM_SETSEL, 0, -1);
                return true;
            }
        }
        if (!index_visible_ && msg->message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000)) {
            const auto key = msg->wParam;
            if (key == '0' || key == VK_NUMPAD0) {
                (view_ == list_view ? list_zoom : album_zoom) = 100;
                if (view_ == list_view) update_row_height();
                else rebuild_tiles();
                return true;
            }
            if (key == VK_ADD || key == VK_OEM_PLUS || key == VK_SUBTRACT || key == VK_OEM_MINUS) {
                zoom(key == VK_ADD || key == VK_OEM_PLUS ? 1 : -1);
                return true;
            }
        }
        if ((msg->message == WM_SYSKEYDOWN && (msg->wParam == VK_LEFT || msg->wParam == VK_RIGHT)
             && (msg->lParam & (1L << 29))) ||
            (msg->message == WM_KEYDOWN && (msg->wParam == VK_BROWSER_BACK || msg->wParam == VK_BROWSER_FORWARD))) {
            const bool forward = msg->wParam == VK_RIGHT || msg->wParam == VK_BROWSER_FORWARD;
            if (!(msg->lParam & (1L << 30))) SendMessageW(window_, WM_COMMAND, forward ? id_forward : id_back, 0);
            return true;
        }
        if (msg->hwnd == query_edit_ && msg->message == WM_KEYDOWN && msg->wParam == VK_DOWN &&
            !SendDlgItemMessageW(window_, id_query, CB_GETDROPPEDSTATE, 0, 0)) {
            SendDlgItemMessageW(window_, id_query, CB_SHOWDROPDOWN, TRUE, 0);
            return true;
        }
        if ((msg->hwnd == GetDlgItem(window_, id_results) || msg->hwnd == GetDlgItem(window_, id_grid)) &&
            msg->message == WM_KEYDOWN && msg->wParam == VK_RETURN) {
            SendMessageW(window_, WM_COMMAND, GetKeyState(VK_CONTROL) < 0 ? id_release : id_play_now, 0);
            return true;
        }
        return IsDialogMessageW(window_, msg) != FALSE;
    }

    INT_PTR message(UINT message, WPARAM wp, LPARAM lp) {
        switch (message) {
        case WM_INITDIALOG: init(); return FALSE;
        case WM_CTLCOLOREDIT: case WM_CTLCOLORSTATIC: case WM_CTLCOLORDLG: case WM_CTLCOLORLISTBOX:
            return control_colors(message, reinterpret_cast<HDC>(wp), reinterpret_cast<HWND>(lp));
        case WM_MEASUREITEM:
            if (wp == id_results && lp) {
                reinterpret_cast<MEASUREITEMSTRUCT*>(lp)->itemHeight = row_text_height_ * 2 + 12;
                return TRUE;
            }
            break;
        case WM_DRAWITEM:
            if (wp == id_results && lp) {
                draw_result(*reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
                return TRUE;
            }
            break;
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) layout();
            return TRUE;
        case WM_GETMINMAXINFO: {
            RECT minimum{0, 0, 400, 314};
            MapDialogRect(window_, &minimum);
            AdjustWindowRectEx(&minimum, GetWindowLongW(window_, GWL_STYLE), FALSE, GetWindowLongW(window_, GWL_EXSTYLE));
            auto& metrics = *reinterpret_cast<MINMAXINFO*>(lp);
            metrics.ptMinTrackSize = {minimum.right - minimum.left, minimum.bottom - minimum.top};
            return TRUE;
        }
        case WM_SETTINGCHANGE:
            if (theme_registered_) apply_palette();
            break;
        case WM_NOTIFY: {
            const auto* notice = reinterpret_cast<NMHDR*>(lp);
            if (!notice || notice->idFrom != id_grid) break;
            const auto grid = notice->hwndFrom;
            if (notice->code == LVN_ITEMCHANGED && !index_visible_ && view_ == album_art_view) {
                const auto* change = reinterpret_cast<const NMLISTVIEW*>(lp);
                if ((change->uChanged & LVIF_STATE) && ((change->uOldState ^ change->uNewState) & LVIS_SELECTED))
                    doujin::host_trace::emit("component.ui.search.selection.changed");
                enable_result_actions(ListView_GetSelectedCount(grid) > 0);
            } else if (notice->code == LVN_GETDISPINFOW) {
                auto& item = reinterpret_cast<NMLVDISPINFOW*>(lp)->item;
                if (item.iItem >= 0 && static_cast<std::size_t>(item.iItem) < visible_.size()) {
                    auto& row = visible_row(item.iItem);
                    if ((item.mask & LVIF_TEXT) && item.pszText && item.cchTextMax > 0 &&
                        !lstrcpynW(item.pszText, tile_label(row).c_str(), item.cchTextMax))
                        item.pszText[0] = L'\0';
                    if (item.mask & LVIF_IMAGE) item.iImage = tile_slot(row);
                }
            } else if (notice->code == LVN_ODFINDITEMW) {
                const auto* find = reinterpret_cast<const NMLVFINDITEMW*>(lp);
                LRESULT found = -1;
                if ((find->lvfi.flags & (LVFI_STRING | LVFI_PARTIAL)) && find->lvfi.psz && !visible_.empty()) {
                    const std::wstring_view typed(find->lvfi.psz);
                    const auto count = visible_.size();
                    const auto start = find->iStart >= 0 ? static_cast<std::size_t>(find->iStart) % count : 0;
                    for (std::size_t step = 0; step < count && found < 0; ++step) {
                        const auto at = (start + step) % count;
                        const auto& title = visible_row(at).title;
                        if (title.size() >= typed.size() &&
                            CompareStringOrdinal(title.data(), static_cast<int>(typed.size()), typed.data(),
                                                 static_cast<int>(typed.size()), TRUE) == CSTR_EQUAL)
                            found = static_cast<LRESULT>(at);
                    }
                }
                SetWindowLongPtrW(window_, DWLP_MSGRESULT, found);
                return TRUE;
            } else if (notice->code == LVN_BEGINDRAG) {
                drag_rows_ = selection();
                drag_tracks(grid);
            } else if (notice->code == NM_DBLCLK) {
                to_playlist(selection(), true);
            } else if (notice->code == LVN_GETINFOTIPW) {
                const auto* note = reinterpret_cast<NMLVGETINFOTIPW*>(lp);
                if (note->iItem >= 0 && static_cast<std::size_t>(note->iItem) < visible_.size() && note->cchTextMax > 0) {
                    const auto& row = visible_row(note->iItem);
                    auto text = row.title + L"\n" + row.artist +
                        (row.rank.empty() ? L"" : L"\n" + row.rank) + (row.tags.empty() ? L"" : L"\n" + row.tags);
                    if (doujin::match_result(row, result_filter_, search_running_, compare_text) ==
                        doujin::FilterMatch::pending) text += L"\nChecking metadata or track availability";
                    if (note->pszText && note->cchTextMax > 0 && !lstrcpynW(note->pszText, text.c_str(), note->cchTextMax))
                        note->pszText[0] = L'\0';
                }
            }
            break;
        }
        case cover_ready_message: take_covers(); return TRUE;
        case WM_TIMER:
            if (wp == poll_timer && process_.value) poll();
            if (wp == tags_timer && tags_thread_.joinable()) poll_tags();
            if (wp == index_timer && index_thread_.joinable()) poll_index();
            if (wp == charts_timer) poll_charts();
            return TRUE;
        case WM_APPCOMMAND: case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: case WM_XBUTTONUP:
            return handle_history_mouse(window_, message, wp, lp) ? TRUE : FALSE;
        case WM_CLOSE: close(); return TRUE;
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) { start(); return TRUE; }
            if (LOWORD(wp) == id_idle) { start_idle(); return TRUE; }
            if (LOWORD(wp) == id_index) { select_index(); return TRUE; }
            if (LOWORD(wp) == id_search_view) { select_search(); return TRUE; }
            if (LOWORD(wp) >= first_layer && LOWORD(wp) < first_layer + layer_labels.size() && HIWORD(wp) == BN_CLICKED) {
                int mask = 0;
                for (std::size_t layer = 0; layer < layer_labels.size(); ++layer)
                    if (IsDlgButtonChecked(window_, first_layer + static_cast<int>(layer)) == BST_CHECKED) mask |= 1 << layer;
                idle_layers = mask;
                return TRUE;
            }
            if ((LOWORD(wp) == id_tag_clear || LOWORD(wp) == id_format_clear) && HIWORD(wp) == BN_CLICKED) {
                const auto combo = LOWORD(wp) == id_tag_clear ? id_tag_filter : id_format_filter;
                SendDlgItemMessageW(window_, combo, CB_SETCURSEL, 0, 0);
                apply_filters();
                return TRUE;
            }
            if ((LOWORD(wp) == id_sort || LOWORD(wp) == id_tag_filter || LOWORD(wp) == id_format_filter) &&
                HIWORD(wp) == CBN_SELCHANGE) {
                apply_filters();
                return TRUE;
            }
            if ((LOWORD(wp) == id_tag_filter || LOWORD(wp) == id_format_filter) && HIWORD(wp) == CBN_CLOSEUP) {
                apply_pending_results();
                return TRUE;
            }
            if (LOWORD(wp) == id_ready_filter && HIWORD(wp) == BN_CLICKED) {
                apply_filters();
                return TRUE;
            }
            if (LOWORD(wp) == id_list_view) { select_view(list_view); return TRUE; }
            if (LOWORD(wp) == id_art_view) { select_view(album_art_view); return TRUE; }
            if (LOWORD(wp) == id_month) { start(SearchSource::month); return TRUE; }
            if (LOWORD(wp) == id_all_time) { start(SearchSource::all_time); return TRUE; }
            if (LOWORD(wp) == id_back || LOWORD(wp) == id_forward) {
                navigate(LOWORD(wp) == id_forward);
                return TRUE;
            }
            if (LOWORD(wp) == id_query && HIWORD(wp) == CBN_DROPDOWN) {
                fill_suggestions(true);
                return TRUE;
            }
            if (LOWORD(wp) == id_release) {
                open_release();
                return TRUE;
            }
            if (LOWORD(wp) == id_play_now || LOWORD(wp) == id_add_playlist ||
                (LOWORD(wp) == id_results && HIWORD(wp) == LBN_DBLCLK)) {
                to_playlist(selection(), LOWORD(wp) != id_add_playlist);
                return TRUE;
            }
            if (LOWORD(wp) == id_results && HIWORD(wp) == LBN_SELCHANGE) {
                doujin::host_trace::emit("component.ui.search.selection.changed");
                const auto list = GetDlgItem(window_, id_results);
                enable_result_actions(SendMessageW(list, LB_GETSELCOUNT, 0, 0) > 0);
                InvalidateRect(list, nullptr, FALSE);
                return TRUE;
            }
            if (LOWORD(wp) == id_stop) {
                download_queue_.clear();
                finish();
                append(L"Stopped. Saved results remain in the catalog.");
                return TRUE;
            }
            if (LOWORD(wp) == IDCANCEL) { close(); return TRUE; }
            if (LOWORD(wp) == id_activity && HIWORD(wp) == BN_CLICKED) { toggle_activity(); return TRUE; }
            break;
        case WM_NCDESTROY:
            if (filter_registered_) {
                message_loop::get()->remove_message_filter(this);
                filter_registered_ = false;
            }
            if (theme_registered_) {
                ui_config_->remove_callback(this);
                theme_registered_ = false;
            }
            clear_tags_worker();
            clear_index_worker();
            KillTimer(window_, charts_timer);
            clear_charts_worker();
            index_refresh_pending_ = false;
            window_ = nullptr;
            clear_worker();
            break;
        }
        return FALSE;
    }

    HWND window_ = nullptr;
    ui_config_manager::ptr ui_config_;
    fb2k::CCoreDarkModeHooks dark_hooks_;
    bool theme_registered_ = false, filter_registered_ = false;
    bool idle_running_ = false, search_running_ = false;
    bool index_visible_ = false, index_refresh_pending_ = false;
    bool drag_armed_ = false, dragging_ = false;
    int view_ = list_view, cover_pixels_ = 144, tile_pixels_ = 108, dpi_ = 96, wheel_delta_ = 0, tile_wheel_ = 0;
    double pinch_distance_ = 0;
    SearchSource source_ = SearchSource::query;
    std::optional<SearchLocation> location_;
    std::vector<SearchVisit> back_, forward_;
    HWND query_edit_ = nullptr;
    std::vector<std::wstring> recent_, tags_;
    bool filling_suggestions_ = false;
    std::optional<std::vector<std::string>> tags_native_;
    std::atomic_bool tags_ready_ = false;
    std::jthread tags_thread_;
    std::optional<std::vector<std::string>> index_native_;
    std::atomic_bool index_ready_ = false;
    std::jthread index_thread_;
    HIMAGELIST tiles_ = nullptr;
    HBRUSH background_ = nullptr, surface_ = nullptr, accent_brush_ = nullptr;
    HFONT body_font_ = nullptr, list_font_ = nullptr, bold_font_ = nullptr;
    COLORREF canvas_ = 0, surface_color_ = 0, text_ = 0, muted_ = 0, accent_ = 0;
    COLORREF selected_ = 0, selected_text_ = 0;
    LONG row_padding_ = 6, row_text_height_ = 14, cover_size_ = 42;
    POINT drag_origin_{};
    std::vector<int> drag_rows_;
    std::vector<PlacedControl> controls_;
    static constexpr int activity_height = 50;  // the log's height when open (dialog units)
    bool activity_open_ = false, busy_ = false, unseen_ = false;
    std::vector<ReleaseRow> rows_;
    std::vector<std::size_t> visible_;
    std::vector<std::wstring> next_chart_ids_;
    doujin::ResultFilter result_filter_;
    std::size_t pending_results_ = 0;
    std::size_t search_page_ = 0, search_pages_ = 0;  // page progress while a search fetches
    bool projection_dirty_ = false, facets_dirty_ = false;
    std::vector<std::wstring> download_queue_;
    std::vector<std::wstring> index_queue_, index_then_ids_;
    bool index_then_play_ = false;
    Handle job_, process_, read_;
    Handle charts_job_, charts_process_, charts_read_;
    fs::path worker_, art_folder_, track_folder_;
    fs::path charts_worker_, charts_output_, charts_catalog_;
    ULONGLONG charts_due_ = 0;
    std::string charts_pending_;
    std::vector<std::wstring> charts_updated_;
    pfc::com_ptr_t<IWICImagingFactory> wic_;
    CoverDecoder covers_;  // covers decoded off the window's thread
    static constexpr std::size_t tile_slots = 256;
    std::vector<std::wstring> slot_owner_;
    std::vector<std::uint64_t> slot_used_;
    std::uint64_t slot_clock_ = 0;
    std::string pending_;
    std::wstring index_text_;
    std::wstring repairing_release_;
    std::vector<std::wstring> updated_tracks_;
};

std::shared_ptr<SearchDialog> search_dialog;

void open_index_status(HWND owner) {
    if (!search_dialog || !search_dialog->is_open()) search_dialog = std::make_shared<SearchDialog>();
    search_dialog->open_status(owner);
}

class SearchShutdown : public initquit {
    void on_init() override {
        const doujin::StartupWork counted;
        if(doujin::live_smoke_enabled()) return; // isolated live playback, no background joins
        observer_ = std::make_unique<CatalogPlaylistObserver>();
        configure_catalog_queue();
    }
    void on_quit() override {
        observer_.reset();
        CatalogLookupQueue::get().shutdown();
        SeekHealQueue::get().shutdown();
        ReleaseHealQueue::get().shutdown();
        if (search_dialog) search_dialog->close();
        search_dialog.reset();
    }
    std::unique_ptr<CatalogPlaylistObserver> observer_;
};

initquit_factory_t<SearchShutdown> search_shutdown;

class SearchMenu : public mainmenu_commands {
    t_uint32 get_command_count() override { return 1; }
    GUID get_command(t_uint32) override {
        return {0x849de867, 0x91bb, 0x4d86, {0x9c,0x1a,0x32,0xf9,0x88,0x44,0xf0,0xd8}};
    }
    void get_name(t_uint32, pfc::string_base& out) override { out = doujin::menu_label::search.data(); }
    bool get_description(t_uint32, pfc::string_base& out) override {
        out = "Search DoujinStyle, cache results, and index a bounded batch of archives.";
        return true;
    }
    GUID get_parent() override { return mainmenu_groups::library; }
    void execute(t_uint32, service_ptr_t<service_base>) override {
        try {
            if (!search_dialog || !search_dialog->is_open()) search_dialog = std::make_shared<SearchDialog>();
            search_dialog->open();
        }
        catch (const std::exception& e) { popup_message::g_show(e.what(), "Search DoujinStyle"); }
    }
};

mainmenu_commands_factory_t<SearchMenu> search_menu;
}

void doujin_lookup_on_playback(std::string id) {
    if(!doujin::live_smoke_enabled()) CatalogLookupQueue::get().signal(std::move(id));
}

// Main thread only (posted by playback): a disc image's saved seek map for the catalog.
void doujin_heal_release(std::string release) {
    if (doujin::live_smoke_enabled()) return;
    ReleaseHealQueue::get().signal(std::move(release));
}

void doujin_heal_seek_map(std::string release, std::wstring map, std::string url, std::string member,
                          std::uint32_t crc, std::uint64_t size, std::size_t points) {
    if (doujin::live_smoke_enabled()) return;
    SeekHealQueue::get().signal({std::move(release), fs::path(std::move(map)), std::move(url), std::move(member), crc,
                                 size, points});
}
