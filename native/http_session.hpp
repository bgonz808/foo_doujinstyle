#pragma once
// What every WinHTTP session of ours is given.
#include <windows.h>
#include <winhttp.h>

namespace doujin {

// A host that lists addresses of both kinds is tried on both, as a browser does: an IPv6 address that does not
// connect from here then costs a fraction of a second, not the system's whole connection timeout per address.
inline void race_address_families(HINTERNET session) noexcept {
#ifdef WINHTTP_OPTION_IPV6_FAST_FALLBACK
    BOOL on = TRUE;
    (void)WinHttpSetOption(session, WINHTTP_OPTION_IPV6_FAST_FALLBACK, &on, sizeof on);  // a Windows without it refuses
#else
    (void)session;
#endif
}

}  // namespace doujin
