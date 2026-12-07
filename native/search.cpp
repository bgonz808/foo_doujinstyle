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
                name(doujin::stats::storage_names, row.storage), name(doujin::stats::format_names, row.format),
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
        const auto url = L"https://doujinstyle.com/?p=page&type=1&id=" + wide(id);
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
                    in_small([&] { write(h / 2, y, wide(row.summary), palette.muted); });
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
        TTTOOLINFOW info{sizeof info};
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
        TTTOOLINFOW info{sizeof info};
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
            }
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
        SHSTOCKICONINFO folder{sizeof folder};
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
            TTTOOLINFOW info{sizeof info};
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
            const auto child = make_control(window_, L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, id,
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
    bool ready_ = false, failed_ = false;
    preferences_page_callback::ptr callback_;
    fb2k::CCoreDarkModeHooks hooks_;
};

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

// The catalog worker ships beside this DLL (#179). Per-run copies older versions wrote to the profile are swept once.
fs::path catalog_worker(const fs::path& profile) {
    fs::create_directories(profile);
    static std::once_flag swept;
    std::call_once(swept, [&] {
        std::error_code error;
        for (fs::directory_iterator it(profile, error), end; !error && it != end; it.increment(error)) {
            const auto name = it->path().filename().wstring();
            if (name.starts_with(L"djs") && (name.ends_with(L".exe") || name.ends_with(L".tmp")))
                DeleteFileW(it->path().c_str());
        }
    });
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

class CatalogLookupQueue {
public:
    static CatalogLookupQueue& get() {
        static CatalogLookupQueue queue;
        return queue;
    }

    void configure() {
        stop();
        if (!join_bangumi.get()) return;
        scanning_ = true;
        playlist_ = item_ = 0;
        arm();
    }

    // Discovery can be followed by stronger evidence when the ZIP is indexed.
    void signal(std::string id, unsigned strength = 1) {
        if (closed_ || !join_bangumi.get() || id.empty() || id.size() > 16 ||
            id.find_first_not_of("0123456789") != id.npos) return;
        if (const auto active = active_.find(id); active != active_.end() && strength <= active->second) return;
        if (const auto prior = memo_.find(id); prior != memo_.end() && strength <= prior->second.strength &&
            GetTickCount64() - prior->second.at < 120000) return;
        const auto [next, created] = pending_.try_emplace(std::move(id), strength);
        if (!created) next->second = std::max(next->second, strength);
        arm();
    }

    void signal_track(const metadb_handle_ptr& track) {
        if (track.is_valid() && join_bangumi.get()) signal(doujin::release_id_from_filename(track->get_path()));
    }

    void stop() {
        disarm();
        clear_child();
        pending_.clear();
        memo_.clear();
        scanning_ = false;
    }

    void shutdown() { closed_ = true; stop(); }

private:
    struct Completed { unsigned strength; ULONGLONG at; };

    void arm() {
        if (!timer_) timer_ = SetTimer(nullptr, 0, 150, tick);
    }

    void disarm() {
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
    }

    static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) noexcept {
        auto& queue = get();
        try { queue.run(); }
        catch (const std::exception& error) {
            console::print((std::string("DoujinStyle: background catalog lookup unavailable: ") + error.what()).c_str());
            queue.stop();
        } catch (...) {
            queue.stop();
        }
    }

    void scan_playlists() {
        const auto manager = playlist_manager::get();
        for (unsigned work = 0; work < 512 && pending_.size() < 128; ++work) {
            if (playlist_ >= manager->get_playlist_count()) {
                scanning_ = false;
                return;
            }
            if (item_ >= manager->playlist_get_item_count(playlist_)) {
                ++playlist_;
                item_ = 0;
                continue;
            }
            signal_track(manager->playlist_get_item_handle(playlist_, item_++));
        }
    }

    void run() {
        if (!join_bangumi.get()) {
            stop();
            return;
        }
        if (scanning_) scan_playlists();
        if (process_.value) {
            output_text_ += read_child_output(reader_.value);
            if (WaitForSingleObject(process_.value, 0) != WAIT_OBJECT_0) return;
            output_text_ += read_child_output(reader_.value);
            publish_results();
            for (const auto& [id, strength] : active_) memo_[id] = {strength, GetTickCount64()};
            clear_child();
        }
        if (pending_.empty()) {
            if (!scanning_) disarm();
            return;
        }
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) {
            stop();
            return;
        }
        const auto profile = profile_directory();
        worker_ = catalog_worker(profile);
        std::wstring command = quote_command_arg(worker_.wstring()) + L" --bangumi " +
            quote_command_arg(cache.wstring()) + L" " + quote_command_arg(output_.wstring());
        while (!pending_.empty() && active_.size() < 6) {
            auto entry = pending_.extract(pending_.begin());
            command += L" " + wide(entry.key());
            active_.insert(std::move(entry));
        }
        // Deferred off the playback callback and independent of the Search dialog.
        launch_process(worker_, profile, std::move(command), job_, process_, reader_, true);
    }

    void publish_results() {
        std::string_view all(output_text_);
        metadb_handle_list tracks;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19')) {
                if (!line.empty()) console::print((std::string("DoujinStyle: ") + std::string(line)).c_str());
                continue;
            }
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (!active_.contains(std::string(id)) || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
        }
        if (tracks.get_count())
            metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                                metadb_io_v2::op_flag_silent, nullptr);
    }

    void clear_child() {
        report_job(job_, "lookup");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 100);
        process_.reset();
        reader_.reset();
        worker_.clear();
        active_.clear();
        output_text_.clear();
    }

    UINT_PTR timer_ = 0;
    bool scanning_ = false, closed_ = false;
    t_size playlist_ = 0, item_ = 0;
    std::map<std::string, unsigned> pending_, active_;
    std::unordered_map<std::string, Completed> memo_;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};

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

