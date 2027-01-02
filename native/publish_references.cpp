#include "worker_build_identity.hpp"
#include "thread_name.hpp"
#include "art_queue.hpp"
#include "page_cover.hpp"
#include "catalog_ingest.hpp"
#include "audio_prefix.hpp"
#include "bangumi.hpp"
#include "catalog_zip_range.hpp"
#include "descriptor.hpp"
#include "failure_report.hpp"
#include "reference_projection.hpp"
#include "sha256.hpp"
#include "mediafire_http.hpp"
#include "http_user_agent.hpp"
#include "mega_cng.hpp"
#include "mega_download_job.hpp"
#include "mediafire_download_job.hpp"
#include "archive_job_plan.hpp"
#include "archive_inspection.hpp"
#include "idle_gate.hpp"
#include "catalog_ui_date.hpp"
#include "catalog_index_plan.hpp"
#include "catalog_idle_plan.hpp"
#include "catalog_browse_step.hpp"
#include "catalog_offer_executor.hpp"
#include "catalog_index_dispatch.hpp"
#include "archive_progress.hpp"
#include "catalog_archive_dispatch.hpp"
#include "catalog_queue_dispatch.hpp"
#include "entry_outcome_catalog.hpp"
#include "picture_absence.hpp"
#include "picture_dates.hpp"
#include "playlist_entry.hpp"
#include "site_allowance.hpp"
#include "worker_control.hpp"
#include "publication_lock.hpp"
#include "site_catalog.hpp"
#include "zip_catalog.hpp"
#include "zip_inventory.hpp"
#include "zip_name_resolution.hpp"
#include "chart_refresh.hpp"
#include "catalog_chart_job.hpp"
#include "catalog_idle_details.hpp"
#include "catalog_idle_frontend.hpp"
#include "catalog_search_frontend.hpp"
#include "catalog_chart_frontend.hpp"
#include "catalog_explicit_job_frontend.hpp"
#include "catalog_status.hpp"
#include "unpacker_listing.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <iostream>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include "units.hpp"

namespace {
namespace fs = std::filesystem;

// As the headers of an archive's tracks are read, the releases it serves are told each track's length, so that a
// playlist entry can show how much of its release is known (playlist_entry.hpp, heard_line).
namespace worker_progress {
inline std::function<void(const std::string&)>& sink() {
    static std::function<void(const std::string&)> to;
    return to;
}
// The releases the archive being read on this thread serves. Held by value: the task's own list is of another
// type, and a pointer to a conversion of it would outlive it.
inline std::vector<std::int64_t>& releases() {
    thread_local std::vector<std::int64_t> ids;
    return ids;
}
struct For {
    template <class Ids>
    explicit For(const Ids& ids) : before(std::move(releases())) {
        releases().clear();
        for (const auto& id : ids)
            if (id.is_number_integer()) releases().push_back(id.template get<std::int64_t>());
    }
    ~For() { releases() = std::move(before); }
    For(const For&) = delete;
    For& operator=(const For&) = delete;
    std::vector<std::int64_t> before;
};
[[maybe_unused]] inline void heard(const nlohmann::ordered_json& probe) {  // its callers are Windows only
    if (!sink() || releases().empty() || !probe.is_object()) return;
    const auto metadata = probe.value("metadata", nlohmann::ordered_json());
    const auto length = metadata.is_object() ? metadata.value("duration_seconds", nlohmann::ordered_json()) : nlohmann::ordered_json();
    if (!length.is_number()) return;
    for (const auto id : releases()) sink()(::doujin::entry::heard_line(id, length.get<double>()));
}
}  // namespace worker_progress

constexpr std::size_t catalog_frame_limit = units::mebi{32};
constexpr int catalog_json_depth_limit = 64;

bool read_catalog_frame(std::string& line, bool& oversized) {
    line.clear();
    oversized = false;
    // The server has a single reader. Use the CRT buffer without locking per byte.
    while (true) {
#ifdef _WIN32
        const int ch = _fgetc_nolock(stdin);
#else
        const int ch = getc_unlocked(stdin);
#endif
        if (ch == EOF) return false;
        if (ch == '\n') return true;
        if (line.size() < catalog_frame_limit) line.push_back(static_cast<char>(ch));
        else oversized = true;
    }
}

bool digits(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == text.npos;
}

bool year_month(std::string_view value) {
    return value.size() == 7 && value[4] == '/' && digits(value.substr(0, 4)) &&
        (value.substr(5, 2) >= "01" && value.substr(5, 2) <= "12") && digits(value.substr(5, 2));
}

bool valid_filename(std::string_view filename) {
    const auto dash = filename.find('-');
    return dash != filename.npos && digits(filename.substr(0, dash)) && filename.size() == dash + 29 &&
        filename.substr(dash + 1, 24).find_first_not_of("0123456789abcdef") == filename.npos &&
        filename.ends_with(".djt");
}

bool valid_placement(std::string_view relative, std::string_view filename) {
    if (relative == filename) return true;
    if (relative.size() <= filename.size() || !relative.ends_with(filename)) return false;
    const auto prefix = relative.substr(0, relative.size() - filename.size());
    return prefix == "undated/" || (prefix.size() == 8 && prefix.back() == '/' && year_month(prefix.substr(0, 7)));
}

std::string date_shard(std::string_view contents) {
    auto start = contents.find("\nDATE=");
    if (start == contents.npos) return "undated";
    contents.remove_prefix(start + 6);
    auto date = contents.substr(0, contents.find('\n'));
    if (date.size() != 10 || date[4] != '-' || date[7] != '-' || !digits(date.substr(0, 4)) ||
        !digits(date.substr(5, 2)) || !digits(date.substr(8, 2))) return "undated";
    const std::chrono::year_month_day parsed{
        std::chrono::year(std::stoi(std::string(date.substr(0, 4)))),
        std::chrono::month(static_cast<unsigned>(std::stoi(std::string(date.substr(5, 2))))),
        std::chrono::day(static_cast<unsigned>(std::stoi(std::string(date.substr(8, 2)))))};
    return parsed.ok() && date.substr(0, 4) != "0000"
        ? std::string(date.substr(0, 4)) + "/" + std::string(date.substr(5, 2)) : "undated";
}

std::vector<std::string> existing_shards(const fs::path& root) {
    std::vector<std::string> result;
    for (const auto& year : fs::directory_iterator(root)) {
        const auto y = year.path().filename().u8string();
        const std::string name(y.begin(), y.end());
        if (name.size() != 4 || !digits(name) || !year.is_directory()) continue;
        for (const auto& month : fs::directory_iterator(year.path())) {
            const auto m = month.path().filename().u8string();
            const auto shard = name + "/" + std::string(m.begin(), m.end());
            if (year_month(shard) && month.is_directory()) result.push_back(shard);
        }
    }
    std::sort(result.begin(), result.end());
    result.insert(result.begin(), "undated");
    return result;
}

std::string choose_placement(const fs::path& root, const std::string& filename, const std::string& descriptor,
                             const std::string& saved, std::optional<std::vector<std::string>>& shards) {
    if (fs::is_regular_file(root / filename)) return filename;
    if (!saved.empty() && fs::is_regular_file(root / saved)) return saved;
    if (!shards) shards = existing_shards(root);
    for (const auto& shard : *shards) {
        if (fs::is_regular_file(root / shard / filename)) return std::string(shard).append("/").append(filename);
    }
    return saved.empty() ? date_shard(descriptor) + "/" + filename : saved;
}

// A single native projection of Python's output.resolve()/normcase() key.
// Both the ordinary idle publisher and Bangumi must find existing structured
// placements under exactly the same stable catalog root identity.
std::pair<std::string, std::string> canonical_output_and_key(const std::string& value) {
    const auto input = fs::path(std::u8string(value.begin(), value.end()));
    const auto output = fs::weakly_canonical(input);
    const auto bytes = output.u8string();
#ifdef _WIN32
    const auto& path = output.native();
    const auto required = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE,
        path.c_str(), static_cast<int>(path.size()), nullptr, 0, nullptr, nullptr, 0);
    if (!required) throw std::runtime_error("Could not normalize the publication path");
    std::wstring lower(static_cast<std::size_t>(required), L'\0');
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, path.c_str(),
        static_cast<int>(path.size()), lower.data(), required, nullptr, nullptr, 0))
        throw std::runtime_error("Could not normalize the publication path");
    const auto key = fs::path(lower).u8string();
#else
    const auto& key = bytes;
#endif
    return {{bytes.begin(), bytes.end()}, {key.begin(), key.end()}};
}

// A reference that could not be replaced because something has it open (its track is playing).
struct ReferenceInUse : std::runtime_error {
    using std::runtime_error::runtime_error;
};

bool write_reference(const fs::path& path, std::string_view data) {
    if (fs::is_regular_file(path)) {
        std::ifstream original(path, std::ios::binary | std::ios::ate);
        const auto length = static_cast<std::streamsize>(data.size());
        if (original.tellg() == std::streampos(length)) {
            std::string contents(data.size(), '\0');
            if (original.seekg(0).read(contents.data(), length) && contents == data &&
                original.peek() == std::char_traits<char>::eof()) return false;
        }
    }
    fs::create_directories(path.parent_path());
    static thread_local std::mt19937_64 random(std::random_device{}());
    auto temp = path;
    temp += "." + std::to_string(random()) + ".tmp";
#ifdef _WIN32
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, temp.c_str(), L"wbx") != 0) file = nullptr;
#else
    std::FILE* file = std::fopen(temp.c_str(), "wbx");
#endif
    if (!file) throw std::runtime_error("Could not create a temporary track file");
    try {
        const auto written = std::fwrite(data.data(), 1, data.size(), file);
        const auto closed = std::fclose(file);
        if (written != data.size() || closed) throw std::runtime_error("Could not write a complete track file");
#ifdef _WIN32
        if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            const auto error = GetLastError();
            if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION)
                throw ReferenceInUse("A track file is in use and was left as it was (Windows error " + std::to_string(error) + ")");
            throw std::runtime_error("Could not replace a track file (Windows error " + std::to_string(error) + ")");
        }
#else
        fs::rename(temp, path);
#endif
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
    return true;
}

struct Reference {
    std::string filename, descriptor, relative;
    bool changed = false;
    std::vector<std::string> superseded{};  // other file names this member was published under
};

nlohmann::ordered_json zip_rows(const std::vector<doujin::ZipCatalogMember>& rows) {
    if (rows.size() > 32768) throw std::runtime_error("Too many ZIP filename records");
    std::vector<doujin::zip_name::Evidence> evidence;
    evidence.reserve(rows.size());
    for (const auto& member : rows)
        evidence.push_back({member.name, member.flags, member.unicode_path, member.bad_unicode_path});
    const auto names = doujin::zip_name::resolve(evidence);
    auto result = nlohmann::ordered_json::array();
    for (std::size_t at = 0; at < rows.size(); ++at) {
        const auto& member = rows[at];
        const auto& name = names[at];
        result.push_back(nlohmann::ordered_json::array({doujin::encode_hex(member.name), member.packed, member.size,
            member.crc, member.header, member.method, member.flags,
            doujin::encode_hex(member.unicode_path), member.bad_unicode_path,
            name.name, name.encoding, name.warning, name.alternate}));
    }
    return result;
}

#ifdef _WIN32
class CatalogZlib {
public:
    CatalogZlib() = default;
    ~CatalogZlib() { if (module_) FreeLibrary(module_); }
    CatalogZlib(const CatalogZlib&) = delete;
    CatalogZlib& operator=(const CatalogZlib&) = delete;

    bool load(const std::string& name) {
        if (module_) return api.init && api.inflate_chunk && api.end && api.checksum;
        const fs::path path(std::u8string(name.begin(), name.end()));
        if (!path.is_absolute() || path.filename() != L"zlib1.dll") return false;
        module_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module_) return false;
        api = {reinterpret_cast<decltype(&inflateInit2_)>(GetProcAddress(module_, "inflateInit2_")),
               reinterpret_cast<decltype(&inflate)>(GetProcAddress(module_, "inflate")),
               reinterpret_cast<decltype(&inflateEnd)>(GetProcAddress(module_, "inflateEnd")),
               reinterpret_cast<decltype(&crc32)>(GetProcAddress(module_, "crc32"))};
        return api.init && api.inflate_chunk && api.end && api.checksum;
    }
    doujin::DeflateApi api{};
private:
    HMODULE module_ = nullptr;
};

nlohmann::ordered_json archive_counts(const doujin::CatalogZipRange& reader) {
    return {{"size", reader.size}, {"fetched", reader.fetched}, {"requests", reader.requests},
            {"etag", reader.etag}, {"modified", reader.modified}, {"disposition", reader.disposition}};
}
#endif

