// The SDK's input templates hold code /W4 reports as unreachable (C4702), a code-generation warning /external:W0
// does not reach; it stays on for our code.
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(push)
#pragma warning(disable : 4702)
#endif
#include <foobar2000/SDK/foobar2000.h>
#include <foobar2000/SDK/album_art_helpers.h>
#include <foobar2000/SDK/archive.h>
#include <foobar2000/SDK/input_impl.h>
#include <foobar2000/SDK/threadsLite.h>
#include <foobar2000/helpers/file_info_delta.h>
#if defined(_MSC_VER) && !defined(__clang__)
#pragma warning(pop)
#endif
#include <shlwapi.h>
#include <shellapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#include "descriptor.hpp"
#include "menu_label.hpp"
#include "open_tracks.hpp"
#include "live_view.hpp"
#include "track_range.hpp"
#include "range_retry.hpp"
#include "http_user_agent.hpp"
#include "mega_cng.hpp"
#include "sha256.hpp"
#include "mediafire_page.hpp"
#include "checkpoint_index.hpp"
#include "memory_window.hpp"
#include "cache_usage.hpp"
#include "start_sets.hpp"
#include "thread_name.hpp"
#include "archive_range_policy.hpp"
#include "fetch_gate.hpp"
#include "span_cache.hpp"
#include "session_linger.hpp"
#include "link_reuse.hpp"
#include "doujin_settings.hpp"
#include "art_sources.hpp"
#include "flac_seek_points.hpp"
#include "archive_playback_stats.hpp"
#include "connection_reuse.hpp"
#include "link_estimate.hpp"
#include "stream_policy.hpp"
#include "http3_policy.hpp"
#include "http_settings.hpp"
#include "fetched_ranges.hpp"
#include "release_selection.hpp"
#include "host_gate.hpp"
#include "playback_headroom.hpp"
#include "start_path.hpp"
#include "stop_wait.hpp"
#include "start_timeline.hpp"
#include "art_policy.hpp"
#include "page_cover.hpp"
#include "zip_member_cache.hpp"
#include "decoder_io_budget.hpp"
#include "content_kind.hpp"
#include "site_art.hpp"
#include "host_zlib.hpp"
#include "trace_time.hpp"
#include "host_trace_etw.hpp"
#include "live_provider_trace.hpp"
#include "doujinstyle_build_version.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <charconv>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <deque>
#include <list>
#include <memory>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#include <unordered_map>
#include <vector>
#include "units.hpp"

void doujin_lookup_on_playback(std::string id);
void doujin_heal_release(std::string release);

void doujin_heal_track_metadata(const std::vector<std::string>& paths, abort_callback& abort);
void doujin_heal_seek_map(std::string release, std::wstring map, std::string url, std::string member,
                          std::uint32_t crc, std::uint64_t size, std::size_t points);

// Keep the update-facing version numeric until foobar2000's comparison
// behavior for SemVer prereleases is qualified. The full build string is in the description; the worker's --version
// reports its own identity.
#if defined(_M_ARM64EC)
#define DOUJIN_ABOUT_ARCH "ARM64EC"
#elif defined(_M_ARM64)
#define DOUJIN_ABOUT_ARCH "ARM64"
#elif defined(_M_X64)
#define DOUJIN_ABOUT_ARCH "x64"
#elif defined(_M_IX86)
#define DOUJIN_ABOUT_ARCH "x86"
#else
#define DOUJIN_ABOUT_ARCH "unknown"
#endif
#if defined(DOUJIN_E2E_TRACE)
#define DOUJIN_ABOUT_KIND "Build type: E2E instrumented test build - not a release\n"
#else
#define DOUJIN_ABOUT_KIND ""
#endif
DECLARE_COMPONENT_VERSION("DoujinStyle Library", DOUJIN_BASE_VERSION,
    "Browse DoujinStyle releases and charts, and play tracks streamed from supported remote archives.\n"
    "Open Library > Search DoujinStyle to start.\n\n"
    "Version: " DOUJIN_FULL_VERSION " (" DOUJIN_ABOUT_ARCH ")\n"
    DOUJIN_ABOUT_KIND
    "\n"
    "Project: https://github.com/bgonz808/foo_doujinstyle\n"
    "License: MIT\n"
    "Not affiliated with DoujinStyle.");
#undef DOUJIN_ABOUT_ARCH
#undef DOUJIN_ABOUT_KIND

// The commit and source digest this DLL was built from, for reproducibility checks; the linker keeps it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays): a plain array keeps the bytes as is.
extern "C" const char doujin_source_identity[] = "commit=" DOUJIN_GIT_COMMIT " source=" DOUJIN_SOURCE_SHA256;
#if defined(_M_IX86)
#pragma comment(linker, "/INCLUDE:_doujin_source_identity")
#else
#pragma comment(linker, "/INCLUDE:doujin_source_identity")
#endif
VALIDATE_COMPONENT_FILENAME("foo_doujinstyle.dll");
DECLARE_FILE_TYPE("DoujinStyle track references", "*.djt");

namespace {
constexpr std::string_view archive_prefix = "doujinarchive://";
constexpr std::string_view member_prefix = "doujinmember://";
constexpr std::size_t block_size = units::kibi{256};
constexpr std::size_t stream_block_size = doujin::archive_range_window;
constexpr std::size_t zip_tail_bytes = 22 + 65535;
// Indexed outer archives and synthesized single-member envelopes are ZIP containers today.
// Other adapters select their own registry entry instead of adding call-site literals.
const doujin::content::ArchiveFormat& zip_container = *doujin::content::archive_format(doujin::content::Kind::zip);
const auto mediafire_link_lifetime = doujin::links::policy(doujin::links::Host::mediafire).lifetime;
constexpr GUID track_input_id = {0x0266a6db, 0x0172, 0x4c94, {0xb5,0x81,0x67,0x71,0x5c,0x29,0x14,0x31}};
using Bytes = std::vector<unsigned char>;
using PlaybackClock = std::chrono::steady_clock;

constexpr GUID http_diagnostics_id = {0x1b44ad3b, 0x63a3, 0x4a65, {0xa0,0x1b,0xf2,0x09,0x16,0x59,0x8d,0xaf}};
advconfig_branch_factory http_diagnostics("DoujinStyle", http_diagnostics_id, advconfig_branch::guid_branch_tools, 0);
advconfig_checkbox_factory_cached trace_archive_requests("Trace all archive HTTP requests", "doujinstyle.trace_archive_http",
    {0x61af9fd3, 0x7dad, 0x487d, {0x9e,0x44,0xce,0x0a,0xf7,0x15,0x4f,0xdd}}, http_diagnostics_id, 0, false);
advconfig_checkbox_factory_cached reuse_mediafire_link("Reuse recent MediaFire download links (experimental)",
    "doujinstyle.reuse_mediafire_link",
    {0xb293c23d, 0x3e76, 0x483d, {0x89,0xdf,0x32,0x49,0xa3,0x22,0xdb,0x27}}, http_diagnostics_id, 2, true);
advconfig_checkbox_factory_cached trace_decoder_bitrate("Trace decoder bitrate events", "doujinstyle.trace_bitrate",
    {0x302dd57f, 0x8f8f, 0x4eca, {0x9b,0x92,0x87,0x29,0x1f,0x4d,0x3c,0x66}}, http_diagnostics_id, 3, false);
advconfig_string_factory catalog_priority("Catalog Number source order", "doujinstyle.catalog_priority",
    catalog_priority_guid, http_diagnostics_id, 4, catalog_priority_default);
advconfig_checkbox_factory_cached coalesce_deflate_ranges("Coalesce DEFLATE playback ranges", "doujinstyle.coalesce_deflate",
    {0xb688f9b1, 0x9ce0, 0x4162, {0x86,0x1a,0x8b,0x43,0x0a,0x24,0x0a,0x52}}, http_diagnostics_id, 5, true);
advconfig_integer_factory_cached checkpoint_spacing("Checkpoint spacing in MiB (rounded up to 2/4/8/16/32)",
    "doujinstyle.checkpoint_spacing", {0x425eaeec, 0xe30d, 0x4f5e, {0x9e,0x99,0x1d,0x60,0x60,0x59,0xd5,0x36}},
    http_diagnostics_id, 6, 4, 2, 32);
advconfig_integer_factory_cached window_playback_ms("Read window target for playback (ms)", "doujinstyle.window_playback_ms",
    {0x62b11155, 0xffc0, 0x4592, {0x91,0xac,0xf0,0x4d,0xf1,0xd0,0xe0,0xbd}}, http_diagnostics_id, 7, 1500, 250, 10000);
advconfig_integer_factory_cached window_bulk_ms("Read window target for conversions and scans (ms)", "doujinstyle.window_bulk_ms",
    {0x924a61f8, 0x9b71, 0x441c, {0xa0,0xc3,0xdd,0xc3,0x79,0x3e,0x87,0xbb}}, http_diagnostics_id, 8, 4000, 250, 30000);
advconfig_integer_factory_cached window_min_kib("Read window minimum (KiB)", "doujinstyle.window_min_kib",
    {0x53cc1102, 0x9cf9, 0x48c0, {0x8b,0x4e,0xf2,0x63,0x35,0xc5,0x30,0x1d}}, http_diagnostics_id, 9, 64, 16, 1024);
advconfig_integer_factory_cached window_max_kib("Read window maximum (KiB)", "doujinstyle.window_max_kib",
    {0xf7ef7039, 0x3f8c, 0x431c, {0xbb,0xdc,0x5a,0xea,0x65,0x74,0x2e,0xd6}}, http_diagnostics_id, 10, 2048, 256, 16384);
advconfig_integer_factory_cached link_weight_percent("Link estimate weight of each new request (%)", "doujinstyle.link_weight",
    {0x3ec09b00, 0xd4a6, 0x4a76, {0x87,0x8d,0xe4,0x84,0x70,0xe7,0x90,0x77}}, http_diagnostics_id, 11, 25, 5, 100);
advconfig_checkbox_factory_cached stream_reads("Stream sequential reads as one request", "doujinstyle.stream_reads",
    {0xe47249a6, 0x5f5d, 0x432d, {0x89,0x36,0x2c,0xb2,0x79,0x6c,0xae,0x27}}, http_diagnostics_id, 12, true);
advconfig_integer_factory_cached stream_start_kib("Stream after reading in order (KiB)", "doujinstyle.stream_start_kib",
    {0x4f00db54, 0x7c39, 0x4ad2, {0x9e,0xaf,0x9e,0x7f,0xe3,0x5a,0x7f,0xe0}}, http_diagnostics_id, 13, 4096, 256, 65536);
advconfig_integer_factory_cached stream_lead_mib("Stream at most this far ahead of its reader (MiB)", "doujinstyle.stream_lead_mib",
    {0x3750b385, 0xcf4f, 0x4df3, {0xb1,0x00,0x8f,0x08,0x7b,0xc4,0x9a,0x48}}, http_diagnostics_id, 14, 8, 1, 256);
advconfig_integer_factory_cached stream_idle_seconds("Stop a stream whose reader is quiet (s)", "doujinstyle.stream_idle_s",
    {0xda3cf96e, 0x73de, 0x4dab, {0xb9,0xd1,0x9d,0xbd,0x1c,0xa4,0x05,0x4d}}, http_diagnostics_id, 15, 60, 1, 3600);
advconfig_integer_factory_cached stream_max("Streams per archive", "doujinstyle.stream_max",
    {0xdd6edcc3, 0xedd3, 0x4d6b, {0x88,0x17,0x99,0xe4,0x94,0xf2,0xdf,0x5d}}, http_diagnostics_id, 16, 3, 0, 8);
advconfig_checkbox_factory_cached stream_bulk_at_once("Stream conversions from their first read", "doujinstyle.stream_bulk_at_once",
    {0x2d0eeeff, 0xdaf6, 0x4a87, {0x8b,0xf0,0x64,0xcc,0xdd,0x16,0x2b,0x4c}}, http_diagnostics_id, 17, true);
advconfig_integer_factory_cached stream_grace_ms("Keep a stream for the next reader (ms)", "doujinstyle.stream_grace_ms",
    {0x6ece03f1, 0x243c, 0x4b34, {0xbc,0x85,0x01,0x4c,0x09,0xe6,0x1b,0x2d}}, http_diagnostics_id, 18, 3000, 0, 60000);
advconfig_integer_factory_cached statistics_file_seconds("Write the statistics file every (s; 0 = off)", "doujinstyle.statistics_file_s",
    {0xd80799ba, 0xcf52, 0x438b, {0x8a,0x69,0xef,0xe5,0xc6,0x05,0xea,0x4d}}, http_diagnostics_id, 19, 60, 0, 3600);
advconfig_integer_factory_cached refetch_recent_seconds("Refetched bytes count as a recent duplicate within (s)",
    "doujinstyle.refetch_recent_s", {0xfaed52c2, 0x5ebb, 0x4a20, {0x8c,0x3f,0xfd,0x77,0x1c,0xf9,0x7e,0x09}},
    http_diagnostics_id, 20, 60, 1, 3600);
advconfig_integer_factory_cached reach_percent("Start and seek reads reach ahead by this share of a round trip (%; 0 = exact)",
    "doujinstyle.reach_percent", {0x2bfd23c1, 0xc9fa, 0x4476, {0xae,0xb5,0x3a,0x0c,0x18,0x09,0x34,0xe7}},
    http_diagnostics_id, 21, 100, 0, 400);
advconfig_integer_factory_cached stream_start_lead_s("Stream lead after a start or seek (s)", "doujinstyle.stream_start_lead_s",
    {0xd16b11ca, 0x69e4, 0x4a7e, {0x9a,0x81,0xb3,0x10,0xe5,0x0d,0x7d,0x65}}, http_diagnostics_id, 22, 10, 1, 600);
advconfig_integer_factory_cached stream_steady_lead_s("Stream lead once listening (s)", "doujinstyle.stream_steady_lead_s",
    {0x447de649, 0xc024, 0x463f, {0xa8,0x01,0xe8,0x79,0x79,0x32,0x09,0xa2}}, http_diagnostics_id, 23, 30, 1, 3600);
advconfig_integer_factory_cached cache_per_reader_mib("Archive cache per reader (MiB)", "doujinstyle.cache_per_reader_mib",
    {0x839422aa, 0x060c, 0x4e4c, {0xaa,0xc8,0x7d,0xb2,0x28,0x41,0x4f,0xdc}}, http_diagnostics_id, 24, 2, 1, 64);
advconfig_integer_factory_cached cache_ceiling_mib("Archive cache at most (MiB)", "doujinstyle.cache_ceiling_mib",
    {0x58664ad1, 0x2836, 0x400a, {0xaa,0x33,0xea,0xa0,0xc8,0xa1,0x7a,0x35}}, http_diagnostics_id, 25, 128, 16, 1024);
advconfig_integer_factory_cached connections_per_host("Connections per host", "doujinstyle.connections_per_host",
    {0x0284ae26, 0xbc57, 0x4e2b, {0x95,0x43,0x52,0x5b,0x5f,0xf1,0xbb,0x3f}}, http_diagnostics_id, 26, 8, 1, 64);

auto elapsed_text(PlaybackClock::time_point begin, PlaybackClock::time_point end = PlaybackClock::now()) {
    return doujin::trace_duration(std::chrono::duration<double>(end - begin).count());
}

template<class Fn>
auto as_io(Fn&& fn) {
    try { return fn(); }
    catch (const std::runtime_error& e) { throw exception_io_data(e.what()); }
}

std::string hostname(std::string_view url) {
    auto host = url.substr(url.find("://") + 3);
    return std::string(host.substr(0, host.find_first_of("/?:")));
}

bool mediafire_share(std::string_view url) {
    const auto host = hostname(url);
    return host == "mediafire.com" || host == "www.mediafire.com" || host == "m.mediafire.com";
}

bool mega_share(std::string_view url) { return url.find('#') != url.npos; }

// Which host serves an archive URL, for the statistics' host slice.
doujin::stats::Host host_of(std::string_view url) {
    return mediafire_share(url) ? doujin::stats::Host::mediafire
         : mega_share(url)      ? doujin::stats::Host::mega
                                : doujin::stats::Host::direct;
}

std::string release_url(std::string_view id) {
    return "https://doujinstyle.com/?p=page&type=1&id=" + std::string(id);
}

bool is_release_site(std::string_view url) {
    if (!url.starts_with("https://")) return false;
    const auto host = hostname(url);
    return host == "doujinstyle.com" || host == "www.doujinstyle.com";
}

#include "component__playing_sampler.hpp"

// Active on the playback thread while a start is pending.
struct StageTrace {
    std::array<std::uint64_t, doujin::stats::priors> own{};  // microseconds
    std::vector<std::chrono::steady_clock::duration> nested;   // children's time, per open stage
    std::chrono::steady_clock::time_point began{};             // when playback asked for the start
    doujin::timeline::Trace events;                             // its timeline (start_timeline.hpp)
    std::shared_ptr<doujin::timeline::Tally> work = std::make_shared<doujin::timeline::Tally>();  // on any thread
};
thread_local StageTrace* g_stage_trace = nullptr;

// One event in the pending start's timeline on this thread (none outside a start).
void timeline_event(std::chrono::steady_clock::time_point at, std::chrono::steady_clock::duration took,
                    std::string what) noexcept {
    auto* trace = g_stage_trace;
    if (!trace || trace->began == std::chrono::steady_clock::time_point{}) return;
    try {
        const auto us = [](auto span) {
            return static_cast<std::uint64_t>(std::max<std::int64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(span).count(), 0));
        };
        trace->events.add(us(at - trace->began), us(took), std::move(what));
    } catch (...) {
    }
}

// A lock another reader holds; a wait of 250 ms or more is a timeline event naming it.
template <class Lock, class Abort>
bool wait_for_lock(Lock& lock, Abort& abort, const char* what) {
    if (lock.try_lock()) return false;
    const auto began = std::chrono::steady_clock::now();
    while (!lock.try_lock_for(std::chrono::milliseconds(25))) abort.check();
    const auto waited = std::chrono::steady_clock::now() - began;
    doujin::timeline::note_wait(
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count()));
    if (waited >= std::chrono::milliseconds(250)) timeline_event(began, waited, what);
    return true;
}

// Which stage a named operation is (none: not a start stage).
std::optional<std::size_t> stage_index(std::string_view stage) {
    if (stage == "MediaFire share-page resolution" || stage == "MEGA public-file resolution") return 0;
    if (stage == "archive directory") return 1;
    if (stage == "ZIP member open" || stage == "direct audio open") return 2;
    if (stage == "audio decoder open") return 3;
    if (stage == "decoder initialization") return 4;
    if (stage == "CUE track start") return 5;
    if (stage == "audio decode") return 6;
    return std::nullopt;
}

// Report only the failing operation. Transport/decoder exception text may contain
// signed URLs, so never copy arbitrary nested exceptions into the console.
template<class Fn>
auto playback_stage(const char* stage, Fn&& fn) {
    // A start stage: its own time goes to the trace, its whole time to the stage around it.
    struct Timing {
        StageTrace* trace;
        const char* name;
        std::optional<std::size_t> index;
        std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
        doujin::timeline::Work before = trace ? trace->work->snapshot() : doujin::timeline::Work{};
        explicit Timing(const char* stage) : trace(g_stage_trace), name(stage), index(stage_index(stage)) {
            if (trace && index) trace->nested.push_back({});
        }
        ~Timing() {
            // The stage's line names the inflating and reading done inside it.
            if (trace) {
                try {
                    timeline_event(began, std::chrono::steady_clock::now() - began,
                                   name + doujin::timeline::work_text(trace->work->snapshot() - before));
                } catch (...) {
                }
            }
            if (!trace || !index || trace->nested.empty()) return;
            const auto whole = std::chrono::steady_clock::now() - began;
            const auto children = trace->nested.back();
            trace->nested.pop_back();
            const auto own = std::chrono::duration_cast<std::chrono::microseconds>(whole - children).count();
            trace->own[*index] += static_cast<std::uint64_t>(std::max<std::int64_t>(own, 1));
            if (!trace->nested.empty()) trace->nested.back() += whole;
        }
    } timing(stage);
    try { return fn(); }
    catch (const exception_aborted&) { throw; }
    catch (...) {
        console::print((std::string("DoujinStyle: ") + stage + " failed.").c_str());
        throw;
    }
}

