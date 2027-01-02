#include <foobar2000/SDK/foobar2000.h>
#include <foobar2000/SDK/coreDarkMode.h>
#include <foobar2000/SDK/message_loop.h>
#include <foobar2000/SDK/ole_interaction.h>
#include "cache_usage.hpp"
#include "site_links.hpp"
#include "site_ledger.hpp"
#include "site_discovery.hpp"
#include "entry_outcome.hpp"
#include "unpacker_listing.hpp"
#include "playlist_entry.hpp"
#include "link_progress.hpp"
#include "menu_label.hpp"
#include "menu_commands.hpp"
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
#include <random>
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
#include <future>
#include <mutex>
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
constexpr int id_pref_catalog_title = 147, id_pref_tracks_title = 148;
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
    std::wstring music_folder;
    PWSTR music = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &music))) {
        music_folder = music;
        CoTaskMemFree(music);
    }
    return doujin::paths::default_tracks(core_api::is_portable_mode_enabled(), music_folder,
                                         profile_directory().wstring());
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

// With `control`, the worker's standard input is a pipe and `control` is its writing end.
void launch_process(const fs::path& launcher, const fs::path& profile, std::wstring command,
                    Handle& job, Handle& running, Handle& reader, bool background, Handle* control = nullptr) {
    Handle held;  // the worker, unchangeable until it has started
    verify_worker(launcher, held);
    SECURITY_ATTRIBUTES inheritance{sizeof inheritance, nullptr, TRUE};
    Handle write, input;
    if (!CreatePipe(&reader.value, &write.value, &inheritance, 0) ||
        !SetHandleInformation(reader.value, HANDLE_FLAG_INHERIT, 0))
        throw std::runtime_error("Could not open the search output pipe.");
    if (control) {
        if (!CreatePipe(&input.value, &control->value, &inheritance, 0) ||
            !SetHandleInformation(control->value, HANDLE_FLAG_INHERIT, 0))
            throw std::runtime_error("Could not open the search worker's standard input.");
    } else {
        input.reset(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &inheritance, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (input.value == INVALID_HANDLE_VALUE)
            throw std::runtime_error("Could not open the search worker's standard input.");
    }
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
                  Handle& reader, fs::path& worker, bool background = false, Handle* control = nullptr) {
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
        arguments.starts_with(L" --repair-release ") || arguments.starts_with(L" --republish-release ");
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
    launch_process(worker, profile, std::move(command), job, running, reader, background, control);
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
#include "search__site_link_loader.hpp"
#include "search__playlist_entries.hpp"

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

#include "search__search_dialog.hpp"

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

// A site address lands on the active playlist at once as one entry, which what it lists then replaces.
void add_address(const std::string& address) {
    const auto entry = doujin::entry::make(address);
    metadb_handle_list items;
    items.add_item(metadb::get()->handle_create(entry.c_str(), 0));
    const auto playlists = playlist_manager::get();
    playlists->activeplaylist_undo_backup();
    playlists->activeplaylist_clear_selection();
    playlists->activeplaylist_add_items(items, pfc::bit_array_true());
    entries::Service::get().open_page(entry, true);
}

// One release among those whose tracks are published, by a draw, with nothing asked of the site.
void add_random_indexed() {
    const auto folder = SiteLinkLoader::folders(fb2k::noAbort).tracks;
    fb2k::splitTask([folder] {
        std::vector<std::wstring> names;
        std::error_code error;
        for (fs::recursive_directory_iterator at(folder, fs::directory_options::skip_permission_denied, error), end;
             !error && at != end; at.increment(error))
            if (at->path().extension() == L".djt") names.push_back(at->path().filename().wstring());
        std::random_device device;
        const auto release = doujin::menu_commands::drawn(doujin::menu_commands::releases(names),
                                                          (static_cast<std::uint64_t>(device()) << 32) | device());
        std::vector<std::string> tracks;
        if (release)
            for (const auto& reference : SiteLinkLoader::release_references(folder, std::to_string(*release), fb2k::noAbort))
                tracks.push_back(utf8(reference.wstring()));
        fb2k::inMainThread([tracks] {
            if (tracks.empty()) {
                popup_message::g_show("No release is indexed yet. Search DoujinStyle, or add an address, to index some.", "DoujinStyle");
                return;
            }
            // As items, so that they stay in playing order: locations are sorted by the player as they are added.
            metadb_handle_list items;
            for (const auto& track : tracks) {
                pfc::string8 location;
                filesystem::g_get_canonical_path(track.c_str(), location);
                items.add_item(metadb::get()->handle_create(location, 0));
            }
            const auto playlists = playlist_manager::get();
            playlists->activeplaylist_undo_backup();
            playlists->activeplaylist_clear_selection();
            playlists->activeplaylist_add_items(items, pfc::bit_array_true());
            metadb_io_v2::get()->load_info_async(items, metadb_io::load_info_default, core_api::get_main_window(),
                                                 metadb_io_v2::op_flag_delay_ui | metadb_io_v2::op_flag_no_errors, nullptr);
        });
    });
}

class SearchMenu : public mainmenu_commands {
    enum : t_uint32 { search, random_draw, latest, random_indexed, count };
    t_uint32 get_command_count() override { return count; }
    GUID get_command(t_uint32 index) override {
        static constexpr GUID ids[count]{
            {0x849de867, 0x91bb, 0x4d86, {0x9c,0x1a,0x32,0xf9,0x88,0x44,0xf0,0xd8}},
            {0xeb7fe083, 0x3086, 0x45a1, {0x82,0xca,0x92,0x5b,0xe0,0xfc,0xeb,0x3d}},
            {0xa073392a, 0x0132, 0x465a, {0x82,0x2c,0x6a,0x54,0x0a,0xbf,0xb5,0x62}},
            {0x74ec453e, 0xb743, 0x4083, {0x81,0xd2,0x96,0x92,0xb2,0x9b,0xb7,0x7b}}};
        return ids[index < count ? index : 0];
    }
    void get_name(t_uint32 index, pfc::string_base& out) override {
        static constexpr std::string_view names[count]{doujin::menu_label::search, doujin::menu_label::add_random,
                                                       doujin::menu_label::add_latest, doujin::menu_label::add_random_indexed};
        out = names[index < count ? index : 0].data();
    }
    bool get_description(t_uint32 index, pfc::string_base& out) override {
        static constexpr const char* said[count]{
            "Search DoujinStyle, cache results, and index a bounded batch of archives.",
            "Add the releases of one random draw from DoujinStyle to the active playlist.",
            "Add the releases most lately added to DoujinStyle to the active playlist.",
            "Add one release, chosen at random among those already indexed, to the active playlist. Nothing is asked of DoujinStyle."};
        out = said[index < count ? index : 0];
        return true;
    }
    GUID get_parent() override { return mainmenu_groups::library; }
    void execute(t_uint32 index, service_ptr_t<service_base>) override {
        try {
            if (index == random_draw) return add_address(doujin::discovery::random_url());
            if (index == latest) return add_address(doujin::discovery::listing_url(0));
            if (index == random_indexed) return add_random_indexed();
            if (!search_dialog || !search_dialog->is_open()) search_dialog = std::make_shared<SearchDialog>();
            search_dialog->open();
        }
        catch (const std::exception& e) { popup_message::g_show(e.what(), "Search DoujinStyle"); }
    }
};

mainmenu_commands_factory_t<SearchMenu> search_menu;
playlist_loader_factory_t<SiteLinkLoader> site_link_loader;
}

void doujin_lookup_on_playback(std::string id) {
    if(!doujin::live_smoke_enabled()) CatalogLookupQueue::get().signal(std::move(id));
}

// Main thread only (posted by playback): a disc image's saved seek map for the catalog.
void doujin_heal_release(std::string release) {
    if (doujin::live_smoke_enabled()) return;
    ReleaseHealQueue::get().signal(std::move(release), ReleaseHealQueue::Depth::repair);
}

// Main thread only: a played track's release has its references written again from the catalog.
void doujin_republish_release(std::string release) {
    if (doujin::live_smoke_enabled()) return;
    // The release played before this one too: its playing track's reference was in use then and is free now.
    static std::string previous;
    if (!previous.empty() && previous != release)
        ReleaseHealQueue::get().signal(previous, ReleaseHealQueue::Depth::republish);
    previous = release;
    ReleaseHealQueue::get().signal(std::move(release), ReleaseHealQueue::Depth::republish);
}

void doujin_heal_seek_map(std::string release, std::wstring map, std::string url, std::string member,
                          std::uint32_t crc, std::uint64_t size, std::size_t points) {
    if (doujin::live_smoke_enabled()) return;
    SeekHealQueue::get().signal({std::move(release), fs::path(std::move(map)), std::move(url), std::move(member), crc,
                                 size, points});
}