class Publisher {
public:
    nlohmann::ordered_json run(const nlohmann::ordered_json& request, const std::function<void(const nlohmann::ordered_json&)>& on_event = {}) {
        const auto operation = request.at("operation").get<std::string>();
#ifdef _WIN32
        if (doujin::live_smoke_enabled() && operation!="initialize" &&
            operation!="catalog_chart_job" && operation!="site_chart_snapshot" &&
            operation!="site_chart_refresh" && operation!="catalog_offer_batch" &&
            operation!="archive_inspect_job" && operation!="site_search_job" && operation!="site_resource" &&
            !(operation=="mediafire_download_archive" && doujin::live_flag(L"DOUJIN_LIVE_CAPTURE_DOWNLOAD")))
            throw std::runtime_error("Live provider smoke operation denied");
        if (doujin::live_smoke_enabled() && doujin::live_flag(L"DOUJIN_LIVE_CAPTURE_DOWNLOAD") &&
            operation!="mediafire_download_archive")
            throw std::runtime_error("Live capture worker operation denied");
        if (doujin::live_smoke_enabled() && operation=="archive_inspect_job" &&
            !doujin::mediafire_index_url(request.at("url").get<std::string>(),true) &&
            !doujin::mediafire_index_url(request.at("url").get<std::string>(),false))
            throw std::runtime_error("Live provider smoke archive family denied");
#endif
        // No alternate unjournaled POST RPC, on any platform. Journaled
        // catalog offer batch is the sole production network POST path.
        if (operation == "site_release_offers")
            throw std::runtime_error("Unjournaled single-release POST disabled; use catalog offer batch");
        if (operation == "ui_date")
            return doujin::ui_date::choose(request.at("release"));
        if (operation == "provider_capability") {
            const auto& offer = request.at("offer");
            if (!offer.is_object() || offer.dump().size() > 65536)
                throw std::runtime_error("Invalid provider offer metadata");
            const auto supported = doujin::index_plan::usable(
                request.at("url").get<std::string>(),
                request.at("host").get<std::string>(), offer.dump());
            return {{"supported", supported}};
        }
        if (operation == "idle_wait") {
            if (request.contains("fixture_idle_ms")) {
                const auto ms = request.at("fixture_now_ms").get<std::uint64_t>();
                const auto since = std::chrono::steady_clock::time_point{std::chrono::milliseconds(ms)};
                return {{"ready", idle_gate_.ready(request.at("fixture_idle_ms").get<std::uint64_t>(), since)}};
            }
#ifdef _WIN32
            for (;;) {
                LASTINPUTINFO last{};
                last.cbSize = sizeof last;
                if (!GetLastInputInfo(&last)) throw std::runtime_error("Windows input idle query failed");
                // dwTime is a 32-bit tick count; the low 32 bits of GetTickCount64 wrap with it.
                const DWORD idle = static_cast<DWORD>(GetTickCount64()) - last.dwTime;
                if (idle_gate_.ready(idle, std::chrono::steady_clock::now()))
                    return {{"ready", true}};
                Sleep(1000);
            }
#else
            throw std::runtime_error("Windows idle scheduling unavailable on this platform");
#endif
        }
        if (operation == "site_resource") {
            const auto url = request.at("url").get<std::string>();
            const auto kind = request.at("kind").get<std::string>();
            const auto cap = request.value("cap", std::size_t{units::kibi{64}});
            if (!doujin::discovery::site_url(url) || cap == 0 || cap > doujin::art_queue::art_ceiling ||
                (kind != "art" && kind != "robots"))
                throw std::runtime_error("Invalid bounded site resource request");
            if (kind == "robots" && url != "https://doujinstyle.com/robots.txt")
                throw std::runtime_error("Invalid robots.txt origin");
            if (kind == "art" && (url.find('?') != url.npos || url.find('#') != url.npos ||
                (url.find("/thumbs/") == url.npos && url.find("/favicon") == url.npos &&
                 url.find("/wp-content/") == url.npos)))
                throw std::runtime_error("Site artwork URL is not an approved path");
            doujin::discovery::ReleaseDocument document{};
            if (request.contains("fixture_body")) {
                document = {request.value("fixture_status", 200u),
                    read_hex(request, "fixture_body", cap), url, ""};
            } else {
#ifdef _WIN32
                if (kind == "art") {
                    // From the page that shows it, and only if it is no longer what the caller holds.
                    const auto referrer = request.value("referrer", std::string{});
                    if (!referrer.empty() && !doujin::discovery::site_url(referrer))
                        throw std::runtime_error("Site artwork referrer is not the site's");
                    const auto got = site_client().picture(url, cap, doujin::discovery::site_url, referrer,
                        doujin::picture_dates::conditions({request.value("modified", std::string{}), request.value("etag", std::string{})}));
                    if (got.url != url) return {{"status", 302}, {"body", ""}};
                    return {{"status", got.status}, {"body", doujin::encode_hex(got.body)}, {"modified", got.modified}, {"etag", got.etag}};
                }
                document = site_client().catalog_document(url, cap, doujin::discovery::site_url);
#else
                throw std::runtime_error("Site HTTPS requires Windows");
#endif
            }
            if (document.url != url) return {{"status", 302}, {"body", ""}};
            return {{"status", document.status}, {"body", doujin::encode_hex(document.body)}};
        }
        if (operation == "site_parse") {
            const auto body = read_hex(request, "html", doujin::catalog_html_limit);
            const auto kind = request.at("kind").get<std::string>();
            if (kind == "listing") return doujin::discovery::listing(body, request.value("limit", std::size_t{20}),
                                                                     request.value("forms", false));
            if (kind == "browse_links") return doujin::discovery::browse_links(body,
                request.at("url").get_ref<const std::string&>(), request.value("referrer_policy", ""));
            if (kind == "charts") return doujin::discovery::charts(body);
            if (kind == "detail") return doujin::discovery::detail(body, request.at("id").get<std::int64_t>(),
                                                                   request.value("url", ""), request.value("policy", ""));
            if (kind == "offers") {
                const auto id = request.at("id").get<std::int64_t>();
                const auto& responses = request.at("responses");
                std::size_t next = 0;
                doujin::discovery::ReleaseOffers release(id, {200, body, request.value("url", ""),
                                                               request.value("policy", "")});
                auto result = release.resolve(request.value("all_forms", false), doujin::discovery::site_url,
                    [&](const auto&, const auto&, const auto&, const auto&) -> doujin::discovery::OfferResponse {
                        const auto& response = responses.at(next++);
                        if (response.contains("error")) throw std::runtime_error(response.at("error").get<std::string>());
                        return {response.at("status").get<unsigned>(), response.value("location", "")};
                    });
                result["posts"] = next;
                return result;
            }
            throw std::runtime_error("Unknown DoujinStyle page kind");
        }
        if (operation == "zip_name_resolve") {
            const auto& rows = request.at("records");
            if (!rows.is_array() || rows.size() > 4096)
                throw std::runtime_error("Invalid ZIP filename evidence count");
            std::vector<std::string> names, extras;
            std::vector<std::uint16_t> flags;
            std::vector<bool> invalid;
            names.reserve(rows.size()); extras.reserve(rows.size());
            flags.reserve(rows.size()); invalid.reserve(rows.size());
            for (const auto& record : rows) {
                if (!record.is_array() || record.size() != 4)
                    throw std::runtime_error("Invalid ZIP filename evidence fields");
                names.push_back(doujin::decode_hex(record.at(0).get_ref<const std::string&>(), 4096));
                if (!record.at(1).is_number_integer() || record.at(1).get<std::int64_t>() < 0 ||
                    record.at(1).get<std::int64_t>() > UINT16_MAX)
                    throw std::runtime_error("ZIP filename flags out of range");
                flags.push_back(record.at(1).get<std::uint16_t>());
                extras.push_back(doujin::decode_hex(record.at(2).get_ref<const std::string&>(), 4096));
                invalid.push_back(record.at(3).get<bool>());
            }
            std::vector<doujin::zip_name::Evidence> evidence;
            evidence.reserve(rows.size());
            for (std::size_t at = 0; at < rows.size(); ++at)
                evidence.push_back({names[at], flags[at], extras[at], invalid[at]});
            const auto resolved = doujin::zip_name::resolve(evidence);
            auto result = nlohmann::ordered_json::array();
            for (const auto& item : resolved)
                result.push_back({item.name, item.encoding, item.warning,
                                  item.alternate.empty() ? nlohmann::ordered_json() : nlohmann::ordered_json(item.alternate)});
            return result;
        }
        if (operation == "zip_inventory") return doujin::zip_inventory::project(request.at("members"));
        if (operation == "zip_catalog_layout") {
            const auto tail = read_hex(request, "tail", doujin::zip_catalog_max_tail);
            const auto layout = doujin::zip_catalog_layout(request.at("size").get<std::uint64_t>(), tail);
            return layout ? nlohmann::ordered_json::array({layout->start, layout->bytes, layout->entries}) : nlohmann::ordered_json();
        }
        if (operation == "zip_catalog_members") {
            const auto directory = read_hex(request, "directory", doujin::zip_catalog_max_directory);
            const auto rows = doujin::zip_catalog_members(directory, request.at("start").get<std::uint64_t>(),
                                                          request.at("entries").get<std::uint64_t>());
            return rows ? zip_rows(*rows) : nlohmann::ordered_json();
        }
        if (operation == "zip_catalog_payload") {
            const auto local = read_hex(request, "local", 30 + 4096);
            const auto name = read_hex(request, "name", 4096);
            const auto payload = doujin::zip_catalog_payload(local, name,
                request.at("offset").get<std::uint64_t>(), request.at("boundary").get<std::uint64_t>(),
                request.at("packed").get<std::uint64_t>(), request.at("size").get<std::uint64_t>(),
                request.at("crc").get<std::uint32_t>(), request.at("method").get<std::uint16_t>(),
                request.at("flags").get<std::uint16_t>());
            return payload ? nlohmann::ordered_json(*payload) : nlohmann::ordered_json();
        }
        if (operation == "audio_prefix") {
            const auto data = read_hex(request, "prefix", 4096);
            return doujin::catalog_audio_prefix(data, request.at("suffix").get_ref<const std::string&>(),
                                               request.at("file_size").get<std::uint64_t>());
        }
#ifdef _WIN32
        if (operation == "catalog_offer_batch" || operation == "catalog_index_dispatch" || operation == "catalog_queue_dispatch") {
            const auto db_path = request.at("db").get<std::string>();
            auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const bool all_forms = request.value("all_forms", false);
            const auto artwork = request.value("artwork", std::string{});
            if (!artwork.empty() && !fs::path(std::u8string(artwork.begin(), artwork.end())).is_absolute())
                throw std::runtime_error("Invalid artwork folder");
            const auto fetch = [all_forms, db_path, artwork](const doujin::offer_executor::Task& task, std::stop_token stop) -> nlohmann::ordered_json {
                const doujin::RequestStopScope stopping(stop);
                nlohmann::ordered_json trace = nlohmann::ordered_json::array();
                doujin::CatalogHttpTraceScope trace_scope(trace);
                std::string stage = "post-ledger";
                try {
                if (stop.stop_requested())
                    throw std::runtime_error("Offer job cancelled");
                // Refuse to replay a POST from an earlier interrupted worker.
                // The SQLite read connection is released before network I/O.
                nlohmann::ordered_json kept_forms;  // the release's forms as an earlier read of its page kept them
                bool answered_mark = false;
                {
                    auto audit = doujin::connect(db_path, SQLITE_OPEN_READONLY);
                    const auto listing = doujin::document(audit.get(), "SELECT listing FROM releases WHERE id=?", task.id);
                    // A mark left by a submission the site is known to have answered is no unknown: it is taken away.
                    if (doujin::post_attempt::pending(audit.get(), task.id)) {
                        if (!doujin::discovery::forms_answered(listing))
                            return {{"observation", nullptr}, {"offers", nlohmann::ordered_json::array()},
                                {"error", "Previous POST outcome unresolved; manual review required"}, {"diagnostics", {{"stage",stage},{"http",trace}}}};
                        answered_mark = true;
                    }
                    if (doujin::discovery::has_kept_forms(listing, task.id)) kept_forms = listing.at("download_forms");
                }
                if (answered_mark) doujin::post_attempt::clear_answered(db_path, task.id);
                // Per-release owner is stable for multiple forms within this
                // job, but cannot coincide with an owner from an earlier run.
                stage = "post-owner";
                std::random_device entropy;
                std::string owner;
                for (int i = 0; i != 4; ++i) {
                    char hex[16];
                    std::snprintf(hex, sizeof hex, "%08x", entropy());
                    owner += hex;
                }
                // The page and its form go out on the worker's one site client, as a visitor's clicks would. Lookups
                // are made one at a time (the queue gives the site lane one slot), so one release's cookies are not
                // mixed into another's request in flight.
                stage = "session-init";
                auto& session = site_client();
                const auto submit = [&](const auto& action, const auto& source, const auto& policy, const auto& body) {
                    if (stop.stop_requested())
                        throw std::runtime_error("Offer job cancelled before POST");
                    const auto started = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
                    // Durable marker MUST commit before bytes can leave the host.
                    doujin::post_attempt::before_post(db_path, task.id, owner, started);
                    if (stop.stop_requested())
                        throw std::runtime_error("Offer job cancelled after POST intent");
                    return session.catalog_post(action, source, policy, body);
                };
                // The page was read before (a dropped link, an earlier pass): its form is submitted as the page would
                // have, and the page is not fetched again. If the site answers but gives no link, the page is read
                // afresh below, as before; an answer that never came is not followed by another submission.
                if (!kept_forms.is_null()) {
                    stage = "kept-form";
                    auto kept = doujin::discovery::ReleaseOffers::kept(task.id, kept_forms);
                    auto result = kept.resolve(all_forms, doujin::discovery::site_url, submit);
                    const auto reason = result.at("error").is_string() ? result.at("error").get<std::string>() : std::string{};
                    const bool unanswered = reason.find("WinHTTP") != reason.npos || reason.find("Request stopped") != reason.npos ||
                                            reason.find("cancelled") != reason.npos;
                    const bool told_to_stop = reason.find("HTTP 401") != reason.npos || reason.find("HTTP 403") != reason.npos ||
                                              reason.find("HTTP 429") != reason.npos || reason.find("HTTP 503") != reason.npos;
                    if (!result.at("offers").empty() || unanswered || told_to_stop) {
                        if (reason.find("HTTP 429") != reason.npos) result["rate_limited"] = true;
                        result["diagnostics"] = {{"stage", stage}, {"http", trace}, {"form", "kept"}};
                        return result;
                    }
                }
                stage = "release-get";
                const auto document = session.catalog_document(task.url, doujin::catalog_html_limit,
                                                                 doujin::discovery::site_url);
                if (document.status == 429)
                    return {{"observation", nullptr}, {"offers", nlohmann::ordered_json::array()},
                            {"error", "DoujinStyle release returned HTTP 429"}, {"rate_limited", true}, {"diagnostics", {{"stage",stage},{"http",trace}}}};
                if (document.status != 200)
                    throw std::runtime_error("DoujinStyle release returned HTTP " + std::to_string(document.status));
                keep_page_art(artwork, task.id, document.body);
                stage = "form-discovery";
                doujin::discovery::ReleaseOffers release(task.id, document);
                stage = "offer-resolution";
                auto result = release.resolve(all_forms, doujin::discovery::site_url, submit);
                if (result.at("error").is_string() &&
                    result.at("error").get_ref<const std::string&>().find("HTTP 429") != std::string::npos)
                    result["rate_limited"] = true;
                result["diagnostics"] = {{"stage",stage},{"http",trace}};
                return result;
                } catch (const std::exception& error) {
                    const std::string message(error.what());
                    return {{"observation",nullptr},{"offers",nlohmann::ordered_json::array()},{"error",message.substr(0,2048)},
                        {"rate_limited",message.find("HTTP 429") != std::string::npos},
                        {"diagnostics",{{"stage",stage},{"http",trace}}}};
                }
            };
            // A release's page read ahead of its lookup: what it says and its download forms; nothing is submitted.
            // The list page each release was found on, where the request says: its page is read as coming from there.
            std::map<std::int64_t, std::string> listed_on;
            for (const auto& [id, address] : request.value("page_referrers", nlohmann::ordered_json::object()).items())
                if (address.is_string() && doujin::discovery::site_url(address.get_ref<const std::string&>()))
                    listed_on[std::strtoll(id.c_str(), nullptr, 10)] = address.get<std::string>();
            const PageFetch page = [artwork, listed_on](std::int64_t id, const std::stop_token& stop) -> nlohmann::ordered_json {
                const doujin::RequestStopScope stopping(stop);
                if (stop.stop_requested()) throw std::runtime_error("Page read cancelled");
                const auto from = listed_on.find(id);
                const auto document = site_client().catalog_document(doujin::discovery::release_url(id), doujin::catalog_html_limit,
                                                                      doujin::discovery::site_url,
                                                                      from == listed_on.end() ? std::string{} : from->second);
                if (document.status == 429)
                    return {{"observation", nullptr}, {"error", "DoujinStyle release returned HTTP 429"}, {"rate_limited", true}};
                if (document.status != 200)
                    throw std::runtime_error("DoujinStyle release returned HTTP " + std::to_string(document.status));
                keep_page_art(artwork, id, document.body);
                return doujin::discovery::page_read(id, document);
            };
            if (operation == "catalog_queue_dispatch")
                return queue_dispatch(request, db_path, db.get(), now, fetch, request.value("pages_first", false) ? page : PageFetch{}, on_event);
            if (operation == "catalog_index_dispatch")
                return doujin::index_dispatch::run(db.get(), request.at("ids"),
                    request.value("workers", 3), now, fetch,
                    request.value("stream_events", false) ? on_event :
                        std::function<void(const nlohmann::ordered_json&)>{[](const nlohmann::ordered_json&) {}},
                    doujin::worker_stop().get_token());
            return doujin::offer_executor::run(db.get(), request.at("ids"), request.value("workers", 3), now,
                fetch, [](const nlohmann::ordered_json&) {}, doujin::worker_stop().get_token());
        }
        if (operation == "site_release") {
            const auto url = request.at("url").get<std::string>();
            const auto id = request.at("id").get<std::int64_t>();
            if (!doujin::discovery::site_url(url) || doujin::discovery::release_id(url) != id)
                throw std::runtime_error("Unexpected DoujinStyle release URL");
            std::optional<doujin::MediaFireHttp> session;
            std::optional<doujin::discovery::ReleaseOffers> release;
            try {
                session.emplace();
                const auto document = session->catalog_document(url, doujin::catalog_html_limit,
                                                                 doujin::discovery::site_url);
                if (document.status != 200) return {{"status", document.status}};
                release.emplace(id, document);
            } catch (const std::runtime_error&) {
                throw;
            }
            return release->page;
        }
        if (operation == "mediafire_resolve" || operation == "mediafire_range") {
            if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
            if (operation == "mediafire_resolve") return mediafire_->resolve(request);
            return mediafire_->range(request);
        }
        if (operation == "archive_inspect_job") {
            const auto url = request.at("url").get<std::string>();
            const auto size = request.at("budget").get<std::size_t>();
            const auto ranges = request.at("requests").get<unsigned>();
            if (!size || size > units::mebi{2} || !ranges || ranges > 64)
                throw std::runtime_error("Invalid archive inspection budget");
            nlohmann::ordered_json args = {{"url", url}, {"budget", size}, {"requests", ranges},
                         {"suffix", request.value("suffix", std::size_t{65557})},
                         {"host_zlib", request.at("host_zlib")},
                         {"headers", request.value("headers", false)}, {"cover", request.value("cover", false)}};
            nlohmann::ordered_json opened;
            bool mega = false;
            if (doujin::mega::is_folder_link(url)) {
                mega = true;
                opened = open_mega_folder(url, request.value("headers", false));
            } else {
                auto file = open_host_file(url, request.value("referrer", ""));
                mega = file.mega;
                opened = open_remote_zip(args, std::move(file.fetch), file.name);
                if (zip_) active_zip_ = mega ? ZipProvider::mega : ZipProvider::mediafire;
            }
            if (opened.is_null()) throw std::runtime_error("Archive reader unavailable");
            nlohmann::ordered_json report;
            if (!zip_ || opened.value("format", "") != "zip") {
                if (!opened.contains("inventory")) {
                    report = {{"format", opened.value("format", "unknown")},
                              {"archive_bytes", opened.at("size")},
                              {"inspection", "No ZIP directory available"}};
                    for (const auto* key : {"container", "rar", "rar_error"})
                        if (opened.contains(key)) report[key] = opened.at(key);
                    report["archive_http"] = {{"requests", opened.at("requests")},
                                             {"body_bytes", opened.at("fetched")}};
                    if (mega) report["archive_http"]["mega_mac"] = "not_verified_for_range_probes";
                    return report;
                }
                // Member inventory without a ZIP directory (RAR): same report shape as ZIP.
                report = nlohmann::ordered_json::object();
                for (auto it = opened.begin(); it != opened.end(); ++it) {
                    const auto& key = it.key();
                    if (key == "size" || key == "fetched" || key == "requests" || key == "etag" ||
                        key == "modified" || key == "disposition" || key == "filename") continue;
                    report[key] = it.value();
                }
                report["sidecar_candidates"] = nlohmann::ordered_json::array();
                report["sidecars"] = nlohmann::ordered_json::array();
                report["catalog_id_candidate_evidence"] = nlohmann::ordered_json::object();
            } else {
                report = inspect_resumably(request, url, ranges);
            }
            report["response_filename"] = opened.value("filename", "");
            const auto filename = opened.value("filename", std::string{});
            const auto name = filename.substr(filename.find_last_of("/\\") == filename.npos
                ? 0 : filename.find_last_of("/\\") + 1);
            doujin::archive_inspection::catalog_candidate(report["catalog_id_candidate_evidence"],
                doujin::archive_inspection::catalog_number(name), "archive_filename", name);
            report["catalog_id_candidates"] = nlohmann::ordered_json::array();
            for (auto it = report["catalog_id_candidate_evidence"].begin();
                 it != report["catalog_id_candidate_evidence"].end(); ++it)
                report["catalog_id_candidates"].push_back(it.key());
            report["archive_http"]["transport"] = "winhttp";
            report["archive_http"]["member_reader"] = "native-batch";
            if (mega) report["archive_http"]["mega_mac"] = "not_verified_for_range_probes";
            return report;
        }
        if (operation == "mediafire_zip_open") return open_mediafire_zip(request);
        if (operation == "mega_zip_open") return open_mega_zip(request);
        if (operation == "archive_download_job") {
            const auto id = request.at("id").get<std::int64_t>();
            auto db = doujin::connect(request.at("db").get<std::string>(), SQLITE_OPEN_READONLY);
            const auto selected = doujin::archive_job::select(db.get(), id);
            // Drop the SQLite connection before any network I/O or file writes.
            db.reset();
            if (selected.at("status") != "ready") return nlohmann::ordered_json::parse(selected.dump());
            const auto& copy = selected.at("copy");
            if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
            nlohmann::json saved;
            if (copy.at("host") == "mediafire.com") {
                saved = doujin::mediafire::download(*mediafire_, copy.at("url").get<std::string>(),
                    request.value("referrer", ""), copy.value("filename", ""),
                    request.at("output").get<std::string>(), static_cast<std::uint64_t>(id));
            } else if (copy.at("host") == "mega.nz") {
                saved = doujin::mega::download(*mediafire_, copy.at("url").get<std::string>(),
                    request.at("output").get<std::string>(), static_cast<std::uint64_t>(id));
            } else {
                throw std::runtime_error("Archive job selected an unsupported provider");
            }
            return nlohmann::ordered_json::parse(nlohmann::json{{"status", "saved"}, {"archive", std::move(saved)}}.dump());
        }
        if (operation == "mediafire_download_archive") {
            if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
            const auto id = request.at("id").get<std::int64_t>();
            if (id <= 0) throw std::runtime_error("Invalid MediaFire download release ID");
            return doujin::mediafire::download(*mediafire_, request.at("url").get<std::string>(),
                request.at("referrer").get<std::string>(), request.value("filename", ""),
                request.at("output").get<std::string>(), static_cast<std::uint64_t>(id));
        }
        if (operation == "mega_download_archive") {
            if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
            const auto id = request.at("id").get<std::int64_t>();
            if (id < 0) throw std::runtime_error("Invalid release ID for MEGA download");
            return doujin::mega::download(*mediafire_, request.at("url").get<std::string>(),
                request.at("output").get<std::string>(), static_cast<std::uint64_t>(id));
        }
        if (operation == "mediafire_zip_probes" || operation == "mega_zip_probes") {
            if (active_zip_ != (operation == "mega_zip_probes" ? ZipProvider::mega : ZipProvider::mediafire))
                throw std::runtime_error("ZIP provider changed during archive probe");
            return probe_mediafire_zip(request);
        }
        if (operation == "mediafire_zip_member" || operation == "mega_zip_member") {
            if (active_zip_ != (operation == "mega_zip_member" ? ZipProvider::mega : ZipProvider::mediafire))
                throw std::runtime_error("ZIP provider changed during member read");
            if (!zip_) throw std::runtime_error("No open MediaFire ZIP");
            const auto limit = request.at("limit").get<std::size_t>();
            const auto budget = request.at("budget").get<std::size_t>();
            const auto requests = request.at("requests").get<unsigned>();
            if (!limit || limit > units::kibi{96} + 1 || budget > units::mebi{2} || requests > 64)
                throw std::runtime_error("Invalid ZIP member read limit");
            zip_->begin_probe(budget, requests);
            nlohmann::ordered_json result = nlohmann::ordered_json::object();
            try {
                result["data"] = doujin::encode_hex(zip_->member(request.at("offset").get<std::uint64_t>(), limit));
            } catch (const std::runtime_error& error) {
                result["error"] = error.what();
            }
            result.update(archive_counts(*zip_));
            return result;
        }
#endif
        const auto db_path = request.at("db").get<std::string>();
        if (operation == "catalog_browse_step") {
            auto db = doujin::connect(request.at("db").get<std::string>(), SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto fetch = [&](const std::string& url, const std::string& referrer,
                                   const std::string& policy) -> std::pair<std::string, std::string> {
                (void)doujin::browse_step::offset(url);
                if (request.contains("fixture_pages")) return {site_body(request, url), ""};
#ifdef _WIN32
                const auto document = site_client().catalog_document(url, doujin::catalog_html_limit,
                    doujin::discovery::site_url, referrer, policy);
                if (document.status != 200 || document.url != url)
                    throw std::runtime_error("Idle browse HTTP response or redirect rejected");
                return {document.body, document.policy};
#else
                (void)referrer;
                (void)policy;
                throw std::runtime_error("Idle browse HTTPS requires Windows");
#endif
            };
            return doujin::browse_step::run(db.get(), now, request.value("state", nlohmann::ordered_json()), fetch);
        }
        if (operation == "catalog_archive_dispatch") {
            const auto& jobs = request.at("jobs");
            const auto ids = request.value("ids", nlohmann::ordered_json());
            const auto idle = request.value("idle", false);
            const auto cover = request.value("cover", false);
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
#ifndef _WIN32
            if (!jobs.empty())
                throw std::runtime_error("WinHTTP archive probing requires Windows");
#endif
            const auto fetch = [&, idle](const doujin::archive_dispatch::Task& task,
                                         const std::stop_token& stop) -> nlohmann::ordered_json {
                return archive_reply(task, stop, idle, request.at("host_zlib"), db_path);
            };
            // Asked where to publish, each archive's releases are published as it is committed, and the event
            // carries what was published. A publication that fails here is left to the batch's closing one.
            const auto report = [&](const nlohmann::ordered_json& event) {
                if (request.value("stream_events", false) && on_event) on_event(with_published(event, request, db_path));
            };
            return doujin::archive_dispatch::run(db.get(), jobs, ids,
                idle ? 1 : request.value("workers", 3), now, fetch, report,
                doujin::worker_stop().get_token(), request.value("headers", true), cover);
        }
        if (operation == "catalog_idle_detail_job") {
            auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto fetch = [&](std::int64_t id) -> nlohmann::ordered_json {
                const std::string url = doujin::discovery::release_url(id);
                if (request.contains("fixture_pages")) {
                    const auto& pages = request.at("fixture_pages");
                    if (!pages.is_object() || pages.size() > doujin::idle_plan::max_jobs ||
                        !pages.contains(std::to_string(id)) ||
                        !pages.at(std::to_string(id)).is_string())
                        throw std::runtime_error("Invalid idle detail fixture");
                    const auto body = doujin::decode_hex(
                        pages.at(std::to_string(id)).get_ref<const std::string&>(),
                        doujin::catalog_html_limit);
                    return doujin::discovery::detail(body, id, url, "");
                }
#ifdef _WIN32
                // Native IdleGate enforces human-idle and per-request spacing.
                // No SQLite writer transaction spans this network operation.
                (void)run({{"operation", "idle_wait"}});
                auto parsed = run({{"operation", "site_release"}, {"url", url}, {"id", id}});
                if (parsed.contains("status"))
                    throw std::runtime_error("DoujinStyle release returned HTTP " +
                        std::to_string(parsed.at("status").get<unsigned>()));
                return parsed;
#else
                throw std::runtime_error("Idle detail HTTPS requires Windows");
#endif
            };
            return doujin::idle_detail::run(db.get(), now, fetch,
                request.value("stream_events", false) ? on_event :
                    std::function<void(const nlohmann::ordered_json&)>{[](const nlohmann::ordered_json&) {}});
        }
        if (operation == "catalog_idle_plan") {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READONLY);
            return doujin::idle_plan::select(db.get(), request.at("layers").get<int>());
        }
        if (operation == "catalog_post_attempts") {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READONLY);
            auto result = nlohmann::ordered_json::array();
            auto table = doujin::prepare(db.get(), "SELECT 1 FROM sqlite_master WHERE type='table' AND name='catalog_post_attempts'");
            if (!doujin::next(table.get())) return result;
            auto rows = doujin::prepare(db.get(), "SELECT release_id,started_at,post_count FROM catalog_post_attempts ORDER BY started_at,release_id LIMIT 1000");
            while (doujin::next(rows.get())) result.push_back({
                {"id", sqlite3_column_int64(rows.get(),0)},
                {"started_at", sqlite3_column_int64(rows.get(),1)},
                {"post_count", sqlite3_column_int(rows.get(),2)}});
            return result;
        }
#ifndef _WIN32
        if (operation == "catalog_index_dispatch") {
            auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            // Only already-known archives can be dispatched in the portable
            // helper. Live offer GET/POST requires the Windows WinHTTP backend.
            auto plan = doujin::index_plan::select(db.get(), request.at("ids"), now, true);
            if (!plan.at("offers").empty())
                throw std::runtime_error("WinHTTP offer discovery is required");
            return doujin::index_dispatch::run(db.get(), request.at("ids"),
                request.value("workers", 3), now,
                [](const doujin::offer_executor::Task&, const std::stop_token&) -> nlohmann::ordered_json {
                    throw std::runtime_error("WinHTTP offer discovery is required");
                }, request.value("stream_events", false) ? on_event :
                        std::function<void(const nlohmann::ordered_json&)>{[](const nlohmann::ordered_json&) {}});
        }
#endif
        if (operation == "catalog_index_plan") {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READONLY);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            return doujin::index_plan::select(db.get(), request.at("ids"), now,
                                              request.value("offers", true));
        }
        if (operation == "archive_download_plan") {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READONLY);
            return doujin::archive_job::select(db.get(), request.at("id").get<std::int64_t>(),
                request.value("exclude", ""));
        }
        if (operation == "bangumi") return bangumi_job(db_path, request);
        if (operation == "heal_seek_map") return heal_seek_map(db_path, request);
        if (operation == "archive_listing") return keep_archive_listing(db_path, request);
        if (operation == "bangumi_idle") {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READONLY);
            return doujin::bangumi::idle_candidates(db.get(), doujin::bangumi::unix_seconds());
        }
        if (operation == "publish") return publish(db_path, request);
        if (operation == "publication_snapshot") return publication_snapshot(db_path, request);
        if (operation == "publish_release") return publish_release(db_path, request);
        if (operation == "publish_many") return publish_many(db_path, request);
        if (operation == "release_outcomes") {
            // Why each of these releases has no tracks, as lines for whoever placed entries for them.
            const auto db = doujin::connect(request.at("db").get<std::string>(), SQLITE_OPEN_READONLY);
            auto lines = nlohmann::ordered_json::array();
            for (const auto& id : request.at("ids")) {
                const auto outcome = doujin::entry_outcome::of(db.get(), id.get<std::int64_t>());
                if (outcome.kind != doujin::entry_outcome::Kind::ready)
                    lines.push_back(doujin::entry_outcome::line(id.get<std::int64_t>(), outcome));
            }
            return {{"outcomes", std::move(lines)}};
        }
        if (operation == "catalog_chart_job") {
            const auto period = request.at("period").get<std::string>();
            const auto ttl = doujin::chart_job::ttl(period);
            const bool prefetch = period == "prefetch";
            const auto path = request.at("db").get<std::string>();
            const auto refresh = request.value("refresh", false);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            auto state = run({{"operation", "site_chart_snapshot"}, {"db", path}});
            auto saved = state.at("snapshot");
            if (!doujin::chart_job::valid_snapshot(saved)) saved = nullptr;
            const auto fetched = state.at("fetched").get<std::int64_t>();
            auto stages = nlohmann::ordered_json::array();
            auto warnings = nlohmann::ordered_json::array();
            const auto show = [&](const nlohmann::ordered_json& page, const std::string& source) {
                auto db = doujin::connect(path, SQLITE_OPEN_READWRITE);
                // Database joins and optional prefetch seeding complete before UI notification.
                const auto event = doujin::chart_job::stage(db.get(), page, period, source, prefetch, now);
                if (request.value("stream_events", false) && on_event) on_event(event);
                stages.push_back(event);
            };
            const bool fresh = saved.is_object() && now >= fetched && now - fetched < ttl;
            if (!prefetch && saved.is_object()) show(saved, fresh ? "cached" : "cached, refresh due");
            if (refresh || !fresh || saved.is_null()) {
                try {
                    const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(saved.is_null() ? 10 : 0);
                    nlohmann::ordered_json updated;
                    do {
                        nlohmann::ordered_json args{{"operation", "site_chart_refresh"}, {"db", path}, {"previous", fetched}};
                        if (request.contains("html")) args["html"] = request["html"];
                        const auto reply = run(args);
                        if (!reply.at("busy").get<bool>()) {
                            updated = reply.at("snapshot");
                            break;
                        }
                        if (saved.is_object() || std::chrono::steady_clock::now() >= deadline) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    } while (true);
                    if (!doujin::chart_job::valid_snapshot(updated)) {
                        if (saved.is_null()) throw std::runtime_error("Another worker is refreshing the charts. Open again shortly");
                    } else if (updated != saved) {
                        show(updated, "updated");
                        saved = std::move(updated);
                    }
                } catch (const std::exception& error) {
                    if (saved.is_null()) throw;
                    warnings.push_back(std::string("Chart refresh failed (") + error.what() + "). Showing saved rankings.");
                }
            }
            if (prefetch && saved.is_object()) show(saved, "prefetch");
            return {{"stages", std::move(stages)}, {"warnings", std::move(warnings)}};
        }
        if (operation == "site_chart_snapshot" || operation == "site_chart_refresh") {
            const auto path = request.at("db").get<std::string>();
            if (path.empty() || path == "None") throw std::runtime_error("Chart catalog path missing");
            const auto db = doujin::connect(path, operation == "site_chart_snapshot"
                                              ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE);
            const auto current = doujin::discovery::snapshot(db.get(), std::string(doujin::discovery::guides));
            const auto snapshot_reply = [](const auto& saved, bool busy, bool updated) {
                return nlohmann::ordered_json{{"snapshot", saved.page.is_object() ? saved.page : nlohmann::ordered_json()},
                            {"fetched", saved.fetched}, {"busy", busy}, {"updated", updated}};
            };
            if (operation == "site_chart_snapshot") return snapshot_reply(current, false, false);
            const auto previous = request.at("previous").get<std::int64_t>();
            if (previous < 0) throw std::runtime_error("Invalid previous chart snapshot timestamp");
            if (current.fetched > previous) return snapshot_reply(current, false, false);
            doujin::discovery::ChartRefreshLease lease(path);
            if (!lease.acquired()) return snapshot_reply(current, true, false);
            // Recheck after taking the lease; another worker may have finished meanwhile.
            const auto saved = doujin::discovery::snapshot(db.get(), std::string(doujin::discovery::guides));
            if (saved.fetched > previous) return snapshot_reply(saved, false, false);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto updated_at = std::max<std::int64_t>(now, saved.fetched + 1);
            const auto fetch = [&](const std::string& url) { return site_body(request, url); };
            (void)doujin::discovery::chart_page(db.get(), updated_at, true, fetch);
            const auto updated = doujin::discovery::snapshot(db.get(), std::string(doujin::discovery::guides));
            return snapshot_reply(updated, false, true);
        }
        if (operation == "site_search" || operation == "site_search_job_page" || operation == "site_search_job" || operation == "site_charts") {
            auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto fetch = [&](const std::string& url) { return site_body(request, url); };
            if (operation == "site_search")
                return doujin::discovery::search_page(db.get(), request.at("url").get<std::string>(), now,
                                                       request.value("refresh", false), fetch);
            // A page the player already fetched (a dropped link) stands in for the job's first fetch, so the
            // releases indexed are the ones the listener was shown.
            const auto given = request.value("given_page", std::string{});
            bool given_used = false;
            // A site that stopped answering is left alone until its pause ends; a page already in hand needs nothing.
            if (given.empty() && (operation == "site_search_job" || operation == "site_search_job_page")) {
                const auto at = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
                (void)doujin::site_allowance::configure(db.get(), doujin::site_allowance::parse(request.value("allowance", std::string{})));
                if (const auto until = doujin::site_allowance::paused_until(db.get(), at); until > 0)
                    throw std::runtime_error("DoujinStyle stopped answering, so it is being left alone for another " +
                                             std::to_string(static_cast<int>((until - at) / 60) + 1) + " minutes.");
            }
            const auto browse = [&](const std::string& url, const std::string& referrer, const std::string& policy) {
                if (!given.empty() && !given_used) {
                    given_used = true;
                    std::ifstream page(fs::path(std::u8string(given.begin(), given.end())), std::ios::binary);
                    std::string body((std::istreambuf_iterator<char>(page)), std::istreambuf_iterator<char>());
                    if (!page.good() && !page.eof()) throw std::runtime_error("The given page could not be read");
                    if (body.empty() || body.size() > units::mebi{4}) throw std::runtime_error("The given page is empty or too large");
                    return doujin::discovery::PageFetch{std::move(body), {}, nlohmann::ordered_json::object()};
                }
                return site_page(request, url, referrer, policy);
            };
            if (operation == "site_search_job_page")
                return doujin::discovery::search_job_page(db.get(), now, request, browse);
            if (operation == "site_search_job")
                return doujin::discovery::search_job(db.get(), now, request, browse,
                    request.value("stream_events", false) ? on_event : std::function<void(const nlohmann::ordered_json&)>{});
            return doujin::discovery::chart_page(db.get(), now, request.value("persist", true), fetch);
        }
        const auto flags = SQLITE_OPEN_READWRITE | (operation == "initialize" ? SQLITE_OPEN_CREATE : 0);
        auto db = doujin::connect(db_path, flags);
        if (operation == "initialize") {
            doujin::initialize_catalog(db.get(), request);
            return nullptr;
        }
        return doujin::ingest(db.get(), operation, request);
    }