// The trace a pending start fills on this thread, for the scope of one call into the decoder.
class StageScope {
public:
    explicit StageScope(StageTrace* trace) : previous_(std::exchange(g_stage_trace, trace)), work_(trace ? trace->work.get() : nullptr) {}
    ~StageScope() { g_stage_trace = previous_; }
    StageScope(const StageScope&) = delete;
    StageScope& operator=(const StageScope&) = delete;
private:
    StageTrace* previous_;
    doujin::timeline::WorkScope work_;
};

using doujin::lower_ascii;

struct HttpHandle {
    HINTERNET value = nullptr;
    ~HttpHandle() { reset(); }
    HttpHandle() = default;
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;

    void reset() {
        if (value) WinHttpCloseHandle(value);
        value = nullptr;
    }
};

// A connection slot for one host (host_gate.hpp), held while a response is open. When let go it
// records how the request ended (Request outcomes).
struct HostSlot {
    std::string key;
    doujin::stats::Host host = doujin::stats::Host::direct;
    PlaybackClock::time_point started{};
    int category = 5;  // Connection failed, until the headers say otherwise
    const abort_callback* abort = nullptr;
    int exceptions = 0;
    bool held = false;
    HostSlot() = default;
    HostSlot(const HostSlot&) = delete;
    HostSlot& operator=(const HostSlot&) = delete;
    ~HostSlot();
};

struct HttpResponse {
    HttpHandle request;
    HostSlot slot;
    std::unique_ptr<doujin::live_smoke::Observation> live;
    BOOL read(void* bytes,DWORD wanted,DWORD* got) const {
        return live?live->read(request.value,bytes,wanted,got):WinHttpReadData(request.value,bytes,wanted,got);
    }
    std::string url, trace_context, trace_label;
    PlaybackClock::time_point started, headers_at;
    DWORD status = 0;
    const char* protocol = "HTTP version unavailable";
    bool trace = false;
    bool new_connection = false;  // the first request on its connection
    std::string reuse_key;        // the host whose connection reuse is learned
    std::optional<doujin::ContentRange> mega_range;
    bool content = false;          // a range of the file (else a page or API request)
};

#ifdef WINHTTP_OPTION_REQUEST_TIMES
std::string request_phases(const WINHTTP_REQUEST_TIMES& times) {
    const auto span = [&](int from, int to) -> std::string {
        const auto begin = times.rgullTimes[from], end = times.rgullTimes[to];
        if (!begin || !end || end < begin) return "-";
        const auto ms = static_cast<double>(end - begin) / 10'000.0;
        char text[32];
        std::snprintf(text, sizeof text, ms < 1000 ? "%.0f ms" : "%.1f s", ms < 1000 ? ms : ms / 1000);
        return text;
    };
    // TLS 1.3 completes in fewer legs; the handshake ends at the last leg recorded.
    const auto tls_end = std::max({times.rgullTimes[WinHttpTlsHandshakeClientLeg1End],
                                   times.rgullTimes[WinHttpTlsHandshakeClientLeg2End],
                                   times.rgullTimes[WinHttpTlsHandshakeClientLeg3End]});
    const auto tls = [&]() -> std::string {
        const auto begin = times.rgullTimes[WinHttpTlsHandshakeClientLeg1Start];
        if (!begin || tls_end < begin) return "-";
        const auto ms = static_cast<double>(tls_end - begin) / 10'000.0;
        char text[32];
        std::snprintf(text, sizeof text, ms < 1000 ? "%.0f ms" : "%.1f s", ms < 1000 ? ms : ms / 1000);
        return text;
    };
    return "proxy detection " + span(WinHttpProxyDetectionStart, WinHttpProxyDetectionEnd) +
           ", pool " + span(WinHttpConnectionAcquireStart, WinHttpConnectionAcquireEnd) +
           ", DNS " + span(WinHttpNameResolutionStart, WinHttpNameResolutionEnd) +
           ", connect " + span(WinHttpConnectionEstablishmentStart, WinHttpConnectionEstablishmentEnd) +
           ", TLS " + tls() +
           ", send " + span(WinHttpSendRequestStart, WinHttpSendRequestEnd) +
           ", waiting for headers " + span(WinHttpSendRequestEnd, WinHttpReceiveResponseHeadersEnd);
}
#endif

struct HttpCapabilities {
    const char* label;
    doujin::http3::Version highest;
};

DWORD protocol_flags(doujin::http3::Version version) {
    DWORD flags = 0;
#ifdef WINHTTP_PROTOCOL_FLAG_HTTP2
    if (version >= doujin::http3::Version::http2) flags |= WINHTTP_PROTOCOL_FLAG_HTTP2;
#endif
#ifdef WINHTTP_PROTOCOL_FLAG_HTTP3
    if (version >= doujin::http3::Version::http3) flags |= WINHTTP_PROTOCOL_FLAG_HTTP3;
#endif
    return flags;
}

const char* protocols_label(doujin::http3::Version version) {
    using doujin::http3::Version;
    return version == Version::http3 ? "HTTP/1.x, HTTP/2, HTTP/3" : version == Version::http2 ? "HTTP/1.x, HTTP/2" : "HTTP/1.x";
}

// WinHTTP's capability mask defaults to HTTP/1.x. The session permits up to the highest version allowed (a limit
// the server negotiates within, never forced), stepping down where this Windows lacks a protocol.
HttpCapabilities configure_http_capabilities(HINTERNET session, doujin::http3::Version highest) {
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
    for (auto version = highest;; version = static_cast<doujin::http3::Version>(static_cast<int>(version) - 1)) {
        DWORD flags = protocol_flags(version);
        if (WinHttpSetOption(session, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &flags, sizeof flags))
            return {protocols_label(version), version};
        if (version == doujin::http3::Version::http1_1) break;
    }
#endif
    return {"WinHTTP defaults", doujin::http3::Version::http1_1};
}

const char* response_protocol(HINTERNET request) {
#ifdef WINHTTP_OPTION_HTTP_PROTOCOL_USED
    DWORD flags = 0, bytes = sizeof flags;
    if (WinHttpQueryOption(request, WINHTTP_OPTION_HTTP_PROTOCOL_USED, &flags, &bytes)) {
#ifdef WINHTTP_PROTOCOL_FLAG_HTTP3
        if (flags & WINHTTP_PROTOCOL_FLAG_HTTP3) return "HTTP/3";
#endif
#ifdef WINHTTP_PROTOCOL_FLAG_HTTP2
        if (flags & WINHTTP_PROTOCOL_FLAG_HTTP2) return "HTTP/2";
#endif
        if (!flags) return "HTTP/1.x";
    }
#endif
    return "HTTP version unavailable";
}

std::string winhttp_diagnostics(HINTERNET request) {
    std::string details;
#ifdef WINHTTP_OPTION_REQUEST_STATS
    WINHTTP_REQUEST_STATS stats{};
    stats.cStats = WinHttpRequestStatLast;
    DWORD stats_size = sizeof stats;
    if (WinHttpQueryOption(request, WINHTTP_OPTION_REQUEST_STATS, &stats, &stats_size)) {
        details += " | connection request index=" + std::to_string(stats.ulIndex) +
            " first=" + ((stats.ullFlags & WINHTTP_REQUEST_STAT_FLAG_FIRST_REQUEST) ? "yes" : "no");
        if (stats.cStats > WinHttpConnectFailureCount)
            details += " connect failures=" + std::to_string(stats.rgullStats[WinHttpConnectFailureCount]);
        if (stats.cStats > WinHttpProxyFailureCount)
            details += " proxy failures=" + std::to_string(stats.rgullStats[WinHttpProxyFailureCount]);
    }
#endif
#ifdef WINHTTP_OPTION_REQUEST_TIMES
    WINHTTP_REQUEST_TIMES times{};
    times.cTimes = WinHttpRequestTimeLast;
    DWORD times_size = sizeof times;
    LARGE_INTEGER frequency{};
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_REQUEST_TIMES, &times, &times_size) ||
        !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return details + " | WinHTTP phase timings unavailable";
    auto stamp = [&](WINHTTP_REQUEST_TIME_ENTRY entry) {
        const auto index = static_cast<std::size_t>(entry);
        return index < static_cast<std::size_t>(times.cTimes) ? times.rgullTimes[index] : 0ULL;
    };
    auto append = [&](const char* phase, ULONGLONG start, ULONGLONG end) {
        if (start && end >= start)
            details += std::string(" | ") + phase + " " +
                doujin::trace_duration(static_cast<double>(end - start) / frequency.QuadPart);  // NOLINT(bugprone-narrowing-conversions): timer frequency
    };
    append("proxy detection", stamp(WinHttpProxyDetectionStart), stamp(WinHttpProxyDetectionEnd));
    append("connection acquire", stamp(WinHttpConnectionAcquireStart), stamp(WinHttpConnectionAcquireEnd));
    append("DNS", stamp(WinHttpNameResolutionStart), stamp(WinHttpNameResolutionEnd));
    append("connection establish", stamp(WinHttpConnectionEstablishmentStart), stamp(WinHttpConnectionEstablishmentEnd));
    append("TLS", stamp(WinHttpTlsHandshakeClientLeg1Start), std::max({
        stamp(WinHttpTlsHandshakeClientLeg1End), stamp(WinHttpTlsHandshakeClientLeg2End),
        stamp(WinHttpTlsHandshakeClientLeg3End)}));
    append("proxy tunnel", stamp(WinHttpProxyTunnelStart), stamp(WinHttpProxyTunnelEnd));
    append("stream wait", stamp(WinHttpStreamWaitStart), stamp(WinHttpStreamWaitEnd));
    append("request sent to response headers", stamp(WinHttpSendRequestHeadersEnd),
           stamp(WinHttpReceiveResponseHeadersEnd));
#endif
    return details;
}

std::optional<double> server_seconds(HINTERNET request) {
#ifdef WINHTTP_OPTION_REQUEST_TIMES
    WINHTTP_REQUEST_TIMES times{};
    times.cTimes = WinHttpRequestTimeLast;
    DWORD size = sizeof times;
    LARGE_INTEGER frequency{};
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_REQUEST_TIMES, &times, &size) ||
        !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return std::nullopt;
    const auto sent = times.rgullTimes[WinHttpSendRequestHeadersEnd];
    const auto headers = times.rgullTimes[WinHttpReceiveResponseHeadersEnd];
    if (!sent || headers < sent) return std::nullopt;
    return static_cast<double>(headers - sent) / static_cast<double>(frequency.QuadPart);
#else
    return std::nullopt;
#endif
}

std::string alt_svc(HINTERNET request) {
    DWORD bytes = 0;
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Alt-Svc", WINHTTP_NO_OUTPUT_BUFFER, &bytes, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes || bytes > 16384) return {};
    std::wstring value(bytes / sizeof(wchar_t) + 1, L'\0');
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Alt-Svc", value.data(), &bytes, WINHTTP_NO_HEADER_INDEX))
        return {};
    value.resize(bytes / sizeof(wchar_t));
    std::string ascii;
    for (const wchar_t unit : value)
        if (unit < 0x80) ascii.push_back(static_cast<char>(unit));
    return ascii;
}

void report_http_body(const HttpResponse& response, std::size_t bytes, PlaybackClock::time_point first) {
    if (response.live) {response.live->complete=true;response.live->failure_stage="none";}
    if (!response.trace) return;
    auto line = response.trace_label + " | body " + std::to_string(bytes) + " bytes";
    if (first != PlaybackClock::time_point{})
        line += " | headers to first readable body " + elapsed_text(response.headers_at, first);
    line += " | request through body " + elapsed_text(response.started);
    console::print(line.c_str());
}

// Set where a range failure is raised: true only for conditions range_retry deems transient.
thread_local bool g_range_transient = false;
// 0 served from cache, 1 joined a read in flight, 2 new request, 3 new connection, 4 retried.
thread_local int g_read_effort = 0;
thread_local int g_decode_effort = 0;  // the most any read of the current decode call had to do
struct ReadTally {
    std::uint64_t cached = 0, joined = 0, total = 0, reads = 0;
};
thread_local ReadTally g_read_tally;
thread_local unsigned g_fetch_attempt = 1;
// None on background threads.
thread_local const std::string* g_reading_path = nullptr;

// Counts for the Caches page: playback starts by how the start cache served them (all, partly, not), archive sessions
// opened and reused, session reads answered from memory and fetched bytes kept.
std::array<std::atomic<std::uint64_t>, 3> g_start_cache_counts{};
std::atomic<std::uint64_t> g_session_opens{0}, g_session_reuses{0}, g_session_reads{0}, g_session_writes{0};
std::atomic<std::uint64_t> g_open_track_reads{0}, g_open_track_writes{0};  // the open-track tier's
std::atomic<std::uint64_t> g_fetched_bytes{0};  // response bytes every archive session received (the Live page)

// Our startup cost (owner 2026-12-07): when this DLL loaded after foobar2000 started, and the time our own startup
// handlers took; printed once, when startup is over.
const FILETIME g_dll_loaded = [] {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return now;
}();
std::atomic<std::int64_t> g_startup_ns{0};
thread_local bool g_heal_metadata = false;  // a heal decode saves the decoder's info like playback

struct ReadingTrack {
    const std::string* prior = g_reading_path;
    explicit ReadingTrack(const std::string& path) { g_reading_path = path.empty() ? prior : &path; }
    ~ReadingTrack() { g_reading_path = prior; }
    ReadingTrack(const ReadingTrack&) = delete;
    ReadingTrack& operator=(const ReadingTrack&) = delete;
};
std::uint32_t reading_track() {
    return g_reading_path ? doujin::read_log.track(*g_reading_path) : doujin::stats::no_track;
}

// One sample in the read log: a next chunk or a request, on this archive's host, storage and format.
void record_read(doujin::stats::Kind kind, int category, std::chrono::steady_clock::duration took,
                 doujin::stats::Host host, doujin::stats::Storage storage, doujin::stats::Format format,
                 doujin::stats::Outcome outcome, std::uint64_t bytes) noexcept {
    try {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(took).count();
        doujin::read_log.record({static_cast<std::uint64_t>(std::max<std::int64_t>(us, 0)),
                                 static_cast<doujin::stats::Prior>(category), host, storage, format, kind,
                                 outcome, reading_track(), 1, bytes});
    } catch (...) {
    }
}

void record_read(doujin::stats::Kind kind, int category, std::chrono::steady_clock::duration took,
                 doujin::stats::Host host, doujin::stats::Storage storage, doujin::stats::Format format,
                 bool failed, std::uint64_t bytes) noexcept {
    record_read(kind, category, took, host, storage, format,
                failed ? doujin::stats::Outcome::failed : doujin::stats::Outcome::completed, bytes);
}

HostSlot::~HostSlot() {
    if (!held) return;
    try {
        doujin::host::gate().release(key);
        if (std::uncaught_exceptions() > exceptions)
            category = abort && abort->is_aborting() ? 6 : category == 0 ? 5 : category;
        record_read(doujin::stats::Kind::outcome, category, PlaybackClock::now() - started, host,
                    doujin::stats::Storage::plain, doujin::stats::Format::other, doujin::stats::Outcome::completed, 0);
    } catch (...) {
    }
}

doujin::stats::Outcome outcome_of(bool thrown, const abort_callback& abort) {
    if (!thrown) return doujin::stats::Outcome::completed;
    return abort.is_aborting() ? doujin::stats::Outcome::cancelled : doujin::stats::Outcome::failed;
}


[[noreturn]] void range_error(const char* operation, DWORD error = GetLastError()) {
    g_range_transient = doujin::range_retry::retryable_winhttp(error);
    const auto message = std::string("DoujinStyle: WinHTTP ") + operation + " failed (" + std::to_string(error) + ")";
    console::print(message.c_str());
    throw exception_io_data(message.c_str());
}

std::wstring http_wide(std::string_view text) {
    if (text.empty()) return {};
    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) range_error("URL conversion");
    std::wstring result(size, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                             result.data(), size))
        range_error("URL conversion");
    return result;
}

std::wstring query_header(HINTERNET request, DWORD kind, const wchar_t* name = WINHTTP_HEADER_NAME_BY_INDEX) {
    wchar_t buffer[4096]{};
    DWORD bytes = sizeof buffer;
    if (WinHttpQueryHeaders(request, kind, name, buffer, &bytes, WINHTTP_NO_HEADER_INDEX))
        return std::wstring(buffer);
    const auto error = GetLastError();
    if (error == ERROR_WINHTTP_HEADER_NOT_FOUND) return {};
    range_error("response header", error);
}

std::string response_referrer_policy(HINTERNET request) {
    const auto header = query_header(request, WINHTTP_QUERY_CUSTOM, L"Referrer-Policy");
    // Referrer-Policy is an ASCII token list; do not silently truncate UTF-16.
    std::string text;
    text.reserve(header.size());
    for (const wchar_t unit : header) {
        if (unit < 0x20 || unit > 0x7E) return std::string(doujin::referrer_policy(""));
        text.push_back(static_cast<char>(unit));
    }
    return std::string(doujin::referrer_policy(text));
}

std::string redirect_url(std::string_view base, const std::wstring& location) {
    std::vector<wchar_t> combined(8193);
    DWORD length = static_cast<DWORD>(combined.size());
    const auto wide = http_wide(base);
    if (FAILED(UrlCombineW(wide.c_str(), location.c_str(), combined.data(), &length, URL_DONT_ESCAPE_EXTRA_INFO)))
        throw exception_io_data("Invalid HTTP redirect location");
    pfc::stringcvt::string_utf8_from_wide utf8(combined.data());
    std::string url(utf8.get_ptr());
    url.resize(url.find('#') == url.npos ? url.size() : url.find('#'));
    as_io([&] { doujin::validate_url(url); });
    if (base.starts_with("https://") && !url.starts_with("https://"))
        throw exception_io_data("HTTP redirect would downgrade HTTPS");
    return url;
}

struct MediaFireDownload {
    std::string url, referrer, policy;
    std::uint64_t size;
    std::wstring etag;
    PlaybackClock::time_point expires;
};

using MegaCipher = doujin::mega::WindowsCipher;

class RangeTransport {
public:
    RangeTransport(const std::string& url, const std::string& referrer, abort_callback& abort,
                   const MediaFireDownload* cached = nullptr) :
        url_(cached ? cached->url : url), referrer_(cached ? cached->referrer : referrer),
        policy_(cached ? cached->policy : std::string{}),
        origin_(cached || mediafire_share(url) ? doujin::stats::host_names[0]
                : mega_share(url)              ? doujin::stats::host_names[1]
                                               : "") {
        session_.value = WinHttpOpen(doujin::http_user_agent, doujin::live_smoke_enabled()?WINHTTP_ACCESS_TYPE_NO_PROXY:WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session_.value && !doujin::live_smoke_enabled() && GetLastError() == ERROR_INVALID_PARAMETER)
            session_.value = WinHttpOpen(doujin::http_user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session_.value) range_error("session open");
        const auto highest = doujin::http3::registry().global();
        capabilities_ = configure_http_capabilities(
            session_.value, doujin::live_smoke_enabled() ? std::min(highest, doujin::http3::Version::http2) : highest);
        if (!WinHttpSetTimeouts(session_.value, 6000, 7000, 7000, 7000))
            range_error("timeout configuration");
        if (!cached) {
            struct Adapter {
                bool (*matches)(std::string_view);
                void (RangeTransport::*resolve)(abort_callback&);
                const char* stage;
            };
            static constexpr Adapter adapters[]{
                {mediafire_share, &RangeTransport::resolve_mediafire, "MediaFire share-page resolution"},
                {mega_share, &RangeTransport::resolve_mega, "MEGA public-file resolution"},
            };
            for (const auto& adapter : adapters) {
                if (adapter.matches(url_)) {
                    const auto began = std::chrono::steady_clock::now();
                    bool resolved = false;
                    const auto record = [&] {
                        record_read(doujin::stats::Kind::request, 2, std::chrono::steady_clock::now() - began,
                                    host_of(url_), doujin::stats::Storage::plain, doujin::stats::Format::other,
                                    !resolved, 0);
                    };
                    try {
                        playback_stage(adapter.stage, [&] { (this->*adapter.resolve)(abort); });
                    } catch (...) {
                        record();
                        throw;
                    }
                    resolved = true;
                    record();
                    break;
                }
            }
        }
    }

    MediaFireDownload remember_download(std::uint64_t size, const std::wstring& etag) const {
        return {url_, referrer_, policy_, size, etag, PlaybackClock::now() + mediafire_link_lifetime};
    }

