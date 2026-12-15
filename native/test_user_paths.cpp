// Preferences page paths: %VARS% shorthand, expansion, and the stored form.
#include "user_paths.hpp"
#include <cassert>
#include <optional>
#include <string>
#include <vector>

int main() {
    using namespace doujin::paths;
    // Same location: letter case, separator style and a trailing separator do not matter.
    assert(same_path(L"C:\\Users\\Me\\Music\\DoujinStyle", L"c:/users/me/music/doujinstyle\\"));
    assert(!same_path(L"C:\\Users\\Me\\Music\\DoujinStyle", L"C:\\Users\\Me\\Music\\DoujinStyle2"));
    assert(!same_path(L"", L"C:\\"));

    const std::vector<Known> known{{L"USERPROFILE", L"C:\\Users\\me"},
                                   {L"APPDATA", L"C:\\Users\\me\\AppData\\Roaming"},
                                   {L"LOCALAPPDATA", L"C:\\Users\\me\\AppData\\Local"}};
    // The most specific known folder, on whole path components.
    assert(shorthand(L"C:\\Users\\me\\AppData\\Roaming\\foobar2000-v2\\DoujinStyle\\doujin.sqlite", known) ==
           L"%APPDATA%\\foobar2000-v2\\DoujinStyle\\doujin.sqlite");
    assert(shorthand(L"C:\\Users\\me\\AppData\\Local\\Temp", known) == L"%LOCALAPPDATA%\\Temp");
    assert(shorthand(L"C:\\Users\\me\\Music\\DoujinStyle", known) == L"%USERPROFILE%\\Music\\DoujinStyle");
    assert(shorthand(L"c:/users/ME/Music", known) == L"%USERPROFILE%\\Music");  // as Windows compares
    assert(shorthand(L"C:\\Users\\me", known) == L"%USERPROFILE%");
    assert(shorthand(L"C:\\Users\\meme\\Music", known) == L"C:\\Users\\meme\\Music");  // not a component match
    assert(shorthand(L"D:\\Music", known) == L"D:\\Music");
    assert(shorthand(L"C:\\Users\\me\\Music", std::vector<Known>{{L"USERPROFILE", L""}}) == L"C:\\Users\\me\\Music");

    // Typed %VARS% expand (names in any case, as Windows does); unknown ones and lone % stay.
    const auto lookup = [&](std::wstring_view name) -> std::optional<std::wstring> {
        for (const auto& folder : known)
            if (same_path(folder.name, name)) return folder.folder;
        return std::nullopt;
    };
    assert(expand(L"%APPDATA%\\foobar2000-v2\\x.sqlite", lookup) == L"C:\\Users\\me\\AppData\\Roaming\\foobar2000-v2\\x.sqlite");
    assert(expand(L"%appdata%\\x", lookup) == L"C:\\Users\\me\\AppData\\Roaming\\x");
    assert(expand(L"%NOPE%\\x", lookup) == L"%NOPE%\\x");
    assert(expand(L"D:\\100% sure\\x", lookup) == L"D:\\100% sure\\x");
    assert(expand(L"C:\\plain", lookup) == L"C:\\plain");
    // What is shown comes back to the same path.
    for (const auto* path : {L"C:\\Users\\me\\AppData\\Local\\Temp", L"C:\\Users\\me\\Music\\DoujinStyle", L"D:\\Music"})
        assert(same_path(expand(shorthand(path, known), lookup), path));

    // Stored form: empty for the default location, else the path.
    assert(stored(L"C:\\Users\\me\\Music\\DoujinStyle", L"c:\\users\\me\\music\\doujinstyle").empty());
    assert(stored(L"D:\\Music", L"C:\\Users\\me\\Music\\DoujinStyle") == L"D:\\Music");

    // Where published tracks go by default: the Music folder for an installed player; inside the profile for a
    // portable one, which keeps everything of its own in its own folder; inside the profile when there is no
    // Music folder.
    using doujin::paths::default_tracks;
    assert(default_tracks(false, L"C:\\Users\\me\\Music", L"C:\\P\\DoujinStyle") == L"C:\\Users\\me\\Music\\DoujinStyle");
    assert(default_tracks(true, L"C:\\Users\\me\\Music", L"D:\\fb2k\\profile\\DoujinStyle") ==
           L"D:\\fb2k\\profile\\DoujinStyle\\Tracks");
    assert(default_tracks(false, L"", L"C:\\P\\DoujinStyle") == L"C:\\P\\DoujinStyle\\Tracks");
}