private:
    doujin::IdleGate idle_gate_;
    nlohmann::ordered_json bangumi_job(const std::string& db_path, const nlohmann::ordered_json& request) {
        const auto& ids = request.at("ids");
        if (!ids.is_array() || ids.empty() || ids.size() > doujin::bangumi::batch_limit)
            throw std::runtime_error("Bangumi lookup requires one to six release IDs");
        for (const auto& id : ids)
            if (!id.is_number_integer() || id < 0 || (id.is_number_unsigned() &&
                id.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX)))
                throw std::runtime_error("Invalid Bangumi release ID");

        const auto source = publication_output(request).u8string();
        const auto [output_name, root_key] = canonical_output_and_key(
            std::string(source.begin(), source.end()));
        const auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
        auto log = nlohmann::ordered_json::array(), references = nlohmann::ordered_json::array(), calls = nlohmann::ordered_json::array();
        const auto fixture = request.find("responses");
#ifdef _WIN32
        // Keep the transport scoped to this job rather than global mutable HTTP state.
        std::unique_ptr<doujin::MediaFireHttp> http;
#endif
        const auto fetch = [&](const std::string& path, const nlohmann::ordered_json& body) -> doujin::bangumi::Response {
            if (fixture != request.end()) {
                const auto index = calls.size();
                calls.push_back({{"path", path}, {"body", body}});
                const auto& reply = fixture->at(index);
                return {reply.at("status").get<unsigned>(), reply.value("raw", reply.value("json", nlohmann::ordered_json{}).dump())};
            }
#ifdef _WIN32
            if (!http) http = std::make_unique<doujin::MediaFireHttp>(doujin::http_user_agent, 6000);
            auto [status, content] = http->json_request(doujin::bangumi::origin + path,
                body.is_null() ? std::string{} : body.dump(), doujin::bangumi::body_limit);
            return {status, std::move(content)};
#else
            throw std::runtime_error("Bangumi HTTPS is available on Windows");
#endif
        };
        doujin::bangumi::enrich(db.get(), ids, fetch, [&](auto line) { log.push_back(std::move(line)); });
        for (const auto& id : ids) {
            doujin::PublicationLock lock(fs::path(std::u8string(db_path.begin(), db_path.end())));
            const auto published = publish_release(db_path, {{"id", id}, {"output", output_name}, {"root", root_key}});
            for (const auto& entry : published)
                if (entry.at(1) == true) references.push_back(nlohmann::ordered_json::array({id, entry.at(0)}));
        }
        return {{"messages", std::move(log)}, {"references", std::move(references)}, {"requests", std::move(calls)}};
    }

    // Fetched with its referrer, under the referring page's policy; returns this page's own policy.
    doujin::discovery::PageFetch site_page(const nlohmann::ordered_json& request, const std::string& url,
                                                  [[maybe_unused]] const std::string& referrer,
                                                  [[maybe_unused]] const std::string& policy) {
        if (request.contains("fixture_pages") || request.contains("html"))
            return {site_body(request, url), {}, nlohmann::ordered_json::object()};
#ifdef _WIN32
        return site_client().catalog_page_fetch(url, doujin::catalog_html_limit, doujin::discovery::site_url,
                                              referrer, policy);
#else
        throw std::runtime_error("DoujinStyle HTTPS is available on Windows");
#endif
    }

    std::string site_body(const nlohmann::ordered_json& request, [[maybe_unused]] const std::string& url) {
        if (request.contains("fixture_pages")) {
            const auto& pages = request.at("fixture_pages");
            if (!pages.is_object() || pages.size() > 3)
                throw std::runtime_error("Invalid search fixture pages");
            const auto found = pages.find(url);
            if (found == pages.end()) throw std::runtime_error("Fixture page unavailable");
            return doujin::decode_hex(found->get<std::string>(), doujin::catalog_html_limit);
        }
        if (request.contains("html")) return read_hex(request, "html", doujin::catalog_html_limit);
#ifdef _WIN32
        return site_client().catalog_page(url, doujin::catalog_html_limit, doujin::discovery::site_url);
#else
        throw std::runtime_error("DoujinStyle HTTPS is available on Windows");
#endif
    }