    void begin(const std::string& range, const std::wstring& validator, bool startup, abort_callback& abort,
               HttpResponse& response) const {
        response.trace = startup || trace_archive_requests.get();
        response.trace_context = "archive " + range;
        response.content = true;
        if (mega_cipher_) {
            const auto span = as_io([&] { return doujin::mega_range(range, mega_size_); });
            response.mega_range = span;
            response.url = url_;
            const auto query = response.url.find('?');
            auto end = query == std::string::npos ? response.url.size() : query;
            if (response.url[end - 1] == '/') response.url.erase(--end, 1);
            response.url.insert(end, "/" + std::to_string(span.first) + "-" + std::to_string(span.last));
            open({}, L"Accept-Encoding: identity\r\n", abort, response, true);
            return;
        }
        auto headers = L"Range: " + http_wide(range) + L"\r\nAccept-Encoding: identity\r\n";
        if (!validator.empty()) headers += L"If-Range: " + validator + L"\r\n";
        get(headers, abort, response, true);
    }

    void open_site_image(abort_callback& abort, HttpResponse& response) const {
        response.url = url_;
        const auto referring_url = doujin::navigation_referrer(referrer_, url_);
        open(referring_url, L"Accept: image/jpeg,image/png,image/x-icon,image/gif\r\nAccept-Encoding: identity\r\n",
             abort, response);
    }

    void decode_mega_range(std::uint64_t offset, Bytes& encrypted) const {
        std::lock_guard lock(cipher_mutex_);
        as_io([&] { mega_cipher_->decrypt(offset, encrypted); });
    }

private:
    struct Origin {
        Origin(const std::wstring& name, INTERNET_PORT target_port, INTERNET_SCHEME target_scheme)
            : host(name), port(target_port), scheme(target_scheme) {}
        std::wstring host;
        INTERNET_PORT port;
        INTERNET_SCHEME scheme;
        HttpHandle handle;
    };

    std::pair<HINTERNET, bool> connection_for(const std::wstring& host, INTERNET_PORT port,
                                              INTERNET_SCHEME scheme) const {
        std::lock_guard lock(origins_mutex_);
        const auto found = std::find_if(origins_.begin(), origins_.end(), [&](const auto& origin) {
            return origin.port == port && origin.scheme == scheme && _wcsicmp(origin.host.c_str(), host.c_str()) == 0;
        });
        if (found != origins_.end()) {
            origins_.splice(origins_.begin(), origins_, found);
            return {origins_.front().handle.value, true};
        }
        origins_.emplace_front(host, port, scheme);
        auto& connection = origins_.front().handle.value;
        connection = WinHttpConnect(session_.value, host.c_str(), port, 0);
        if (!connection) {
            const auto error = GetLastError();
            origins_.pop_front();
            range_error("connection setup", error);
        }
        if (origins_.size() > 32) origins_.pop_back();
        return {connection, false};
    }

    void get(const std::wstring& headers, abort_callback& abort, HttpResponse& response,
             bool archive_range = false) const {
        response.url = url_;
        auto referrer = referrer_;
        auto policy = policy_;
        constexpr std::wstring_view document = L"Accept: text/html,application/xhtml+xml;q=0.9,*/*;q=0.1\r\n";
        for (unsigned redirects = 0; ; ++redirects) {
            referrer = as_io([&] { return doujin::navigation_referrer(referrer, response.url, policy); });
            auto sent = headers;
            if (sent.starts_with(document))
                sent.replace(0, document.size(), http_wide(as_io([&] { return doujin::navigation_request_headers(referrer_, response.url); })));
            open(referrer, sent, abort, response, archive_range);
            const auto status = response.status;
            if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) return;
            const auto location = query_header(response.request.value, WINHTTP_QUERY_LOCATION);
            if (location.empty()) return;
            if (redirects == 5) throw exception_io_data("Too many HTTP redirects");
            if (auto next = response_referrer_policy(response.request.value); !next.empty()) policy = std::move(next);
            response.url = redirect_url(response.url, location);
            if (response.live) {response.live->complete=true;response.live->failure_stage="none";}
            response.live.reset();
            response.request.reset();
        }
    }

    // A slot for this host before the request goes out: waits while the host is at its cap or has asked
    // us to slow down; after 5 s of waiting at the cap (not during the host's delay) it goes over it.
    void acquire_slot(HttpResponse& response, abort_callback& abort) const {
        if (response.slot.held) return;
        const auto service = host_of(response.url);
        response.slot.host = service;
        response.slot.key = service != doujin::stats::Host::direct
                                ? std::string(doujin::stats::host_names[static_cast<std::size_t>(service)])
                                : lower_ascii(hostname(response.url));
        doujin::link::origins().note(response.slot.key, origin_, response.content);  // whose server this is
        doujin::host::Settings settings;
        settings.connections = static_cast<std::size_t>(connections_per_host.get());
        doujin::host::gate().configure(settings);
        const auto began = std::chrono::steady_clock::now();
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            const auto seconds = std::chrono::duration<double>(now.time_since_epoch()).count();
            const bool waited = now - began >= std::chrono::seconds(5);
            if (doujin::host::gate().try_acquire(response.slot.key, seconds, waited)) break;
            abort.check();
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        response.slot.held = true;
        response.slot.started = PlaybackClock::now();
        response.slot.abort = &abort;
        response.slot.exceptions = std::uncaught_exceptions();
        if (const auto waited = std::chrono::steady_clock::now() - began; waited >= std::chrono::milliseconds(250))
            timeline_event(began, waited, "waited for a connection to " + response.slot.key);
    }

    static void settle_slot(HttpResponse& response, HINTERNET request) {
        std::optional<double> retry_after;
        if (response.status == 429 || response.status == 503) {
            std::string ascii;
            for (const wchar_t unit : query_header(request, WINHTTP_QUERY_RETRY_AFTER))
                if (unit < 0x80) ascii.push_back(static_cast<char>(unit));
            retry_after = doujin::host::retry_after_seconds(ascii);
        }
        response.slot.category = doujin::stats::outcome_of_status(response.status, retry_after.has_value());
        auto& gate = doujin::host::gate();
        if (response.slot.category == 1) {
            const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            gate.rate_limited(response.slot.key, retry_after, now);
            console::print(("DoujinStyle: " + response.slot.key + " asked us to slow down (HTTP " +
                            std::to_string(response.status) + "); waiting " +
                            std::to_string(static_cast<int>(gate.waiting(response.slot.key, now) + 0.5)) +
                            " s, then at most " + std::to_string(gate.limit(response.slot.key)) + " connections").c_str());
        } else if (response.slot.category == 0) {
            gate.succeeded(response.slot.key);
        }
    }

    void open(const std::string& referrer, const std::wstring& headers, abort_callback& abort,
              HttpResponse& response, bool archive_range = false, std::string_view body = {}) const {
        abort.check();
        acquire_slot(response, abort);
        response.started = PlaybackClock::now();
        const auto wide = http_wide(response.url);
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof parts;
        parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
        if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts))
            range_error("URL parsing");
        if (!parts.lpszHostName || !parts.dwHostNameLength) throw exception_io_data("The link has no host name");
        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        if (doujin::live_smoke_enabled()) {
            const pfc::stringcvt::string_utf8_from_wide host_utf8(host.c_str());
            response.live=std::make_unique<doujin::live_smoke::Observation>();
            as_io([&] {response.live->begin(lower_ascii(host_utf8.get_ptr()),parts.nScheme,parts.nPort,
                response.url,body.empty()?L"GET":L"POST",body.size());});
        }
        if (!response.trace_context.empty()) {
            const pfc::stringcvt::string_utf8_from_wide host_utf8(host.c_str());
            response.trace_label = "DoujinStyle: HTTP " + std::to_string(session_id_) + "." +
                std::to_string(++requests_) + " " + response.trace_context + " host=" + host_utf8.get_ptr();
        }
        std::wstring path = parts.lpszUrlPath && parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
        if (parts.lpszExtraInfo && parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        const DWORD flags = (parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) |
            WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY;
        if(response.live) response.live->failure_stage="connection_setup";
        const auto [connection, reused_origin] = connection_for(host, parts.nPort, parts.nScheme);
        const auto referring_url = http_wide(referrer);
        const auto request = response.request.value = WinHttpOpenRequest(
            connection, body.empty() ? L"GET" : L"POST", path.c_str(), nullptr,
            referring_url.empty() ? WINHTTP_NO_REFERER : referring_url.c_str(), WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!request) {
            const auto error=GetLastError();
            if(response.live) response.live->failed("request_setup",error);
            range_error("request setup",error);
        }
        const char* protocols = capabilities_.label;
        const pfc::stringcvt::string_utf8_from_wide host_name(host.c_str());
        auto& versions = doujin::http3::registry();
        const auto site_limit = versions.limit(host_name.get_ptr());
        const auto allowed = doujin::http3::highest(capabilities_.highest, site_limit,
                                                    versions.allow(host_name.get_ptr(), archive_range));
        bool http3 = capabilities_.highest == doujin::http3::Version::http3;
#ifdef WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
        if (allowed < capabilities_.highest) {
            DWORD lowered = protocol_flags(allowed);
            if (WinHttpSetOption(request, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, &lowered, sizeof lowered)) {
                http3 = allowed == doujin::http3::Version::http3;
                if (site_limit && *site_limit == allowed)
                    protocols = allowed == doujin::http3::Version::http2 ? "HTTP/1.x, HTTP/2 (site limit)"
                                                                         : "HTTP/1.x (site limit)";
                else
                    protocols = archive_range ? "HTTP/1.x, HTTP/2 (host has not offered HTTP/3)"
                                              : "HTTP/1.x, HTTP/2 (HTTP/3 stalled on this host)";
            }
        }
#endif
        DWORD disabled_features = WINHTTP_DISABLE_REDIRECTS;
        if (!response.reuse_key.empty() && !doujin::connection_reuse::registry().reuse(response.reuse_key))
            disabled_features |= WINHTTP_DISABLE_KEEP_ALIVE;
        if (!WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled_features, sizeof disabled_features)) {
            const auto error=GetLastError();if(response.live) response.live->failed("redirect_configuration",error);
            range_error("redirect configuration",error);
        }
        if (response.live) {
            DWORD autologon=WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
            if (!WinHttpSetOption(request,WINHTTP_OPTION_AUTOLOGON_POLICY,&autologon,sizeof autologon)) {
                const auto error=GetLastError();response.live->failed("credential_policy",error);
                range_error("credential policy",error);
            }
        }
        if(response.live) response.live->failure_stage="request_send";
        const auto send_at = PlaybackClock::now();
        const auto body_size = static_cast<DWORD>(body.size());
        if (!WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(headers.size()),
                                body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                                body_size, body_size, 0)) {
            const auto error = GetLastError();
            if(response.live) response.live->failed("request_send",error);
            abort.check();
            if (!response.trace_label.empty())
                console::print((response.trace_label + " | send failed after " +
                                elapsed_text(send_at)).c_str());
            range_error("request send", error);
        }
        if(response.live) response.live->failure_stage="receive_headers";
        const auto sent_at = PlaybackClock::now();
        abort.check();
        if (!WinHttpReceiveResponse(request, nullptr)) {
            const auto error = GetLastError();
            if(response.live) response.live->failed("receive_headers",error);
            abort.check();
            if (!response.trace_label.empty())
                console::print((response.trace_label + " | receive headers failed after " +
                                elapsed_text(sent_at)).c_str());
            range_error("response", error);
        }
        response.headers_at = PlaybackClock::now();
        abort.check();
        DWORD status_bytes = sizeof response.status;
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &response.status, &status_bytes, WINHTTP_NO_HEADER_INDEX))
            range_error("response status");
        settle_slot(response, request);
        response.protocol = response_protocol(request);
        const bool offered_h3 = std::string_view(response.protocol) == "HTTP/3" || doujin::http3::offers_h3(alt_svc(request));
        if (offered_h3) versions.advertised(host_name.get_ptr());
        if (const auto used = doujin::http3::version_of(response.protocol))
            versions.observed(host_name.get_ptr(), *used, offered_h3,
                              std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::system_clock::now().time_since_epoch()).count());
        if (http3 && std::string_view(response.protocol) != "HTTP/3")
            if (const auto server = server_seconds(request)) {
                const auto waited = std::chrono::duration<double>(response.headers_at - send_at).count();
                if (doujin::http3::stalled(waited, *server) && doujin::http3::registry().stalled_host(host_name.get_ptr()))
                    console::print(("DoujinStyle: " + std::string(host_name.get_ptr()) + " waited " +
                                    elapsed_text(send_at, response.headers_at) + " before its headers with HTTP/3 "
                                    "permitted (the server answered in " + doujin::trace_duration(*server) +
                                    "); HTTP/3 is off for this host").c_str());
            }
#ifdef WINHTTP_OPTION_REQUEST_STATS
        {
            WINHTTP_REQUEST_STATS stats{};
            stats.cStats = WinHttpRequestStatLast;
            DWORD stats_size = sizeof stats;
            if (WinHttpQueryOption(request, WINHTTP_OPTION_REQUEST_STATS, &stats, &stats_size))
                response.new_connection = (stats.ullFlags & WINHTTP_REQUEST_STAT_FLAG_FIRST_REQUEST) != 0;
        }
#endif
        if(response.live) {response.live->headers(request,response.status);response.live->failure_stage="body_or_validation";}
        if (response.trace || (!response.trace_label.empty() && response.status >= 400)) {
            std::string closure;
            if (std::string_view(response.protocol) == "HTTP/1.x") {
                std::array<wchar_t, 128> value{};
                DWORD bytes = sizeof value;
                if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONNECTION, WINHTTP_HEADER_NAME_BY_INDEX,
                    value.data(), &bytes, WINHTTP_NO_HEADER_INDEX) && _wcsicmp(value.data(), L"close") == 0)
                    closure = " | server requested connection close";
            }
            console::print((response.trace_label + " | HTTP " + std::to_string(response.status) +
                " via " + response.protocol + " | allowed " + protocols +
                " | origin handle " + (reused_origin ? "reused" : "new") +
                " | local setup " + elapsed_text(response.started, send_at) +
                " | send " + elapsed_text(send_at, sent_at) +
                " | receive headers " + elapsed_text(sent_at, response.headers_at) +
                " | headers total " + elapsed_text(response.started, response.headers_at) +
                winhttp_diagnostics(request) + closure).c_str());
        }
    }

    void resolve_mediafire(abort_callback& abort) {
        HttpResponse response;
        response.trace = true;
        response.trace_context = "MediaFire share";
        get(L"Accept: text/html,application/xhtml+xml;q=0.9,*/*;q=0.1\r\nAccept-Encoding: identity\r\n", abort, response);
        console::print(("DoujinStyle: MediaFire share page HTTP " + std::to_string(response.status) +
                        " via " + response.protocol).c_str());
        if (response.status == 403)
            throw exception_io_data("MediaFire share page returned HTTP 403. In DoujinStyle Search, try Repair track metadata to check the current offer.");
        if (response.status != 200)
            throw exception_io_data(("MediaFire share page returned HTTP " + std::to_string(response.status)).c_str());
        if (!mediafire_share(response.url)) throw exception_io_data("Unexpected MediaFire share page destination");
        std::string page;
        PlaybackClock::time_point first;
        char block[8192];
        constexpr std::size_t limit = units::mebi{1};
        while (page.size() < limit) {
            abort.check();
            DWORD got = 0;
            const auto wanted = static_cast<DWORD>(std::min(sizeof block, limit - page.size()));
            if (!response.read(block, wanted, &got)) range_error("share page read");
            if (!got) break;
            if (page.empty()) first = PlaybackClock::now();
            page.append(block, got);
        }
        report_http_body(response, page.size(), first);
        auto link = as_io([&] {
            return doujin::extract_mediafire_download(page, response_referrer_policy(response.request.value));
        });
        const auto base = link.base.empty() ? response.url : redirect_url(response.url, http_wide(link.base));
        auto destination = link.href.starts_with("https://") ? std::move(link.href) : redirect_url(base, http_wide(link.href));
        as_io([&] { doujin::validate_url(destination); });
        if (!destination.starts_with("https://") || !hostname(destination).ends_with(".mediafire.com"))
            throw exception_io_data("Unexpected MediaFire download destination");
        url_ = std::move(destination);
        referrer_ = std::move(response.url);
        policy_ = std::move(link.policy);
    }

    void resolve_mega(abort_callback& abort) {
        const auto link = as_io([&] { return doujin::parse_mega_link(url_); });
        HttpResponse response;
        response.trace = true;
        response.trace_context = "MEGA public file";
        response.url = "https://g.api.mega.co.nz/cs?id=" + std::to_string(GetTickCount64());
        const auto body = R"([{"a":"g","p":")" + link.handle + R"(","g":1,"ssl":2}])";
        open({}, L"Content-Type: application/json\r\nAccept-Encoding: identity\r\n",
             abort, response, false, body);
        if (response.status != 200) throw exception_io_data(("MEGA public API returned HTTP " +
                                                            std::to_string(response.status)).c_str());
        std::string metadata;
        std::array<char, 4096> buffer{};
        while (metadata.size() < units::kibi{64}) {
            abort.check();
            DWORD count = 0;
            if (!response.read(buffer.data(), static_cast<DWORD>(buffer.size()), &count))
                range_error("MEGA public API read");
            if (!count) break;
            metadata.append(buffer.data(), count);
        }
        if (metadata.size() >= units::kibi{64}) throw exception_io_data("MEGA public API response was too large");
        const auto public_file = as_io([&] { return doujin::mega::parse_public_file(metadata); });
        mega_size_ = public_file.size;
        url_ = public_file.endpoint;
        mega_cipher_ = as_io([&] { return std::make_unique<MegaCipher>(link); });
    }

    HttpHandle session_;
    mutable std::mutex origins_mutex_;
    mutable std::list<Origin> origins_;
    inline static std::atomic<unsigned> next_session_id_ = 0;
    const unsigned session_id_ = ++next_session_id_;
    mutable std::atomic<unsigned> requests_{0};
    mutable std::mutex cipher_mutex_;
    HttpCapabilities capabilities_{"WinHTTP defaults", doujin::http3::Version::http1_1};
    std::string url_, referrer_, policy_;
    const std::string origin_;  // the hoster this link is for (its servers are its); empty for a direct link
    std::unique_ptr<MegaCipher> mega_cipher_;
    std::uint64_t mega_size_ = 0;
};

struct Span {
    std::uint64_t first;
    Bytes data;
};

// A stop token that fires when foobar2000's token does, for the span of one blocking wait.
class StopBridge {
public:
    explicit StopBridge(abort_callback& abort) : notify_(abort, [this] { source_.request_stop(); }) {}
    std::stop_token token() const { return source_.get_token(); }

private:
    std::stop_source source_;
    fb2k::abort_notify notify_;
};

