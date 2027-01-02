#pragma once
// The members of an archive that only foobar2000's archive unpacker (foo_unpack) reads, as the player lists them
// and hands them to the worker, and what the catalog keeps for an archive listed that way.
#include "content_kind.hpp"
#include "zip_inventory.hpp"
#include "third_party/json.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::unpacker_listing {

struct Member {
    std::string path;
    std::uint64_t size = 0;
};
inline constexpr std::size_t most_members = 10'000, longest_path = 1024;

// One "<size>\t<path>" a line.
inline std::string text(const std::vector<Member>&) { return {}; }
inline std::vector<Member> parse(std::string_view) { return {}; }
inline nlohmann::ordered_json archive(std::string_view, std::uint64_t, const std::vector<Member>&) { return {}; }

}  // namespace doujin::unpacker_listing