#ifdef _WIN32
    std::unique_ptr<doujin::MediaFireHttp> mediafire_;
    // One client for everything this worker asks of the site: one set of cookies, and connections that stay open, as
    // one visitor's browser has. Pages and lookups go one after another on it; pictures may overlap, as a page's
    // pictures do in a browser.
    static doujin::MediaFireHttp& site_client() {
        static doujin::MediaFireHttp client;
        return client;
    }
    using PageFetch = std::function<nlohmann::ordered_json(std::int64_t, const std::stop_token&)>;
    // The cover a release's page carries, and where its full cover is, kept beside the other pictures.
    static void keep_page_art(const std::string& artwork, std::int64_t id, std::string_view body) {
        if (artwork.empty()) return;
        const auto folder = fs::path(std::u8string(artwork.begin(), artwork.end()));
        const auto save = [&](const std::string& name, std::string_view bytes) {
            (void)write_reference(folder / fs::path(std::u8string(name.begin(), name.end())), bytes);
        };
        if (const auto cover = doujin::page_cover::cover(body)) save(std::to_string(id) + "-page.img", *cover);
        // With its stamp: the kept link then changes when the picture does.
        if (const auto link = doujin::page_cover::stamped_cover_link(body)) save(std::to_string(id) + "-cover.link", *link);
    }
    CatalogZlib zlib_;
    enum class ZipProvider { none, mediafire, mega };
    // A batch under the queue (catalog_queue_dispatch.hpp): lookups and archive reads side by side.
    template <class OfferFetch>
    nlohmann::ordered_json queue_dispatch(const nlohmann::ordered_json& request, const std::string& db_path, sqlite3* db,
                                          std::int64_t now, const OfferFetch& offer_fetch, const PageFetch& page_fetch,
                                          const std::function<void(const nlohmann::ordered_json&)>& on_event) {
        (void)doujin::offer_executor::repair_mediafire_fragments(db);  // links recorded before a '#' in a name was understood
        doujin::queue_dispatch::Options options;
        options.queue.site_slots = request.value("site_slots", 3);
        options.queue.host_slots = request.value("host_slots", 3);
        options.headers = request.value("headers", true);
        options.cover = request.value("cover", false);
        options.again = request.value("again", false);
        if (options.queue.site_slots < 1 || options.queue.site_slots > 4 || options.queue.host_slots < 1 || options.queue.host_slots > 3)
            throw std::runtime_error("Invalid queue slots");
        // What may be asked of the site: counted in the catalog, shared by every worker, reset by changed settings.
        // Reading a release's page and looking up its download link are counted apart.
        auto allowed = doujin::site_allowance::parse(request.value("allowance", std::string{}));
        auto pages = doujin::site_allowance::parse(request.value("page_allowance", std::string{}), {100, 1, 0.25});
        allowed.jitter = pages.jitter = std::clamp(request.value("site_jitter", 0.0), 0.0, 0.5);
        const auto reserve = std::clamp(request.value("lookup_reserve", 0), 0, 50);  // lookups held back for what is played
        const auto leave_alone = std::clamp(request.value("site_pause_seconds", 3 * 3600.0), 300.0, 86400.0);
        const auto wall = [] {
            return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        };
        (void)doujin::site_allowance::configure(db, allowed);
        (void)doujin::site_allowance::configure(db, pages, "(page settings)");
        options.lookup_wait = [&, db](bool play) {
            const auto at = wall();
            const auto wait = doujin::site_allowance::wait(db, "lookup", allowed, at, play ? 0 : reserve);
            if (wait <= 0) doujin::site_allowance::spend(db, "lookup", allowed, at);
            return wait;
        };
        if (page_fetch) {
            options.page_fetch = page_fetch;
            options.page_wait = [&, db] {
                const auto at = wall();
                const auto wait = doujin::site_allowance::wait(db, "page", pages, at);
                if (wait <= 0) doujin::site_allowance::spend(db, "page", pages, at);
                return wait;
            };
            options.page_kept = [db](std::int64_t release) {
                const bool kept = doujin::discovery::has_kept_forms(doujin::document(db, "SELECT listing FROM releases WHERE id=?", release), release);
                if (kept && !doujin::site_ledger::file().empty())
                    doujin::site_ledger::append(doujin::site_ledger::file(), doujin::site_ledger::not_asked(
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
                        "release page already read"));
                return kept;
            };
        }
        options.site_paused = [&, db] { return doujin::site_allowance::paused_until(db, wall()) > 0; };
        // The site is left alone for a while, past this run, and the request record says why.
        const auto leave = [&, db](const char* after) {
            doujin::site_allowance::pause(db, wall(), leave_alone);
            if (doujin::site_ledger::file().empty()) return;
            doujin::site_ledger::Request note;
            note.started = static_cast<std::int64_t>(wall() * 1000);
            note.who = "worker";
            note.kind = "left alone";
            note.method = "-";
            note.target = "for " + std::to_string(static_cast<int>(leave_alone)) + " s after " + after;
            doujin::site_ledger::append(doujin::site_ledger::file(), note);
        };
        options.site_refused = [leave] { leave("three requests in a row went unanswered"); };
        options.site_limited = [leave] { leave("it answered that too much was asked (429)"); };
        // Where each page read and lookup spent its time goes into the request record, beside the requests themselves.
        options.job_timed = [&](const doujin::queue_dispatch::Timing& timing) {
            if (doujin::site_ledger::file().empty()) return;
            const auto began = static_cast<std::int64_t>((wall() - timing.ran - timing.saved - timing.told) * 1000);
            doujin::site_ledger::append(doujin::site_ledger::file(), doujin::site_ledger::job(timing.page, timing.release, began,
                timing.waited, timing.allowance, timing.ran, timing.saved, timing.told));
        };
        // What is not asked of the site because it is already known is recorded too, so that a later pass over
        // familiar releases can be seen to cost less.
        const auto spared = [&](std::string_view why) {
            if (!doujin::site_ledger::file().empty())
                doujin::site_ledger::append(doujin::site_ledger::file(),
                    doujin::site_ledger::not_asked(static_cast<std::int64_t>(wall() * 1000), why));
        };
        auto first = request.value("ranks", nlohmann::ordered_json::array());
        const bool streamed = request.value("stream_events", false) && on_event;
        const auto result = doujin::queue_dispatch::run(db, request.at("ids"), now, options, offer_fetch,
            [&](const doujin::archive_dispatch::Task& task, const std::stop_token& stop) {
                return archive_reply(task, stop, false, request.at("host_zlib"), db_path);
            },
            [&](const nlohmann::ordered_json& told) {
                if (!streamed) return;
                if (told.at("kind") != "archive") return on_event(told);
                on_event({{"kind", "archive"}, {"event", with_published(told.at("event"), request, db_path)}});
            },
            [&] {
                std::vector<doujin::queue_dispatch::Raise> raised;
                for (const auto& item : first)
                    raised.emplace_back(item.at(0).get<std::int64_t>(),
                                        static_cast<doujin::index_queue::Rank>(std::clamp(item.at(1).get<int>(), 0, 4)));
                first = nlohmann::ordered_json::array();
                for (const auto& asked : doujin::worker_control::mailbox().take()) raised.push_back(asked);
                return raised;
            }, doujin::worker_stop().get_token());
        for (std::int64_t known = result.value("lookups_not_due", std::int64_t{0}); known > 0; --known)
            spared("download link already known");
        return result;
    }

    // The pass over the open ZIP's tracks. Given a catalog to keep progress in, the headers an interrupted pass
    // read are taken up again while the archive is in the same state, saved every few seconds and when the pass
    // ends early, and dropped once it completes.
    nlohmann::ordered_json inspect_resumably(const nlohmann::ordered_json& request, const std::string& url, unsigned ranges) {
        namespace progress = doujin::archive_progress;
        const doujin::archive_inspection::Options options{request.value("headers", false), request.value("cover", false),
                                                          ranges, units::kibi{96}};
        const auto catalog = request.value("progress_db", std::string{});
        if (catalog.empty() || !options.headers) {
            doujin::archive_inspection::Progress plain;
            plain.stop = doujin::request_stop();
            plain.learned = [](const std::string&, const nlohmann::ordered_json& probe) { worker_progress::heard(probe); };
            return doujin::archive_inspection::inspect(*zip_, options, plain);
        }
        const auto db = doujin::connect(catalog, SQLITE_OPEN_READWRITE);
        const auto state = progress::version(zip_->size, zip_->etag, zip_->modified);
        const auto known = progress::load(db.get(), url, state);
        auto kept = known;
        std::size_t saved = known.size();
        auto last = std::chrono::steady_clock::now();
        const auto save = [&] {
            if (kept.size() == saved) return;
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            progress::save(db.get(), url, state, kept, now);
            saved = kept.size();
            last = std::chrono::steady_clock::now();
        };
        doujin::archive_inspection::Progress pass;
        pass.known = &known;
        pass.stop = doujin::request_stop();
        pass.learned = [&](const std::string& name, const nlohmann::ordered_json& probe) {
            worker_progress::heard(probe);
            kept[name] = probe;
            if (std::chrono::steady_clock::now() - last >= std::chrono::seconds(2)) save();
        };
        try {
            auto report = doujin::archive_inspection::inspect(*zip_, options, pass);
            report["archive_http"]["headers_kept_from_earlier"] = known.size();
            if (report.value("header_probe_pass_complete", false)) progress::clear(db.get(), url);
            else save();
            return report;
        } catch (...) {
            try { save(); } catch (const std::exception&) {}
            throw;
        }
    }

    ZipProvider active_zip_ = ZipProvider::none;
    std::unique_ptr<doujin::CatalogZipRange> zip_;

    nlohmann::ordered_json open_remote_zip(const nlohmann::ordered_json& args, doujin::CatalogFetch fetch, std::string filename = {}) {
        zip_.reset();
        active_zip_ = ZipProvider::none;
        if (!zlib_.load(args.at("host_zlib").get<std::string>())) throw std::runtime_error("Archive zlib unavailable");
        const auto budget = args.at("budget").get<std::size_t>();
        const auto requests = args.at("requests").get<unsigned>();
        const auto suffix = args.at("suffix").get<std::size_t>();
        if (!budget || budget > units::mebi{2} || !requests || requests > 64 ||
            !suffix || suffix > doujin::zip_catalog_max_tail)
            throw std::runtime_error("Invalid ZIP inspection budget");
        auto reader = std::make_unique<doujin::CatalogZipRange>(std::move(fetch), zlib_.api, budget, requests);
        if (!reader->open(suffix)) {
            // No ZIP directory: classify by head bytes and walk RAR headers within this budget.
            if (filename.empty()) filename = doujin::archive_inspection::filename_from_disposition(reader->disposition);
            const auto probe = doujin::archive_inspection::head_probe(*reader, filename,
                {args.value("headers", false), args.value("cover", false), requests, units::kibi{96}});
            auto result = archive_counts(*reader);
            for (auto it = probe.begin(); it != probe.end(); ++it) result[it.key()] = nlohmann::ordered_json(it.value());
            if (!filename.empty()) result["filename"] = std::move(filename);
            return result;
        }
        for (const auto& row : reader->rows)
            if (row.method == 8 && (row.size > UINT32_MAX || row.packed > UINT32_MAX)) throw std::runtime_error("Archive ZIP member exceeds 32-bit inflate limit");
        auto result = archive_counts(*reader);
        result["members"] = zip_rows(reader->rows);
        result["format"] = "zip";
        if (filename.empty()) filename = doujin::archive_inspection::filename_from_disposition(reader->disposition);
        if (!filename.empty()) result["filename"] = std::move(filename);
        zip_ = std::move(reader);
        return result;
    }

    // A file at a host, opened for ranges the host's own way (hosts.hpp): the archive reader and the reading of a
    // whole file's start both go through `fetch`.
    struct HostFile {
        doujin::CatalogFetch fetch;
        std::string name;   // when the host said it on opening
        bool mega = false;
        unsigned opening_requests = 0;  // asked of the host before any range
    };

    // A file asked for by a Range header: at a MediaFire download host, or (`plain`) at a host whose link is the file.
    HostFile ranged_file(std::string url, std::string referrer, std::string policy, bool plain) {
        if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
        return {[this, url = std::move(url), referrer = std::move(referrer), policy = std::move(policy), plain]
            (auto offset, auto length, const auto& validator) {
                auto range = mediafire_->range_bytes(url, referrer, policy, offset, length, validator, plain);
                if (range.status != 206)
                    throw doujin::MediaFireRangeError(std::string(plain ? "Archive" : "MediaFire archive") +
                        " range returned HTTP " + std::to_string(range.status) + "; response body skipped");
                return doujin::CatalogRangeReply{range.span, std::move(range.body), std::move(range.etag),
                                                std::move(range.modified), std::move(range.disposition)};
            }, {}, false, 0};
    }

    // A MEGA file: a public file by its link, or a folder's file by its address and key. MEGA's API is sent the
    // file's handle (and the folder's) only; never a key.
    HostFile mega_file(const std::string& url, const std::string& key) {
        const auto link = doujin::mega_file(url, key);
        if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
        const auto api_url = "https://g.api.mega.co.nz/cs?id=" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
            (link.folder.empty() ? std::string() : "&n=" + link.folder);
        const auto body = nlohmann::ordered_json::array(
            {{{"a", "g"}, {link.folder.empty() ? "p" : "n", link.handle}, {"g", 1}, {"ssl", 2}}}).dump();
        const auto [status, api_reply] = mediafire_->json_request(api_url, body, 65536);
        if (status != 200) throw std::runtime_error("MEGA public-file API returned HTTP " + std::to_string(status));
        auto file = doujin::mega::parse_public_file(api_reply);
        const auto cipher = std::make_shared<doujin::mega::WindowsCipher>(link);
        auto name = cipher->decrypt_filename(file.attributes);
        // Range responses are unauthenticated until the whole-file MEGA MAC is checked;
        // inspect only bounded metadata and verify ZIP CRC on complete members.
        return {[this, cipher, file = std::move(file)](auto offset, auto length, const std::string& validator) {
                if (!validator.empty()) throw std::runtime_error("MEGA range cannot use an HTTP validator");
                const auto first = offset.value_or(file.size - std::min<std::uint64_t>(file.size, length));
                const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(length, file.size - first));
                auto response = mediafire_->mega_storage_range(file, first, amount);
                cipher->decrypt(first, response.body);
                return doujin::CatalogRangeReply{{first, first + amount - 1, file.size},
                                                 std::move(response.body), "", "", ""};
            }, std::move(name), true, 1};
    }

    // Any file we read, by its address as the catalog keeps it: the host table says how.
    HostFile open_host_file(const std::string& url, const std::string& referrer, const std::string& key = {}) {
        if (url.starts_with("https://mega.nz/") || url.starts_with("https://www.mega.nz/") ||
            url.starts_with("https://mega.co.nz/") || url.starts_with("https://www.mega.co.nz/"))
            return mega_file(url, key);
        if (doujin::hosts::plain_file(url)) return ranged_file(url, {}, {}, true);
        if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
        if (doujin::mediafire_index_url(url, true)) {
            const auto resolved = mediafire_->resolve({{"url", url}, {"referrer", referrer}});
            if (resolved.at("status") != 200)
                throw std::runtime_error("MediaFire archive link resolution failed: HTTP " +
                                         std::to_string(resolved.at("status").get<unsigned>()));
            auto file = ranged_file(resolved.at("url").get<std::string>(), resolved.value("referrer", ""),
                                    resolved.value("policy", ""), false);
            file.opening_requests = 1;
            return file;
        }
        if (!doujin::mediafire_index_url(url, false)) throw std::runtime_error("Unsupported archive inspection destination");
        return ranged_file(url, referrer, {}, false);
    }

    nlohmann::ordered_json open_mediafire_zip(const nlohmann::ordered_json& args) {
        // `plain`: a host whose link is the file itself; the same reader, asked of that host.
        auto result = open_remote_zip(args, ranged_file(args.at("url").get<std::string>(), args.value("referrer", ""),
                                                        args.value("policy", ""), args.value("plain", false)).fetch);
        if (zip_) active_zip_ = ZipProvider::mediafire;
        return result;
    }

    static constexpr std::size_t folder_start_limit = 64;  // audio files of one folder whose starts are read in one pass

    // A MEGA folder: its listing as a container whose members are its files, each whole at its own address.
    // Only the folder's handle is sent; the key after '#' never is.
    nlohmann::ordered_json open_mega_folder(const std::string& url, bool headers) {
        const auto link = doujin::mega::parse_folder_link(url);
        if (!mediafire_) mediafire_ = std::make_unique<doujin::MediaFireHttp>();
        const auto api_url = "https://g.api.mega.co.nz/cs?id=" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "&n=" + link.handle;
        const auto [status, reply] = mediafire_->json_request(api_url, doujin::mega::folder_listing_request(),
                                                             doujin::mega::folder_reply_limit);
        if (status != 200) throw std::runtime_error("MEGA folder API returned HTTP " + std::to_string(status));
        const auto folder = doujin::mega::parse_folder(reply, link,
            [](const doujin::mega::Key16& key, std::string& blocks, bool chained) { doujin::mega::aes_decrypt(key, blocks, chained); });
        const auto projected = doujin::zip_inventory::project(doujin::mega::folder_records(folder, link));
        std::uint64_t total = 0;
        for (const auto& file : folder.files) total += file.size;
        nlohmann::ordered_json result{{"format", std::string(doujin::content::host_folder_format)}, {"archive_bytes", total}};
        for (const auto* key : {"members", "audio_members", "audio", "inventory", "member_types", "unknown_suffixes", "artwork"})
            result[key] = projected.at(key);
        if (folder.unreadable) result["unreadable_members"] = folder.unreadable;
        // The start of each audio file, read as an archive member's is: its length, its tags and its seek table come
        // from it. Each is a file of its own, opened the host's way; one that cannot be read says why and is read
        // when it is played. Every file has an entry, so the folder is not listed again for want of one.
        unsigned requests = 1;
        std::uint64_t fetched = reply.size();
        result["audio_probes"] = nlohmann::ordered_json::object();
        std::size_t read = 0;
        for (const auto& member : projected.at("inventory")) {
            if (member.value("kind", std::string()) != "audio_candidate") continue;
            const auto path = member.at("path").get<std::string>();
            if (!headers || read >= folder_start_limit) {
                result["audio_probes"][path] = {{"prefix_status", "read when played"}};
                continue;
            }
            ++read;
            try {
                const auto file = open_host_file(member.at("address").get<std::string>(), {}, member.value("key", std::string()));
                const auto size = member.at("uncompressed_bytes").get<std::uint64_t>();
                const auto start = file.fetch(std::uint64_t{0}, static_cast<std::size_t>(std::min<std::uint64_t>(size, 4096)), {});
                requests += file.opening_requests + 1;
                fetched += start.body.size();
                result["audio_probes"][path] = doujin::catalog_audio_prefix(
                    start.body, doujin::zip_inventory::suffix(path), size);
            } catch (const std::runtime_error& error) {
                result["audio_probes"][path] = {{"prefix_status", error.what()}};
            }
        }
        result["header_probe_pass_complete"] = true;
        result["cue_sheets"] = nlohmann::ordered_json::object();
        result["archive_http"] = {{"requests", requests}, {"body_bytes", fetched}};
        return result;
    }

    nlohmann::ordered_json open_mega_zip(const nlohmann::ordered_json& args) {
        // Same validated ZIP reader and probe limits used for MediaFire.
        auto file = mega_file(args.at("url").get<std::string>(), {});
        auto result = open_remote_zip(args, std::move(file.fetch), file.name);
        if (zip_) active_zip_ = ZipProvider::mega;
        return result;
    }

    nlohmann::ordered_json probe_mediafire_zip(const nlohmann::ordered_json& args) {
        if (!zip_) throw std::runtime_error("No open MediaFire ZIP");
        const auto& members = args.at("members");
        const auto requests = args.at("requests").get<unsigned>();
        if (!members.is_array() || members.size() > 32 || !requests || requests > 64)
            throw std::runtime_error("Invalid ZIP probe batch");
        auto observations = nlohmann::ordered_json::array();
        for (const auto& target : members) {
            const auto offset = target.at(0).get<std::uint64_t>();
            const auto size = target.at(1).get<std::uint64_t>();
            const auto& suffix = target.at(2).get_ref<const std::string&>();
            zip_->begin_probe(4096 + 128 * 1024, requests);
            try {
                const auto data = zip_->member(offset, 4096);
                observations.push_back(nlohmann::ordered_json(doujin::catalog_audio_prefix(data, suffix, size)));
            } catch (const doujin::CatalogRangeChanged&) {
                throw;
            } catch (const doujin::MediaFireRangeError&) {
                throw;
            } catch (const std::runtime_error& error) {
                observations.push_back({{"prefix_status", error.what()}});
            }
        }
        auto result = archive_counts(*zip_);
        result["observations"] = std::move(observations);
        return result;
    }