class RangeObject {
public:
    // `opening` (offset, length): containers without a central directory (RAR member data) need no
    // ZIP tail; their first request is the member's first window, which the decoder reads next.
    RangeObject(const std::string& url, const std::string& referrer, abort_callback& abort,
                const MediaFireDownload* cached = nullptr,
                std::optional<std::pair<std::uint64_t, std::size_t>> opening = std::nullopt) :
        stats_host_(host_of(url)), transport_(url, referrer, abort, cached),
        archive_key_(url + "\n" + referrer + "\n") {
        if (opening && opening->second) {
            const auto [offset, length] = *opening;
            auto [head, bytes] = playback_stage("archive directory", [&] {
                return fetch("bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1), abort, length);
            });
            if (head.first != offset || head.last != offset + length - 1)
                throw exception_io_data("Archive host returned a mismatched member range");
            if (cached && (size_ != cached->size || (!cached->etag.empty() && etag_ != cached->etag)))
                throw exception_io_data("MediaFire archive no longer matches the recent download link");
            store_span(head.first, std::move(bytes), doujin::SpanCache::Retention::start);
            return;
        }
        auto [head, bytes] = playback_stage("archive directory", [&] {
            return fetch("bytes=-" + std::to_string(zip_tail_bytes), abort, zip_tail_bytes);
        });
        if (head.last != size_ - 1 || head.first != size_ - std::min<std::uint64_t>(size_, zip_tail_bytes))
            throw exception_io_data("Archive host returned a mismatched suffix range");
        if (cached && (size_ != cached->size || (!cached->etag.empty() && etag_ != cached->etag)))
            throw exception_io_data("MediaFire archive no longer matches the recent download link");
        tail_ = {head.first, std::move(bytes)};
    }

    MediaFireDownload remember_download() const {
        return transport_.remember_download(size_, etag_);
    }

    std::uint64_t size() const { return size_; }
    // For keeping the session between tracks: when it was last read, and dropping its bulk.
    std::chrono::steady_clock::time_point last_used() const {
        return std::chrono::steady_clock::time_point(
            std::chrono::steady_clock::duration(used_.load(std::memory_order_relaxed)));
    }
    void thin() {
        {
            std::lock_guard lock(cache_mutex_);
            spans_.thin();
            thinned_ = true;
        }
        resize_cache(readers_);
    }
    // Playback runs over stored members (archive offsets), for background readers to follow.
    doujin::PlaybackFollow& follow() { return follow_; }
    std::uint64_t body_bytes() const { return body_bytes_.load(); }
    unsigned range_count() const { return responses_.load(); }

    std::optional<doujin::ZipMember> locate_member(std::string_view name,
                                                   const std::optional<doujin::ZipLocator>& locator,
                                                   abort_callback& abort) {
        std::unique_lock<std::timed_mutex> lock(member_mutex_, std::defer_lock);
        wait_for_lock(lock, abort, "waited for another read of the archive directory");
        abort.check();
        return members_.locate(name, locator, [&] {
            const doujin::ZipReadAt read = [&](auto offset, auto data) {
                if (read_at(offset, data.data(), data.size(), abort) != data.size())
                    throw exception_io_data("Short read from ZIP directory");
            };
            return locator ? doujin::find_zip_member(size(), *locator, read) : doujin::find_zip_member(size(), name, read);
        });
    }

    // What this session holds in memory: cached spans and the archive's tail, its streams' chunks, and the bytes the
    // open-track tier keeps (counted there); the most it holds in use and once idle.
    struct Held {
        std::uint64_t spans = 0, streams = 0, kept = 0, active_bound = 0, idle_bound = 0;
    };
    Held held() {
        const std::lock_guard lock(cache_mutex_);
        Held out;
        out.kept = spans_.kept_bytes();
        out.spans = spans_.bytes() - out.kept + tail_.data.size();
        for (const auto& stream : streams_)
            for (const auto& chunk : stream.chunks) out.streams += chunk.data.size();
        const auto settings = stream_settings();
        out.active_bound = span_budget_ + settings.max_streams * settings.max_lead + tail_.data.size();
        out.idle_bound = span_starts + tail_.data.size() + out.streams;  // streams still winding down count
        return out;
    }

    // The open-track tier's ranges in this archive and the bytes kept for them (open_tracks.hpp).
    void keep(std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges, std::size_t budget) {
        const std::lock_guard lock(cache_mutex_);
        spans_.keep(std::move(ranges), budget);
    }
    std::uint64_t kept_within(std::uint64_t first, std::uint64_t last) {
        const std::lock_guard lock(cache_mutex_);
        return spans_.kept_within(first, last);
    }

    // Under cache_mutex_: keeps fetched bytes, counting those the open-track tier keeps.
    void store_span(std::uint64_t first, doujin::SpanCache::Bytes bytes,
                    doujin::SpanCache::Retention retention = doujin::SpanCache::Retention::normal, bool consumed = false) {
        const auto kept_writes = spans_.kept_writes();
        spans_.insert(first, std::move(bytes), retention, consumed);
        if (spans_.kept_writes() != kept_writes) g_open_track_writes.fetch_add(1, std::memory_order_relaxed);
    }

    // Archive cursor statistics: one distant read's inflated bytes, by the cursor it started from.
    // One file pre-warmed from this archive: its time, what was warmed (category), the requests and bytes it took.
    void record_prewarm(int category, std::chrono::steady_clock::duration took, std::uint32_t requests,
                        std::uint64_t bytes, doujin::stats::Storage storage, doujin::stats::Format format,
                        std::uint32_t track) noexcept {
        try {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(took).count();
            doujin::read_log.record({static_cast<std::uint64_t>(std::max<std::int64_t>(us, 1)),
                                     static_cast<doujin::stats::Prior>(category), stats_host_, storage, format,
                                     doujin::stats::Kind::prewarm,
                                     category == 2 ? doujin::stats::Outcome::failed : doujin::stats::Outcome::completed,
                                     track, requests, bytes});
        } catch (...) {
        }
    }

    // One distant read of a compressed member: the bytes it inflates to reach its target (the value), the cursor it
    // started from (category), and the range requests and response bytes until it got there.
    void record_archive_cursor(int category, std::uint64_t distance, std::uint32_t requests, std::uint64_t bytes,
                               doujin::stats::Format format, std::uint32_t track,
                               const std::array<std::uint32_t, doujin::stats::priors>& stages, doujin::stats::Reader reader,
                               std::uint32_t timeline) noexcept {
        try {
            doujin::stats::Start sample{std::max<std::uint64_t>(distance, 1), static_cast<doujin::stats::Prior>(category),
                                        stats_host_, doujin::stats::Storage::compressed, format,
                                        doujin::stats::Kind::archive_cursor, doujin::stats::Outcome::completed, track,
                                        requests, bytes};
            sample.stages = stages;
            sample.timeline = timeline;
            sample.reader = reader;
            doujin::read_log.record(sample);
        } catch (...) {
        }
    }

    // The host's measured throughput (bytes a second), when known (link_estimate.hpp).
    std::optional<double> throughput_estimate() const {
        const auto estimate = doujin::link::registry().estimate(reuse_key());
        if (const auto rate = estimate.throughput(false)) return rate;
        return estimate.throughput(true);
    }
    // Its first-byte time (seconds), reused connections first, when known.
    std::optional<double> first_byte_estimate() const {
        const auto estimate = doujin::link::registry().estimate(reuse_key());
        if (const auto seconds = estimate.first_byte(false)) return seconds;
        return estimate.first_byte(true);
    }

    std::filesystem::path checkpoint_directory(const doujin::ZipMember& entry) const {
        if (etag_.size() < 2 || etag_.front() != L'"' || etag_.back() != L'"') return {};
        // ETag is an opaque HTTP revision identifier. Encode UTF-16 into
        // UTF-8 without lossy wchar_t -> char truncation before hashing.
        if (etag_.size() > 4096) return {};
        const auto units = static_cast<int>(etag_.size());
        const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, etag_.data(),
                                               units, nullptr, 0, nullptr, nullptr);
        if (length <= 0) return {};
        std::string etag(static_cast<std::size_t>(length), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, etag_.data(), units,
                                etag.data(), length, nullptr, nullptr) != length)
            return {};
        const auto name = doujin::sha256_key(archive_key_ + etag + "\n" + std::to_string(size_) + "\n" +
                                     std::to_string(entry.offset) + "\n" + std::to_string(entry.packed_size) + "\n" +
                                     std::to_string(entry.size) + "\n" + std::to_string(entry.crc));
        if (name.empty()) return {};
        const auto profile = filesystem::g_get_native_path(core_api::get_profile_path());
        return std::filesystem::path(http_wide(profile.c_str())) / L"DoujinStyle" / L"Seek" / name;
    }

    void report(const char* stage) const {
        console::print((std::string("DoujinStyle: ") + stage + " | " + std::to_string(body_bytes()) +
                        " archive response bytes in " + std::to_string(responses_.load()) + " ranges | archive session age " +
                        elapsed_text(started_)).c_str());
    }

    void record_cursor(int move, std::uint64_t window, std::uint64_t distance) noexcept {
        try {
            doujin::read_log.record({window, static_cast<doujin::stats::Prior>(move), stats_host_,
                                     static_cast<doujin::stats::Storage>(stats_storage_.load(std::memory_order_relaxed)),
                                     static_cast<doujin::stats::Format>(stats_format_.load(std::memory_order_relaxed)),
                                     doujin::stats::Kind::cursor, doujin::stats::Outcome::completed,
                                     reading_track(), 1, distance});
        } catch (...) {
        }
    }

    void stats_context(doujin::stats::Storage storage, doujin::stats::Format format) {
        stats_storage_.store(static_cast<std::uint8_t>(storage), std::memory_order_relaxed);
        stats_format_.store(static_cast<std::uint8_t>(format), std::memory_order_relaxed);
    }

private:
    struct StreamReader {
        const void* token;
        std::uint64_t at;
        std::chrono::steady_clock::time_point touched;
        std::chrono::steady_clock::time_point joined;  // since then it has read in order: its listening
        std::uint64_t joined_at = 0;
        std::uint64_t largest_read = 0;
        bool whole = false;  // a conversion: reads all of it, never skips
    };
    // Why a stream's last reader left, in unused_category_names order.
    enum class Left : int { closed, moved_away, idle };
    struct Stream {
        std::vector<StreamReader> readers;  // empty while the stream waits for a reader to take it over
        std::chrono::steady_clock::time_point orphaned{};
        Left left = Left::closed;
        std::uint64_t origin = 0, start = 0, received = 0;
        std::uint64_t end = 0;         // shrinks when another stream starts inside it
        std::uint64_t served_end = 0;  // past the furthest byte a reader copied
        std::uint32_t served_readers = 0;
        std::uint64_t lead = 0;  // earned by its fastest reader; 0 until known
        std::deque<Span> chunks;  // [chunks.front().first, received)
        std::string track;        // the reference it was started for (statistics)
        std::pair<std::uint64_t, std::uint64_t> zone{1, 0};
        bool downloading = true, finished = false;
        abort_callback_impl abort;
        std::thread thread;
        std::uint64_t front() const { return std::min(origin, chunks.empty() ? received : chunks.front().first); }
    };

    static void detach(Stream& stream, const void* token, Left why) {
        const auto found = std::find_if(stream.readers.begin(), stream.readers.end(),
                                        [&](const StreamReader& reader) { return reader.token == token; });
        if (found == stream.readers.end()) return;
        stream.readers.erase(found);
        if (stream.readers.empty()) {
            stream.orphaned = std::chrono::steady_clock::now();
            stream.left = why;
        }
    }

    static void drop_idle(Stream& stream, const doujin::stream::Settings& settings) {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = stream.readers.begin(); it != stream.readers.end();) {
            if (std::chrono::duration<double>(now - it->touched).count() <= settings.idle_seconds) {
                ++it;
                continue;
            }
            it = stream.readers.erase(it);
            if (stream.readers.empty()) {
                stream.orphaned = now;
                stream.left = Left::idle;
            }
        }
    }

    static std::vector<std::uint64_t> positions(const Stream& stream) {
        std::vector<std::uint64_t> found;
        found.reserve(stream.readers.size());
        for (const auto& reader : stream.readers) found.push_back(reader.at);
        return found;
    }

    static std::uint64_t earned_lead(const Stream& stream, const doujin::stream::Settings& settings) {
        const auto now = std::chrono::steady_clock::now();
        const StreamReader* fastest = nullptr;
        std::uint64_t largest = 0;
        bool whole = false;
        for (const auto& reader : stream.readers) {
            largest = std::max(largest, reader.largest_read);
            whole = whole || reader.whole;
            if (!fastest || reader.at > fastest->at) fastest = &reader;
        }
        const auto floor = std::max<std::uint64_t>(2 * largest, units::kibi{256});
        if (!fastest) return floor;
        const auto listened = std::chrono::duration<double>(now - fastest->joined).count();
        const auto rate = listened >= 0.5 && fastest->at > fastest->joined_at
                              ? static_cast<double>(fastest->at - fastest->joined_at) / listened
                              : 0.0;
        return doujin::stream::lead_bytes(settings, rate, listened, floor, whole);
    }

    // Under cache_mutex_. Bytes a stream lets go go to the block cache, to leave first: they only use
    // room other readers' unread blocks do not need.
    void release(Stream& stream, doujin::stream::Settings settings) {
        if (stream.lead) settings.max_lead = stream.lead;
        const auto slowest = doujin::stream::slowest(positions(stream));
        while (!stream.chunks.empty()) {
            auto& chunk = stream.chunks.front();
            const bool read = slowest && doujin::stream::releasable(settings, chunk.first + chunk.data.size(), *slowest);
            if (!read && !doujin::stream::over_budget(settings, chunk.first, stream.received)) break;
            store_span(chunk.first, std::move(chunk.data), doujin::SpanCache::Retention::normal, true);
            stream.chunks.pop_front();
        }
    }

    // Under cache_mutex_: what a stream still holds when it ends goes to the block cache.
    void hand_over(Stream& stream) {
        for (auto& chunk : stream.chunks)
            store_span(chunk.first, std::move(chunk.data), doujin::SpanCache::Retention::normal, true);
        stream.chunks.clear();
    }

    // Readers wait for a stream only while it is moving.
    void set_zone(Stream& stream, std::pair<std::uint64_t, std::uint64_t> zone) {
        const auto found = std::find(in_flight_.begin(), in_flight_.end(), stream.zone);
        stream.zone = zone;
        if (found != in_flight_.end()) *found = zone;
    }

    static bool grace_over(const Stream& stream, const doujin::stream::Settings& settings) {
        return stream.readers.empty() &&
               doujin::stream::grace_over(settings, std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                                                  stream.orphaned).count());
    }

public:
    ~RangeObject() {
        std::list<Stream> ending;
        {
            std::lock_guard lock(cache_mutex_);
            for (auto& stream : streams_) stream.abort.abort();
            ending.splice(ending.end(), streams_);
        }
        for (auto& stream : ending)
            if (stream.thread.joinable()) stream.thread.join();
    }

    // Sequential readers share one long request per run of bytes (hosts that close every connection
    // make each window pay connect, TLS and slow start). Every read reports here.
    // `demand`: bytes the reader is known to need in order from `at` (0 when unknown).
    void stream_reader(const void* token, std::uint64_t at, std::uint64_t sequential, doujin::ReadClass klass,
                       std::uint64_t end, std::uint64_t demand = 0, std::uint64_t reading = 0) {
        const auto settings = stream_settings();
        const auto window = stream_window();
        const auto now = std::chrono::steady_clock::now();
        std::list<Stream> done;
        {
            std::lock_guard lock(cache_mutex_);
            for (auto it = streams_.begin(); it != streams_.end();) {
                const auto next = std::next(it);
                if (it->finished) done.splice(done.end(), streams_, it);
                it = next;
            }
            const auto holds = [&](const Stream& stream) {
                return doujin::stream::joins(at, stream.front(), stream.received, window) &&
                       (stream.downloading || at < stream.received);
            };
            Stream* mine = nullptr;
            for (auto& stream : streams_)
                for (const auto& reader : stream.readers)
                    if (reader.token == token) mine = &stream;
            if (mine && !holds(*mine)) {
                detach(*mine, token, Left::moved_away);
                mine = nullptr;
            }
            if (!mine)
                for (auto& stream : streams_)
                    if (!stream.abort.is_aborting() && holds(stream)) {
                        stream.readers.push_back({token, at, now, now, at, reading, klass == doujin::ReadClass::bulk});
                        ++stream.served_readers;
                        mine = &stream;
                        break;
                    }
            if (mine) {
                for (auto& reader : mine->readers)
                    if (reader.token == token) {
                        reader.at = at;
                        reader.touched = now;
                        reader.largest_read = std::max(reader.largest_read, reading);
                    }
                mine->served_end = std::max(mine->served_end, at);
                release(*mine, settings);
            } else {
                // A stream heading into this reader's bytes ends here, whether or not this reader streams.
                for (auto& stream : streams_)
                    if (stream.downloading)
                        if (const auto cut = doujin::stream::cut_before(stream.received, stream.end, at))
                            stream.end = *cut;
                start_stream(token, at, sequential, klass, end, demand, reading, settings, window);
            }
        }
        for (auto& stream : done) stream.thread.join();
    }

    // The reader is gone; its stream waits a moment for the next reader (the next track) to take it over.
    void end_stream(const void* token) noexcept {
        std::lock_guard lock(cache_mutex_);
        for (auto& stream : streams_) detach(stream, token, Left::closed);
    }

    static doujin::stream::Settings stream_settings() {
        doujin::stream::Settings settings;
        settings.enabled = stream_reads.get();
        settings.start_after = static_cast<std::uint64_t>(stream_start_kib.get()) * 1024;
        settings.max_lead = static_cast<std::uint64_t>(stream_lead_mib.get()) * 1024 * 1024;
        settings.idle_seconds = static_cast<double>(stream_idle_seconds.get());
        settings.max_streams = static_cast<std::size_t>(stream_max.get());
        settings.bulk_at_once = stream_bulk_at_once.get();
        settings.grace_seconds = static_cast<double>(stream_grace_ms.get()) / 1000.0;
        settings.start_lead_seconds = static_cast<double>(stream_start_lead_s.get());
        settings.steady_lead_seconds =
            std::max(settings.start_lead_seconds, static_cast<double>(stream_steady_lead_s.get()));
        return settings;
    }

    static std::uint64_t stream_window() { return static_cast<std::uint64_t>(window_max_kib.get()) * 1024; }

    // Every reader of this archive counts toward its cache budget while it is open.
    void reader_opened() noexcept {
        {
            std::lock_guard lock(cache_mutex_);
            thinned_ = false;  // in use again
        }
        resize_cache(++readers_);
    }
    void reader_closed() noexcept { resize_cache(--readers_); }
    void resize_cache(std::size_t readers) noexcept {
        constexpr std::uint64_t mib = units::mebi{1};
        std::lock_guard lock(cache_mutex_);
        const auto budget = doujin::stream::cache_budget(readers, 16 * mib,
            static_cast<std::uint64_t>(cache_per_reader_mib.get()) * mib,
            static_cast<std::uint64_t>(cache_ceiling_mib.get()) * mib, thinned_);
        spans_.set_budget(static_cast<std::size_t>(budget));
        span_budget_ = budget;
    }

    void record_saved(const ReadTally& tally) noexcept {
        if (!tally.total) return;
        const auto reads = static_cast<std::uint32_t>(std::min<std::uint64_t>(tally.reads, UINT32_MAX));
        if (tally.cached) record_value(doujin::stats::Kind::saved, 0, tally.cached, tally.total, reads);
        if (tally.joined) record_value(doujin::stats::Kind::saved, 1, tally.joined, tally.total, reads);
    }

    std::size_t sized_window(std::size_t base, doujin::ReadClass klass) {
        if (!base || klass == doujin::ReadClass::interactive || klass == doujin::ReadClass::metadata) return base;
        doujin::link::Policy policy;
        policy.target_seconds =
            static_cast<double>(klass == doujin::ReadClass::bulk ? window_bulk_ms.get() : window_playback_ms.get()) / 1000.0;
        policy.minimum = static_cast<std::uint64_t>(window_min_kib.get()) * 1024;
        policy.maximum = std::max<std::uint64_t>(policy.minimum, static_cast<std::uint64_t>(window_max_kib.get()) * 1024);
        const auto key = reuse_key();
        const auto estimate = doujin::link::registry().estimate(key);
        const bool fresh = !doujin::connection_reuse::registry().reuse(key);
        const auto sized = doujin::link::window(estimate, fresh, policy);
        if (!sized || *sized >= base) {
            window_reason_ = 4;  // the reader's own
            return base;
        }
        const auto chosen = static_cast<std::size_t>(std::clamp<std::uint64_t>(std::min<std::uint64_t>(base, *sized),
                                                                              policy.minimum, policy.maximum));
        window_reason_ = chosen <= policy.minimum ? 2 : chosen >= policy.maximum ? 3 : 0;
        if (chosen != base && chosen != last_sized_.exchange(chosen)) {
            char text[160];
            std::snprintf(text, sizeof text, " window %zu KiB (asked %zu KiB; %.0f KB/s, first byte %.0f ms)",
                          chosen / 1024, base / 1024, estimate.throughput(fresh).value_or(0) / 1000.0,
                          estimate.first_byte(fresh).value_or(0) * 1000.0);
            timeline_event(std::chrono::steady_clock::now(), {}, key + text);
        }
        return chosen;
    }

    std::size_t read_at(std::uint64_t at, void* output, std::size_t requested, abort_callback& abort,
                        std::size_t read_ahead = block_size, std::uint64_t end_limit = UINT64_MAX,
                        std::size_t exact_range_limit = stream_block_size,
                        doujin::ReadClass klass = doujin::ReadClass::metadata) {
        read_ahead = sized_window(read_ahead, klass);
        // Steady playback reads that had to wait are next-chunk samples; cache hits are not.
        const auto asked = Clock::now();
        g_read_effort = 0;
        struct ChunkSample {
            RangeObject& owner;
            const abort_callback& abort;
            Clock::time_point asked;
            bool steady;
            int exceptions = std::uncaught_exceptions();
            ~ChunkSample() {
                g_decode_effort = std::max(g_decode_effort, g_read_effort);
                if (steady && g_read_effort > 0)
                    owner.record(doujin::stats::Kind::chunk, g_read_effort - 1, asked,
                                 outcome_of(std::uncaught_exceptions() > exceptions, abort), 0);
            }
        } chunk{*this, abort, asked, klass == doujin::ReadClass::streaming};
        used_.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
        const auto limit = std::min(size_, end_limit);
        if (at >= limit) return 0;
        auto* dst = static_cast<unsigned char*>(output);
        const auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>(requested, limit - at));
        std::size_t written = 0;
        while (written < wanted) {
            abort.check();
            const bool consumed = klass == doujin::ReadClass::streaming;
            auto count = copy_cached(at, dst + written, wanted - written, consumed);
            auto* source = &g_read_tally.cached;
            if (!count && await_in_flight(at, abort)) {
                count = copy_cached(at, dst + written, wanted - written, consumed);
                if (count) g_read_effort = std::max(g_read_effort, 1);
                source = &g_read_tally.joined;
            }
            if (!count) {
                const auto queued = Clock::now();
                const doujin::FetchTurn turn(gate_, klass, [&] { abort.check(); });
                if (const auto now = Clock::now(); now - queued >= std::chrono::milliseconds(250)) {
                    timeline_event(queued, now - queued, "waited for another read's request (byte " +
                                                         std::to_string(at) + ")");
                    console::print(("DoujinStyle: archive range waited " + elapsed_text(queued, now) +
                                    " for byte " + std::to_string(at) + " (" + doujin::read_class_name(klass) + ")").c_str());
                }
                abort.check();
                count = copy_cached(at, dst + written, wanted - written, consumed);
                if (count) g_read_effort = std::max(g_read_effort, 1);  // another read fetched it meanwhile
                source = &g_read_tally.joined;
                if (!count) {
                    count = fetch_and_copy(at, limit, read_ahead, exact_range_limit, dst + written,
                                           wanted - written, abort, klass);
                    source = nullptr;
                }
            }
            if (source) *source += count;
            g_read_tally.total += count;
            written += count;
            at += count;
        }
        ++g_read_tally.reads;
        return written;
    }

