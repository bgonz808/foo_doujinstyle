#pragma once
// How an archive member's bytes are packed, and what follows from it for reading the member: one row per
// packing, asked for by everything that reads members. A packing with no row cannot be read by the component.
#include "decoder_io_budget.hpp"
#include "start_stats.hpp"
#include <array>
#include <cstdint>
#include <string_view>

namespace doujin::packing {

enum class Kind : std::uint8_t { stored, deflate };
// Whether something is offered for a packing: done, wanted but not written, or not wanted for it.
enum class Support : std::uint8_t { yes, not_yet, never };

struct Traits {
    Kind kind;
    std::uint16_t zip_method;
    std::string_view name;
    bool decoded;                // read through a decoder; a stored member is read as it lies
    bool exact_ranges;           // any position is one exact range request, so a far seek costs nothing more
    Support restore_points;      // saved decoder states, to reach a far position without decoding what precedes it
    Support tail_alone;          // the end can be read without reading everything before it
    Support prewarm;             // a release's other tracks are filled ahead from one track's start
    Support embedded_pictures;   // pictures inside the member are read for covers
    MemberStorage startup;       // which startup limits bound the decoder before first audio
    stats::Storage stats;        // the Stats category, for a member of a ZIP
};

inline constexpr std::array<Traits, 2> table{{
    {Kind::stored, 0, "stored slice", false, true, Support::never, Support::yes, Support::yes, Support::yes,
     MemberStorage::stored, stats::Storage::stored},
    // Its tail is read alone only from a restore point near it.
    {Kind::deflate, 8, "streaming DEFLATE", true, false, Support::yes, Support::yes, Support::yes, Support::yes,
     MemberStorage::compressed, stats::Storage::compressed},
}};

// The row for a ZIP method number; none for a packing the component does not read.
inline const Traits* of(std::uint16_t zip_method) {
    for (const auto& row : table)
        if (row.zip_method == zip_method) return &row;
    return nullptr;
}

// Whether a member can be read now: its packing has a row and, when it is decoded, the decoder is there.
inline bool readable(std::uint16_t zip_method, bool decoder_present) {
    const auto* row = of(zip_method);
    return row && (!row->decoded || decoder_present);
}

}  // namespace doujin::packing