#endif

    static std::string read_hex(const nlohmann::ordered_json& request, const char* key, std::size_t limit) {
        return doujin::decode_hex(request.at(key).get_ref<const std::string&>(), limit);
    }

    static nlohmann::ordered_json publication_snapshot(const std::string& path, const nlohmann::ordered_json& request) {
        auto db = doujin::connect(path, SQLITE_OPEN_READONLY);
        // A single read statement observes the release, its selected copy, and tracklists together.
        auto row = doujin::query(db.get(), R"sql(
            SELECT r.listing, c.share_url, c.archive, (
                SELECT json_group_array(json(tracks)) FROM (
                    SELECT tracks FROM tracklists WHERE release_id=?1 ORDER BY source_url
                )
            )
            FROM release_copies AS rc
            JOIN releases AS r ON r.id=rc.release_id
            JOIN copies AS c ON c.id=rc.copy_id
            WHERE r.id=?1 AND (?2 IS NULL OR c.id=?2)
              AND COALESCE(c.archive_error,'')=''
              -- A format the worker lists itself, or an archive the player had foobar2000's archive unpacker list.
              AND (json_extract(NULLIF(c.archive,''),'$.format') IN (SELECT value FROM json_each(?3))
                   OR json_extract(NULLIF(c.archive,''),'$.listed_by') IS NOT NULL)
            ORDER BY (rc.source='doujinstyle' AND rc.current=1) DESC,
                     rc.current DESC, rc.last_seen DESC, c.id
            LIMIT 1
        )sql", {request.at("id"), request.value("copy_id", nlohmann::ordered_json{}),
                doujin::content::publishable_catalog_formats_json()});
        if (!doujin::next(row.get())) return nullptr;
        const auto url = doujin::string_column(row.get(), 1);
        if (!url.starts_with("http://") && !url.starts_with("https://")) return nullptr;
        // A link with a '#' is MEGA's: a public file, or a folder.
        if (url.find('#') != url.npos && !doujin::hosts::readable("mega.nz", url)) return nullptr;
        auto tracks = nlohmann::ordered_json::array();
        // Sorted object keys make track equality independent of the source's field order.
        std::set<nlohmann::json> seen;
        for (const auto& source : nlohmann::json::parse(doujin::string_column(row.get(), 3))) {
            for (const auto& track : source) {
                if (seen.insert(track).second) tracks.push_back(nlohmann::ordered_json(track));
            }
        }
        return nlohmann::ordered_json::array({nlohmann::ordered_json::parse(doujin::string_column(row.get(), 0)), url,
                            nlohmann::ordered_json::parse(doujin::string_column(row.get(), 2)), std::move(tracks)});
    }

    static fs::path publication_output(const nlohmann::ordered_json& request) {
        const auto name = request.at("output").get<std::string>();
        fs::path path(std::u8string(name.begin(), name.end()));
        if (!path.is_absolute()) throw std::runtime_error("The output path must be absolute");
        return path;
    }

    static std::string stored_placement(sqlite3_stmt* lookup, const std::string& root,
                                        const std::string& filename) {
        doujin::bind(lookup, 1, root);
        doujin::bind(lookup, 2, filename);
        auto saved = doujin::next(lookup) ? doujin::string_column(lookup, 0) : std::string{};
        doujin::check(sqlite3_db_handle(lookup), sqlite3_reset(lookup));
        return valid_placement(saved, filename) ? saved : std::string{};
    }

    static nlohmann::ordered_json publish_release(const std::string& db_path, const nlohmann::ordered_json& request) {
        const auto snapshot = publication_snapshot(db_path, request);
        if (snapshot.is_null()) return nullptr;
        const auto output = publication_output(request);
        const auto root_key = request.at("root").get<std::string>();
        fs::create_directories(output);
        const auto& archive = snapshot.at(2);
        const auto members = archive.find("inventory");
        const auto& items = members == archive.end() ? doujin::projection::get(archive, "audio") : *members;
        const auto& release = snapshot.at(0);
        const auto id = request.at("id").dump();
        if (!digits(id)) throw std::runtime_error("Invalid release ID for publication");
        const auto& url = snapshot.at(1).get_ref<const std::string&>();
        const auto db = doujin::connect(db_path, SQLITE_OPEN_READONLY);
        doujin::projection::ReleaseProjection projection(release, archive, snapshot.at(3));
        // What playback measured in this copy's members (each CUE track's own bitrate).
        projection.measured(doujin::measured::for_url(db.get(), doujin::projection::reference_url(url)));
        auto lookup = doujin::prepare(db.get(), "SELECT path FROM published_references WHERE root=? AND filename=?");
        std::optional<std::vector<std::string>> shards;
        const auto file_name = [&](std::string_view member) {
            const auto key = doujin::sha256_key(member);
            if (key.empty()) throw std::runtime_error("Could not hash the archive member name");
            return id + "-" + key.substr(0, 24) + ".djt";
        };
        std::vector<Reference> references;
        for (const auto& item : items) {
            using doujin::projection::get;
            using doujin::projection::text;
            const auto kind = item.find("kind");
            if ((kind != item.end() && *kind != "audio_candidate") || doujin::truthy(get(item, "encrypted"))) continue;
            // A disc image described by a CUE sheet publishes one reference per sheet track.
            if (const auto& cue = projection.cue_tracks(text(get(item, "path"))); !cue.empty()) {
                const auto image = std::string(text(get(item, "path")));
                for (const auto& track : cue) {
                    auto descriptor = projection.descriptor(item, url, &track);
                    if (descriptor.empty()) continue;
                    references.push_back({file_name(image + "\ncue " + std::to_string(track.disc) + "." +
                                                    std::to_string(track.number)), std::move(descriptor), {}});
                }
                continue;
            }
            auto descriptor = projection.descriptor(item, url);
            if (descriptor.empty()) continue;
            const auto member = text(get(item, "path"));
            const auto& zip_name = get(item, "zip_name");
            const auto previous = doujin::projection::legacy_name(member, zip_name);
            const auto alias = text(get(zip_name, "legacy_unicode_path"));
            auto filename = file_name(previous);
            std::vector<std::string> others;
            if (previous != member || !alias.empty()) {
                std::vector<std::string> candidates{previous, std::string(member)};
                if (!alias.empty()) candidates.emplace_back(alias);
                const auto original_count = candidates.size();
                for (std::size_t i = 0; i < original_count; ++i) {
                    auto normalized = doujin::projection::portable_slashes(candidates[i]);
                    if (std::find(candidates.begin(), candidates.end(), normalized) == candidates.end())
                        candidates.push_back(std::move(normalized));
                }
                std::vector<std::string> names;
                for (const auto& candidate : candidates) {
                    auto possible = candidate == previous ? filename : file_name(candidate);
                    if (std::find(names.begin(), names.end(), possible) == names.end()) names.push_back(std::move(possible));
                }
                for (const auto& possible : names) {
                    const auto saved = root_key.empty() ? std::string{} : stored_placement(lookup.get(), root_key, possible);
                    if (fs::is_regular_file(output / choose_placement(output, possible, "", saved, shards))) {
                        filename = possible;
                        break;
                    }
                }
                for (auto& possible : names)
                    if (possible != filename) others.push_back(std::move(possible));
            }
            references.push_back({std::move(filename), std::move(descriptor), {}, false, std::move(others)});
        }
        return publish_references(db_path, output, root_key, references);
    }

    // Playback measured a member's seek map: record it in the catalog (the source of truth), then
    // republish the release from it, so each CUE track's reference carries its own bitrate. Only
    // references whose text changed are returned (for foobar2000 to reload); republishing also
    // heals a stale reference when the catalog already knew.
    static nlohmann::ordered_json heal_seek_map(const std::string& db_path, const nlohmann::ordered_json& request) {
        const auto& id = request.at("id");
        const auto& crc = request.at("crc32");
        const auto& size = request.at("size");
        if (!id.is_number_integer() || id.get<std::int64_t>() < 0 || !crc.is_number_unsigned() ||
            crc.get<std::uint64_t>() > UINT32_MAX || !size.is_number_unsigned())
            throw std::runtime_error("Invalid measured seek map request");
        const auto& url = request.at("url").get_ref<const std::string&>();
        const auto& member = request.at("member").get_ref<const std::string&>();
        if (!url.starts_with("http://") && !url.starts_with("https://"))
            throw std::runtime_error("Invalid measured seek map URL");
        const auto map = doujin::decode_hex(request.at("map").get_ref<const std::string&>(),
                                            doujin::measured::max_map_bytes);
        const auto source = publication_output(request).u8string();
        const auto [output_name, root_key] = canonical_output_and_key(std::string(source.begin(), source.end()));
        {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            (void)doujin::measured::record(db.get(), url, member, static_cast<std::uint32_t>(crc.get<std::uint64_t>()),
                size.get<std::uint64_t>(), doujin::measured::method_version,
                std::span(reinterpret_cast<const std::uint8_t*>(map.data()), map.size()), now);
        }
        auto references = nlohmann::ordered_json::array();
        doujin::PublicationLock lock(fs::path(std::u8string(db_path.begin(), db_path.end())));
        const auto published = publish_release(db_path, {{"id", id}, {"output", output_name}, {"root", root_key}});
        if (published.is_array())
            for (const auto& entry : published)
                if (entry.at(1) == true) references.push_back(nlohmann::ordered_json::array({id, entry.at(0)}));
        return {{"references", std::move(references)}};
    }

    // The player's list of an archive that only foobar2000's archive unpacker reads: kept for the release's download
    // at that link, whose inspection named the same format, and the release published from it.
    static nlohmann::ordered_json keep_archive_listing(const std::string& db_path, const nlohmann::ordered_json& request) {
        const auto& id = request.at("id");
        const auto& url = request.at("url").get_ref<const std::string&>();
        const auto& format = request.at("format").get_ref<const std::string&>();
        if (!id.is_number_integer() || id.get<std::int64_t>() <= 0 ||
            (!url.starts_with("http://") && !url.starts_with("https://")))
            throw std::runtime_error("Invalid archive listing request");
        const auto members = doujin::unpacker_listing::parse(request.at("members").get_ref<const std::string&>());
        const auto source = publication_output(request).u8string();
        const auto [output_name, root_key] = canonical_output_and_key(std::string(source.begin(), source.end()));
        {
            const auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            std::int64_t copy = 0;
            nlohmann::ordered_json inspected;
            {
                auto row = doujin::query(db.get(), "SELECT c.id, c.archive FROM release_copies r JOIN copies c ON c.id=r.copy_id "
                                                   "WHERE r.release_id=? AND r.current=1 AND c.share_url=?", {id, url});
                if (!doujin::next(row.get())) throw std::runtime_error("The release has no download at that link");
                copy = sqlite3_column_int64(row.get(), 0);
                const auto* text = sqlite3_column_text(row.get(), 1);
                inspected = nlohmann::ordered_json::parse(text ? reinterpret_cast<const char*>(text) : "null", nullptr, false);
            }
            if (!inspected.is_object() || inspected.value("format", nlohmann::ordered_json()) != format)
                throw std::runtime_error("The download was not inspected as that format");
            const auto bytes = inspected.value("archive_bytes", nlohmann::ordered_json());
            const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            doujin::save_archive(db.get(), {{"id", copy}, {"now", now}, {"error", nullptr},
                {"archive", doujin::unpacker_listing::archive(format, bytes.is_number_unsigned() ? bytes.get<std::uint64_t>() : 0, members)}});
        }
        auto references = nlohmann::ordered_json::array();
        doujin::PublicationLock lock(fs::path(std::u8string(db_path.begin(), db_path.end())));
        const auto published = publish_release(db_path, {{"id", id}, {"output", output_name}, {"root", root_key}});
        if (published.is_array())
            for (const auto& entry : published)
                if (entry.at(1) == true) references.push_back(nlohmann::ordered_json::array({id, entry.at(0)}));
        return {{"references", std::move(references)}};
    }

    // One archive read on the calling thread, with its own transport and ZIP reader; requests end when `stop` is
    // requested. Never throws for a failed read: the reply says what happened.
    nlohmann::ordered_json archive_reply(const doujin::archive_dispatch::Task& task, const std::stop_token& stop, bool idle,
                                         const nlohmann::ordered_json& host_zlib, const std::string& db_path) {
        if (stop.stop_requested()) throw std::runtime_error("Archive job cancelled");
        const doujin::RequestStopScope stopping(stop);
        const worker_progress::For reading(task.ids);
#ifdef _WIN32
        // Every archive probe has its OWN transport/ZIP reader; the
        // publisher's IPC frontend remains on the coordinator thread.
        if (idle) (void)run({{"operation", "idle_wait"}});
        if (stop.stop_requested()) throw std::runtime_error("Archive job cancelled");
        nlohmann::ordered_json trace = nlohmann::ordered_json::array();
        doujin::CatalogHttpTraceScope trace_scope(trace);
        try {
            Publisher peer;
            auto archive = peer.run({{"operation", "archive_inspect_job"}, {"progress_db", db_path},
                {"url", task.url}, {"referrer", task.referrer},
                {"host_zlib", host_zlib},
                {"headers", task.headers}, {"cover", task.cover},
                {"budget", 2 * 1024 * 1024}, {"requests", 12}, {"suffix", 65557}});
            const auto payload = archive.value("cover_payload", nlohmann::ordered_json());
            archive.erase("cover_payload");
            return {{"archive", std::move(archive)}, {"cover_payload", payload},
                    {"error", nullptr}, {"diagnostics", {{"stage","archive-probe"},{"http",trace}}}};
        } catch (const std::exception& error) {
            const std::string message(error.what());
            return {{"archive",nullptr},{"error",message.substr(0,2048)},
                {"rate_limited",message.find("HTTP 429") != std::string::npos},
                {"diagnostics",{{"stage","archive-probe"},{"http",trace}}}};
        }
#else
        (void)task;
        (void)idle;
        (void)host_zlib;
        (void)db_path;
        throw std::runtime_error("WinHTTP archive probing requires Windows");
#endif
    }

    // Asked where to publish, an indexed archive's releases are published as it is committed, and its event carries
    // what was published. A publication that fails here is left to the batch's closing one.
    static nlohmann::ordered_json with_published(const nlohmann::ordered_json& event, const nlohmann::ordered_json& request,
                                                 const std::string& db_path) {
        if (!request.contains("publish") || event.value("ok", false) != true || !event.contains("ids")) return event;
        auto told = event;
        try {
            const auto& where = request.at("publish");
            told["published"] = publish_many(db_path, {{"ids", event.at("ids")}, {"output", where.at("output")},
                {"root", where.at("root")}, {"copy_id", nullptr}}).at("notifications");
        } catch (const std::exception&) {
            told.erase("published");
        }
        return told;
    }

    static nlohmann::ordered_json publish_many(const std::string& db_path, const nlohmann::ordered_json& request) {
        // A single publication lock covers every release in this batch. Keep the
        // existing per-release snapshot and stable filename contracts unchanged.
        (void)publication_output(request);
        const auto root_key = request.at("root").get<std::string>();
        const auto& ids = request.at("ids");
        if (!ids.is_array() || ids.size() > 4096)
            throw std::runtime_error("Invalid publication batch size");
        for (const auto& id : ids) {
            if (!id.is_number_unsigned() && !(id.is_number_integer() && id.get<std::int64_t>() >= 0))
                throw std::runtime_error("Publication batch contains an invalid release ID");
        }
        doujin::PublicationLock lock(fs::path(std::u8string(db_path.begin(), db_path.end())));
        nlohmann::ordered_json results = nlohmann::ordered_json::array();
        std::size_t total = 0, written = 0, skipped = 0;
        for (const auto& id : ids) {
            nlohmann::ordered_json one = {{"id", id}, {"output", request.at("output")}, {"root", root_key},
                        {"copy_id", request.value("copy_id", nlohmann::ordered_json())}};
            const auto files = publish_release(db_path, one);
            if (files.is_null()) { ++skipped; continue; }
            for (const auto& entry : files) {
                if (!entry.is_array() || entry.size() != 2 || !entry.at(0).is_string() || !entry.at(1).is_boolean())
                    throw std::runtime_error("Publisher returned a malformed reference notification");
                const bool changed = entry.at(1).get<bool>();
                ++total;
                if (changed) ++written;
                results.push_back(nlohmann::ordered_json::array({id, entry.at(0), changed}));
            }
        }
        return {{"references", total}, {"written", written},
                {"skipped_releases", skipped}, {"notifications", std::move(results)}};
    }

    static nlohmann::ordered_json publish(const std::string& db_path, const nlohmann::ordered_json& request) {
        const auto output = publication_output(request);
        const auto root_key = request.at("root").get<std::string>();
        std::vector<Reference> references;
        for (const auto& track : request.at("references")) {
            auto filename = track.at(0).get<std::string>();
            auto descriptor = track.at(1).get<std::string>();
            if (!valid_filename(filename) || !descriptor.starts_with("DOUJIN-TRACK 1\n"))
                throw std::runtime_error("Invalid track reference in publication request");
            references.push_back({std::move(filename), std::move(descriptor), {}});
        }

        return publish_references(db_path, output, root_key, references);
    }

    // One reference in use does not stop the others: it keeps its contents until the next publication, and the
    // catalog's log says so.
    static bool write_or_leave(const std::string& db_path, const fs::path& path, std::string_view data) {
        try {
            return write_reference(path, data);
        } catch (const ReferenceInUse& busy) {
            const auto catalog = fs::path(std::u8string(db_path.begin(), db_path.end()));
            if (catalog.is_absolute()) (void)doujin::failure::record(catalog.parent_path() / "worker.log", "publication", busy.what());
            return false;
        }
    }

    static nlohmann::ordered_json publish_references(const std::string& db_path, const fs::path& output,
                                   const std::string& root_key, std::vector<Reference>& references) {
        fs::create_directories(output);
        if (!references.empty() && !root_key.empty()) {
            auto db = doujin::connect(db_path, SQLITE_OPEN_READWRITE);
            auto lookup = doujin::prepare(db.get(), "SELECT path FROM published_references WHERE root=? AND filename=?");
            std::optional<std::vector<std::string>> shards;
            std::vector<std::string> removed;
            for (auto& reference : references) {
                const auto saved = stored_placement(lookup.get(), root_key, reference.filename);
                reference.relative = choose_placement(output, reference.filename, reference.descriptor, saved, shards);
                reference.changed = write_or_leave(db_path, output / reference.relative, reference.descriptor);
                for (const auto& other : reference.superseded) {
                    const auto placed = stored_placement(lookup.get(), root_key, other);
                    std::error_code ignored;
                    if (fs::remove(output / choose_placement(output, other, "", placed, shards), ignored))
                        removed.push_back(other);
                }
            }
            update_placements(db.get(), root_key, references);
            forget_placements(db.get(), root_key, removed);
        } else {
            for (auto& reference : references) {
                reference.relative = reference.filename;
                reference.changed = write_or_leave(db_path, output / reference.relative, reference.descriptor);
                for (const auto& other : reference.superseded) {
                    std::error_code ignored;
                    fs::remove(output / other, ignored);
                }
            }
        }
        auto result = nlohmann::ordered_json::array();
        for (const auto& reference : references)
            result.push_back(nlohmann::ordered_json::array({reference.relative, reference.changed}));
        return result;
    }

    static void update_placements(sqlite3* db, const std::string& root, const std::vector<Reference>& references) {
        doujin::Transaction transaction(db);
        auto upsert = doujin::prepare(db, "INSERT INTO published_references VALUES (?,?,?) "
            "ON CONFLICT(root,filename) DO UPDATE SET path=excluded.path WHERE path<>excluded.path");
        for (const auto& reference : references) {
            doujin::bind(upsert.get(), 1, root);
            doujin::bind(upsert.get(), 2, reference.filename);
            doujin::bind(upsert.get(), 3, reference.relative);
            doujin::next(upsert.get());
            doujin::check(db, sqlite3_reset(upsert.get()));
        }
        transaction.commit();
    }

    static void forget_placements(sqlite3* db, const std::string& root, const std::vector<std::string>& filenames) {
        if (filenames.empty()) return;
        doujin::Transaction transaction(db);
        auto forget = doujin::prepare(db, "DELETE FROM published_references WHERE root=? AND filename=?");
        for (const auto& filename : filenames) {
            doujin::bind(forget.get(), 1, root);
            doujin::bind(forget.get(), 2, filename);
            doujin::next(forget.get());
            doujin::check(db, sqlite3_reset(forget.get()));
        }
        transaction.commit();
    }
};
}

