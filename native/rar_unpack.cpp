// First-party I/O bridge for the vendored, unmodified UnRAR 7.3.2 decompression subset
// (see unrar_source.py). UnRAR's Unpack reads packed bytes and writes decoded bytes only
// through ComprDataIO::UnpRead/UnpWrite; this file defines those members (instead of the
// file/archive-bound rdwrfn.cpp) against bounded in-memory buffers, plus the ErrorHandler
// members the subset references (instead of the console/process-exit errhnd.cpp).
#include "rar.hpp"
#include "rar_unpack.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>

namespace {
struct Context {
    std::string_view input;
    std::size_t consumed = 0;
    std::string* output = nullptr;
    std::uint64_t size = 0;
    bool overflow = false;
    // A piece at a time (unpack_stream): where packed bytes come from and decoded bytes go.
    const doujin::rar::Source* source = nullptr;
    const doujin::rar::Sink* sink = nullptr;
    std::uint64_t written = 0;
};
struct Enough {};  // the sink has what it wanted
thread_local Context* active = nullptr;

struct Activation {
    explicit Activation(Context& context) { active = &context; }
    ~Activation() { active = nullptr; }
    Activation(const Activation&) = delete;
    Activation& operator=(const Activation&) = delete;
};
}  // namespace

ComprDataIO::ComprDataIO() {
    UnpackFromMemory = false;
    UnpackFromMemorySize = 0;
    UnpackFromMemoryAddr = nullptr;
    UnpackToMemory = false;
    UnpackToMemorySize = 0;
    UnpackToMemoryAddr = nullptr;
    UnpWrSize = 0;
    UnpWrAddr = nullptr;
    UnpPackedSize = UnpPackedLeft = 0;
    ShowProgress = false;
    TestMode = false;
    SkipUnpCRC = true;
    NoFileHeader = false;
    SrcFile = DestFile = nullptr;
    Command = nullptr;
    SubHead = nullptr;
    SubHeadPos = nullptr;
#ifndef RAR_NOCRYPT
    Crypt = Decrypt = nullptr;
#endif
    LastPercent = -1;
    CurrentCommand = 0;
    PackVolume = UnpVolume = NextVolumeMissing = false;
    CurPackRead = CurPackWrite = CurUnpRead = CurUnpWrite = 0;
    ProcessedArcSize = LastArcSize = TotalArcSize = 0;
    Encryption = Decryption = false;
}

ComprDataIO::~ComprDataIO() = default;

int ComprDataIO::UnpRead(byte* Addr, size_t Count) {
    if (active == nullptr) return -1;
    if (active->source) return static_cast<int>((*active->source)(reinterpret_cast<char*>(Addr), std::min<size_t>(Count, 1u << 20)));
    const auto left = active->input.size() - active->consumed;
    const auto count = std::min(left, Count);
    if (count != 0) std::memcpy(Addr, active->input.data() + active->consumed, count);
    active->consumed += count;
    return static_cast<int>(count);
}

void ComprDataIO::UnpWrite(byte* Addr, size_t Count) {
    if (active == nullptr) return;
    if (active->sink) {
        const auto left = active->size - active->written;
        if (Count > left) {
            active->overflow = true;
            Count = static_cast<size_t>(left);
        }
        active->written += Count;
        if (Count != 0 && !(*active->sink)(std::string_view(reinterpret_cast<const char*>(Addr), Count))) throw Enough{};
        return;
    }
    const auto room = static_cast<std::size_t>(active->size - active->output->size());
    if (Count > room) {
        active->overflow = true;
        Count = room;
    }
    active->output->append(reinterpret_cast<const char*>(Addr), Count);
}

ErrorHandler::ErrorHandler() { Clean(); }

void ErrorHandler::Clean() {
    ExitCode = RARX_SUCCESS;
    ErrCount = 0;
    EnableBreak = false;
    Silent = true;
    DisableShutdown = true;
    ReadErrIgnoreAll = false;
    UserBreak = false;
    MainExit = false;
}

// Never print or terminate the host process: every UnRAR failure unwinds to unpack().
void ErrorHandler::MemoryError() { throw std::bad_alloc(); }
void ErrorHandler::Throw(RAR_EXIT Code) { throw Code; }
void ErrorHandler::Exit(RAR_EXIT Code) { throw Code; }
void ErrorHandler::GeneralErrMsg(const wchar*, ...) {}
void ErrorHandler::SysErrMsg() {}

// Referenced by DataHash (embedded in ComprDataIO) but outside the decoding path:
// wipe is kept functional; the archive-encryption MAC is unreachable (encrypted members
// are refused before decoding and DataHash::Cmp is never called) and fails closed.
void cleandata(void* data, size_t size) {
    auto* bytes = static_cast<volatile unsigned char*>(data);
    for (size_t i = 0; i < size; ++i) bytes[i] = 0;
}
void ConvertHashToMAC(HashValue*, byte*) { throw RARX_FATAL; }
// Conservative: no SSE dispatch in hashing helpers until crc.cpp's own initializer runs.
SSE_VERSION _SSE_Version = SSE_NONE;

// Instead of largepage.cpp (privilege prompts, console, shutdown helpers on Windows): large
// pages are never enabled, which is upstream's own behavior while UseLargePages is false —
// new_large yields nothing and delete_large declines, so Unpack uses new[]/delete[].
LargePageAlloc::LargePageAlloc() {
    UseLargePages = false;
#ifdef _WIN_ALL
    PageSize = 0;
#endif
}
void* LargePageAlloc::new_large(size_t) { return nullptr; }
bool LargePageAlloc::delete_large(void*) { return false; }

std::optional<std::string> doujin::rar::unpack(std::string_view packed, unsigned method, std::uint64_t size) {
    if (method == 0 || size > unpack_limit) return std::nullopt;
    std::string output;
    output.reserve(static_cast<std::size_t>(size));
    Context context;
    context.input = packed;
    context.output = &output;
    context.size = size;
    try {
        const auto io = std::make_unique<ComprDataIO>();
        const auto unpacker_owner = std::make_unique<Unpack>(io.get());
        auto& unpacker = *unpacker_owner;
        // A 4 MiB window covers every distance inside a non-solid member up to unpack_limit.
        unpacker.Init(unpack_limit, false);
        unpacker.SetDestSize(static_cast<int64>(size));
        const Activation activation(context);
        unpacker.DoUnpack(method, false);
    } catch (...) {
        return std::nullopt;
    }
    if (context.overflow || output.size() != size) return std::nullopt;
    return output;
}

doujin::rar::Unpacked doujin::rar::unpack_stream(unsigned method, std::uint64_t dictionary, std::uint64_t size,
                                                 const Source& source, const Sink& sink) {
    if (method == 0 || dictionary > dictionary_limit || !source || !sink) return Unpacked::failed;
    Context context;
    context.source = &source;
    context.sink = &sink;
    context.size = size;
    try {
        const auto io = std::make_unique<ComprDataIO>();
        const auto unpacker_owner = std::make_unique<Unpack>(io.get());
        auto& unpacker = *unpacker_owner;
        unpacker.Init(static_cast<uint64>(std::max<std::uint64_t>(dictionary, units::kibi{256})), false);
        unpacker.SetDestSize(static_cast<int64>(size));
        const Activation activation(context);
        unpacker.DoUnpack(method, false);
    } catch (const Enough&) {
        return Unpacked::stopped;
    } catch (...) {
        return Unpacked::failed;
    }
    return !context.overflow && context.written == size ? Unpacked::complete : Unpacked::failed;
}
