#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// What one read of a member is asked with: whose it is and how it stands to the reads before it.
struct MemberAsk {
    doujin::ReadClass klass = doujin::ReadClass::interactive;
    bool playing = false;     // steady playback, which may read ahead in longer runs
    bool sequential = false;  // follows the read before it
};

// A decoded member being read: one for all who read it at once. Every packing that is decoded offers this, and one
// cursor (MemberCursor) reads through it, so that what a cursor records is recorded the same for each of them.
class MemberReader {
public:
    virtual ~MemberReader() = default;
    virtual std::uint64_t size() const = 0;
    // Playback runs over this member (decoded offsets), for background readers to follow.
    virtual doujin::PlaybackFollow& follow() = 0;
    // Up to `bytes` at `at`, fewer only at the member's end. `from_memory`: nothing was fetched or decoded for them.
    virtual t_size read(std::uint64_t at, void* to, t_size bytes, abort_callback& abort, const MemberAsk& ask,
                        bool& from_memory) = 0;
};