class SeekHealQueue {
public:
    static SeekHealQueue& get() {
        static SeekHealQueue queue;
        return queue;
    }

    void signal(SeekHeal heal) {
        if (closed_ || heal.release.empty() || heal.release.size() > 16 ||
            heal.release.find_first_not_of("0123456789") != heal.release.npos || heal.url.empty() ||
            heal.member.empty() || heal.map.empty() || !heal.points)
            return;
        auto key = utf8(heal.map.wstring());
        if (const auto healed = healed_.find(key); healed != healed_.end() && healed->second == heal.points) return;
        settle_.signal(std::move(key), std::move(heal), std::chrono::steady_clock::now());
        arm();
    }

    void shutdown() {
        closed_ = true;
        disarm();
        settle_.clear();
        clear_child();
    }

private:
    void arm() {
        if (!timer_) timer_ = SetTimer(nullptr, 0, 500, tick);
    }

    void disarm() {
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
    }

    static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) noexcept {
        auto& queue = get();
        try { queue.run(); }
        catch (const std::exception& error) {
            console::print((std::string("DoujinStyle: reference heal unavailable: ") + error.what()).c_str());
            queue.clear_child();
        } catch (...) {
            queue.clear_child();
        }
    }

    void run() {
        if (process_.value) {
            output_text_ += read_child_output(reader_.value);
            if (WaitForSingleObject(process_.value, 0) != WAIT_OBJECT_0) return;
            output_text_ += read_child_output(reader_.value);
            DWORD code = 1;
            if (!GetExitCodeProcess(process_.value, &code)) code = 1;
            finish(code == 0);
            clear_child();
        }
        if (settle_.empty()) {
            disarm();
            return;
        }
        auto heal = settle_.take(std::chrono::steady_clock::now());
        if (!heal) return;
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) return;
        const auto profile = profile_directory();
        worker_ = catalog_worker(profile);
        current_ = std::move(*heal);
        std::wstring command = quote_command_arg(worker_.wstring()) + L" --heal-seek-map --cache " +
            quote_command_arg(cache.wstring()) + L" --output " + quote_command_arg(output_.wstring()) +
            L" --release " + wide(current_.release) + L" --map " + quote_command_arg(current_.map.wstring()) +
            L" --crc " + std::to_wstring(current_.crc) + L" --size " + std::to_wstring(current_.size) +
            L" --url " + quote_command_arg(wide(current_.url)) + L" --member " + quote_command_arg(wide(current_.member));
        launch_process(worker_, profile, std::move(command), job_, process_, reader_, true);
    }

    void finish(bool ok) {
        if (!ok) {
            console::print("DoujinStyle: reference heal from playback could not complete");
            return;
        }
        healed_[utf8(current_.map.wstring())] = current_.points;
        std::string_view all(output_text_);
        metadb_handle_list tracks;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19')) continue;
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (id != current_.release || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
        }
        if (!tracks.get_count()) return;
        console::print(("DoujinStyle: references healed from playback | " + std::to_string(tracks.get_count()) +
                        " updated").c_str());
        metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                            metadb_io_v2::op_flag_silent, nullptr);
    }

    void clear_child() {
        report_job(job_, "heal");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 100);
        process_.reset();
        reader_.reset();
        worker_.clear();
        output_text_.clear();
    }

    doujin::heal::Settle<SeekHeal> settle_{std::chrono::seconds(8)};
    std::map<std::string, std::size_t> healed_;
    SeekHeal current_;
    UINT_PTR timer_ = 0;
    bool closed_ = false;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};