private:
    // Checks a range response against the archive as first seen; returns its Content-Range.
    doujin::ContentRange checked_range(const HttpResponse& response, std::uint64_t byte_limit) {
        const auto request = response.request.value;
        const auto status = response.status;
        const auto encoding = query_header(request, WINHTTP_QUERY_CONTENT_ENCODING);
        if (!encoding.empty() && _wcsicmp(encoding.c_str(), L"identity") != 0)
            throw exception_io_data("Archive response has unexpected Content-Encoding");
        const auto range_header = query_header(request, WINHTTP_QUERY_CONTENT_RANGE);
        const auto range = response.mega_range ? *response.mega_range : as_io([&] {
            // Content-Range is an ASCII grammar. Reject non-ASCII bytes
            // rather than truncating wchar_t values under Windows.
            std::string ascii;
            ascii.reserve(range_header.size());
            for (const wchar_t unit : range_header) {
                if (unit < 0x20 || unit > 0x7E)
                    throw exception_io_data("Archive Content-Range is not ASCII");
                ascii.push_back(static_cast<char>(unit));
            }
            return doujin::parse_content_range(ascii);
        });
        if (response.mega_range && status == 206 && range_header != L"bytes " + std::to_wstring(range.first) +
            L"-" + std::to_wstring(range.last) + L"/" + std::to_wstring(range.size))
            throw exception_io_data("MEGA storage returned a mismatched Content-Range");
        const auto etag = response.mega_range ? std::wstring{} : query_header(request, WINHTTP_QUERY_ETAG);
        const auto modified = response.mega_range ? std::wstring{} : query_header(request, WINHTTP_QUERY_LAST_MODIFIED);
        const auto length = range.last - range.first + 1;
        if (length > byte_limit) throw exception_io_data("Unexpectedly large HTTP range");
        const auto content_length = query_header(request, WINHTTP_QUERY_CONTENT_LENGTH);
        if (!content_length.empty() && content_length != std::to_wstring(length))
            throw exception_io_data("Archive Content-Length disagrees with Content-Range");
        if (size_ == 0) {
            size_ = range.size;
            if (!etag.starts_with(L"W/")) etag_ = etag;
            modified_ = modified;
        } else if (size_ != range.size || (!etag_.empty() && !etag.empty() && etag != etag_) ||
                   (etag_.empty() && !modified_.empty() && !modified.empty() && modified != modified_)) {
            throw exception_io_data("Archive changed while reading");
        }
        return range;
    }

    // Under cache_mutex_.
    void start_stream(const void* token, std::uint64_t at, std::uint64_t sequential, doujin::ReadClass klass,
                      std::uint64_t end, std::uint64_t demand, std::uint64_t reading,
                      const doujin::stream::Settings& settings, std::uint64_t window) {
        if (!size_ || stream_failures_ >= 3 ||
            !doujin::stream::should_start(settings, klass, sequential, demand))
            return;
        const auto downloading = static_cast<std::size_t>(
            std::count_if(streams_.begin(), streams_.end(), [](const Stream& stream) { return stream.downloading; }));
        const auto waiting = static_cast<std::size_t>(std::count_if(streams_.begin(), streams_.end(), [](const Stream& stream) {
            return stream.downloading && stream.readers.empty() && !stream.abort.is_aborting();
        }));
        if (!doujin::stream::room_for(settings, downloading, waiting)) return;
        if (!doujin::stream::room_for(settings, downloading))
            for (auto& stream : streams_)
                if (stream.downloading && stream.readers.empty() && !stream.abort.is_aborting()) {
                    stream.abort.abort();  // a stream waiting for a next reader gives its slot to this one
                    break;
                }
        std::vector<std::uint64_t> origins;
        for (const auto& stream : streams_) origins.push_back(stream.start);
        const auto from = spans_.covered_until(at);
        end = doujin::stream::end_before(from, std::min(end, size_), origins);
        if (from >= end) return;
        // A stream behind this one stops where this one begins.
        for (auto& stream : streams_)
            if (stream.downloading && stream.received <= from && from < stream.end) stream.end = from;
        auto& stream = streams_.emplace_back();
        stream.readers.push_back({token, at, std::chrono::steady_clock::now(), std::chrono::steady_clock::now(), at,
                                  reading, klass == doujin::ReadClass::bulk});
        stream.served_readers = 1;
        stream.origin = at;
        stream.start = stream.received = stream.served_end = from;
        stream.end = end;
        stream.zone = doujin::stream::wait_zone(from, end, window);
        in_flight_.push_back(stream.zone);
        try {
            stream.track = g_reading_path ? *g_reading_path : std::string{};  // its samples name the track it reads for
            stream.thread = std::thread([this, &stream, settings] {
                const ReadingTrack reading(stream.track);
                run_stream(stream, settings);
            });
        } catch (...) {
            in_flight_.pop_back();
            streams_.pop_back();
        }
    }

    static std::chrono::steady_clock::duration refetch_window() {
        return std::chrono::seconds(refetch_recent_seconds.get());
    }

    // Under cache_mutex_: how much of [first, first + count) was fetched before; it is fetched now.
    doujin::FetchedRanges::Overlap seen_before(std::uint64_t first, std::uint64_t count) {
        const auto now = doujin::FetchedRanges::Clock::now();
        const auto seen = fetched_.overlap(first, first + count - 1, now, refetch_window());
        fetched_.add(first, first + count - 1, now);
        return seen;
    }

    void record_refetched(const doujin::FetchedRanges::Overlap& seen, std::uint64_t requested) noexcept {
        if (seen.recent) record_value(doujin::stats::Kind::refetched, 0, seen.recent, requested);
        if (seen.older) record_value(doujin::stats::Kind::refetched, 1, seen.older, requested);
    }

    void account_fetched(std::uint64_t first, std::uint64_t count) noexcept {
        if (!count) return;
        try {
            doujin::FetchedRanges::Overlap seen;
            {
                std::lock_guard lock(cache_mutex_);
                seen = seen_before(first, count);
            }
            record_refetched(seen, count);
        } catch (...) {
        }
    }

    void run_stream(Stream& stream, doujin::stream::Settings settings) noexcept {
        using SteadyClock = std::chrono::steady_clock;
        const auto began = SteadyClock::now();
        const auto window = stream_window();
        std::uint64_t start = 0, received = 0, end = 0;
        {
            std::lock_guard lock(cache_mutex_);
            start = received = stream.start;
            end = stream.end;
        }
        const char* reason = "finished";
        auto outcome = doujin::stats::Outcome::completed;
        doujin::FetchedRanges::Overlap seen;
        try {
            timeline_event(began, {}, reuse_key() + " stream from byte " + std::to_string(start));
            HttpResponse response;
            response.reuse_key = reuse_key();
            const auto& validator = etag_.empty() ? modified_ : etag_;
            transport_.begin("bytes=" + std::to_string(start) + "-" + std::to_string(end - 1), validator, false,
                             stream.abort, response);
            if (response.status != 206 && !(response.mega_range && response.status == 200)) {
                reason = "refused";
                outcome = doujin::stats::Outcome::failed;
            } else {
                const auto range = checked_range(response, end - start);
                if (range.first != start || range.last != end - 1)
                    throw exception_io_data("Archive host returned a mismatched byte range");
                if (response.headers_at != PlaybackClock::time_point{} && response.headers_at > response.started)
                    record_value(doujin::stats::Kind::first_byte, response.new_connection ? 0 : 1,
                                 static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     response.headers_at - response.started).count()), 0);
                PlaybackClock::time_point first_body{};
                Bytes piece(block_size);
                constexpr std::uint64_t sample_bytes = units::mebi{4};  // one Throughput sample per 4 MiB read
                std::uint64_t sample_received = 0;
                SteadyClock::duration sample_time{};
                std::uint64_t buffered = 0;  // after a pause, bytes the system kept receiving come at once
                for (;;) {
                    // Paced by the slowest reader; with none, it waits for one to take over.
                    bool stop = false;
                    for (;;) {
                        bool pause = false;
                        {
                            std::lock_guard lock(cache_mutex_);
                            end = stream.end;
                            drop_idle(stream, settings);
                            if (received >= end) {
                                stop = true;
                            } else if (grace_over(stream, settings)) {
                                reason = "no reader";
                                stop = true;
                            } else {
                                const auto fastest = doujin::stream::fastest(positions(stream));
                                stream.lead = earned_lead(stream, settings);
                                auto paced = settings;
                                paced.max_lead = stream.lead;
                                pause = !fastest || doujin::stream::should_pause(paced, received, *fastest);
                            }
                            set_zone(stream, pause ? std::pair<std::uint64_t, std::uint64_t>{1, 0}
                                                   : doujin::stream::wait_zone(received, end, window));
                        }
                        if (stop || !pause) break;
                        buffered = settings.max_lead;
                        sample_received = 0;
                        sample_time = {};
                        stream.abort.check();
                        std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    }
                    if (stop) break;
                    stream.abort.check();
                    const auto asked = SteadyClock::now();
                    DWORD count = 0;
                    const auto wanted = static_cast<DWORD>(std::min<std::uint64_t>(piece.size(), end - received));
                    if (!response.read(piece.data(), wanted, &count) || !count) {
                        reason = "connection ended";
                        if (received - start < window) outcome = doujin::stats::Outcome::failed;
                        break;
                    }
                    if (first_body == PlaybackClock::time_point{}) first_body = PlaybackClock::now();
                    Bytes got(piece.begin(), piece.begin() + count);
                    if (response.mega_range) transport_.decode_mega_range(received, got);
                    {
                        std::lock_guard lock(cache_mutex_);
                        auto& chunks = stream.chunks;
                        if (!chunks.empty() && chunks.back().data.size() + count <= block_size)
                            chunks.back().data.insert(chunks.back().data.end(), got.begin(), got.end());
                        else
                            chunks.push_back({received, std::move(got)});
                        const auto again = seen_before(received, count);
                        seen.recent += again.recent;
                        seen.older += again.older;
                        received += count;
                        stream.received = received;
                        release(stream, settings);
                        set_zone(stream, doujin::stream::wait_zone(received, stream.end, window));
                    }
                    in_flight_done_.notify_all();
                    body_bytes_.fetch_add(count, std::memory_order_relaxed);
            g_fetched_bytes.fetch_add(count, std::memory_order_relaxed);
                    if (buffered) {
                        buffered -= std::min<std::uint64_t>(buffered, count);
                        continue;
                    }
                    sample_received += count;
                    sample_time += SteadyClock::now() - asked;
                    if (sample_received >= sample_bytes) {
                        const auto seconds = std::chrono::duration<double>(sample_time).count();
                        if (seconds > 0)
                            record_value(doujin::stats::Kind::throughput, 2,
                                         static_cast<std::uint64_t>(static_cast<double>(sample_received) / seconds),
                                         sample_received);
                        sample_received = 0;
                        sample_time = {};
                    }
                }
                report_http_body(response, static_cast<std::size_t>(received - start), first_body);
            }
        } catch (const exception_aborted&) {
            reason = "stopped";
            outcome = doujin::stats::Outcome::cancelled;
        } catch (const std::exception& error) {
            reason = "failed";
            outcome = doujin::stats::Outcome::failed;
            try {
                console::print(("DoujinStyle: " + reuse_key() + " stream failed: " + error.what()).c_str());
            } catch (...) {
            }
        } catch (...) {
            reason = "failed";
            outcome = doujin::stats::Outcome::failed;
        }
        // The connection is closed; readers keep reading what the stream holds.
        {
            std::lock_guard lock(cache_mutex_);
            stream.downloading = false;
            const auto zone = std::find(in_flight_.begin(), in_flight_.end(), stream.zone);
            if (zone != in_flight_.end()) in_flight_.erase(zone);
            stream.zone = {1, 0};
        }
        in_flight_done_.notify_all();
        if (outcome == doujin::stats::Outcome::failed) ++stream_failures_;
        const auto took = SteadyClock::now() - began;
        record(doujin::stats::Kind::request, 4, began, outcome, received - start);
        record_refetched(seen, received - start);
        try {
            for (;;) {
                {
                    std::lock_guard lock(cache_mutex_);
                    drop_idle(stream, settings);
                    release(stream, settings);
                    if (stream.chunks.empty() || grace_over(stream, settings)) break;
                }
                stream.abort.check();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        } catch (...) {
        }
        std::uint64_t unused = 0;
        int category = 3;
        std::uint32_t readers = 0;
        {
            std::lock_guard lock(cache_mutex_);
            unused = received - std::clamp(stream.served_end, start, received);
            if (stream.readers.empty()) category = static_cast<int>(stream.left);
            readers = stream.served_readers;
            hand_over(stream);
        }
        record_value(doujin::stats::Kind::unused, category, unused, received - start, readers);
        try {
            const auto summary = " stream " + std::to_string((received - start) / 1024) + " KiB from byte " +
                                 std::to_string(start) + " in " + elapsed_text(began, began + took) + " (" + reason +
                                 "); " + std::to_string(unused / 1024) + " KiB unused, " + std::to_string(readers) +
                                 (readers == 1 ? " reader" : " readers");
            timeline_event(began, took, reuse_key() + summary);
            if (!core_api::is_shutting_down()) console::print(("DoujinStyle: " + reuse_key() + summary).c_str());
        } catch (...) {
        }
        std::lock_guard lock(cache_mutex_);
        stream.finished = true;
    }

    std::size_t copy_cached(std::uint64_t at, unsigned char* out, std::size_t wanted, bool consumed = false) {
        const auto copy = [&](const Span& span) -> std::size_t {
            if (at < span.first || at - span.first >= span.data.size()) return 0;
            const auto offset = static_cast<std::size_t>(at - span.first);
            const auto count = std::min(span.data.size() - offset, wanted);
            std::memcpy(out, span.data.data() + offset, count);
            return count;
        };
        // The archive tail is immutable after opening and survives audio cache eviction.
        if (const auto count = copy(tail_)) return count;
        std::lock_guard lock(cache_mutex_);
        const auto kept_reads = spans_.kept_reads();
        if (const auto count = spans_.copy(at, out, wanted, consumed)) {
            g_session_reads.fetch_add(1, std::memory_order_relaxed);
            if (spans_.kept_reads() != kept_reads) g_open_track_reads.fetch_add(1, std::memory_order_relaxed);
            return count;
        }
        for (auto& stream : streams_)
            for (const auto& chunk : stream.chunks)
                if (const auto count = copy(chunk)) {
                    stream.served_end = std::max(stream.served_end, at + count);
                    return count;
                }
        return 0;
    }

    std::size_t fetch_and_copy(std::uint64_t at, std::uint64_t limit, std::size_t read_ahead, std::size_t exact_range_limit,
                               unsigned char* out, std::size_t wanted, abort_callback& abort,
                               doujin::ReadClass klass = doujin::ReadClass::metadata) {
        // Healing: transient failures (timeouts, resets, 429/5xx, truncated bodies) get bounded,
        // abortable retries; changed, forbidden or missing archives stay fatal. Bytes an
        // interrupted attempt received are kept, so a retry serves them and fetches the rest.
        for (unsigned attempt = 1;; ++attempt) {
            if (attempt > 1)
                if (const auto count = copy_cached(at, out, wanted)) return count;
            // Exact reads pass zero; start/seek windows begin at the start position; other windows
            // align down to the cache block (fetch_gate.hpp fetch_start).
            auto start = doujin::fetch_start(at, read_ahead, klass, block_size);
            auto window = read_ahead ? read_ahead : std::min(wanted, exact_range_limit);
            int reason = read_ahead ? window_reason_.load(std::memory_order_relaxed) : 4;
            // Playback and conversion reads (start and seek windows, an inflater's input, streaming
            // windows) reach as far as beats another round trip to this host, filling whole cache blocks.
            if (reach_percent.get() > 0 && doujin::reaches(klass)) {
                const auto key = reuse_key();
                const auto reached = doujin::link::reach(
                    doujin::link::registry().estimate(key), !doujin::connection_reuse::registry().reuse(key), at, window,
                    block_size, static_cast<std::uint64_t>(window_max_kib.get()) * 1024,
                    static_cast<double>(reach_percent.get()) / 100.0);
                if (reached > window) {
                    window = static_cast<std::size_t>(reached);
                    reason = 5;
                }
            }
            auto end = start + std::min<std::uint64_t>(limit - start, window) - 1;
            if (at < tail_.first) end = std::min(end, tail_.first - 1);
            {
                std::lock_guard lock(cache_mutex_);
                std::tie(start, end) = spans_.trim(at, start, end);
                in_flight_.emplace_back(start, end);
            }
            const struct InFlight {
                RangeObject& owner;
                std::pair<std::uint64_t, std::uint64_t> range;
                ~InFlight() {
                    {
                        std::lock_guard lock(owner.cache_mutex_);
                        const auto found = std::find(owner.in_flight_.begin(), owner.in_flight_.end(), range);
                        if (found != owner.in_flight_.end()) owner.in_flight_.erase(found);
                    }
                    owner.in_flight_done_.notify_all();
                }
            } in_flight{*this, {start, end}};
            g_range_transient = false;
            try {
                g_fetch_attempt = attempt;
                record_value(doujin::stats::Kind::window, reason, end - start + 1, 0);
                auto [range, bytes] = fetch("bytes=" + std::to_string(start) + "-" + std::to_string(end), abort, window);
                g_fetch_attempt = 1;
                if (range.first != start || range.last != end)
                    throw exception_io_data("Archive host returned a mismatched byte range");
                const auto offset = static_cast<std::size_t>(at - start);
                const auto count = std::min(bytes.size() - offset, wanted);
                std::memcpy(out, bytes.data() + offset, count);
                std::lock_guard lock(cache_mutex_);
                g_session_writes.fetch_add(1, std::memory_order_relaxed);
                store_span(start, std::move(bytes), klass == doujin::ReadClass::interactive
                                                           ? doujin::SpanCache::Retention::start
                                                           : doujin::SpanCache::Retention::normal);
                return count;
            } catch (const exception_aborted&) {
                throw;
            } catch (const exception_io_data& error) {
                if (!g_range_transient || attempt >= doujin::range_retry::max_attempts) throw;
                console::print(("DoujinStyle: archive range retry " + std::to_string(attempt) + " of " +
                                std::to_string(doujin::range_retry::max_attempts - 1) + " after: " + error.what()).c_str());
                const auto until = std::chrono::steady_clock::now() + doujin::range_retry::delay(attempt);
                if (!doujin::stop::sleep_until(StopBridge(abort).token(), until)) abort.check();
            }
        }
    }

    std::pair<doujin::ContentRange, Bytes> fetch(const std::string& header, abort_callback& abort,
                                                std::size_t byte_limit = block_size) {
        const auto& validator = etag_.empty() ? modified_ : etag_;
        // Declared before the sample, which reads it on the way out.
        HttpResponse response;
        response.reuse_key = reuse_key();
        struct RequestSample {
            RangeObject& owner;
            const abort_callback& abort;
            Clock::time_point asked = Clock::now();
            const HttpResponse* response = nullptr;
            const std::string* range = nullptr;
            std::uint64_t bytes = 0;
            int exceptions = std::uncaught_exceptions();
            ~RequestSample() {
                const bool retried = g_fetch_attempt > 1;
                const bool fresh = response && response->new_connection;
                g_read_effort = std::max(g_read_effort, retried ? 4 : fresh ? 3 : 2);
                owner.record(doujin::stats::Kind::request, retried ? 3 : fresh ? 1 : 0, asked,
                             outcome_of(std::uncaught_exceptions() > exceptions, abort), bytes);
                if (!response) return;
                try {
                    const auto seconds = std::chrono::duration<double>(Clock::now() - asked).count();
                    const auto& key = response->reuse_key;
                    std::string phases;
                    const auto first_byte = response->headers_at == PlaybackClock::time_point{} ? seconds
                        : std::chrono::duration<double>(response->headers_at - asked).count();
                    if (response->headers_at != PlaybackClock::time_point{} &&
                        std::uncaught_exceptions() == exceptions)
                    {
                        doujin::link::registry().record(key, {fresh, first_byte, std::max(0.0, seconds - first_byte), bytes},
                                                        static_cast<double>(link_weight_percent.get()) / 100.0);
                        owner.record_value(doujin::stats::Kind::first_byte, fresh ? 0 : 1,
                                           static_cast<std::uint64_t>(first_byte * 1e6), bytes);
                        if (bytes >= doujin::link::Estimate::throughput_floor && seconds > first_byte)
                            owner.record_value(doujin::stats::Kind::throughput, fresh ? 0 : 1,
                                               static_cast<std::uint64_t>(static_cast<double>(bytes) / (seconds - first_byte)), bytes);
                    }
                    if (doujin::connection_reuse::registry().record(key, fresh, first_byte)) {
                        const auto health = doujin::connection_reuse::registry().health(key);
                        char text[160];
                        std::snprintf(text, sizeof text, "requests on a reused connection stall (%.1f s, against %.2f s "
                                      "on a new one); a new connection per request this session",
                                      health.stalled_seconds(), health.new_median());
                        console::print(("DoujinStyle: " + key + ": " + text).c_str());
                        timeline_event(Clock::now(), {}, key + ": " + text);
                    }
                    if (seconds >= 2.0) {
#ifdef WINHTTP_OPTION_REQUEST_TIMES
                        WINHTTP_REQUEST_TIMES times{};
                        times.cTimes = WinHttpRequestTimeLast;
                        DWORD times_size = sizeof times;
                        if (response->request.value &&
                            WinHttpQueryOption(response->request.value, WINHTTP_OPTION_REQUEST_TIMES, &times, &times_size))
                            phases = ": " + request_phases(times);
#endif
                        console::print(("DoujinStyle: slow " + key + " archive request " + elapsed_text(asked) +
                                        " (" + (fresh ? "new" : "reused") + " connection, " + response->protocol +
                                        ", " + std::to_string(bytes) + " bytes)" + phases).c_str());
                    }
                    if (response->headers_at != PlaybackClock::time_point{} && seconds > first_byte && bytes) {
                        char transfer[96];
                        const auto rate = static_cast<double>(bytes) / (seconds - first_byte);
                        std::snprintf(transfer, sizeof transfer, " \xc2\xb7 transfer %s at %.2f MiB/s",
                                      doujin::trace_duration(seconds - first_byte).c_str(), rate / 1048576.0);
                        phases = transfer + phases;
                    }
                    if (g_stage_trace)
                        timeline_event(asked, Clock::now() - asked,
                                       key + " request " + (range ? *range : std::string{}) + " \xc2\xb7 " +
                                       std::to_string(bytes) + " B \xc2\xb7 " + (fresh ? "new" : "reused") +
                                       " connection \xc2\xb7 " + response->protocol +
                                       (retried ? " \xc2\xb7 retry" : "") +
                                       (std::uncaught_exceptions() > exceptions ? " \xc2\xb7 failed" : "") + phases);
                } catch (...) {}
            }
        } sample{*this, abort};
        sample.response = &response;
        sample.range = &header;
        transport_.begin(header, validator, responses_.load() < 4, abort, response);
        const auto request = response.request.value;
        const auto status = response.status;
        const bool valid_status = status == 206 || (response.mega_range && status == 200);
        if (size_ == 0 || !valid_status || std::string_view(last_protocol_.load()) != response.protocol) {
            console::print(("DoujinStyle: archive " + header + " HTTP " + std::to_string(status) +
                            " via " + response.protocol).c_str());
            last_protocol_ = response.protocol;
        }
        if (!valid_status) g_range_transient = doujin::range_retry::retryable_status(status);
        if (!valid_status && response.mega_range)
            throw exception_io_data(("MEGA archive range returned HTTP " + std::to_string(status)).c_str());
        if (!valid_status)
            throw exception_io_data(("Archive range returned HTTP " + std::to_string(status) + ", expected 206").c_str());
        const auto range = checked_range(response, byte_limit);
        const auto length = range.last - range.first + 1;
        const auto content_length = query_header(request, WINHTTP_QUERY_CONTENT_LENGTH);
        Bytes bytes(static_cast<std::size_t>(length));
        Clock::time_point first;
        std::size_t offset = 0;
        // Bytes that arrived before an interruption (Stop, a dropped connection) are kept for the
        // next reader or the retry, which then fetches only the remainder. (A copy, not a move:
        // `bytes` stays valid on every path; this runs only when a request is interrupted.)
        const auto keep_received = [&] {
            if (!offset) return;
            const auto received = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
            {
                std::lock_guard lock(cache_mutex_);
                store_span(range.first, Bytes(bytes.begin(), received));
            }
            account_fetched(range.first, offset);
        };
        while (offset < bytes.size()) {
            if (abort.is_aborting()) {
                keep_received();
                abort.check();
            }
            DWORD count = 0;
            const auto wanted = static_cast<DWORD>(std::min(bytes.size() - offset, block_size));
            if (!response.read(bytes.data() + offset, wanted, &count)) {
                const auto error = GetLastError();
                keep_received();
                abort.check();
                console::print((response.trace_label + " | body read failed after " +
                                elapsed_text(response.headers_at) + " and " +
                                std::to_string(offset) + " bytes").c_str());
                range_error("range read", error);
            }
            if (!count) {
                g_range_transient = true;  // connection dropped mid-body
                keep_received();
                throw exception_io_data("Archive range body is shorter than Content-Range");
            }
            if (offset == 0 && response.trace) first = Clock::now();
            offset += count;
            body_bytes_.fetch_add(count, std::memory_order_relaxed);
            g_fetched_bytes.fetch_add(count, std::memory_order_relaxed);
        }
        abort.check();
        if (content_length.empty()) {
            unsigned char extra = 0;
            DWORD count = 0;
            if (!response.read(&extra, 1, &count)) range_error("range EOF");
            if (count) throw exception_io_data("Archive range body is longer than Content-Range");
        }
        if(response.live) {
            response.live->range_first=range.first;
            response.live->range_last=range.last;
            response.live->resource_size=range.size;
            response.live->range_sha256=doujin::sha256_key(std::string_view(
                reinterpret_cast<const char*>(bytes.data()),bytes.size()));
            if(response.live->range_sha256.empty()) throw exception_io_data("Live range digest failed");
        }
        report_http_body(response, offset, first);
        sample.bytes = offset;
        account_fetched(range.first, offset);
        if (response.mega_range) transport_.decode_mega_range(range.first, bytes);
        if (header.starts_with("bytes=-"))
            console::print(("DoujinStyle: ZIP tail ready (" + std::to_string(length) + " bytes)").c_str());
        ++responses_;
        if (const auto now = Clock::now(); [&] {
                std::lock_guard lock(progress_mutex_);
                if (now - last_progress_ < std::chrono::seconds(3)) return false;
                last_progress_ = now;
                return true;
            }()) {
            report("ZIP transfer progress");
        }
        return {range, std::move(bytes)};
    }

    std::string reuse_key() const {
        if (stats_host_ != doujin::stats::Host::direct)
            return doujin::stats::host_names[static_cast<std::size_t>(stats_host_)];
        return lower_ascii(hostname(std::string_view(archive_key_).substr(0, archive_key_.find('\n'))));
    }

    using Clock = std::chrono::steady_clock;
    // A sample whose value is not a duration (a rate, a size).
    void record_value(doujin::stats::Kind kind, int category, std::uint64_t value, std::uint64_t bytes,
                      std::uint32_t requests = 1) noexcept {
        try {
            doujin::read_log.record({std::max<std::uint64_t>(value, 1), static_cast<doujin::stats::Prior>(category),
                                     stats_host_,
                                     static_cast<doujin::stats::Storage>(stats_storage_.load(std::memory_order_relaxed)),
                                     static_cast<doujin::stats::Format>(stats_format_.load(std::memory_order_relaxed)), kind,
                                     doujin::stats::Outcome::completed, reading_track(), requests, bytes});
        } catch (...) {
        }
    }

    void record(doujin::stats::Kind kind, int category, Clock::time_point asked, doujin::stats::Outcome outcome,
                std::uint64_t bytes) noexcept {
        record_read(kind, category, Clock::now() - asked, stats_host_,
                    static_cast<doujin::stats::Storage>(stats_storage_.load(std::memory_order_relaxed)),
                    static_cast<doujin::stats::Format>(stats_format_.load(std::memory_order_relaxed)), outcome, bytes);
    }
    const doujin::stats::Host stats_host_;
    std::atomic<std::uint8_t> stats_storage_{static_cast<std::uint8_t>(doujin::stats::Storage::plain)};
    std::atomic<std::uint8_t> stats_format_{static_cast<std::uint8_t>(doujin::stats::Format::other)};
    const Clock::time_point started_ = Clock::now();
    std::atomic<Clock::rep> used_{Clock::now().time_since_epoch().count()};
    Clock::time_point last_progress_ = started_;
    std::mutex progress_mutex_;
    std::atomic<std::uint64_t> body_bytes_ = 0;
    std::atomic<unsigned> responses_ = 0;
    RangeTransport transport_;
    std::string archive_key_;
    std::atomic<const char*> last_protocol_{""};
    std::wstring etag_, modified_;
    std::uint64_t size_ = 0;
    std::atomic<std::size_t> last_sized_{0};
    std::atomic<int> window_reason_{4};  // Window statistics category: link-limited, demand, minimum, maximum, own
    doujin::FetchGate gate_{doujin::archive_lanes};
    doujin::PlaybackFollow follow_;
    std::timed_mutex member_mutex_;
    doujin::ZipMemberCache members_;
    std::mutex cache_mutex_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> in_flight_;  // inclusive byte ranges being fetched
    std::condition_variable_any in_flight_done_;
    std::list<Stream> streams_;  // fields under cache_mutex_, except abort and thread
    std::atomic<unsigned> stream_failures_{0};
    doujin::FetchedRanges fetched_;  // under cache_mutex_
    std::atomic<std::size_t> readers_{0};

    // Waits while another request is fetching `at`; true when it waited.
    bool await_in_flight(std::uint64_t at, abort_callback& abort) {
        const auto covering = [&] {
            return std::any_of(in_flight_.begin(), in_flight_.end(),
                               [&](const auto& range) { return range.first <= at && at <= range.second; });
        };
        {
            const std::lock_guard lock(cache_mutex_);
            if (!covering()) return false;
        }
        const StopBridge bridge(abort);
        {
            std::unique_lock lock(cache_mutex_);
            doujin::stop::wait(in_flight_done_, lock, bridge.token(), [&] { return !covering(); });
        }
        abort.check();
        return true;
    }
    Span tail_{};
    // Shared by every reader of this archive: 16 MiB in blocks (more with many readers), 2 MiB of it for run starts.
    static constexpr std::size_t span_floor = units::mebi{16}, span_starts = units::mebi{2};
    doujin::SpanCache spans_{block_size, span_floor, span_starts};
    std::uint64_t span_budget_ = span_floor;  // under cache_mutex_
    bool thinned_ = false;                    // under cache_mutex_: idle, thinned to its run starts
};