// Query frontend now uses the same persistent C++ worker as ZIP indexing,
// offer dispatch, charts and idle backfill. Its output protocol is kept
// identical to the legacy Python SearchDialog process.
class ForegroundArtworkPool {
public:
    using Emit = std::function<void(const std::string&)>;
    // Given the catalog, what the site said of each picture is kept there, so that a later check of it can be
    // answered "not modified".
    ForegroundArtworkPool(std::string artwork, Emit emit, const std::string& catalog = {},
                          std::chrono::hours keep = doujin::picture_absence::kept) :
        root_(fs::path(std::u8string(artwork.begin(), artwork.end()))), emit_(std::move(emit)), keep_(keep) {
        fs::create_directories(root_);
        if (!catalog.empty()) {
            try { dates_ = doujin::connect(catalog, SQLITE_OPEN_READWRITE); }
            catch (const std::exception&) {}  // pictures are still fetched, whole
        }
        try {
            // Six covers in flight, like a browser.
            for (int n = 0; n < 6; ++n)
                workers_.emplace_back([this] { consume(); });
        } catch (...) {
            finish();
            throw;
        }
    }
    ~ForegroundArtworkPool() { finish(); }

    void enqueue(std::int64_t id, std::string url) {
        if (id < 0) throw std::runtime_error("Invalid artwork identity");
        {
            std::lock_guard lock(lock_);
            if (closing_ || !queue_.push(id, std::move(url))) return;
        }
        ready_.notify_one();
    }

    void finish() noexcept {
        {
            std::lock_guard lock(lock_);
            closing_ = true;
        }
        ready_.notify_all();
        for (auto& worker : workers_)
            if (worker.joinable()) worker.join();
    }

private:
    using Task = doujin::art_queue::Task;
    fs::path root_;
    Emit emit_;
    std::chrono::hours keep_;  // how long a kept picture, or the site's "none", stands before the site is asked again
    std::mutex lock_;
    static std::int64_t unix_now() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    // Marker files from before the catalog held this are taken in with their dates, once; a catalog that is busy is
    // tried again at the next picture. Called with file_lock_ held.
    void adopt_markers() {
        if (adopted_ || !dates_) return;
        try {
            doujin::picture_dates::absent::adopt(dates_->get(), root_, unix_now());
            adopted_ = true;
        } catch (const std::exception&) {}
    }
    bool adopted_ = false;
    std::mutex file_lock_;  // also guards dates_
    std::optional<decltype(doujin::connect(std::string{}, 0))> dates_;
    std::condition_variable ready_;
    doujin::art_queue::Queue queue_;
    std::vector<std::thread> workers_;
    bool closing_ = false;

