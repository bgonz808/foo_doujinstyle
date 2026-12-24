#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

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
        doujin::race_address_families(session_.value);
        const auto highest = doujin::http3::registry().global();
        capabilities_ = configure_http_capabilities(
            session_.value, doujin::live_smoke_enabled() ? std::min(highest, doujin::http3::Version::http2) : highest);
        const auto& full = doujin::range_retry::full_timeouts;
        if (!WinHttpSetTimeouts(session_.value, full.resolve_ms, full.connect_ms, full.send_ms, full.receive_ms))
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
        if (!doujin::host::gate().acquire(response.slot.key, StopBridge(abort).token())) {
            abort.check();
            throw exception_aborted();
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
        const auto& limits = response.timeouts;
        if (limits != doujin::range_retry::full_timeouts &&
            !WinHttpSetTimeouts(request, limits.resolve_ms, limits.connect_ms, limits.send_ms, limits.first_byte_ms))
            range_error("timeout configuration");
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
                    protocols = "HTTP/1.x, HTTP/2 (host has not offered HTTP/3, or it stalled there)";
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
        const CloseOnAbort cancelling(abort, response.request);  // a cancel ends a call blocked on this request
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
        if (limits.first_byte_ms != limits.receive_ms) {
            // The response has begun: a pause between its bytes gets the full limit.
            auto receive = static_cast<DWORD>(limits.receive_ms);
            if (!WinHttpSetOption(request, WINHTTP_OPTION_RECEIVE_TIMEOUT, &receive, sizeof receive))
                range_error("timeout configuration");
        }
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
        const CloseOnAbort cancelling(abort, response.request);  // a cancel ends a call blocked on this request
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
        // A file inside a folder is asked for through the folder, by its key from the track file.
        const auto link = as_io([&] { return doujin::mega_file(url_, doujin::member_keys::of(url_)); });
        HttpResponse response;
        response.trace = true;
        response.trace_context = "MEGA public file";
        response.url = "https://g.api.mega.co.nz/cs?id=" + std::to_string(GetTickCount64()) +
                       (link.folder.empty() ? std::string() : "&n=" + link.folder);
        const auto body = std::string(R"([{"a":"g",")") + (link.folder.empty() ? "p" : "n") + R"(":")" + link.handle +
                          R"(","g":1,"ssl":2}])";
        open({}, L"Content-Type: application/json\r\nAccept-Encoding: identity\r\n",
             abort, response, false, body);
        if (response.status != 200) throw exception_io_data(("MEGA public API returned HTTP " +
                                                            std::to_string(response.status)).c_str());
        std::string metadata;
        std::array<char, 4096> buffer{};
        const CloseOnAbort cancelling(abort, response.request);  // a cancel ends a call blocked on this request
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