// Archive sessions kept between tracks (session_linger.hpp): the next track of the same archive
// reuses the connection, resolved link and cached header. The session in use stays whole until
// idle 60 s; idle or superseded sessions keep only their run starts for 10 min (at most two).
struct KeptSessions {
    std::mutex mutex;
    doujin::SessionLinger<RangeObject> linger{std::chrono::seconds(60), std::chrono::minutes(10), 2};
    bool sweep_scheduled = false;
};

KeptSessions& kept_sessions() {
    static KeptSessions kept;
    return kept;
}

#include "component__kept_tracks.hpp"

KeptTracks& kept_tracks() {
    static auto* kept = new KeptTracks;  // outlives late callbacks at shutdown
    return *kept;
}

void sweep_kept_sessions();

// With kept.mutex held: arm the main-thread timer for the next deadline, once.
void schedule_session_sweep(KeptSessions& kept) {
    if (kept.sweep_scheduled) return;
    const auto next = kept.linger.next_deadline();
    if (!next) return;
    const auto wait = std::max<std::chrono::steady_clock::duration>(
        *next - std::chrono::steady_clock::now(), std::chrono::seconds(1));
    const double seconds = std::chrono::duration<double>(wait).count();
    kept.sweep_scheduled = true;
    fb2k::inMainThread([seconds] { fb2k::callLater(seconds, [] { sweep_kept_sessions(); }); });
}

void sweep_kept_sessions() {
    auto& kept = kept_sessions();
    std::lock_guard lock(kept.mutex);
    kept.sweep_scheduled = false;
    if (core_api::is_shutting_down()) {
        kept.linger.clear();
        return;
    }
    kept.linger.sweep(std::chrono::steady_clock::now());
    schedule_session_sweep(kept);
}

void keep_session(const std::string& key, const std::shared_ptr<RangeObject>& session) {
    auto& kept = kept_sessions();
    std::lock_guard lock(kept.mutex);
    kept.linger.retain(key, session, std::chrono::steady_clock::now());
    schedule_session_sweep(kept);
}

// The Caches page's snapshot (cache_usage.hpp).
doujin::CacheSnapshot snapshot_caches() {
    doujin::CacheSnapshot s;
    const auto sets = doujin::start_sets().summary();
    s.start_bytes = sets.bytes;
    s.start_budget = sets.budget;
    s.start_files = sets.files;
    s.start_tracks = sets.tracks;
    s.start_played = sets.played_bytes;
    s.start_warmed = sets.warmed_bytes;
    s.start_served_reads = sets.served_reads;
    s.start_served_bytes = sets.served_bytes;
    s.start_writes = sets.writes;
    s.start_last_hit = sets.last_hit;
    for (std::size_t category = 0; category < 3; ++category)
        s.start_counts[category] = g_start_cache_counts[category].load(std::memory_order_relaxed);
    auto& cursors = doujin::archive_cursors();
    const auto held = cursors.summary();
    s.cursor_bytes = cursors.bytes();
    s.cursor_budget = held.budget;
    s.cursor_members = held.members;
    s.cursor_starts = held.starts;
    s.cursor_tails = held.tails;
    s.cursor_grid = held.grid;
    for (const auto& [spacing, members] : held.spacing) s.cursor_spacing[spacing] = members;
    for (std::size_t tier = 0; tier < 3; ++tier) {
        s.cursor_hits[tier] = held.hits[tier];
        s.cursor_used[tier] = held.used[tier];
    }
    s.cursor_not_inflated = held.not_inflated;
    s.cursor_writes = held.writes;
    s.cursor_last_hit = held.last_hit;
    const auto& pool = doujin::chunk_pool();
    s.chunks_in_use = pool.in_use();
    s.chunk_spares = pool.spares();
    s.chunk_spare_cap = pool.cap();
    s.chunks_allocated = pool.allocated();
    s.chunks_taken = pool.taken();
    s.chunks_given = pool.given();
    s.session_opens = g_session_opens.load(std::memory_order_relaxed);
    s.session_reuses = g_session_reuses.load(std::memory_order_relaxed);
    s.session_reads = g_session_reads.load(std::memory_order_relaxed);
    s.session_writes = g_session_writes.load(std::memory_order_relaxed);
    auto& kept = kept_sessions();
    const std::lock_guard lock(kept.mutex);
    kept.linger.each([&](RangeObject& session, bool active) {
        const auto held = session.held();
        if (active) {
            s.session_active_bytes += held.spans;
            s.session_stream_bytes += held.streams;
            s.session_bound += held.active_bound;
        } else {
            s.session_idle_bytes += held.spans + held.streams;
            s.session_bound += held.idle_bound;
        }
        ++s.sessions;
    });
    s.stats_start_bytes = doujin::start_log.memory_bytes();
    s.stats_read_bytes = doujin::read_log.memory_bytes();
    s.stats_paint_bytes = doujin::paint_log.memory_bytes();
    s.stats_timeline_bytes = doujin::timeline::book().memory_bytes();
    s.stats_bound = (doujin::start_log.cap() + doujin::read_log.cap() + doujin::paint_log.cap()) * sizeof(doujin::stats::Start);
    s.stats_samples = doujin::start_log.samples() + doujin::read_log.samples() + doujin::paint_log.samples();
    s.stats_timelines = doujin::timeline::book().size();
    s.stats_writes = doujin::start_log.generation() + doujin::read_log.generation() + doujin::paint_log.generation();
    const auto tier = kept_tracks().usage();
    s.open_track_bytes = tier.open;
    s.closed_track_bytes = tier.closed;
    s.open_track_budget = tier.budget;
    s.open_tracks = tier.open_tracks;
    s.closed_tracks = tier.closed_tracks;
    s.open_track_reads = g_open_track_reads.load(std::memory_order_relaxed);
    s.open_track_writes = g_open_track_writes.load(std::memory_order_relaxed);
    return s;
}

class KeptSessionsQuit : public initquit {
public:
    void on_quit() override {
        auto& kept = kept_sessions();
        std::lock_guard lock(kept.mutex);
        kept.linger.clear();
    }
};
initquit_factory_t<KeptSessionsQuit> kept_sessions_quit;

// The highest HTTP version settings at start; the sites' latched observations kept at exit.
class HttpVersionsLifetime : public initquit {
public:
    void on_init() override {
        const doujin::StartupWork counted;
        doujin::http_settings::load();
        fb2k::inMainThread([] {  // queued: runs once every component's startup is done
            FILETIME created{}, exited{}, kernel{}, user{};
            if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return;
            const auto ticks = [](const FILETIME& time) {
                return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
            };
            const auto after = ticks(g_dll_loaded) > ticks(created) ? ticks(g_dll_loaded) - ticks(created) : 0;
            console::print(("DoujinStyle: loaded " + doujin::trace_duration(static_cast<double>(after) / 1e7) +
                            " after foobar2000 started; our startup work " +
                            doujin::trace_duration(static_cast<double>(g_startup_ns.load()) / 1e9)).c_str());
        });
    }
    void on_quit() override { doujin::http_settings::save_history(); }
};
initquit_factory_t<HttpVersionsLifetime> http_versions_lifetime;

#include "component__statistics_file.hpp"

StatisticsFile statistics_file;

class StatisticsFileLifetime : public initquit {
public:
    void on_init() override {
        const doujin::StartupWork counted;
        statistics_file.start();
    }
    void on_quit() override { statistics_file.stop(); }
};
initquit_factory_t<StatisticsFileLifetime> statistics_file_lifetime;

// Per-host circuit breaker for reused resolved links (link_reuse.hpp), shared by every open.
struct LinkBreakers {
    std::mutex mutex;
    doujin::links::LinkBreaker breaker;
};

LinkBreakers& link_breakers() {
    static LinkBreakers breakers;
    return breakers;
}

bool link_breaker_try_fast(doujin::links::Host host) {
    auto& breakers = link_breakers();
    std::lock_guard lock(breakers.mutex);
    return breakers.breaker.try_fast(host, std::chrono::steady_clock::now());
}

void link_breaker_result(doujin::links::Host host, bool worked) {
    auto& breakers = link_breakers();
    std::lock_guard lock(breakers.mutex);
    if (worked) {
        breakers.breaker.succeeded(host);
    } else {
        breakers.breaker.failed(host, std::chrono::steady_clock::now());
        console::print("DoujinStyle: reused download links rest on the safe path for a while (they will be tried again)");
    }
}

using OpeningWindow = std::optional<std::pair<std::uint64_t, std::size_t>>;