// Repairs a whole release (as "Repair track metadata") the first time one of its tracks plays.
class ReleaseHealQueue {
public:
    static ReleaseHealQueue& get() {
        static ReleaseHealQueue queue;
        return queue;
    }

    void signal(std::string release) {
        if (closed_ || release.empty() || release.size() > 16 ||
            release.find_first_not_of("0123456789") != release.npos || !asked_.insert(release).second)
            return;
        auto key = release;
        settle_.signal(std::move(key), std::move(release), std::chrono::steady_clock::now());
        arm();
    }

    void shutdown() {
        closed_ = true;
        disarm();
        settle_.clear();
        clear_child();
        abort_.abort();
        if (decoding_.joinable()) decoding_.join();
    }

private:
    void arm() {
        if (!timer_) timer_ = SetTimer(nullptr, 0, 500, tick);
    }

    void disarm() {
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
    }

    static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) noexcept {
        auto& queue = get();
        try { queue.run(); }
        catch (const std::exception& error) {
            console::print((std::string("DoujinStyle: release heal unavailable: ") + error.what()).c_str());
            queue.clear_child();
        } catch (...) {
            queue.clear_child();
        }
    }

    void run() {
        if (process_.value) {
            output_text_ += read_child_output(reader_.value);
            if (WaitForSingleObject(process_.value, 0) != WAIT_OBJECT_0) return;
            output_text_ += read_child_output(reader_.value);
            DWORD code = 1;
            if (!GetExitCodeProcess(process_.value, &code)) code = 1;
            finish(code == 0);
            clear_child();
        }
        if (settle_.empty()) {
            disarm();
            return;
        }
        auto release = settle_.take(std::chrono::steady_clock::now());
        if (!release) return;
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) return;
        current_ = std::move(*release);
        console::print(("DoujinStyle: healing release " + current_ + " from its archive (a track of it played)").c_str());
        launch_child(cache, L" --repair-release " + wide(current_) + L" --output " + quote_command_arg(output_.wstring()) +
                     L" --art-cache " + quote_command_arg((profile_directory() / L"Artwork").wstring()),
                     job_, process_, reader_, worker_, true);
    }

    void finish(bool ok) {
        if (!ok) {
            console::print(("DoujinStyle: release " + current_ + " could not be healed from its archive").c_str());
            return;
        }
        std::string_view all(output_text_);
        std::vector<std::string> paths;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19') && !line.starts_with('\x1c')) continue;
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (id != current_ || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            if (std::find(paths.begin(), paths.end(), path.get_ptr()) == paths.end()) paths.emplace_back(path.get_ptr());
        }
        if (paths.empty()) return;
        if (decoding_.joinable()) decoding_.join();
        decoding_ = std::thread([this, paths = std::move(paths), release = current_] {
            try {
                doujin_heal_track_metadata(paths, abort_);
            } catch (...) {
            }
            fb2k::inMainThread([paths, release] {
                metadb_handle_list tracks;
                for (const auto& path : paths) tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
                console::print(("DoujinStyle: release " + release + " healed | " +
                                std::to_string(tracks.get_count()) + " tracks read by their decoders").c_str());
                metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                                    metadb_io_v2::op_flag_silent, nullptr);
            });
        });
    }

    void clear_child() {
        report_job(job_, "release heal");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 100);
        process_.reset();
        reader_.reset();
        worker_.clear();
        output_text_.clear();
    }

    doujin::heal::Settle<std::string> settle_{std::chrono::seconds(8)};
    std::set<std::string> asked_;
    std::thread decoding_;
    abort_callback_impl abort_;
    std::string current_;
    UINT_PTR timer_ = 0;
    bool closed_ = false;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};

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

