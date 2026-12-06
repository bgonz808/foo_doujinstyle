#include "zip_name_resolution.hpp"
#include <cassert>
#include <string>
#include <vector>

using doujin::zip_name::Evidence;
using doujin::zip_name::resolve;

int main() {
    {
        const std::vector<Evidence> records{{"cover.jpg", 0, "", false}, {"\xc3\xa9.mp3", 0x800, "", false}};
        const auto names = resolve(records);
        assert(names.size() == 2 && names[0].name == "cover.jpg" && names[0].encoding == "cp437");
        assert(names[1].name == "\xc3\xa9.mp3" && names[1].encoding == "utf-8");
    }
    {
        const std::vector<Evidence> records{{"\xff.mp3", 0x800, "\xe6\x97\xa5.mp3", false}};
        const auto names = resolve(records);
        assert(names.size() == 1 && names[0].name == "\xe6\x97\xa5.mp3");
        assert(names[0].encoding == "unicode-path" && names[0].warning);
    }
    {
        // Valid CP932 Japanese name makes that encoding available to other members
        // with weaker individual evidence, but never overrides a UTF-8 flag.
        const std::vector<Evidence> records{{"\x82\xa0\x82\xa2\x82\xa4.mp3", 0, "", false},
                                            {"\x82\xa0.mp3", 0, "", false},
                                            {"\xc3\xa9.mp3", 0x800, "", false}};
        const auto names = resolve(records);
        assert(names.size() == 3 && names[0].encoding == "cp932-inferred");
        assert(names[1].encoding == "cp932-inferred" && names[2].encoding == "utf-8");
    }
    {
        const std::vector<Evidence> records{{"\x82\xa0.mp3", 0, "", false}};
        assert(resolve(records)[0].encoding == "cp437");
    }
    {
        const std::vector<Evidence> records{{"hello.mp3", 0, "", true}};
        assert(resolve(records)[0].warning);
    }
    {
        // Many tools store UTF-8 names without the UTF-8 flag (release 27624: 巡るHarvest read as
        // CP437 "σ╖íπéïHarvest"). A non-ASCII name that is valid UTF-8 is read as UTF-8.
        const std::vector<Evidence> records{{"02 \xe5\xb7\xa1\xe3\x82\x8bHarvest.m4a", 0, "", false},
                                            {"\x82\xa0\x82\xa2\x82\xa4.mp3", 0, "", false}};
        const auto names = resolve(records);
        assert(names[0].name == "02 \xe5\xb7\xa1\xe3\x82\x8bHarvest.m4a" && names[0].encoding == "utf-8-inferred");
        assert(names[1].encoding == "cp932-inferred");
    }
    {
        // Telltales for names decoded by older rules: exact (recorded CP437, raw bytes valid UTF-8)
        // and by symptom (CP437 graphics and Greek, or UTF-8 read as Latin-1).
        using doujin::zip_name::stale_cp437;
        using doujin::zip_name::looks_mojibake;
        assert(stale_cp437("\xe5\xb7\xa1.m4a", "cp437"));
        assert(!stale_cp437("\xe5\xb7\xa1.m4a", "utf-8-inferred"));
        assert(!stale_cp437("\x82\xa0.mp3", "cp437") && !stale_cp437("plain.mp3", "cp437"));
        assert(looks_mojibake("\xcf\x83\xe2\x95\x96\xc3\xad\xcf\x80\xc3\xa9\xc3\xafHarvest"));  // σ╖íπéïHarvest
        assert(looks_mojibake("Caf\xc3\x83\xc2\xa9"));                                      // CafÃ©
        assert(!looks_mojibake("\xe5\xb7\xa1\xe3\x82\x8bHarvest") && !looks_mojibake("Caf\xc3\xa9"));
    }
}