// First window of a stored member addressed by published member data (no ZIP tail needed).
OpeningWindow member_opening(const std::optional<doujin::MemberData>& data) {
    if (!data) return std::nullopt;
    const auto window = doujin::member_opening_window(data->offset, data->packed_size);
    if (!window) return std::nullopt;
    return std::pair{window->first, static_cast<std::size_t>(window->second)};
}

// `keep`: a playback open; the session is kept between tracks and becomes the active one. Other
// opens (art, background readers) share a live session but never keep or demote one.
std::shared_ptr<RangeObject> shared_range_object(const std::string& url, const std::string& referrer, abort_callback& abort,
                                                 OpeningWindow opening = std::nullopt, bool keep = false,
                                                 bool* reused = nullptr, bool* remembered = nullptr) {
    struct OpenSlot {
        std::timed_mutex open;
        std::weak_ptr<RangeObject> resource;
        std::optional<MediaFireDownload> download;
        std::exception_ptr failure;
        std::chrono::steady_clock::time_point retry_after;
    };
    static std::mutex mutex;
    static std::unordered_map<std::string, std::shared_ptr<OpenSlot>> active;
    std::shared_ptr<OpenSlot> slot;
    {
        std::lock_guard lock(mutex);
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(active, [now](const auto& item) {
            const auto& entry = item.second;
            return entry.use_count() == 1 && entry->resource.expired() && now >= entry->retry_after &&
                (!entry->download || now >= entry->download->expires);
        });
        auto& entry = active[url + "\n" + referrer];
        if (!entry) entry = std::make_shared<OpenSlot>();
        slot = entry;
    }
    const auto queued = PlaybackClock::now();
    std::unique_lock<std::timed_mutex> lock(slot->open, std::defer_lock);
    wait_for_lock(lock, abort, "waited for the archive to open (another start opening it)");
    abort.check();
    g_session_opens.fetch_add(1, std::memory_order_relaxed);
    if (auto live = slot->resource.lock()) {
        g_session_reuses.fetch_add(1, std::memory_order_relaxed);
        if (reused) *reused = true;
        timeline_event(std::chrono::steady_clock::now(), {}, "reusing the open archive session");
        console::print(("DoujinStyle: reusing archive session | waited " +
                        elapsed_text(queued) + " for archive open").c_str());
        if (keep) keep_session(url + "\n" + referrer, live);
        return live;
    }
    if (slot->failure && std::chrono::steady_clock::now() < slot->retry_after)
        std::rethrow_exception(slot->failure);
    try {
        // Resolved links are reused per host policy (link_reuse.hpp); a host whose reused link
        // failed rests on the safe path for a cool-down, then tries the fast path again.
        const auto host = mediafire_share(url) ? doujin::links::Host::mediafire : doujin::links::Host::direct;
        const bool experiment = reuse_mediafire_link.get() && doujin::links::policy(host).reusable &&
                                link_breaker_try_fast(host);
        if (slot->download && (!experiment || PlaybackClock::now() >= slot->download->expires))
            slot->download.reset();
        std::shared_ptr<RangeObject> opened;
        if (slot->download) {
            console::print("DoujinStyle: trying recent MediaFire CDN link in a fresh session");
            try {
                opened = std::make_shared<RangeObject>(url, referrer, abort, &*slot->download, opening);
                if (remembered) *remembered = true;
                console::print("DoujinStyle: recent MediaFire CDN link passed suffix range validation");
                link_breaker_result(host, true);
            } catch (const exception_io_data&) {
                abort.check();
                slot->download.reset();
                console::print("DoujinStyle: recent MediaFire CDN link failed; resolving share page");
                link_breaker_result(host, false);
            }
        }
        if (!opened) {
            opened = std::make_shared<RangeObject>(url, referrer, abort, nullptr, opening);
            if (experiment) slot->download = opened->remember_download();
        }
        slot->resource = opened;
        slot->failure = {};
        if (keep) keep_session(url + "\n" + referrer, opened);
        return opened;
    } catch (const exception_aborted&) {
        throw;
    } catch (...) {
        slot->failure = std::current_exception();
        slot->retry_after = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        throw;
    }
}

// A playback reader's membership in a follow registry; leaves it when the reader goes away.
class FollowMembership {
public:
    FollowMembership() = default;
    FollowMembership(doujin::PlaybackFollow& follow, std::uint64_t begin, std::uint64_t end) :
        follow_(&follow), id_(follow.join(begin, end)) {}
    ~FollowMembership() {
        if (follow_) follow_->leave(id_);
    }
    FollowMembership(const FollowMembership&) = delete;
    FollowMembership& operator=(const FollowMembership&) = delete;
    void played(std::uint64_t at, std::uint64_t end) {
        if (follow_) follow_->played(id_, at, end);
    }

private:
    doujin::PlaybackFollow* follow_ = nullptr;
    doujin::PlaybackFollow::Reader id_ = 0;
};

#include "component__range_cursor.hpp"

std::optional<doujin::ZipMember> locate_member(RangeObject& resource, std::string_view member, abort_callback& abort,
                                              const std::optional<doujin::ZipLocator>& locator = {}) {
    return as_io([&] { return resource.locate_member(member, locator, abort); });
}

const doujin::DeflateApi* host_deflate_api() {
    static const auto bindings = [] {
        const auto library = doujin::foobar_zlib_path();
        if (library.empty()) return doujin::DeflateApi{};
        // The host already imports this DLL. Look up that exact image without loading a PATH candidate.
        const auto module = GetModuleHandleW(library.c_str());
        if (!module) return doujin::DeflateApi{};
        return doujin::DeflateApi{
            reinterpret_cast<decltype(&inflateInit2_)>(GetProcAddress(module, "inflateInit2_")),
            reinterpret_cast<decltype(&inflate)>(GetProcAddress(module, "inflate")),
            reinterpret_cast<decltype(&inflateEnd)>(GetProcAddress(module, "inflateEnd")),
            reinterpret_cast<decltype(&crc32)>(GetProcAddress(module, "crc32")),
            reinterpret_cast<decltype(&inflatePrime)>(GetProcAddress(module, "inflatePrime")),
            reinterpret_cast<decltype(&inflateSetDictionary)>(GetProcAddress(module, "inflateSetDictionary")),
            reinterpret_cast<decltype(&inflateGetDictionary)>(GetProcAddress(module, "inflateGetDictionary")),
        };
    }();
    return bindings.init && bindings.inflate_chunk && bindings.end && bindings.checksum ? &bindings : nullptr;
}

class IoBudgetExceeded : public exception_io_data {
public:
    explicit IoBudgetExceeded(const char* message) : exception_io_data(message) {}
};

doujin::CheckpointCacheBudget seek_cache_budget{units::mebi{128}};

// Inflated bytes a lane keeps behind its reader, in memory; older ones are rebuilt from a restore point.
constexpr std::size_t lane_window = units::mebi{2};

#include "component__deflated_member.hpp"

struct DeflatedMembers {
    std::mutex mutex;
    std::map<std::pair<RangeObject*, std::uint64_t>, std::weak_ptr<DeflatedMember>> members;
};
DeflatedMembers& deflated_members() {
    static DeflatedMembers held;
    return held;
}

std::shared_ptr<DeflatedMember> shared_deflated_member(const std::shared_ptr<RangeObject>& resource,
                                                     const doujin::ZipMember& entry, abort_callback& abort) {
    const auto* api = host_deflate_api();
    if (!api) throw exception_io_data("The foobar2000 zlib runtime is unavailable");
    auto& held = deflated_members();
    std::lock_guard lock(held.mutex);
    auto& members = held.members;
    std::erase_if(members, [](const auto& member) { return member.second.expired(); });
    auto& slot = members[{resource.get(), entry.offset}];
    if (auto running = slot.lock()) return running;
    auto member = as_io([&] { return std::make_shared<DeflatedMember>(resource, entry, *api, abort); });
    slot = member;
    return member;
}

// An open compressed member's format and the track that opened it (its distant reads' attribution); none open, none.
void describe_deflated_member(const std::shared_ptr<RangeObject>& resource, const doujin::ZipMember& entry,
                              doujin::stats::Format format, const std::string& track) {
    if (entry.method != 8) return;
    std::shared_ptr<DeflatedMember> member;
    {
        auto& held = deflated_members();
        const std::lock_guard lock(held.mutex);
        if (const auto found = held.members.find({resource.get(), entry.offset}); found != held.members.end())
            member = found->second.lock();
    }
    if (member) member->describe(format, track);
}

#include "component__deflate_cursor.hpp"

file::ptr open_member_cursor(const std::shared_ptr<RangeObject>& resource, const doujin::ZipMember& entry,
                             abort_callback& abort, doujin::ReaderRole role = doujin::ReaderRole::playback) {
    if (entry.method == 0)
        return fb2k::service_new<RangeCursor>(resource, entry.offset, entry.size, doujin::SingleMemberZip{},
                                              std::nullopt, role);
    return fb2k::service_new<DeflateCursor>(shared_deflated_member(resource, entry, abort), role);
}

#include "component__start_set_file.hpp"

// The start-set key of an audio file inside an archive: the reference's URL and member, and the member's size and
// CRC32 from the archive directory read this session, so a changed archive gets a new key.
std::string start_set_key(std::string_view url, std::string_view member, std::uint64_t size, std::uint32_t crc) {
    return std::string(url) + "\n" + std::string(member) + "\n" + std::to_string(size) + "\n" + std::to_string(crc);
}

// Pre-warm: once a playback start of a release's track has learned its start set, the start sets of the release's
// other tracks in the same archive are predicted from it (predict_sibling) and filled in the background, in
// prewarm_order: heads always; tails only where a short read reaches them (stored members, or a deflated member with
// a restore point near its tail this session). Never a whole track; at most 4 MiB per release, once per release and
// archive in a session. A new release's job replaces the running one.
struct PrewarmJob {
    std::shared_ptr<RangeObject> archive;
    std::filesystem::path folder;  // where the release's references are
    std::string release, url, member;
    std::vector<doujin::Extent> learned;  // the played member's start set
    std::uint64_t size = 0;               // the played member's
};

#include "component__prewarm.hpp"

class PrewarmQuit : public initquit {
public:
    void on_quit() override { Prewarm::get().stop(); }
};
initquit_factory_t<PrewarmQuit> prewarm_quit;

// Decoded audio past a start that is still learned into its start set: the start region.
constexpr double start_runway_seconds = 1.5;

// Saved seek map of one FLAC image under the profile (tens of bytes per point).
std::vector<doujin::flac::SeekPoint> load_seek_map(const std::filesystem::path& file, const doujin::flac::Metadata& meta) {
    std::ifstream in{file, std::ios::binary};
    if (!in) return {};
    const std::string saved((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t*>(saved.data()), saved.size());
    auto points = doujin::flac::decode_seek_map(bytes, meta);
    return points ? std::move(*points) : std::vector<doujin::flac::SeekPoint>{};
}

void save_seek_map(const std::filesystem::path& file, const doujin::flac::Metadata& meta,
                   std::span<const doujin::flac::SeekPoint> points) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    const auto temporary = std::filesystem::path(file).concat(L".tmp");
    const auto bytes = doujin::flac::encode_seek_map(meta, points);
    if (std::ofstream out{temporary, std::ios::binary | std::ios::trunc}) {
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (out) std::filesystem::rename(temporary, file, error);
    }
}

// Called with an image's saved map and its point count whenever playback has points the catalog
// may not (the playback heal signal); empty when the open is not playback.
using SeekMapSaved = std::function<void(const std::filesystem::path&, std::size_t)>;

#include "component__seek_learning.hpp"

// CUE tracks in SEEKTABLE-less FLAC images: track-start frame positions are found once (bounded by
// the points already known for the image), saved under the profile, and served to the decoder as a
// SEEKTABLE in place of the image's PADDING block (same length, so no audio offset moves). A replay
// then reaches its start with one read. With `learning`, playback also learns points passively
// (sparse grid + this track's end). Any failure falls back to the plain cursor.
RangeCursor::Overlay cue_seek_overlay(RangeObject& resource, const doujin::ZipMember& entry,
                                      const std::string& identity, const doujin::TrackFrames& frames,
                                      abort_callback& abort, doujin::ReadClass klass,
                                      std::shared_ptr<SeekLearning>* learning,
                                      std::optional<std::uint32_t>* track_kbps = nullptr,
                                      const SeekMapSaved& saved = {}, bool* start_known = nullptr) {
    try {
        const auto end = entry.offset + entry.size;
        std::vector<std::uint8_t> head(static_cast<std::size_t>(std::min<std::uint64_t>(entry.size, units::kibi{64})));
        if (resource.read_at(entry.offset, head.data(), head.size(), abort, 0, end, stream_block_size, klass) !=
            head.size()) return {};
        const auto meta = doujin::flac::parse_metadata(head);
        if (!meta || meta->has_seektable || !meta->padding) return {};
        const auto capacity = doujin::flac::seektable_capacity(*meta->padding);
        const auto key = doujin::sha256_key(identity);
        if (!capacity || key.empty()) return {};
        const auto profile = filesystem::g_get_native_path(core_api::get_profile_path());
        const auto folder = std::filesystem::path(http_wide(profile.c_str())) / L"DoujinStyle" / L"SeekPoints";
        const auto file = folder / (http_wide(key.substr(0, 32)) + L".bin");
        auto known = load_seek_map(file, *meta);
        if (learning) {
            // Sparse grid points use at most half the map; the rest stays for exact track starts.
            const auto spacing = doujin::flac::grid_spacing(entry.size, capacity);
            std::vector<std::uint64_t> targets;
            if (frames.end) targets.push_back(*frames.end * meta->sample_rate / 75);
            *learning = std::make_shared<SeekLearning>(*meta, file, capacity, spacing, std::move(targets), saved);
        }
        bool learned = false;
        const auto before = resource.range_count();
        if (frames.start) {
            const auto target = frames.start * meta->sample_rate / 75;
            const doujin::flac::ReadAt read = [&](std::uint64_t at, std::size_t n) {
                std::vector<std::uint8_t> data(n);
                data.resize(resource.read_at(entry.offset + at, data.data(), n, abort, 0, end, stream_block_size, klass));
                return data;
            };
            const auto point = doujin::flac::locate(target, *meta, entry.size, read, units::kibi{64}, 24, known);
            if (!point) return {};
            learned = std::find(known.begin(), known.end(), *point) == known.end();
            if (learned) {
                known = doujin::flac::merge_points(known, std::span(&*point, 1), capacity);
                save_seek_map(file, *meta, known);
            }
        }
        // For the start log: the first track starts at the audio; a saved point needed no search.
        if (start_known) *start_known = !frames.start || !learned;
        if (track_kbps) {
            // This track's own average once both of its ends are in the map (else the image's stays).
            std::optional<std::uint64_t> end_sample;
            if (frames.end) end_sample = *frames.end * meta->sample_rate / 75;
            *track_kbps = doujin::flac::track_bitrate_kbps(known, *meta, entry.size,
                                                           frames.start * meta->sample_rate / 75, end_sample);
        }
        if (known.empty()) return {};
        // Playback heal signal: the catalog may not have this image's points yet (new, or learned
        // before playback healed the catalog); the queue skips a count it already healed.
        if (saved) saved(file, known.size());
        auto overlay = doujin::flac::seektable_overlay(*meta->padding, known);
        if (!overlay) return {};
        if (frames.start)
            console::print((std::string("DoujinStyle: CUE seek point ") + (learned ? "learned" : "reused") + " | " +
                            std::to_string(known.size()) + " saved for this image | " +
                            std::to_string(resource.range_count() - before) + " ranges to locate").c_str());
        return std::pair{static_cast<std::uint64_t>(meta->padding->header_offset), std::move(*overlay)};
    } catch (const exception_aborted&) {
        throw;
    } catch (...) {
        return {};
    }
}

#include "component__budgeted_member_file.hpp"

#include "component__archive_filesystem.hpp"

doujin::Descriptor read_track(const file::ptr& file, abort_callback& abort, std::string* fingerprint = nullptr) {
    const auto size = file->get_size(abort);
    if (size == 0 || size > 65536) throw exception_io_data("Invalid Doujin track reference size");
    if (file->get_position(abort) != 0) file->seek(0, abort);
    std::string text(static_cast<std::size_t>(size), '\0');
    file->read_object(text.data(), text.size(), abort);
    if (fingerprint) *fingerprint = doujin::sha256_key(text);
    return as_io([&] { return doujin::parse_descriptor(text); });
}

constexpr std::string_view metadata_signature = "DOUJIN-PLAYBACK-METADATA 1\n";
constexpr std::size_t metadata_limit = units::kibi{128};

bool load_playback_metadata(const std::filesystem::path& path, file_info& output, abort_callback& abort) {
    if (path.empty()) return false;
    try {
        std::ifstream stream(path, std::ios::binary | std::ios::ate);
        const auto size = stream.tellg();
        if (size <= 0 || static_cast<std::uintmax_t>(size) > metadata_limit) return false;
        std::string bytes(static_cast<std::size_t>(size), '\0');
        stream.seekg(0);
        if (!stream.read(bytes.data(), bytes.size()) || !bytes.starts_with(metadata_signature)) return false;  // NOLINT(bugprone-narrowing-conversions): capped by metadata_limit
        stream_reader_memblock_ref reader(bytes.data() + metadata_signature.size(),
                                          bytes.size() - metadata_signature.size());
        file_info_impl recovered;
        recovered.from_stream(&reader, abort);
        if (reader.get_remaining() || !std::isfinite(recovered.get_length()) || recovered.get_length() < 0)
            return false;
        // The SDK's from_stream() reads the ReplayGain fields but does not assign them.
        reader.reset();
        stream_reader_formatter<> format(reader, abort);
        double duration;
        replaygain_info gain;
        format >> duration >> gain.m_track_gain >> gain.m_album_gain >> gain.m_track_peak >> gain.m_album_peak;
        recovered.set_replaygain(gain);
        output.copy(recovered);
        return true;
    } catch (const exception_aborted&) {
        throw;
    } catch (...) {
        return false;
    }
}

bool save_playback_metadata(const std::filesystem::path& path, const stream_writer_buffer_simple& snapshot) {
    const auto size = snapshot.m_buffer.get_size();
    if (path.empty() || size > metadata_limit - metadata_signature.size()) return false;
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetCurrentThreadId()) + L".tmp";
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    stream.write(metadata_signature.data(), metadata_signature.size());
    stream.write(reinterpret_cast<const char*>(snapshot.m_buffer.get_ptr()), size);  // NOLINT(bugprone-narrowing-conversions): a metadata snapshot
    stream.close();
    if (stream && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    std::filesystem::remove(temporary, error);
    return false;
}

bool cover_image(const void* bytes, std::size_t size) {
    return size >= 8 && (std::memcmp(bytes, "\xff\xd8\xff", 3) == 0 ||
                        std::memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) == 0);
}

album_art_data_ptr remote_site_picture(const std::string& path, const std::string& referrer,
                                      bool icon, abort_callback& abort) {
    using Clock = std::chrono::steady_clock;
    struct Entry { album_art_data_ptr cover; Clock::time_point retry; };
    static std::mutex mutex;
    static std::unordered_map<std::string, Entry> cache;
    // Normal album-art jobs run on a worker. A main-thread query remains local.
    {
        std::lock_guard lock(mutex);
        const auto now = Clock::now();
        if (const auto found = cache.find(path); found != cache.end() && found->second.retry > now)
            return found->second.cover;
        if (core_api::is_main_thread()) return {};
        if (cache.size() >= 32) cache.erase(cache.begin());
        cache[path] = {{}, now + std::chrono::seconds(60)};
    }
    try {
        RangeTransport transport("https://doujinstyle.com" + path, referrer, abort);
        HttpResponse response;
        transport.open_site_image(abort, response);
        if (response.status != 200) return {};
        const auto limit = icon ? doujin::site_icon_bytes : doujin::page_art_bytes;
        const auto length = query_header(response.request.value, WINHTTP_QUERY_CONTENT_LENGTH);
        std::size_t expected = 0;
        if (!length.empty()) {
            wchar_t* end = nullptr;
            const auto count = std::wcstoull(length.c_str(), &end, 10);
            if (end != length.c_str() + length.size() || !count || count > limit) return {};
            expected = static_cast<std::size_t>(count);
        }
        // The bound is for hostile responses only, not an allocation size.
        Bytes data(expected ? expected + 1 : std::min<std::size_t>(limit + 1, units::kibi{256}));
        std::size_t size = 0;
        for (;;) {
            abort.check();
            if (size == data.size()) {
                if (data.size() > limit) break;
                data.resize(std::min<std::size_t>(limit + 1, data.size() * 2));
            }
            DWORD count = 0;
            if (!response.read(data.data() + size, static_cast<DWORD>(data.size() - size), &count))
                return {};
            if (!count) break;
            size += count;
        }
        auto cover = doujin::site_art(std::span(data).first(size), icon);
        if (cover.is_empty()) return {};
        std::lock_guard lock(mutex);
        cache[path] = {cover, Clock::now() + std::chrono::hours(24)};
        return cover;
    } catch (const exception_aborted&) {
        std::lock_guard lock(mutex);
        cache.erase(path);
        throw;
    } catch (const exception_io&) {
        return {};
    }
}

