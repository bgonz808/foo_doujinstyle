#pragma once
// Settings shared between translation units: the Advanced entry (component.cpp) and the
// Preferences page (search.cpp) edit the same stored value, found by this GUID. Include after the
// foobar2000 SDK headers (GUID).

// Catalog Number source order: first available source wins.
inline constexpr GUID catalog_priority_guid = {0xf9e27dfa, 0x0f97, 0x4530, {0xbc, 0xf0, 0x09, 0x09, 0x4a, 0x0d, 0xb4, 0xd2}};
inline constexpr const char* catalog_priority_default = "track, release, lookup, album";

// How much is asked of the site (site_allowance.hpp): the Advanced settings (component.cpp) as worker arguments,
// for whatever starts a search (search.cpp).
#include <string>
std::wstring doujin_site_allowance_arguments();