class CoverDecoder {
public:
    struct Job {
        std::wstring id;
        fs::path folder;
        UINT size, list_size, tile_size;
        COLORREF background;
        int have;  // the rank already shown; only better sources are tried
    };
    struct Done {
        std::wstring id;
        Bitmap cover, list, tile;
        UINT list_size = 0, tile_size = 0;
        int rank = 0;
    };

    ~CoverDecoder() { stop(); }

    void ask(HWND window, Job job) {
        {
            std::lock_guard lock(mutex_);
            window_ = window;
            if (!asked_.insert(job.id).second) return;  // asked already; one decode at a time per release
            jobs_.push_back(std::move(job));
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        }
        ready_.notify_one();
    }

    std::vector<Done> take() {
        std::lock_guard lock(mutex_);
        posted_ = false;
        return std::exchange(done_, {});
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_all();
        if (thread_.joinable()) thread_.join();
        std::lock_guard lock(mutex_);
        stopping_ = false;
        jobs_.clear();
        done_.clear();
        asked_.clear();
    }

private:
    void run() noexcept {
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        pfc::com_ptr_t<IWICImagingFactory> wic;
        static constexpr std::array<const wchar_t*, 3> sources{L"-page.img", L".jpg", L"-archive.img"};
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
                if (stopping_) break;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            Done result{job.id};
            try {
                // Best first: the release page's own, the site's thumbnail, the archive's.
                for (int at = 0; at < static_cast<int>(sources.size()) && 3 - at > job.have; ++at) {
                    const auto file = job.folder / (job.id + sources[static_cast<std::size_t>(at)]);
                    result.cover = decode_image(wic, file, job.size, job.background);
                    if (!result.cover) continue;
                    result.rank = 3 - at;
                    if (job.list_size) result.list = decode_image(wic, file, job.list_size, job.background);
                    if (job.tile_size) result.tile = decode_image(wic, file, job.tile_size, job.background);
                    result.list_size = job.list_size;
                    result.tile_size = job.tile_size;
                    break;
                }
            } catch (...) {
            }
            std::lock_guard lock(mutex_);
            asked_.erase(job.id);
            if (!result.cover) continue;
            done_.push_back(std::move(result));
            if (!posted_ && window_ && PostMessageW(window_, cover_ready_message, 0, 0)) posted_ = true;
        }
        wic.release();
        if (com) CoUninitialize();
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> jobs_;
    std::vector<Done> done_;
    std::set<std::wstring> asked_;
    std::thread thread_;
    HWND window_ = nullptr;
    bool stopping_ = false, posted_ = false;
};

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
        if (playlist == pfc_infinite) {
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