    // The file's date becomes now: it was just checked against the site and is the same.
    static void checked_now(const fs::path& target) noexcept {
#ifdef _WIN32
        const HANDLE file = CreateFileW(target.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return;
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        SetFileTime(file, nullptr, nullptr, &now);
        CloseHandle(file);
#else
        std::error_code ignored;
        fs::last_write_time(target, fs::file_time_type::clock::now(), ignored);
#endif
    }

    void consume() noexcept {
        doujin::thread_name::set("artwork");
        Publisher fetcher;
        for (;;) {
            Task item{};
            {
                std::unique_lock lock(lock_);
                ready_.wait(lock, [&] { return closing_ || queue_.size() > 0; });
                auto next = queue_.pop();
                if (!next) return;
                item = std::move(*next);
            }
            bool fetched = false, absent = false;
            try {
                const auto name = item.id
                    ? std::to_string(item.id) + ".jpg" : std::string("site-icon.img");
                const auto target = root_ / std::u8string(name.begin(), name.end());
                bool ready = doujin::picture_absence::recent(target, keep_);
                // The site said lately that it has no picture for this release: it is not asked again yet.
                const auto none = root_ / doujin::picture_absence::marker(std::to_string(item.id));
                // The catalog says so; the marker file still does for the player, which does not read the catalog.
                if (item.id && !ready) {
                    std::lock_guard files(file_lock_);
                    adopt_markers();
                    absent = doujin::picture_absence::recent(none, keep_);
                    try {
                        absent = absent || (dates_ && doujin::picture_dates::absent::recent(dates_->get(), item.id, unix_now(), keep_));
                    } catch (const std::exception&) {}  // the catalog is busy: the marker file has spoken
                }
                if (absent && !doujin::site_ledger::file().empty())
                    doujin::site_ledger::append(doujin::site_ledger::file(), doujin::site_ledger::not_asked(
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
                        "the site has no picture for it"));
                if (ready && !doujin::site_ledger::file().empty())
                    doujin::site_ledger::append(doujin::site_ledger::file(), doujin::site_ledger::not_asked(
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(),
                        "picture still fresh"));
                if (!ready && !absent) {
                    const auto url = item.id
                        ? "https://doujinstyle.com/thumbs/" + std::to_string(item.id) + ".jpg"
                        : (item.url.empty() ? "https://doujinstyle.com/favicon.ico" : item.url);
                    nlohmann::ordered_json asked{{"operation", "site_resource"}, {"kind", "art"}, {"url", url},
                        {"cap", doujin::art_queue::art_ceiling}, {"referrer", doujin::picture_dates::referrer(item.id)}};
                    const bool held = fs::is_regular_file(target);
                    if (held && dates_) {
                        std::lock_guard files(file_lock_);
                        const auto known = doujin::picture_dates::known(dates_->get(), name);
                        asked["modified"] = known.modified;
                        asked["etag"] = known.etag;
                    }
                    const auto response = fetcher.run(asked);
                    if (item.id && response.value("status", 0) == 404) {
                        std::lock_guard files(file_lock_);
                        doujin::picture_absence::mark(none);
                        try {
                            if (dates_) doujin::picture_dates::absent::mark(dates_->get(), item.id, unix_now());
                        } catch (const std::exception&) {}  // taken in from the marker file later
                        absent = true;
                    }
                    if (held && response.value("status", 0) == 304) {
                        std::lock_guard files(file_lock_);
                        checked_now(target);  // the site says it is still what we hold
                        ready = true;
                    }
                    if (dates_ && response.value("status", 0) == 200) {
                        std::lock_guard files(file_lock_);
                        const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
                        doujin::picture_dates::keep(dates_->get(), name, {response.value("modified", std::string{}),
                                                                         response.value("etag", std::string{})}, now);
                    }
                    if (response.value("status", 0) == 200 && response.contains("body") &&
                        response.at("body").is_string()) {
                        const auto bytes = doujin::decode_hex(response.at("body").get_ref<const std::string&>(),
                                                              doujin::art_queue::art_ceiling);
                        const bool jpeg = bytes.size() >= 3 &&
                            static_cast<unsigned char>(bytes[0]) == 0xff &&
                            static_cast<unsigned char>(bytes[1]) == 0xd8 &&
                            static_cast<unsigned char>(bytes[2]) == 0xff;
                        const bool png = bytes.starts_with("\x89PNG\r\n\x1a\n");
                        const bool gif = bytes.starts_with("GIF87a") || bytes.starts_with("GIF89a");
                        const bool ico = bytes.size() >= 4 && bytes[0] == '\0' && bytes[1] == '\0' &&
                            bytes[2] == '\x01' && bytes[3] == '\0';
                        if (jpeg || (!item.id && (png || gif || ico))) {
                            std::lock_guard files(file_lock_);
                            if (!write_reference(target, bytes)) checked_now(target);  // unchanged: only its date moves
                            ready = true;
                        }
                    }
                }
                fetched = ready || fs::is_regular_file(target);
                if (fetched) emit_(item.id ? "\x1d" + std::to_string(item.id) : "\x17");
            } catch (const std::exception&) {
                // Artwork is optional; native search, SQLite publication and
                // track references must not fail due to a temporary JPG fetch.
            }
            {
                // A failure is tried once more, after the rest.
                std::lock_guard lock(lock_);
                queue_.finished(item.id, fetched, absent);
            }
            ready_.notify_one();
        }
    }
};

// The archive's front cover saved at index time, read by the component's art provider for
// archives without a directory (no network at playback).
void write_archive_cover(const std::string& directory, std::int64_t release, const std::string& hex) {
    if (directory.empty()) return;
    const auto bytes = doujin::decode_hex(hex, units::kibi{128});
    const auto filename = std::to_string(release) + "-archive.img";
    (void)write_reference(fs::path(std::u8string(directory.begin(), directory.end())) /
                              fs::path(std::u8string(filename.begin(), filename.end())), bytes);
}

// The failure log sits beside the catalog a job was given (--cache, or Bangumi's catalog argument).
fs::path failure_log(const std::vector<std::string>& args) {
    std::string catalog;
    for (std::size_t i = 1; i + 1 < args.size() && catalog.empty(); ++i)
        if (args[i] == "--cache") catalog = args[i + 1];
    if (catalog.empty() && args.size() >= 3 && args[1] == "--bangumi") catalog = args[2];
    const auto path = fs::path(std::u8string(catalog.begin(), catalog.end()));
    return path.is_absolute() ? path.parent_path() / "worker.log" : fs::path();
}

// "<what>: <kind> — <masked reason>. Details: <log>"; an unexpected failure shows the reason alone.
std::string failure_line(std::string_view what, std::string_view job, const std::vector<std::string>& args,
                         const std::exception& error) {
    const auto log = failure_log(args);
    const auto found = log.empty() ? doujin::failure::kind(error.what()) : doujin::failure::record(log, job, error.what());
    const auto reason = doujin::failure::summary(error.what());
    auto line = std::string(what) + ": ";
    if (found != "unexpected") line.append(found).append(reason.empty() ? "" : " \xe2\x80\x94 ");
    line.append(reason).append(".");
    if (!log.empty()) {
        const auto text = log.u8string();
        line += " Details: " + std::string(text.begin(), text.end());
    }
    return line + "\n";
}

int native_foreground(const std::vector<std::string>& args) {
    try {
        doujin::search_frontend::Options options;
        options.queue = true;
        options.pages_first = true;
        options.outcomes = true;
        std::string chart_period;
        bool cached_only = false;
        std::set<std::string> keys;
        for (std::size_t i = 2; i < args.size(); ++i) {
            const auto& name = args[i];
            if (name.starts_with("--query=")) {
                if (!keys.insert("--query").second || !chart_period.empty()) throw std::runtime_error("Conflicting search mode");
                options.query = name.substr(8);
                continue;
            }
            if (!keys.insert(name).second) throw std::runtime_error("Duplicate search argument");
            if (name == "--refresh") { options.refresh = true; continue; }
            if (name.starts_with("--page-body=")) { options.page_body = name.substr(12); options.refresh = true; continue; }
            if (name.starts_with("--site-allowance=")) { options.allowance = name.substr(17); continue; }
            if (name.starts_with("--site-pages=")) { options.page_allowance = name.substr(13); continue; }
            if (name.starts_with("--site-reserve=")) {
                const auto text = name.substr(15);
                std::from_chars(text.data(), text.data() + text.size(), options.lookup_reserve);
                continue;
            }
            if (name.starts_with("--site-jitter-percent=")) {
                int percent = 0;
                const auto text = name.substr(22);
                std::from_chars(text.data(), text.data() + text.size(), percent);
                options.site_jitter = std::clamp(percent, 0, 50) / 100.0;
                continue;
            }
            if (name.starts_with("--site-picture-days=")) {
                std::int64_t count = 0;
                const auto text = name.substr(20);
                std::from_chars(text.data(), text.data() + text.size(), count);
                options.picture_keep = doujin::picture_absence::days(count);
                continue;
            }
            if (name == "--pages-with-lookups") { options.pages_first = false; continue; }
            if (name == "--again") { options.again = true; continue; }  // the listener asked for these again  // each page read with its lookup, for comparison
            if (name.starts_with("--site-pause-minutes=")) {
                int minutes = 0;
                const auto text = name.substr(21);
                std::from_chars(text.data(), text.data() + text.size(), minutes);
                options.site_pause_seconds = 60.0 * std::clamp(minutes, 5, 1440);
                continue;
            }
            if (name == "--lookups-first") { options.queue = false; continue; }  // the order before the queue, for comparison
            if (name == "--cached-only") { cached_only = true; continue; }
            if (name == "--result-rows") { options.result_rows = true; continue; }
            if (name == "--prefetch-charts") {
                if (!options.query.empty() || !chart_period.empty()) throw std::runtime_error("Conflicting prefetch mode");
                chart_period = "prefetch";
                options.workers = 1;
                continue;
            }
            if (i + 1 == args.size()) throw std::runtime_error("Missing search argument value");
            const auto& value = args[++i];
            if (name == "--cache") options.db = value;
            else if (name == "--popular") {
                if (!options.query.empty() || !chart_period.empty() || (value != "month" && value != "all"))
                    throw std::runtime_error("Invalid or conflicting chart period");
                chart_period = value;
            }
            else if (name == "--output") options.output = value;
            else if (name == "--art-cache") options.artwork = value;
            else if (name == "--host-zlib") options.host_zlib = value;
            else if (name == "--pages") {
                if (value == "all") {
                    options.pages = static_cast<int>(doujin::discovery::search_page_limit);
                    continue;
                }
                const auto parse = std::from_chars(value.data(), value.data() + value.size(), options.pages);
                if (parse.ec != std::errc{} || parse.ptr != value.data() + value.size() ||
                    !doujin::discovery::valid_page_count(options.pages))
                    throw std::runtime_error("Invalid page count");
            } else throw std::runtime_error("Unsupported search argument");
        }
        if (options.db.empty() || options.output.empty() ||
            (options.query.empty() == chart_period.empty()))
            throw std::runtime_error("Exactly one search or chart mode is required");
        auto cache = fs::path(std::u8string(options.db.begin(), options.db.end()));
        if (!cache.is_absolute()) throw std::runtime_error("Search catalog must be absolute");
        const auto output = fs::path(std::u8string(options.output.begin(), options.output.end()));
        if (!output.is_absolute()) throw std::runtime_error("Search output must be absolute");
        if (cached_only && ((chart_period != "month" && chart_period != "all") || options.refresh))
            throw std::runtime_error("Cached-only requires a saved chart period without refresh");
        const auto display_cached = [&]() {
            auto db = doujin::connect(options.db, SQLITE_OPEN_READONLY);
            // Validate schema before using saved data; reject future schemas.
            auto version = doujin::prepare(db.get(), "PRAGMA user_version");
            if (!doujin::next(version.get()) || sqlite3_column_int(version.get(), 0) != 2)
                throw std::runtime_error("Cached chart requires known current schema");
            const auto saved = doujin::discovery::snapshot(db.get(), std::string(doujin::discovery::guides));
            const auto stage = doujin::chart_job::stage(db.get(), saved.page, chart_period, "cached, read only", false, 0);
            std::string ranks;
            for (const auto& row : stage.at("ranks")) {
                if (!ranks.empty()) ranks += '\t';
                ranks += std::to_string(row.at("id").get<std::int64_t>());
            }
            const auto emit = [](const std::string& line) {
                if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size() ||
                    std::fputc('\n', stdout) == EOF || std::fflush(stdout) != 0)
                    throw std::runtime_error("Cached chart progress pipe closed");
            };
            if (options.result_rows) {
                emit("\x15" + ranks);
                for (const auto& row : stage.at("releases"))
                    emit(doujin::search_frontend::record(row, doujin::search_frontend::text(row, "_native_ui_date")));
            }
            emit("Showing saved rankings. Indexing unavailable (read-only mode).");
            return 0;
        };
        if (cached_only) return display_cached();
        fs::create_directories(cache.parent_path());
        const auto [canonical, root] = canonical_output_and_key(options.output);
        options.output = canonical;
        options.root = root;

#ifdef _WIN32
        const auto type = GetDriveTypeW(cache.root_path().c_str());
        const bool wal = type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
#else
        const bool wal = true;
#endif
        Publisher worker;
        try {
            (void)worker.run({{"operation", "initialize"}, {"db", options.db}, {"wal", wal}});
        } catch (const std::exception&) {
            if (chart_period == "month" || chart_period == "all") return display_cached();
            throw;
        }
        const auto emit = [](const std::string& line) {
            if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size() ||
                std::fputc('\n', stdout) == EOF || std::fflush(stdout) != 0)
                throw std::runtime_error("Search UI progress pipe closed");
        };
        std::mutex stdout_lock;
        const auto serialized_emit = [&](const std::string& line) {
            std::lock_guard lock(stdout_lock);
            emit(line);
        };
        std::unique_ptr<ForegroundArtworkPool> art;
        if (!options.artwork.empty()) {
            try { art = std::make_unique<ForegroundArtworkPool>(options.artwork, serialized_emit, options.db, options.picture_keep); }
            catch (const std::exception&) { serialized_emit("Artwork cache unavailable; continuing foreground job."); }
        }
        auto read_db = doujin::connect(options.db, SQLITE_OPEN_READONLY);
        const auto submit = [&](const nlohmann::ordered_json& command, const std::function<void(const nlohmann::ordered_json&)>& event) {
            return worker.run(command, event);
        };
        const auto read_listing = [&](std::int64_t id) -> nlohmann::ordered_json {
            return doujin::document(read_db.get(), "SELECT listing FROM releases WHERE id=?", id);
        };
        const auto schedule_artwork = [&](std::int64_t id, std::string url) {
            if (art) art->enqueue(id, std::move(url));
        };
        const auto write_archive_art = [&](std::int64_t id, const std::string& hex) {
            write_archive_cover(options.artwork, id, hex);
            serialized_emit("\x1d" + std::to_string(id));
        };
        // The queue needs network code that exists on Windows only. Charts and the idle pass index under it as a
        // search does, so they too are counted against what may be asked of the site.
#ifndef _WIN32
        options.queue = false;
#endif
        worker_progress::sink() = options.result_rows ? std::function<void(const std::string&)>(serialized_emit)
                                                               : std::function<void(const std::string&)>{};
        struct Quiet {
            ~Quiet() { worker_progress::sink() = {}; }
        } quiet;
        const auto result = chart_period.empty()
            ? doujin::search_frontend::run(options, submit, serialized_emit,
                  read_listing, schedule_artwork, write_archive_art)
            : doujin::chart_frontend::run(options, chart_period, submit, serialized_emit,
                  read_listing, schedule_artwork, write_archive_art);
        if (art) art->finish();
        serialized_emit("Done. " + std::to_string(result.listings) + " listings, " +
            std::to_string(result.archives_indexed) + "/" +
            std::to_string(result.archives_attempted) + " archives inspected, " +
            std::to_string(result.references_written) + " references written.");
        serialized_emit("Coverage: " + std::to_string(result.releases_with_tracks) + "/" +
            std::to_string(result.listings) + " releases have published tracks.");
        return 0;
    } catch (const std::exception& exc) {
        if (doujin::worker_stop().stop_requested()) {
            // Asked to stop: what was finished is committed and published; nothing went wrong.
            std::fputs("Stopped on request.\n", stdout);
            return 0;
        }
        std::fputs(failure_line("Search stopped", "search", args, exc).c_str(), stdout);
        return 2;
    }
}

// Catalog reads printed for the component, which carries no SQLite of its own: the Index status
// report (--catalog-status) and the search window's tag suggestions (--catalog-tags).
int native_catalog_read(const std::vector<std::string>& args) {
    try {
        if (args.size() != 4 || args[2] != "--cache") throw std::runtime_error("usage");
        const auto& cache = args[3];
        const auto path = fs::path(std::u8string(cache.begin(), cache.end()));
        if (!path.is_absolute() || !fs::is_regular_file(path)) throw std::runtime_error("catalog");
        const auto lines = args[1] == "--catalog-tags" ? doujin::catalog_tags(cache) : doujin::catalog_status(cache);
        if (!lines) throw std::runtime_error("status");
        for (const auto& line : *lines) {
            if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size() || std::fputc('\n', stdout) == EOF)
                throw std::runtime_error("output");
        }
        return std::fflush(stdout) == 0 ? 0 : 2;
    } catch (const std::exception& exc) {
        std::fputs(failure_line("Catalog read unavailable", "catalog read", args, exc).c_str(), stderr);
        return 2;
    }
}

