#pragma once

#include "mega_public.hpp"

#include <map>
#include <vector>

// A MEGA folder link, and the files its listing names. AES comes from a vetted provider, never from here.
namespace doujin::mega {

using Key16 = std::array<unsigned char, 16>;

struct FolderLink {
    std::string handle;
    Key16 key{};
    std::string key_text;  // as the link wrote it
    std::string within;    // a folder or a file inside it the link points at; empty: the whole folder
};

struct FolderFile {
    std::string handle;
    std::string path;  // below the folder the link points at, '/' between names
    std::uint64_t size = 0;
    std::array<unsigned char, 32> key{};  // as a public file's link carries it
};

struct Folder {
    std::vector<FolderFile> files;  // in the listing's order
    std::size_t unreadable = 0;     // files whose key or name could not be read
};

inline constexpr std::size_t folder_reply_limit = 8 * 1024 * 1024, folder_node_limit = 20'000, folder_depth_limit = 32;

inline FolderLink parse_folder_link(std::string_view) { return {}; }
inline bool is_folder_link(std::string_view) { return false; }
inline std::string folder_file_address(const FolderLink&, std::string_view) { return {}; }
inline std::string folder_listing_request() { return {}; }
inline std::string folder_file_request(std::string_view) { return {}; }
// `decrypt(key, blocks, chained)` decrypts a multiple of 16 bytes in place with AES-128: ECB, or CBC from a zero IV.
template <class Decrypt> Folder parse_folder(std::string_view, const FolderLink&, Decrypt&&) { return {}; }

}  // namespace doujin::mega
