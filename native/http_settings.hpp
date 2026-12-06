#pragma once
// The highest HTTP version settings (DoujinStyle preferences page): kept in foobar2000's configuration, applied to
// the shared registry (http3_policy.hpp) and handed to the catalog worker in DOUJINSTYLE_HTTP_LIMITS.
#include "http3_policy.hpp"
#include <foobar2000/SDK/foobar2000.h>
#include <algorithm>
#include <cstdint>
#include <optional>

namespace doujin::http_settings {

inline constexpr const char* limit_name = "doujinstyle.http_version_limit";
inline constexpr const char* sites_name = "doujinstyle.http_site_limits";
inline constexpr const char* history_name = "doujinstyle.http_history";
// The Advanced checkbox it replaces ("Disable HTTP/3 for requests"): when on, the limit starts at HTTP/2.
inline constexpr const char* legacy_name = "doujinstyle.disable_http3";

inline void publish_to_worker() {
    const pfc::stringcvt::string_wide_from_utf8 text(http3::registry().worker_limits_json().c_str());
    SetEnvironmentVariableW(L"DOUJINSTYLE_HTTP_LIMITS", text.get_ptr());
}

inline http3::Version stored_limit() {
    const auto store = fb2k::configStore::get();
    const auto value = std::clamp<std::int64_t>(store->getConfigInt(limit_name, 3), 1, 3);
    auto version = static_cast<http3::Version>(value);
    if (store->getConfigBool(legacy_name, false)) version = std::min(version, http3::Version::http2);
    return version;
}

inline void load() {
    const auto store = fb2k::configStore::get();
    auto& registry = http3::registry();
    registry.set_global(stored_limit());
    registry.load_limits(store->getConfigString(sites_name, "{}")->c_str());
    registry.load_history(store->getConfigString(history_name, "{}")->c_str());
    publish_to_worker();
}

inline void save_limits(http3::Version global) {
    const auto store = fb2k::configStore::get();
    auto& registry = http3::registry();
    registry.set_global(global);
    store->setConfigInt(limit_name, static_cast<std::int64_t>(global));
    store->setConfigBool(legacy_name, false);
    store->setConfigString(sites_name, registry.limits_json().c_str());
    publish_to_worker();
}

inline void save_history() {
    fb2k::configStore::get()->setConfigString(history_name, http3::registry().history_json().c_str());
}

}  // namespace doujin::http_settings