// The player's list of an archive it had foobar2000's archive unpacker list (Publisher::keep_archive_listing): every
// named flag exactly once, the list read from the file the component saved. Prints \x19<release>\t<file> per
// reference written. Fails closed without echoing a value, and never creates a missing catalog.
int native_archive_listing(const std::vector<std::string>& args) {
    try {
        constexpr std::array<std::string_view, 6> keys{"--cache", "--output", "--release", "--url", "--format", "--members"};
        if (args.size() != 2 + 2 * keys.size()) throw std::runtime_error("usage");
        std::map<std::string, std::string, std::less<>> values;
        for (std::size_t i = 2; i < args.size(); i += 2)
            if (std::find(keys.begin(), keys.end(), args[i]) == keys.end() || !values.emplace(args[i], args[i + 1]).second)
                throw std::runtime_error("usage");
        const auto& release = values.find("--release")->second;
        std::int64_t id = 0;
        const auto parsed = std::from_chars(release.data(), release.data() + release.size(), id);
        if (release.empty() || parsed.ec != std::errc{} || parsed.ptr != release.data() + release.size()) throw std::runtime_error("number");
        const auto& cache = values.find("--cache")->second;
        const auto catalog = fs::path(std::u8string(cache.begin(), cache.end()));
        if (!catalog.is_absolute() || !fs::is_regular_file(catalog)) throw std::runtime_error("catalog");
        constexpr std::size_t most = doujin::unpacker_listing::most_members * (doujin::unpacker_listing::longest_path + 24);
        const auto& list_name = values.find("--members")->second;
        std::ifstream in(fs::path(std::u8string(list_name.begin(), list_name.end())), std::ios::binary);
        std::string members((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!in.good() && !in.eof()) throw std::runtime_error("members");
        if (members.empty() || members.size() > most) throw std::runtime_error("members");
        const auto result = Publisher{}.run({{"operation", "archive_listing"}, {"db", cache},
            {"output", values.find("--output")->second}, {"id", id}, {"url", values.find("--url")->second},
            {"format", values.find("--format")->second}, {"members", std::move(members)}});
        for (const auto& entry : result.at("references"))
            std::printf("\x19%s\t%s\n", entry.at(0).dump().c_str(), entry.at(1).get_ref<const std::string&>().c_str());
        return std::fflush(stdout) == 0 ? 0 : 2;
    } catch (const std::exception& exc) {
        std::fputs(failure_line("Archive listing unavailable", "archive listing", args, exc).c_str(), stderr);
        return 2;
    }
}

// Playback's heal request (Publisher::heal_seek_map): every named flag exactly once, the map read
// from the file the component saved. Prints \x19<release>\t<file> per changed reference. Fails
// closed without echoing a value, and never creates a missing catalog.
int native_heal_seek_map(const std::vector<std::string>& args) {
    try {
        constexpr std::array<std::string_view, 8> keys{"--cache", "--output", "--release", "--map",
                                                       "--crc", "--size", "--url", "--member"};
        if (args.size() != 2 + 2 * keys.size()) throw std::runtime_error("usage");
        std::map<std::string, std::string, std::less<>> values;
        for (std::size_t i = 2; i < args.size(); i += 2)
            if (std::find(keys.begin(), keys.end(), args[i]) == keys.end() || !values.emplace(args[i], args[i + 1]).second)
                throw std::runtime_error("usage");
        const auto number = [&](std::string_view key) {
            const auto& text = values.find(key)->second;
            std::uint64_t value = 0;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                throw std::runtime_error("number");
            return value;
        };
        const auto& cache = values.find("--cache")->second;
        const auto catalog = fs::path(std::u8string(cache.begin(), cache.end()));
        if (!catalog.is_absolute() || !fs::is_regular_file(catalog)) throw std::runtime_error("catalog");
        const auto& map_name = values.find("--map")->second;
        std::ifstream in(fs::path(std::u8string(map_name.begin(), map_name.end())), std::ios::binary);
        std::string map(doujin::measured::max_map_bytes + 1, '\0');
        in.read(map.data(), static_cast<std::streamsize>(map.size()));
        map.resize(static_cast<std::size_t>(in.gcount()));
        if (map.empty() || map.size() > doujin::measured::max_map_bytes) throw std::runtime_error("map");
        const auto result = Publisher{}.run({{"operation", "heal_seek_map"}, {"db", cache},
            {"output", values.find("--output")->second}, {"id", number("--release")}, {"crc32", number("--crc")},
            {"size", number("--size")}, {"url", values.find("--url")->second},
            {"member", values.find("--member")->second}, {"map", doujin::encode_hex(map)}});
        for (const auto& entry : result.at("references"))
            std::printf("\x19%s\t%s\n", entry.at(0).dump().c_str(), entry.at(1).get_ref<const std::string&>().c_str());
        return std::fflush(stdout) == 0 ? 0 : 2;
    } catch (const std::exception& exc) {
        std::fputs(failure_line("Seek map heal unavailable", "seek map heal", args, exc).c_str(), stderr);
        return 2;
    }
}

int native_explicit_archive(const std::vector<std::string>& args) {
    try {
        doujin::explicit_job::Options options;
        std::set<std::string> used;
        bool have_action = false;
        for (std::size_t i = 2; i < args.size(); ++i) {
            const auto& key = args[i];
            if (!used.insert(key).second) throw std::runtime_error("Duplicate archive argument");
            if (i + 1 == args.size()) throw std::runtime_error("Missing archive argument");
            const auto& value = args[++i];
            if (key == "--cache") options.db = value;
            else if (key == "--output") options.output = value;
            else if (key == "--host-zlib") options.host_zlib = value;
            else if (key == "--art-cache") options.artwork = value;
            else if (key == "--download-archive" || key == "--repair-release" || key == "--republish-release") {
                if (have_action) throw std::runtime_error("Ambiguous archive action");
                have_action = true;
                options.action = key == "--download-archive" ? doujin::explicit_job::Action::download
                    : key == "--repair-release"              ? doujin::explicit_job::Action::repair
                                                             : doujin::explicit_job::Action::republish;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), options.release_id);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
                    options.release_id <= 0)
                    throw std::runtime_error("Invalid archive release identity");
            } else throw std::runtime_error("Unsupported archive argument");
        }
        if (!have_action) throw std::runtime_error("Missing archive action");
        doujin::explicit_job::check_options(options);
        const auto cache = fs::path(std::u8string(options.db.begin(), options.db.end()));
        const auto output = fs::path(std::u8string(options.output.begin(), options.output.end()));
        if (!cache.is_absolute() || !output.is_absolute() ||
            (!options.artwork.empty() &&
             !fs::path(std::u8string(options.artwork.begin(), options.artwork.end())).is_absolute()))
            throw std::runtime_error("Archive paths must be absolute");
        fs::create_directories(cache.parent_path());
        const auto [canonical, root] = canonical_output_and_key(options.output);
        options.output = canonical;
        options.root = root;
#ifdef _WIN32
        const auto type = GetDriveTypeW(cache.root_path().c_str());
        const bool wal = type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
#else
        const bool wal = true;
#endif
        Publisher worker;
        (void)worker.run({{"operation", "initialize"}, {"db", options.db}, {"wal", wal}});
        auto reader = doujin::connect(options.db, SQLITE_OPEN_READONLY);
        const auto emit = [](const std::string& line) {
            if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size() ||
                std::fputc('\n', stdout) == EOF || std::fflush(stdout) != 0)
                throw std::runtime_error("Archive progress pipe closed");
        };
        const auto submit = [&](const nlohmann::ordered_json& request, const std::function<void(const nlohmann::ordered_json&)>& event) {
            return worker.run(request, event);
        };
        const auto read_listing = [&](std::int64_t id) -> nlohmann::ordered_json {
            return doujin::document(reader.get(), "SELECT listing FROM releases WHERE id=?", id);
        };
        if (options.action == doujin::explicit_job::Action::download)
            doujin::explicit_job::download(options, submit, read_listing, emit);
        else if (options.action == doujin::explicit_job::Action::republish)
            doujin::explicit_job::republish(options, submit, read_listing, emit);
        else
            doujin::explicit_job::repair(options, submit, read_listing, emit,
                [&](std::int64_t id, const std::string& hex) { write_archive_cover(options.artwork, id, hex); });
        return 0;
    } catch (const std::exception& exc) {
        std::fputs(failure_line("Archive action stopped", "archive action", args, exc).c_str(), stdout);
        return 2;
    }
}

int worker_main(const std::vector<std::string>& args) {
    if (args.size() == 2 && args[1] == "--version") {
        doujin::print_worker_build_identity();
        return 0;
    }
    // Requests to the site are recorded beside the catalog (site_ledger.hpp).
    if (const auto log = failure_log(args); !log.empty()) doujin::site_ledger::file() = log.parent_path() / "site-requests.tsv";
    if (args.size() >= 2 && args[1] == "--site-requests-report") {
        std::fputs(doujin::site_ledger::report(doujin::site_ledger::summarise(
                       doujin::site_ledger::read_file(doujin::site_ledger::file()))).c_str(), stdout);
        return 0;
    }
    if (args.size() >= 2 && args[1] == "--foreground-search") {
        // Asked to stay, the worker takes further searches from its input after the first: each runs in this
        // process with the same settings, so all of them ask the site as one visitor on one connection. A line
        // of one control character and the search's result marks where each ends.
        auto search = args;
        const bool stay = std::erase(search, "--stay") != 0;
        int code = native_foreground(search);
        while (stay && !doujin::worker_stop().stop_requested()) {
            std::fputs(("\x18" + std::to_string(code) + "\n").c_str(), stdout);
            std::fflush(stdout);
            const auto next = doujin::worker_control::searches().next(doujin::worker_stop().get_token());
            if (!next) break;
            std::erase_if(search, [](const std::string& value) {
                return value.starts_with("--query=") || value.starts_with("--page-body=") || value == "--again";
            });
            if (next->again) search.push_back("--again");
            search.push_back("--query=" + next->query);
            if (!next->page.empty()) search.push_back("--page-body=" + next->page);
            code = native_foreground(search);
        }
        return code;
    }
    if (args.size() >= 2 && (args[1] == "--catalog-status" || args[1] == "--catalog-tags"))
        return native_catalog_read(args);
    if (args.size() >= 2 && args[1] == "--heal-seek-map")
        return native_heal_seek_map(args);
    if (args.size() >= 2 && args[1] == "--archive-listing")
        return native_archive_listing(args);
    if (args.size() >= 2 && args[1] == "--explicit-archive")
        return native_explicit_archive(args);
    if (args.size() >= 2 && args[1] == "--idle-backfill") {
        try {
            doujin::idle_frontend::Options options;
            std::set<std::string> used;
            for (std::size_t i = 2; i < args.size(); ++i) {
                const auto& key = args[i];
                if (!used.insert(key).second) throw std::runtime_error("Duplicate idle argument");
                if (key == "--idle-catalog-signals") { options.catalog_signals = true; continue; }
                if (i + 1 == args.size()) throw std::runtime_error("Missing idle argument value");
                const auto& value = args[++i];
                if (key == "--cache") options.db = value;
                else if (key == "--output") options.output = value;
                else if (key == "--art-cache") options.artwork = value;
                else if (key == "--host-zlib") options.host_zlib = value;
                else if (key == "--idle-layers") {
                    int layers = 0;
                    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), layers);
                    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
                        throw std::runtime_error("Invalid idle layer mask");
                    options.layers = layers;
                } else throw std::runtime_error("Unsupported idle argument");
            }
            const auto [output, root] = canonical_output_and_key(options.output);
            options.output = output;
            options.root = root;
            Publisher worker;
            const auto emit = [](const std::string& line) {
                if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size() ||
                    std::fputc('\n', stdout) == EOF || std::fflush(stdout) != 0)
                    throw std::runtime_error("Idle stdout closed");
            };
            doujin::idle_frontend::run(options,
                [&](const nlohmann::ordered_json& command, const std::function<void(const nlohmann::ordered_json&)>& event) {
                    return worker.run(command, event);
                }, emit, [&](const std::string& directory, std::int64_t release, const std::string& hex) {
                    write_archive_cover(directory, release, hex);
                });
            return 0;
        } catch (const std::exception& error) {
            std::fputs("Idle indexing stopped: ", stderr);
            std::fputs(error.what(), stderr);
            std::fputc('\n', stderr);
            return 2;
        }
    }
    if (args.size() >= 2 && args[1] == "--bangumi") {
        try {
            if (args.size() < 5 || args.size() > 4 + doujin::bangumi::batch_limit)
                throw std::runtime_error("Expected catalog path, output path, and one to six release IDs");
            auto ids = nlohmann::ordered_json::array();
            for (std::size_t i = 4; i < args.size(); ++i) {
                const auto& text = args[i];
                std::int64_t id = 0;
                const auto result = std::from_chars(text.data(), text.data() + text.size(), id);
                if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || id < 0)
                    throw std::runtime_error("Invalid Bangumi release ID");
                ids.push_back(id);
            }
            const auto result = Publisher{}.run({{"operation", "bangumi"}, {"db", args[2]},
                                                 {"output", args[3]}, {"ids", std::move(ids)}});
            for (const auto& line : result.at("messages")) std::puts(line.get_ref<const std::string&>().c_str());
            for (const auto& entry : result.at("references"))
                std::printf("\x19%s\t%s\n", entry.at(0).dump().c_str(), entry.at(1).get_ref<const std::string&>().c_str());
            if (std::fflush(stdout) != 0) return 3;
            return 0;
        } catch (const std::exception& exc) {
            std::fputs(failure_line("Bangumi catalog job could not complete", "bangumi", args, exc).c_str(), stderr);
            return 2;
        }
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1) return 2;
#endif
    if (args.size() == 2 && args[1] == "--serve") {
#ifdef _WIN32
        constexpr std::string_view hello = "DoujinStyle catalog 1\n";
        DWORD written = 0;
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), hello.data(),
                static_cast<DWORD>(hello.size()), &written, nullptr) || written != hello.size())
            return 2;
#else
        std::cout << "DoujinStyle catalog 1\n" << std::flush;
#endif
    }
    Publisher publisher;
    // Progress frames are emitted synchronously on the coordinator thread,
    // *after* SQLite commits. The last frame for each request is result/error.
    // An interrupted process may leave committed progress but never a false
    // success frame. Consumers must not automatically replay POSTs.
    const auto frame = [](const nlohmann::ordered_json& value) {
        const auto bytes = value.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
        if (std::fwrite(bytes.data(), 1, bytes.size(), stdout) != bytes.size() ||
            std::fputc('\n', stdout) == EOF || std::fflush(stdout) != 0)
            throw std::runtime_error("Catalog event pipe closed");
    };
    std::string line;
    bool oversized = false;
    while (read_catalog_frame(line, oversized)) {
        nlohmann::ordered_json response;
        try {
            if (oversized) {
                std::string{}.swap(line);
                throw std::runtime_error("Catalog request exceeds the frame limit.");
            }
            if (line.find('\0') != line.npos) throw std::runtime_error("Catalog request contains a raw NUL byte.");
            auto request = nlohmann::ordered_json::parse(line, [](int depth, nlohmann::ordered_json::parse_event_t, const nlohmann::ordered_json&) {
                if (depth > catalog_json_depth_limit)
                    throw std::runtime_error("Catalog request exceeds the JSON nesting limit.");
                return true;
            });
            response = nlohmann::ordered_json{{"result", publisher.run(request, [&](const nlohmann::ordered_json& event) {
                frame(nlohmann::ordered_json{{"event", event}});
            })}};
        } catch (const nlohmann::ordered_json::exception&) {
            // Parser diagnostics can contain pieces of a share URL or its key.
            response = nlohmann::ordered_json{{"error", "Invalid catalog request or stored catalog data."}};
        } catch (const std::exception& error) {
            response = nlohmann::ordered_json{{"error", error.what()}};
        }
        try { frame(response); }
        catch (const std::exception&) { return 3; }
    }
    return 0;
}

#ifdef _WIN32
// A named event in DOUJINSTYLE_STOP_EVENT, when signalled, asks everything this worker is doing to stop.
static void watch_for_stop() {
    std::wstring name(260, L'\0');
    const auto length = GetEnvironmentVariableW(L"DOUJINSTYLE_STOP_EVENT", name.data(), static_cast<DWORD>(name.size()));
    if (!length || length >= name.size()) return;
    name.resize(length);
    const HANDLE asked = OpenEventW(SYNCHRONIZE, FALSE, name.c_str());
    if (!asked) return;
    std::thread([asked] {
        if (WaitForSingleObject(asked, INFINITE) == WAIT_OBJECT_0) doujin::worker_stop().request_stop();
    }).detach();
}

// A search whose standard input is a pipe reads lines from it that ask for releases sooner (worker_control.hpp).
// Other modes use standard input for their own requests.
static void watch_control(bool search) {
    if (!search || GetFileType(GetStdHandle(STD_INPUT_HANDLE)) != FILE_TYPE_PIPE) return;
    std::thread([] {
        const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
        constexpr char chr_newline = 10;
        std::string pending;
        char block[512];
        DWORD got = 0;
        while (ReadFile(input, block, sizeof block, &got, nullptr) && got) {
            pending.append(block, got);
            for (auto end = pending.find(chr_newline); end != pending.npos; end = pending.find(chr_newline)) {
                const auto line = std::string_view(pending).substr(0, end);
                if (const auto asked = doujin::worker_control::parse(line)) doujin::worker_control::mailbox().post(*asked);
                else if (auto search = doujin::worker_control::parse_search(line)) doujin::worker_control::searches().post(std::move(*search));
                pending.erase(0, end + 1);
            }
            if (pending.size() > 16384) pending.clear();  // not a request line
        }
        doujin::worker_control::searches().close();  // the input ended: a worker asked to stay has nothing more to do
    }).detach();
}

int wmain(int argc, wchar_t** argv) {
    watch_for_stop();
    bool search = false;
    for (int i = 1; i < argc; ++i) search |= std::wstring_view(argv[i]) == L"--foreground-search";
    watch_control(search);
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) {
        const auto count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, nullptr, 0, nullptr, nullptr);
        if (!count) return 2;
        std::string value(static_cast<std::size_t>(count), '\0');
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, value.data(), count, nullptr, nullptr)) return 2;
        value.pop_back();
        args.push_back(std::move(value));
    }
    return worker_main(args);
}
#else
int main(int argc, char** argv) { return worker_main({argv, argv + argc}); }
#endif