std::filesystem::path artwork_folder() {
    const auto profile = filesystem::g_get_native_path(core_api::get_profile_path());
    return std::filesystem::path(http_wide(profile.c_str())) / L"DoujinStyle" / L"Artwork";
}

// Checked again on read.
std::optional<std::string> recorded_cover_link(const std::string& release_id) {
    const auto path = artwork_folder() / http_wide(release_id + "-cover.link");
    // Win32 directly: Clang's EnumCastOutOfRange rejects MSVC std::filesystem status flags.
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || data.nFileSizeHigh || data.nFileSizeLow > 128)
        return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return doujin::page_cover::cover_link("\"./" + text + "\"");
}

void keep_site_picture(const std::string& name, const album_art_data_ptr& picture) noexcept {
    try {
        const auto target = artwork_folder() / http_wide(name);
        auto staging = target;
        staging += L".part";
        {
            std::ofstream out(staging, std::ios::binary | std::ios::trunc);
            out.write(static_cast<const char*>(picture->data()), static_cast<std::streamsize>(picture->size()));
            if (!out) return;
        }
        if (!MoveFileExW(staging.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(staging.c_str());
    } catch (...) {
    }
}

album_art_data_ptr cached_site_picture(const char* name, bool icon, abort_callback& abort) {
    pfc::string8 path;
    path.set_string(core_api::get_profile_path());
    path.add_filename("DoujinStyle");
    path.add_filename("Artwork");
    path.add_filename(name);
    try {
        file::ptr picture;
        filesystem::g_open_read(picture, path, abort);
        const auto size = picture->get_size(abort);
        if (size == 0 || size > (icon ? doujin::site_icon_bytes : doujin::page_art_bytes)) return {};
        Bytes bytes(static_cast<std::size_t>(size));
        picture->read_object(bytes.data(), bytes.size(), abort);
        return doujin::site_art(bytes, icon);
    } catch (const exception_aborted&) {
        throw;
    } catch (const exception_io&) {
        return {};
    }
}

constexpr std::size_t artwork_limit = units::mebi{4};

bool archive_image(const void* bytes, std::size_t size) {
    if (cover_image(bytes, size)) return true;
    if (size < 12) return false;
    const std::string_view signature(static_cast<const char*>(bytes), 12);
    return signature.starts_with("GIF87a") || signature.starts_with("GIF89a") ||
           signature.starts_with("BM") ||
           (signature.starts_with("RIFF") && signature.substr(8) == "WEBP");
}

// Decoders can read tags at either end of a stored member. A seek deep into
// DEFLATE would inflate the skipped bytes, so that case is limited separately.
class ArtProbeCursor : public file_readonly {
public:
    ArtProbeCursor(file::ptr source, bool compressed) : source_(std::move(source)), compressed_(compressed) {}
    t_size read(void* output, t_size size, abort_callback& abort) override {
        if (size > remaining_ || (compressed_ && size > artwork_limit - get_position(abort)))
            throw exception_io_data("Embedded artwork probe reached its byte limit");
        const auto count = source_->read(output, size, abort);
        remaining_ -= count;
        return count;
    }
    t_filesize get_size(abort_callback& abort) override { return source_->get_size(abort); }
    t_filesize get_position(abort_callback& abort) override { return source_->get_position(abort); }
    void seek(t_filesize position, abort_callback& abort) override {
        if (compressed_ && position > artwork_limit) throw exception_io_seek_out_of_range();
        source_->seek(position, abort);
    }
    void reopen(abort_callback& abort) override { source_->reopen(abort); }
    bool can_seek() override { return source_->can_seek(); }
    bool is_remote() override { return true; }
    bool get_content_type(pfc::string_base& type) override { return source_->get_content_type(type); }
private:
    file::ptr source_;
    t_size remaining_ = artwork_limit;
    bool compressed_;
};

file::ptr archive_art_cursor(const std::shared_ptr<RangeObject>& resource, const doujin::Descriptor& track,
                             const doujin::ZipMember& member, const std::string& name, abort_callback& abort) {
    if (member.method == 0 || host_deflate_api())
        return open_member_cursor(resource, member, abort, doujin::ReaderRole::metadata);
    auto locator = doujin::encode_hex(track.url);
    if (!track.referrer.empty()) locator += "." + doujin::encode_hex(track.referrer);
    const auto outer = std::string(archive_prefix) + locator + "~" + doujin::encode_hex(name) +
        std::string(zip_container.outer_suffix);
    pfc::string8 path;
    archive_impl::g_make_unpack_path(path, outer.c_str(), name.c_str(), std::string(zip_container.unpack_type).c_str());
    file::ptr source;
    filesystem::g_open_read(source, path.c_str(), abort);
    return source;
}

album_art_data_ptr extract_member_picture(const doujin::Descriptor& track,
                                          const std::shared_ptr<RangeObject>& resource,
                                          const GUID& type, abort_callback& abort) {
    try {
        if (!album_art_extractor::g_is_supported_path(track.filename.c_str())) return {};
        file::ptr source;
        bool compressed = false;
        if (resource) {
            const auto entry = track.member_data ? doujin::member_from_data(*track.member_data, resource->size())
                                                 : locate_member(*resource, track.member, abort, track.zip_locator);
            if (!entry || (entry->method == 8 && !host_deflate_api())) return {};
            compressed = entry->method == 8;
            source = open_member_cursor(resource, *entry, abort, doujin::ReaderRole::metadata);
        } else {
            filesystem::g_open_read(source, track.url.c_str(), abort);
        }
        file::ptr file = fb2k::service_new<ArtProbeCursor>(source, compressed);
        auto extractor = album_art_extractor::g_open(file, track.filename.c_str(), abort);
        if (extractor.is_empty()) return {};
        auto picture = extractor->query(type, abort);
        if (picture.is_valid() && picture->size() <= artwork_limit) return picture;
    } catch (const exception_aborted&) {
        throw;
    } catch (const std::exception&) {}
    return {};
}

album_art_data_ptr indexed_archive_cover(const std::string& release_id, abort_callback& abort) {
    if (release_id.empty()) return {};
    try {
        pfc::string8 path;
        path.set_string(core_api::get_profile_path());
        path.add_filename("DoujinStyle");
        path.add_filename("Artwork");
        path.add_filename((release_id + "-archive.img").c_str());
        file::ptr picture;
        filesystem::g_open_read(picture, path, abort);
        const auto size = picture->get_size(abort);
        if (size == 0 || size > artwork_limit) return {};
        auto art = album_art_data_impl::g_create(picture.get_ptr(), static_cast<t_size>(size), abort);
        if (!archive_image(art->data(), art->size())) return {};
        return art;
    } catch (const exception_aborted&) {
        throw;
    } catch (const std::exception&) {
        return {};
    }
}

doujin::art::Kind art_kind(const GUID& type) {
    if (type == album_art_ids::cover_front) return doujin::art::Kind::front;
    if (type == album_art_ids::cover_back) return doujin::art::Kind::back;
    if (type == album_art_ids::disc) return doujin::art::Kind::disc;
    if (type == album_art_ids::artist) return doujin::art::Kind::artist;
    return doujin::art::Kind::other;
}

std::optional<doujin::ArtworkType> archive_art_type(const GUID& type) {
    if (type == album_art_ids::cover_front) return doujin::ArtworkType::front;
    if (type == album_art_ids::cover_back) return doujin::ArtworkType::back;
    if (type == album_art_ids::disc) return doujin::ArtworkType::disc;
    if (type == album_art_ids::artist) return doujin::ArtworkType::artist;
    return {};
}

album_art_data_ptr extract_folder_picture(const doujin::Descriptor& track,
                                          const std::shared_ptr<RangeObject>& resource,
                                          doujin::ArtworkType type, abort_callback& abort) {
    const auto album = track.metadata.find("ALBUM");
    const auto names = doujin::find_zip_artwork(resource->size(), track.member,
        album != track.metadata.end() ? std::string_view(album->second) : std::string_view{},
        type, artwork_limit, [&](auto offset, auto bytes) {
            abort.check();
            if (resource->read_at(offset, bytes.data(), bytes.size(), abort) != bytes.size())
                throw exception_io_data("Short read from ZIP artwork directory");
        });
    unsigned attempts = 0;
    for (const auto& name : names) {
        if (++attempts > 3) break;
        try {
            const auto entry = locate_member(*resource, name, abort);
            if (!entry || entry->size > artwork_limit || entry->packed_size > artwork_limit) continue;
            const auto file = archive_art_cursor(resource, track, *entry, name, abort);
            auto art = album_art_data_impl::g_create(file.get_ptr(), static_cast<t_size>(entry->size), abort);
            if (!archive_image(art->data(), art->size())) continue;
            if (const auto* zlib = host_deflate_api())
                if (zlib->checksum(0, static_cast<const unsigned char*>(art->data()),
                                   static_cast<unsigned>(art->size())) != entry->crc) continue;
            return art;
        } catch (const exception_aborted&) {
            throw;
        } catch (const exception_io&) {}
    }
    return {};
}

#include "component__archive_picture_cache.hpp"

#include "component__track_cover.hpp"

class TrackCoverExtractor : public album_art_extractor_v2 {
    bool is_our_path(const char*, const char* extension) override { return stricmp_utf8(extension, "djt") == 0; }
    GUID get_guid() override { return track_input_id; }

    album_art_extractor_instance_ptr open(file_ptr file, const char* path, abort_callback& abort) override {
        if (!file) filesystem::g_open_read(file, path, abort);
        auto track = read_track(file, abort);
        if (track.release_id.empty()) track.release_id = doujin::release_id_from_filename(path);
        if (track.referrer.empty() && !track.release_id.empty() && mediafire_share(track.url))
            track.referrer = release_url(track.release_id);
        return fb2k::service_new<TrackCover>(std::move(track));
    }
};

#include "component__site_cover.hpp"

class SiteCoverFallback : public album_art_fallback {
public:
    album_art_extractor_instance_v2::ptr open(metadb_handle_list_cref items, pfc::list_base_const_t<GUID> const& ids,
                                              abort_callback& abort) override {
        bool front = false;
        for (t_size i = 0; i < ids.get_count(); ++i) front = front || ids[i] == album_art_ids::cover_front;
        // The host queries the returned extractor even when this provider has no artwork.
        if (!front) return fb2k::service_new<SiteCover>();
        std::vector<std::string> releases;
        const auto paths = std::min<t_size>(items.get_count(), 32);
        for (t_size i = 0; i < paths && releases.size() < 3; ++i) {
            abort.check();
            const auto path = items[i]->get_path();
            if (stricmp_utf8(pfc::string_extension(path), "djt") != 0) continue;
            try {
                file::ptr file;
                filesystem::g_open_read(file, path, abort);
                auto id = read_track(file, abort).release_id;
                if (id.empty()) id = doujin::release_id_from_filename(path);
                if (!id.empty() && std::find(releases.begin(), releases.end(), id) == releases.end())
                    releases.push_back(std::move(id));
            } catch (const exception_aborted&) {
                throw;
            } catch (const exception_io&) {}
        }
        return fb2k::service_new<SiteCover>(std::move(releases));
    }
};

doujin::Descriptor read_playback_reference(const file::ptr& file, const char* path, abort_callback& abort,
                                          std::string* fingerprint = nullptr) {
    auto track = read_track(file, abort, fingerprint);
    if (track.release_id.empty()) track.release_id = doujin::release_id_from_filename(path);
    if (track.referrer.empty() && !track.release_id.empty() && mediafire_share(track.url))
        track.referrer = release_url(track.release_id);
    return track;
}

// The DoujinStyle submenu of the context menu; its items keep their own GUIDs (and so their keyboard shortcuts).
constexpr GUID doujin_menu_id = {0xf14470ca, 0x5c08, 0x467c, {0xad,0x27,0x93,0xbe,0x2a,0xa7,0xac,0x40}};
contextmenu_group_popup_factory doujin_menu_factory(doujin_menu_id, contextmenu_groups::root,
                                                    doujin::menu_label::submenu.data());

#include "component__build_seek_index_menu.hpp"

#include "component__release_menu.hpp"

void append_release_event(file_info& info, const std::string& event) {
    if (event.empty()) return;
    const auto field = info.meta_find("RELEASE EVENT");
    if (field != static_cast<t_size>(pfc_infinite))
        for (t_size index = 0; index < info.meta_enum_value_count(field); ++index)
            if (doujin::release_event_from_tag(info.meta_enum_value(field, index)) == event) return;
    info.meta_add("RELEASE EVENT", event.c_str());
}

std::string catalog_id_tag(const file_info& info) {
    const auto field = info.meta_find("CATALOGID");
    if (field != static_cast<t_size>(pfc_infinite)) {
        for (t_size index = 0; index < info.meta_enum_value_count(field); ++index)
            if (auto code = doujin::catalog_number_from_tag(info.meta_enum_value(field, index)); !code.empty())
                return code;
    }
    return {};
}

void fill_release_metadata(file_info& info) {
    if (!info.meta_exists("LABEL")) {
        if (const auto label = info.meta_get("PUBLISHER", 0); label && *label) info.meta_set("LABEL", label);
    }
    for (const auto field : {"CATALOGNUMBER", "CATALOG NUMBER"}) {
        if (const auto value = info.meta_get(field, 0); value && *value)
            if (auto event = doujin::release_event_from_tag(value); !event.empty()) {
                info.meta_remove_field(field);
                append_release_event(info, event);
            }
    }
    std::vector<std::string> comment_events;
    if (const auto field = info.meta_find("COMMENT"); field != static_cast<t_size>(pfc_infinite))
        for (t_size index = 0; index < info.meta_enum_value_count(field); ++index)
            if (auto event = doujin::release_event_from_tag(info.meta_enum_value(field, index)); !event.empty())
                comment_events.push_back(std::move(event));
    for (const auto& event : comment_events) append_release_event(info, event);
    if (!info.meta_exists("CATALOGNUMBER")) {
        if (const auto explicit_number = info.meta_get("CATALOG NUMBER", 0); explicit_number && *explicit_number)
            info.meta_set("CATALOGNUMBER", explicit_number);
        else if (const auto alias = catalog_id_tag(info); !alias.empty())
            info.meta_set("CATALOGNUMBER", alias.c_str());
    }
    if (const auto value = info.meta_get("DATE", 0); value && *value) {
        const std::string raw(value);
        if (const auto date = doujin::format_release_date(raw); !date.empty()) info.meta_set("DATE", date.c_str());
        else {
            if (raw.size() == 4 && raw.find_first_not_of("0123456789") == raw.npos)
                info.meta_set("RELEASE YEAR", raw.c_str());
            info.meta_remove_field("DATE");
        }
    }
}

constexpr const char* raw_track_catalog = "DOUJINSTYLE PLAYBACK TRACK CATALOG";

void apply_catalog_priority(file_info& info, const doujin::Descriptor& descriptor, const std::string& decoded) {
    if (!descriptor.has_catalog_sources) return;
    info.meta_remove_field("CATALOGNUMBER");
    info.meta_remove_field("CATALOG NUMBER");
    info.meta_remove_field("CATALOG NUMBER SOURCE");
    pfc::string8 configured;
    catalog_priority.get(configured);
    for (const auto source : doujin::catalog_source_order(configured.c_str())) {
        const auto& candidate = source == 0 && !decoded.empty() ? decoded : descriptor.catalog_sources[source];
        if (candidate.empty() || !doujin::release_event_from_tag(candidate).empty()) continue;
        info.meta_set("CATALOGNUMBER", candidate.c_str());
        info.meta_set("CATALOG NUMBER SOURCE", doujin::catalog_source_names[source]);
        return;
    }
}

class LegacyInfoDelta : public file_info_filter {
public:
    LegacyInfoDelta(const file_info& baseline, const file_info& current) : change_(baseline, current) {}

    bool apply_filter(trackRef, t_filestats, file_info& info) override {
        change_.apply(info);
        return true;
    }

private:
    const file_info_delta change_;
};

#include "component__track_input.hpp"

service_factory_single_t<ArchiveFilesystem> archive_filesystem_factory;
service_factory_single_t<TrackCoverExtractor> track_cover_factory;
service_factory_single_t<SiteCoverFallback> site_cover_factory;
contextmenu_item_factory_t<ReleaseMenu> release_menu_factory;
contextmenu_item_factory_t<BuildSeekIndexMenu> seek_index_menu_factory;
input_singletrack_factory_t<TrackInput, input_entry::flag_redirect> track_input_factory;
}

// Each reference's first audio through foobar2000's own decoder; what it reports is saved as playback saves it.
void doujin_heal_track_metadata(const std::vector<std::string>& paths, abort_callback& abort) {
    for (const auto& path : paths) {
        abort.check();
        try {
            input_decoder::ptr decoder;
            input_entry::g_open_for_decoding(decoder, nullptr, path.c_str(), abort);
            g_heal_metadata = true;
            decoder->initialize(0, input_flag_no_seeking | input_flag_no_looping, abort);
            g_heal_metadata = false;
            audio_chunk_impl chunk;
            for (int step = 0; step < 3 && decoder->run(chunk, abort); ++step) {
            }
        } catch (const exception_aborted&) {
            g_heal_metadata = false;
            throw;
        } catch (...) {
            g_heal_metadata = false;
        }
    }
}

doujin::CacheSnapshot doujin::cache_snapshot() { return snapshot_caches(); }
doujin::StartupWork::~StartupWork() {
    g_startup_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began_).count();
}

// The Live page's snapshot: each host's estimates, connections and pushback; the session's read work.
doujin::LiveSnapshot doujin::live_snapshot() {
    using namespace doujin::stats;
    LiveSnapshot live;
    live.work = timeline::session().snapshot();
    live.fetched = g_fetched_bytes.load(std::memory_order_relaxed);
    std::map<std::string, LiveHost> hosts;
    for (const auto& [key, estimate] : link::registry().all()) {
        auto& host = hosts[key];
        host.name = key;
        host.first_byte_new = estimate.first_byte(true);
        host.first_byte_reused = estimate.first_byte(false);
        host.throughput_new = estimate.throughput(true);
        host.throughput_reused = estimate.throughput(false);
    }
    const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto servers = link::origins().all();
    for (const auto& seen : host::gate().snapshot(now)) {
        const auto found = servers.find(seen.key);
        const auto origin = found == servers.end() ? seen.key : found->second.origin;
        auto& host = hosts[origin];
        host.name = origin;
        if (origin == seen.key && (found == servers.end() || found->second.content)) {  // a direct link's own server
            host.open = seen.open;
            host.limit = seen.limit;
            host.waiting = seen.waiting;
        } else {
            host.servers.push_back({seen.key, seen.open, seen.limit, seen.waiting,
                                    found != servers.end() && found->second.content});
        }
    }
    // Streamed throughput (median) and pushback come from the read log, by service (direct hosts together).
    for (auto& [key, host] : hosts) {
        Slice slice;
        slice.host = key == host_names[0] ? Host::mediafire : key == host_names[1] ? Host::mega : Host::direct;
        slice.kind = Kind::throughput;
        std::vector<std::uint64_t> streamed;
        for (const auto& sample : read_log.samples(slice))
            if (static_cast<int>(sample.prior) == 2) streamed.push_back(sample.us);
        if (!streamed.empty()) {
            std::nth_element(streamed.begin(), streamed.begin() + static_cast<std::ptrdiff_t>(streamed.size() / 2), streamed.end());
            host.streamed = static_cast<double>(streamed[streamed.size() / 2]);
        }
        slice.kind = Kind::outcome;
        for (const auto& sample : read_log.samples(slice)) {
            if (static_cast<int>(sample.prior) == 1) ++host.rate_limited;
            if (static_cast<int>(sample.prior) == 4) ++host.server_errors;
        }
    }
    for (auto& [key, host] : hosts) live.hosts.push_back(std::move(host));
    return live;
}
void doujin::clear_start_cache() { start_sets().clear(); }
void doujin::clear_archive_cursor_cache() { archive_cursors().clear(); }
