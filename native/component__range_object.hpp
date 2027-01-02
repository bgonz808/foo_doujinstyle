#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class RangeObject {
public:
    // `opening` (offset, length): containers without a central directory (RAR member data) need no
    // ZIP tail; their first request is the member's first window, which the decoder reads next.
    RangeObject(const std::string& url, const std::string& referrer, abort_callback& abort,
                const MediaFireDownload* cached = nullptr,
                std::optional<std::pair<std::uint64_t, std::size_t>> opening = std::nullopt) :
        stats_host_(host_of(url)), transport_(url, referrer, abort, cached),
        archive_key_(url + "\n" + referrer + "\n") {
        // A first window the host will not serve (a position the archive no longer has) leaves the session to open
        // at the archive's end, as one without a position does.
        if (opening && opening->second) try {
            const auto [offset, length] = *opening;
            auto [head, bytes] = playback_stage("archive directory", [&] {
                return fetch("bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1), abort, length);
            });
            // A window that reaches past the archive's end comes back short, ending at its last byte.
            if (head.first != offset || (head.last != offset + length - 1 && head.last != size_ - 1))
                throw exception_io_data("Archive host returned a mismatched member range");
            if (cached && (size_ != cached->size || (!cached->etag.empty() && etag_ != cached->etag)))
                throw exception_io_data("MediaFire archive no longer matches the recent download link");
            store_span(head.first, std::move(bytes), doujin::SpanCache::Retention::start);
            opened_at_member_ = true;
            return;
        } catch (const exception_aborted&) {
            throw;
        } catch (const exception_io&) {
        }
        auto [head, bytes] = playback_stage("archive directory", [&] {
            return fetch("bytes=-" + std::to_string(zip_tail_bytes), abort, zip_tail_bytes);
        });
        if (head.last != size_ - 1 || head.first != size_ - std::min<std::uint64_t>(size_, zip_tail_bytes))
            throw exception_io_data("Archive host returned a mismatched suffix range");
        if (cached && (size_ != cached->size || (!cached->etag.empty() && etag_ != cached->etag)))
            throw exception_io_data("MediaFire archive no longer matches the recent download link");
        tail_ = {head.first, std::move(bytes)};
    }

    MediaFireDownload remember_download() const {
        return transport_.remember_download(size_, etag_);
    }

    std::uint64_t size() const { return size_; }
    // For keeping the session between tracks: when it was last read, and dropping its bulk.
    std::chrono::steady_clock::time_point last_used() const {
        return std::chrono::steady_clock::time_point(
            std::chrono::steady_clock::duration(used_.load(std::memory_order_relaxed)));
    }
    void thin() {
        {
            std::lock_guard lock(cache_mutex_);
            spans_.thin();
            thinned_ = true;
        }
        resize_cache(readers_);
    }
    // Playback runs over stored members (archive offsets), for background readers to follow.
    doujin::PlaybackFollow& follow() { return follow_; }
    std::uint64_t body_bytes() const { return body_bytes_.load(); }
    unsigned range_count() const { return responses_.load(); }

    std::optional<doujin::ZipMember> locate_member(std::string_view name,
                                                   const std::optional<doujin::ZipLocator>& locator,
                                                   abort_callback& abort,
                                                   const std::optional<doujin::MemberAt>& at = std::nullopt) {
        std::unique_lock<std::timed_mutex> lock(member_mutex_, std::defer_lock);
        wait_for_lock(lock, abort, "waited for another read of the archive directory");
        abort.check();
        return members_.locate(name, locator, [&] {
            const doujin::ZipReadAt read = [&](auto offset, auto data) {
                if (read_at(offset, data.data(), data.size(), abort) != data.size())
                    throw exception_io_data("Short read from ZIP directory");
            };
            // A session opened at a member's header has no directory in hand: the header decides when it can.
            if (opened_at_member_ && !directory_read_) {
                if (locator) {
                    if (auto member = doujin::zip_member_at_header(size(), *locator, read)) return member;
                } else if (at) {
                    const doujin::ZipLocator named{std::string(name), at->local_header, at->crc};
                    if (auto member = doujin::zip_member_at_header(size(), named, read)) return member;
                }
                // Otherwise the directory, in the one request a session opened at its end makes.
                auto [range, bytes] = fetch("bytes=-" + std::to_string(zip_tail_bytes), abort, zip_tail_bytes);
                store_span(range.first, std::move(bytes), doujin::SpanCache::Retention::start);
                directory_read_ = true;
            }
            return locator ? doujin::find_zip_member(size(), *locator, read) : doujin::find_zip_member(size(), name, read);
        });
    }

    // What this session holds in memory: cached spans and the archive's tail, its streams' chunks, and the bytes the
    // open-track tier keeps (counted there); the most it holds in use and once idle.
    struct Held {
        std::uint64_t spans = 0, streams = 0, kept = 0, active_bound = 0, idle_bound = 0;
    };
    Held held() {
        const std::lock_guard lock(cache_mutex_);
        Held out;
        out.kept = spans_.kept_bytes();
        out.spans = spans_.bytes() - out.kept + tail_.data.size();
        for (const auto& stream : streams_)
            for (const auto& chunk : stream.chunks) out.streams += chunk.data.size();
        const auto settings = stream_settings();
        out.active_bound = span_budget_ + settings.max_streams * settings.max_lead + tail_.data.size();
        out.idle_bound = span_starts + tail_.data.size() + out.streams;  // streams still winding down count
        return out;
    }

    // The open-track tier's ranges in this archive and the bytes kept for them (open_tracks.hpp).
    void keep(std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges, std::size_t budget) {
        const std::lock_guard lock(cache_mutex_);
        spans_.keep(std::move(ranges), budget);
    }
    std::uint64_t kept_within(std::uint64_t first, std::uint64_t last) {
        const std::lock_guard lock(cache_mutex_);
        return spans_.kept_within(first, last);
    }

    // Under cache_mutex_: keeps fetched bytes, counting those the open-track tier keeps.
    void store_span(std::uint64_t first, doujin::SpanCache::Bytes bytes,
                    doujin::SpanCache::Retention retention = doujin::SpanCache::Retention::normal, bool consumed = false) {
        const auto kept_writes = spans_.kept_writes();
        spans_.insert(first, std::move(bytes), retention, consumed);
        if (spans_.kept_writes() != kept_writes) g_open_track_writes.fetch_add(1, std::memory_order_relaxed);
    }

    // Archive cursor statistics: one distant read's inflated bytes, by the cursor it started from.
    // One file pre-warmed from this archive: its time, what was warmed (category), the requests and bytes it took.
    void record_prewarm(int category, std::chrono::steady_clock::duration took, std::uint32_t requests,
                        std::uint64_t bytes, doujin::stats::Storage storage, doujin::stats::Format format,
                        std::uint32_t track) noexcept {
        try {
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(took).count();
            doujin::read_log.record({static_cast<std::uint64_t>(std::max<std::int64_t>(us, 1)),
                                     static_cast<doujin::stats::Prior>(category), stats_host_, storage, format,
                                     doujin::stats::Kind::prewarm,
                                     category == 2 ? doujin::stats::Outcome::failed : doujin::stats::Outcome::completed,
                                     0, track, requests, bytes});
        } catch (...) {
        }
    }

    // One distant read of a compressed member: the bytes it inflates to reach its target (the value), the cursor it
    // started from (category), and the range requests and response bytes until it got there.
    void record_archive_cursor(int category, std::uint64_t distance, std::uint32_t requests, std::uint64_t bytes,
                               doujin::stats::Format format, std::uint32_t track,
                               const std::array<std::uint32_t, doujin::stats::priors>& stages, doujin::stats::Reader reader,
                               std::uint32_t timeline) noexcept {
        try {
            doujin::stats::Start sample{std::max<std::uint64_t>(distance, 1), static_cast<doujin::stats::Prior>(category),
                                        stats_host_, doujin::stats::Storage::compressed, format,
                                        doujin::stats::Kind::archive_cursor, doujin::stats::Outcome::completed, 0, track,
                                        requests, bytes};
            sample.stages = stages;
            sample.timeline = timeline;
            sample.reader = reader;
            doujin::read_log.record(sample);
        } catch (...) {
        }
    }

    // The host's measured throughput (bytes a second), when known (link_estimate.hpp).
    std::optional<double> throughput_estimate() const {
        const auto estimate = doujin::link::registry().estimate(reuse_key());
        if (const auto rate = estimate.throughput(false)) return rate;
        return estimate.throughput(true);
    }
    // Its first-byte time (seconds), reused connections first, when known.
    std::optional<double> first_byte_estimate() const {
        const auto estimate = doujin::link::registry().estimate(reuse_key());
        if (const auto seconds = estimate.first_byte(false)) return seconds;
        return estimate.first_byte(true);
    }

    // What this host's link explains of something that took these requests and bytes (link_estimate.hpp).
    std::optional<double> explained_seconds(bool new_connection, unsigned requests, std::uint64_t bytes) const {
        return doujin::link::explained_seconds(doujin::link::registry().estimate(reuse_key()), new_connection, requests, bytes);
    }

    std::filesystem::path checkpoint_directory(const doujin::ZipMember& entry) const {
        if (etag_.size() < 2 || etag_.front() != L'"' || etag_.back() != L'"') return {};
        // ETag is an opaque HTTP revision identifier. Encode UTF-16 into
        // UTF-8 without lossy wchar_t -> char truncation before hashing.
        if (etag_.size() > 4096) return {};
        const auto units = static_cast<int>(etag_.size());
        const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, etag_.data(),
                                               units, nullptr, 0, nullptr, nullptr);
        if (length <= 0) return {};
        std::string etag(static_cast<std::size_t>(length), '\0');
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, etag_.data(), units,
                                etag.data(), length, nullptr, nullptr) != length)
            return {};
        const auto name = doujin::sha256_key(archive_key_ + etag + "\n" + std::to_string(size_) + "\n" +
                                     std::to_string(entry.offset) + "\n" + std::to_string(entry.packed_size) + "\n" +
                                     std::to_string(entry.size) + "\n" + std::to_string(entry.crc));
        if (name.empty()) return {};
        const auto profile = filesystem::g_get_native_path(core_api::get_profile_path());
        return std::filesystem::path(http_wide(profile.c_str())) / L"DoujinStyle" / L"Seek" / name;
    }

    void report(const char* stage) const {
        console::print((std::string("DoujinStyle: ") + stage + " | " + std::to_string(body_bytes()) +
                        " archive response bytes in " + std::to_string(responses_.load()) + " ranges | archive session age " +
                        elapsed_text(started_)).c_str());
    }

    void record_cursor(int move, std::uint64_t window, std::uint64_t distance) noexcept {
        try {
            doujin::read_log.record({window, static_cast<doujin::stats::Prior>(move), stats_host_,
                                     static_cast<doujin::stats::Storage>(stats_storage_.load(std::memory_order_relaxed)),
                                     static_cast<doujin::stats::Format>(stats_format_.load(std::memory_order_relaxed)),
                                     doujin::stats::Kind::cursor, doujin::stats::Outcome::completed,
                                     0, reading_track(), 1, distance});
        } catch (...) {
        }
    }

    void stats_context(doujin::stats::Storage storage, doujin::stats::Format format) {
        stats_storage_.store(static_cast<std::uint8_t>(storage), std::memory_order_relaxed);
        stats_format_.store(static_cast<std::uint8_t>(format), std::memory_order_relaxed);
    }

private:
    struct StreamReader {
        const void* token;
        std::uint64_t at;
        std::chrono::steady_clock::time_point touched;
        std::chrono::steady_clock::time_point joined;  // since then it has read in order: its listening
        std::uint64_t joined_at = 0;
        std::uint64_t largest_read = 0;
        bool whole = false;  // a conversion: reads all of it, never skips
    };
    // Why a stream's last reader left, in unused_category_names order.
    enum class Left : int { closed, moved_away, idle };
    struct Stream {
        std::vector<StreamReader> readers;  // empty while the stream waits for a reader to take it over
        std::chrono::steady_clock::time_point orphaned{};
        Left left = Left::closed;
        std::uint64_t origin = 0, start = 0, received = 0;
        std::uint64_t end = 0;         // shrinks when another stream starts inside it
        std::uint64_t served_end = 0;  // past the furthest byte a reader copied
        std::uint32_t served_readers = 0;
        std::uint64_t lead = 0;  // earned by its fastest reader; 0 until known
        std::deque<Span> chunks;  // [chunks.front().first, received)
        std::string track;        // the reference it was started for (statistics)
        std::pair<std::uint64_t, std::uint64_t> zone{1, 0};
        bool downloading = true, finished = false;
        abort_callback_impl abort;
        std::thread thread;
        std::uint64_t front() const { return std::min(origin, chunks.empty() ? received : chunks.front().first); }
    };

    static void detach(Stream& stream, const void* token, Left why) {
        const auto found = std::find_if(stream.readers.begin(), stream.readers.end(),
                                        [&](const StreamReader& reader) { return reader.token == token; });
        if (found == stream.readers.end()) return;
        stream.readers.erase(found);
        if (stream.readers.empty()) {
            stream.orphaned = std::chrono::steady_clock::now();
            stream.left = why;
        }
    }

    static void drop_idle(Stream& stream, const doujin::stream::Settings& settings) {
        const auto now = std::chrono::steady_clock::now();
        for (auto it = stream.readers.begin(); it != stream.readers.end();) {
            if (std::chrono::duration<double>(now - it->touched).count() <= settings.idle_seconds) {
                ++it;
                continue;
            }
            it = stream.readers.erase(it);
            if (stream.readers.empty()) {
                stream.orphaned = now;
                stream.left = Left::idle;
            }
        }
    }

    static std::vector<std::uint64_t> positions(const Stream& stream) {
        std::vector<std::uint64_t> found;
        found.reserve(stream.readers.size());
        for (const auto& reader : stream.readers) found.push_back(reader.at);
        return found;
    }

    static std::uint64_t earned_lead(const Stream& stream, const doujin::stream::Settings& settings) {
        const auto now = std::chrono::steady_clock::now();
        const StreamReader* fastest = nullptr;
        std::uint64_t largest = 0;
        bool whole = false;
        for (const auto& reader : stream.readers) {
            largest = std::max(largest, reader.largest_read);
            whole = whole || reader.whole;
            if (!fastest || reader.at > fastest->at) fastest = &reader;
        }
        const auto floor = std::max<std::uint64_t>(2 * largest, units::kibi{256});
        if (!fastest) return floor;
        const auto listened = std::chrono::duration<double>(now - fastest->joined).count();
        const auto rate = listened >= 0.5 && fastest->at > fastest->joined_at
                              ? static_cast<double>(fastest->at - fastest->joined_at) / listened
                              : 0.0;
        return doujin::stream::lead_bytes(settings, rate, listened, floor, whole);
    }

    // Under cache_mutex_. Bytes a stream lets go go to the block cache, to leave first: they only use
    // room other readers' unread blocks do not need.
    void release(Stream& stream, doujin::stream::Settings settings) {
        if (stream.lead) settings.max_lead = stream.lead;
        const auto slowest = doujin::stream::slowest(positions(stream));
        while (!stream.chunks.empty()) {
            auto& chunk = stream.chunks.front();
            const bool read = slowest && doujin::stream::releasable(settings, chunk.first + chunk.data.size(), *slowest);
            if (!read && !doujin::stream::over_budget(settings, chunk.first, stream.received)) break;
            store_span(chunk.first, std::move(chunk.data), doujin::SpanCache::Retention::normal, true);
            stream.chunks.pop_front();
        }
    }

    // Under cache_mutex_: what a stream still holds when it ends goes to the block cache.
    void hand_over(Stream& stream) {
        for (auto& chunk : stream.chunks)
            store_span(chunk.first, std::move(chunk.data), doujin::SpanCache::Retention::normal, true);
        stream.chunks.clear();
    }

    // Readers wait for a stream only while it is moving.
    void set_zone(Stream& stream, std::pair<std::uint64_t, std::uint64_t> zone) {
        const auto found = std::find(in_flight_.begin(), in_flight_.end(), stream.zone);
        stream.zone = zone;
        if (found != in_flight_.end()) *found = zone;
    }

    static bool grace_over(const Stream& stream, const doujin::stream::Settings& settings) {
        return stream.readers.empty() &&
               doujin::stream::grace_over(settings, std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                                                                  stream.orphaned).count());
    }

public:
    ~RangeObject() {
        std::list<Stream> ending;
        {
            std::lock_guard lock(cache_mutex_);
            for (auto& stream : streams_) stream.abort.abort();
            ending.splice(ending.end(), streams_);
        }
        for (auto& stream : ending)
            if (stream.thread.joinable()) stream.thread.join();
    }

    // Sequential readers share one long request per run of bytes (hosts that close every connection
    // make each window pay connect, TLS and slow start). Every read reports here.
    // `demand`: bytes the reader is known to need in order from `at` (0 when unknown).
    void stream_reader(const void* token, std::uint64_t at, std::uint64_t sequential, doujin::ReadClass klass,
                       std::uint64_t end, std::uint64_t demand = 0, std::uint64_t reading = 0) {
        const auto settings = stream_settings();
        const auto window = stream_window();
        const auto now = std::chrono::steady_clock::now();
        std::list<Stream> done;
        {
            std::lock_guard lock(cache_mutex_);
            for (auto it = streams_.begin(); it != streams_.end();) {
                const auto next = std::next(it);
                if (it->finished) done.splice(done.end(), streams_, it);
                it = next;
            }
            const auto holds = [&](const Stream& stream) {
                return doujin::stream::joins(at, stream.front(), stream.received, window) &&
                       (stream.downloading || at < stream.received);
            };
            Stream* mine = nullptr;
            for (auto& stream : streams_)
                for (const auto& reader : stream.readers)
                    if (reader.token == token) mine = &stream;
            if (mine && !holds(*mine)) {
                detach(*mine, token, Left::moved_away);
                mine = nullptr;
            }
            if (!mine)
                for (auto& stream : streams_)
                    if (!stream.abort.is_aborting() && holds(stream)) {
                        stream.readers.push_back({token, at, now, now, at, reading, klass == doujin::ReadClass::bulk});
                        ++stream.served_readers;
                        mine = &stream;
                        break;
                    }
            if (mine) {
                for (auto& reader : mine->readers)
                    if (reader.token == token) {
                        reader.at = at;
                        reader.touched = now;
                        reader.largest_read = std::max(reader.largest_read, reading);
                    }
                mine->served_end = std::max(mine->served_end, at);
                release(*mine, settings);
            } else {
                // A stream heading into this reader's bytes ends here, whether or not this reader streams.
                for (auto& stream : streams_)
                    if (stream.downloading)
                        if (const auto cut = doujin::stream::cut_before(stream.received, stream.end, at))
                            stream.end = *cut;
                start_stream(token, at, sequential, klass, end, demand, reading, settings, window);
            }
        }
        for (auto& stream : done) stream.thread.join();
    }

    // The reader is gone; its stream waits a moment for the next reader (the next track) to take it over.
    void end_stream(const void* token) noexcept {
        std::lock_guard lock(cache_mutex_);
        for (auto& stream : streams_) detach(stream, token, Left::closed);
    }

    static doujin::stream::Settings stream_settings() {
        doujin::stream::Settings settings;
        settings.enabled = stream_reads.get();
        settings.start_after = static_cast<std::uint64_t>(stream_start_kib.get()) * 1024;
        settings.max_lead = static_cast<std::uint64_t>(stream_lead_mib.get()) * 1024 * 1024;
        settings.idle_seconds = static_cast<double>(stream_idle_seconds.get());
        settings.max_streams = static_cast<std::size_t>(stream_max.get());
        settings.bulk_at_once = stream_bulk_at_once.get();
        settings.grace_seconds = static_cast<double>(stream_grace_ms.get()) / 1000.0;
        settings.start_lead_seconds = static_cast<double>(stream_start_lead_s.get());
        settings.steady_lead_seconds =
            std::max(settings.start_lead_seconds, static_cast<double>(stream_steady_lead_s.get()));
        return settings;
    }

    static std::uint64_t stream_window() { return static_cast<std::uint64_t>(window_max_kib.get()) * 1024; }

    // Every reader of this archive counts toward its cache budget while it is open.
    void reader_opened() noexcept {
        {
            std::lock_guard lock(cache_mutex_);
            thinned_ = false;  // in use again
        }
        resize_cache(++readers_);
    }
    void reader_closed() noexcept { resize_cache(--readers_); }
    void resize_cache(std::size_t readers) noexcept {
        constexpr std::uint64_t mib = units::mebi{1};
        std::lock_guard lock(cache_mutex_);
        const auto budget = doujin::stream::cache_budget(readers, 16 * mib,
            static_cast<std::uint64_t>(cache_per_reader_mib.get()) * mib,
            static_cast<std::uint64_t>(cache_ceiling_mib.get()) * mib, thinned_);
        spans_.set_budget(static_cast<std::size_t>(budget));
        span_budget_ = budget;
    }

    void record_saved(const ReadTally& tally) noexcept {
        if (!tally.total) return;
        const auto reads = static_cast<std::uint32_t>(std::min<std::uint64_t>(tally.reads, UINT32_MAX));
        if (tally.cached) record_value(doujin::stats::Kind::saved, 0, tally.cached, tally.total, reads);
        if (tally.joined) record_value(doujin::stats::Kind::saved, 1, tally.joined, tally.total, reads);
    }

    std::size_t sized_window(std::size_t base, doujin::ReadClass klass) {
        if (!base || klass == doujin::ReadClass::interactive || klass == doujin::ReadClass::metadata) return base;
        doujin::link::Policy policy;
        policy.target_seconds =
            static_cast<double>(klass == doujin::ReadClass::bulk ? window_bulk_ms.get() : window_playback_ms.get()) / 1000.0;
        policy.minimum = static_cast<std::uint64_t>(window_min_kib.get()) * 1024;
        policy.maximum = std::max<std::uint64_t>(policy.minimum, static_cast<std::uint64_t>(window_max_kib.get()) * 1024);
        const auto key = reuse_key();
        const auto estimate = doujin::link::registry().estimate(key);
        const bool fresh = !doujin::connection_reuse::registry().reuse(key);
        const auto sized = doujin::link::window(estimate, fresh, policy);
        if (!sized || *sized >= base) {
            window_reason_ = 4;  // the reader's own
            return base;
        }
        const auto chosen = static_cast<std::size_t>(std::clamp<std::uint64_t>(std::min<std::uint64_t>(base, *sized),
                                                                              policy.minimum, policy.maximum));
        window_reason_ = chosen <= policy.minimum ? 2 : chosen >= policy.maximum ? 3 : 0;
        if (chosen != base && chosen != last_sized_.exchange(chosen)) {
            char text[160];
            std::snprintf(text, sizeof text, " window %zu KiB (asked %zu KiB; %.0f KB/s, first byte %.0f ms)",
                          chosen / 1024, base / 1024, estimate.throughput(fresh).value_or(0) / 1000.0,
                          estimate.first_byte(fresh).value_or(0) * 1000.0);
            timeline_event(std::chrono::steady_clock::now(), {}, key + text);
        }
        return chosen;
    }

    // `stepped_back`: the reader jumped back to here; the first byte it may read (fetch_gate.hpp, step_back_start).
    std::size_t read_at(std::uint64_t at, void* output, std::size_t requested, abort_callback& abort,
                        std::size_t read_ahead = block_size, std::uint64_t end_limit = UINT64_MAX,
                        std::size_t exact_range_limit = stream_block_size,
                        doujin::ReadClass klass = doujin::ReadClass::metadata,
                        std::optional<std::uint64_t> stepped_back = std::nullopt) {
        read_ahead = sized_window(read_ahead, klass);
        // Steady playback reads that had to wait are next-chunk samples; cache hits are not.
        const auto asked = Clock::now();
        g_read_effort = 0;
        struct ChunkSample {
            RangeObject& owner;
            const abort_callback& abort;
            Clock::time_point asked;
            bool steady;
            int exceptions = std::uncaught_exceptions();
            ~ChunkSample() {
                g_decode_effort = std::max(g_decode_effort, g_read_effort);
                if (steady && g_read_effort > 0)
                    owner.record(doujin::stats::Kind::chunk, g_read_effort - 1, asked,
                                 outcome_of(std::uncaught_exceptions() > exceptions, abort), 0);
            }
        } chunk{*this, abort, asked, klass == doujin::ReadClass::streaming};
        used_.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
        const auto limit = std::min(size_, end_limit);
        if (at >= limit) return 0;
        auto* dst = static_cast<unsigned char*>(output);
        const auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>(requested, limit - at));
        std::size_t written = 0;
        while (written < wanted) {
            abort.check();
            const bool consumed = klass == doujin::ReadClass::streaming;
            auto count = copy_cached(at, dst + written, wanted - written, consumed);
            auto* source = &g_read_tally.cached;
            if (!count && await_in_flight(at, abort)) {
                count = copy_cached(at, dst + written, wanted - written, consumed);
                if (count) g_read_effort = std::max(g_read_effort, 1);
                source = &g_read_tally.joined;
            }
            if (!count) {
                const auto queued = Clock::now();
                const doujin::FetchTurn turn(gate_, klass, [&] { abort.check(); });
                if (const auto now = Clock::now(); now - queued >= std::chrono::milliseconds(250)) {
                    timeline_event(queued, now - queued, "waited for another read's request (byte " +
                                                         std::to_string(at) + ")");
                    console::print(("DoujinStyle: archive range waited " + elapsed_text(queued, now) +
                                    " for byte " + std::to_string(at) + " (" + doujin::read_class_name(klass) + ")").c_str());
                }
                abort.check();
                count = copy_cached(at, dst + written, wanted - written, consumed);
                if (count) g_read_effort = std::max(g_read_effort, 1);  // another read fetched it meanwhile
                source = &g_read_tally.joined;
                if (!count) {
                    // Only the read that jumped back reaches back; what follows it reads on.
                    count = fetch_and_copy(at, limit, read_ahead, exact_range_limit, dst + written,
                                           wanted - written, abort, klass, written ? std::nullopt : stepped_back);
                    source = nullptr;
                }
            }
            if (source) *source += count;
            g_read_tally.total += count;
            count_archive_read(count);
            written += count;
            at += count;
        }
        ++g_read_tally.reads;
        return written;
    }

private:
    // Checks a range response against the archive as first seen; returns its Content-Range.
    doujin::ContentRange checked_range(const HttpResponse& response, std::uint64_t byte_limit) {
        const auto request = response.request.value;
        const auto status = response.status;
        const auto encoding = query_header(request, WINHTTP_QUERY_CONTENT_ENCODING);
        if (!encoding.empty() && _wcsicmp(encoding.c_str(), L"identity") != 0)
            throw exception_io_data("Archive response has unexpected Content-Encoding");
        const auto range_header = query_header(request, WINHTTP_QUERY_CONTENT_RANGE);
        const auto range = response.mega_range ? *response.mega_range : as_io([&] {
            // Content-Range is an ASCII grammar. Reject non-ASCII bytes
            // rather than truncating wchar_t values under Windows.
            std::string ascii;
            ascii.reserve(range_header.size());
            for (const wchar_t unit : range_header) {
                if (unit < 0x20 || unit > 0x7E)
                    throw exception_io_data("Archive Content-Range is not ASCII");
                ascii.push_back(static_cast<char>(unit));
            }
            return doujin::parse_content_range(ascii);
        });
        if (response.mega_range && status == 206 && range_header != L"bytes " + std::to_wstring(range.first) +
            L"-" + std::to_wstring(range.last) + L"/" + std::to_wstring(range.size))
            throw exception_io_data("MEGA storage returned a mismatched Content-Range");
        const auto etag = response.mega_range ? std::wstring{} : query_header(request, WINHTTP_QUERY_ETAG);
        const auto modified = response.mega_range ? std::wstring{} : query_header(request, WINHTTP_QUERY_LAST_MODIFIED);
        const auto length = range.last - range.first + 1;
        if (length > byte_limit) throw exception_io_data("Unexpectedly large HTTP range");
        const auto content_length = query_header(request, WINHTTP_QUERY_CONTENT_LENGTH);
        if (!content_length.empty() && content_length != std::to_wstring(length))
            throw exception_io_data("Archive Content-Length disagrees with Content-Range");
        if (size_ == 0) {
            size_ = range.size;
            if (!etag.starts_with(L"W/")) etag_ = etag;
            modified_ = modified;
        } else if (size_ != range.size || (!etag_.empty() && !etag.empty() && etag != etag_) ||
                   (etag_.empty() && !modified_.empty() && !modified.empty() && modified != modified_)) {
            throw exception_io_data("Archive changed while reading");
        }
        return range;
    }

    // Under cache_mutex_.
    void start_stream(const void* token, std::uint64_t at, std::uint64_t sequential, doujin::ReadClass klass,
                      std::uint64_t end, std::uint64_t demand, std::uint64_t reading,
                      const doujin::stream::Settings& settings, std::uint64_t window) {
        if (!size_ || stream_failures_ >= 3 ||
            !doujin::stream::should_start(settings, klass, sequential, demand))
            return;
        const auto downloading = static_cast<std::size_t>(
            std::count_if(streams_.begin(), streams_.end(), [](const Stream& stream) { return stream.downloading; }));
        const auto waiting = static_cast<std::size_t>(std::count_if(streams_.begin(), streams_.end(), [](const Stream& stream) {
            return stream.downloading && stream.readers.empty() && !stream.abort.is_aborting();
        }));
        if (!doujin::stream::room_for(settings, downloading, waiting)) return;
        if (!doujin::stream::room_for(settings, downloading))
            for (auto& stream : streams_)
                if (stream.downloading && stream.readers.empty() && !stream.abort.is_aborting()) {
                    stream.abort.abort();  // a stream waiting for a next reader gives its slot to this one
                    break;
                }
        std::vector<std::uint64_t> origins;
        for (const auto& stream : streams_) origins.push_back(stream.start);
        const auto from = spans_.covered_until(at);
        end = doujin::stream::end_before(from, std::min(end, size_), origins);
        if (from >= end) return;
        // A stream behind this one stops where this one begins.
        for (auto& stream : streams_)
            if (stream.downloading && stream.received <= from && from < stream.end) stream.end = from;
        auto& stream = streams_.emplace_back();
        stream.readers.push_back({token, at, std::chrono::steady_clock::now(), std::chrono::steady_clock::now(), at,
                                  reading, klass == doujin::ReadClass::bulk});
        stream.served_readers = 1;
        stream.origin = at;
        stream.start = stream.received = stream.served_end = from;
        stream.end = end;
        stream.zone = doujin::stream::wait_zone(from, end, window);
        in_flight_.push_back(stream.zone);
        try {
            stream.track = g_reading_path ? *g_reading_path : std::string{};  // its samples name the track it reads for
            stream.thread = std::thread([this, &stream, settings] {
                const ReadingTrack reading(stream.track);
                run_stream(stream, settings);
            });
        } catch (...) {
            in_flight_.pop_back();
            streams_.pop_back();
        }
    }

    static std::chrono::steady_clock::duration refetch_window() {
        return std::chrono::seconds(refetch_recent_seconds.get());
    }

    // Under cache_mutex_: how much of [first, first + count) was fetched before; it is fetched now.
    doujin::FetchedRanges::Overlap seen_before(std::uint64_t first, std::uint64_t count) {
        const auto now = doujin::FetchedRanges::Clock::now();
        const auto seen = fetched_.overlap(first, first + count - 1, now, refetch_window());
        fetched_.add(first, first + count - 1, now);
        return seen;
    }

    void record_refetched(const doujin::FetchedRanges::Overlap& seen, std::uint64_t requested) noexcept {
        if (seen.recent) record_value(doujin::stats::Kind::refetched, 0, seen.recent, requested);
        if (seen.older) record_value(doujin::stats::Kind::refetched, 1, seen.older, requested);
    }

    void account_fetched(std::uint64_t first, std::uint64_t count) noexcept {
        if (!count) return;
        try {
            doujin::FetchedRanges::Overlap seen;
            {
                std::lock_guard lock(cache_mutex_);
                seen = seen_before(first, count);
            }
            record_refetched(seen, count);
        } catch (...) {
        }
    }

    void run_stream(Stream& stream, doujin::stream::Settings settings) noexcept {
        using SteadyClock = std::chrono::steady_clock;
        const auto began = SteadyClock::now();
        const auto window = stream_window();
        std::uint64_t start = 0, received = 0, end = 0;
        {
            std::lock_guard lock(cache_mutex_);
            start = received = stream.start;
            end = stream.end;
        }
        const char* reason = "finished";
        auto outcome = doujin::stats::Outcome::completed;
        doujin::FetchedRanges::Overlap seen;
        try {
            timeline_event(began, {}, reuse_key() + " stream from byte " + std::to_string(start));
            HttpResponse response;
            response.reuse_key = reuse_key();
            const auto& validator = etag_.empty() ? modified_ : etag_;
            transport_.begin("bytes=" + std::to_string(start) + "-" + std::to_string(end - 1), validator, false,
                             stream.abort, response);
            if (response.status != 206 && !(response.mega_range && response.status == 200)) {
                reason = "refused";
                outcome = doujin::stats::Outcome::failed;
            } else {
                const auto range = checked_range(response, end - start);
                if (range.first != start || range.last != end - 1)
                    throw exception_io_data("Archive host returned a mismatched byte range");
                if (response.headers_at != PlaybackClock::time_point{} && response.headers_at > response.started)
                    record_value(doujin::stats::Kind::first_byte, response.new_connection ? 0 : 1,
                                 static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     response.headers_at - response.started).count()), 0);
                PlaybackClock::time_point first_body{};
                Bytes piece(block_size);
                constexpr std::uint64_t sample_bytes = units::mebi{4};  // one Throughput sample per 4 MiB read
                std::uint64_t sample_received = 0;
                SteadyClock::duration sample_time{};
                std::uint64_t buffered = 0;  // after a pause, bytes the system kept receiving come at once
                for (;;) {
                    // Paced by the slowest reader; with none, it waits for one to take over.
                    bool stop = false;
                    const CloseOnAbort cancelling(stream.abort, response.request);  // a cancel ends a call blocked on this request
                    for (;;) {
                        bool pause = false;
                        {
                            std::lock_guard lock(cache_mutex_);
                            end = stream.end;
                            drop_idle(stream, settings);
                            if (received >= end) {
                                stop = true;
                            } else if (grace_over(stream, settings)) {
                                reason = "no reader";
                                stop = true;
                            } else {
                                const auto fastest = doujin::stream::fastest(positions(stream));
                                stream.lead = earned_lead(stream, settings);
                                auto paced = settings;
                                paced.max_lead = stream.lead;
                                pause = !fastest || doujin::stream::should_pause(paced, received, *fastest);
                            }
                            set_zone(stream, pause ? std::pair<std::uint64_t, std::uint64_t>{1, 0}
                                                   : doujin::stream::wait_zone(received, end, window));
                        }
                        if (stop || !pause) break;
                        buffered = settings.max_lead;
                        sample_received = 0;
                        sample_time = {};
                        stream.abort.check();
                        std::this_thread::sleep_for(std::chrono::milliseconds(25));
                    }
                    if (stop) break;
                    stream.abort.check();
                    const auto asked = SteadyClock::now();
                    DWORD count = 0;
                    const auto wanted = static_cast<DWORD>(std::min<std::uint64_t>(piece.size(), end - received));
                    if (!response.read(piece.data(), wanted, &count) || !count) {
                        reason = "connection ended";
                        if (received - start < window) outcome = doujin::stats::Outcome::failed;
                        break;
                    }
                    if (first_body == PlaybackClock::time_point{}) first_body = PlaybackClock::now();
                    Bytes got(piece.begin(), piece.begin() + count);
                    if (response.mega_range) transport_.decode_mega_range(received, got);
                    {
                        std::lock_guard lock(cache_mutex_);
                        auto& chunks = stream.chunks;
                        if (!chunks.empty() && chunks.back().data.size() + count <= block_size)
                            chunks.back().data.insert(chunks.back().data.end(), got.begin(), got.end());
                        else
                            chunks.push_back({received, std::move(got)});
                        const auto again = seen_before(received, count);
                        seen.recent += again.recent;
                        seen.older += again.older;
                        received += count;
                        stream.received = received;
                        release(stream, settings);
                        set_zone(stream, doujin::stream::wait_zone(received, stream.end, window));
                    }
                    in_flight_done_.notify_all();
                    body_bytes_.fetch_add(count, std::memory_order_relaxed);
            g_fetched_bytes.fetch_add(count, std::memory_order_relaxed);
                    if (buffered) {
                        buffered -= std::min<std::uint64_t>(buffered, count);
                        continue;
                    }
                    sample_received += count;
                    sample_time += SteadyClock::now() - asked;
                    if (sample_received >= sample_bytes) {
                        const auto seconds = std::chrono::duration<double>(sample_time).count();
                        if (seconds > 0)
                            record_value(doujin::stats::Kind::throughput, 2,
                                         static_cast<std::uint64_t>(static_cast<double>(sample_received) / seconds),
                                         sample_received);
                        sample_received = 0;
                        sample_time = {};
                    }
                }
                report_http_body(response, static_cast<std::size_t>(received - start), first_body);
            }
        } catch (const exception_aborted&) {
            reason = "stopped";
            outcome = doujin::stats::Outcome::cancelled;
        } catch (const std::exception& error) {
            reason = "failed";
            outcome = doujin::stats::Outcome::failed;
            try {
                console::print(("DoujinStyle: " + reuse_key() + " stream failed: " + error.what()).c_str());
            } catch (...) {
            }
        } catch (...) {
            reason = "failed";
            outcome = doujin::stats::Outcome::failed;
        }
        // The connection is closed; readers keep reading what the stream holds.
        {
            std::lock_guard lock(cache_mutex_);
            stream.downloading = false;
            const auto zone = std::find(in_flight_.begin(), in_flight_.end(), stream.zone);
            if (zone != in_flight_.end()) in_flight_.erase(zone);
            stream.zone = {1, 0};
        }
        in_flight_done_.notify_all();
        if (outcome == doujin::stats::Outcome::failed) ++stream_failures_;
        const auto took = SteadyClock::now() - began;
        record(doujin::stats::Kind::request, 4, began, outcome, received - start);
        record_refetched(seen, received - start);
        try {
            for (;;) {
                {
                    std::lock_guard lock(cache_mutex_);
                    drop_idle(stream, settings);
                    release(stream, settings);
                    if (stream.chunks.empty() || grace_over(stream, settings)) break;
                }
                stream.abort.check();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        } catch (...) {
        }
        std::uint64_t unused = 0;
        int category = 3;
        std::uint32_t readers = 0;
        {
            std::lock_guard lock(cache_mutex_);
            unused = received - std::clamp(stream.served_end, start, received);
            if (stream.readers.empty()) category = static_cast<int>(stream.left);
            readers = stream.served_readers;
            hand_over(stream);
        }
        record_value(doujin::stats::Kind::unused, category, unused, received - start, readers);
        try {
            const auto summary = " stream " + std::to_string((received - start) / 1024) + " KiB from byte " +
                                 std::to_string(start) + " in " + elapsed_text(began, began + took) + " (" + reason +
                                 "); " + std::to_string(unused / 1024) + " KiB unused, " + std::to_string(readers) +
                                 (readers == 1 ? " reader" : " readers");
            timeline_event(began, took, reuse_key() + summary);
            if (!core_api::is_shutting_down()) console::print(("DoujinStyle: " + reuse_key() + summary).c_str());
        } catch (...) {
        }
        std::lock_guard lock(cache_mutex_);
        stream.finished = true;
    }

    std::size_t copy_cached(std::uint64_t at, unsigned char* out, std::size_t wanted, bool consumed = false) {
        const auto copy = [&](const Span& span) -> std::size_t {
            if (at < span.first || at - span.first >= span.data.size()) return 0;
            const auto offset = static_cast<std::size_t>(at - span.first);
            const auto count = std::min(span.data.size() - offset, wanted);
            std::memcpy(out, span.data.data() + offset, count);
            return count;
        };
        // The archive tail is immutable after opening and survives audio cache eviction.
        if (const auto count = copy(tail_)) return count;
        std::lock_guard lock(cache_mutex_);
        const auto kept_reads = spans_.kept_reads();
        if (const auto count = spans_.copy(at, out, wanted, consumed)) {
            g_session_reads.fetch_add(1, std::memory_order_relaxed);
            if (spans_.kept_reads() != kept_reads) g_open_track_reads.fetch_add(1, std::memory_order_relaxed);
            return count;
        }
        for (auto& stream : streams_)
            for (const auto& chunk : stream.chunks)
                if (const auto count = copy(chunk)) {
                    stream.served_end = std::max(stream.served_end, at + count);
                    return count;
                }
        return 0;
    }

    std::size_t fetch_and_copy(std::uint64_t at, std::uint64_t limit, std::size_t read_ahead, std::size_t exact_range_limit,
                               unsigned char* out, std::size_t wanted, abort_callback& abort,
                               doujin::ReadClass klass = doujin::ReadClass::metadata,
                               std::optional<std::uint64_t> stepped_back = std::nullopt) {
        // Healing: transient failures (timeouts, resets, 429/5xx, truncated bodies) get bounded,
        // abortable retries; changed, forbidden or missing archives stay fatal. Bytes an
        // interrupted attempt received are kept, so a retry serves them and fetches the rest.
        for (unsigned attempt = 1;; ++attempt) {
            if (attempt > 1)
                if (const auto count = copy_cached(at, out, wanted)) return count;
            // Exact reads pass zero; start/seek windows begin at the start position; other windows
            // align down to the cache block (fetch_gate.hpp fetch_start).
            auto start = doujin::fetch_start(at, read_ahead, klass, block_size);
            auto window = read_ahead ? read_ahead : std::min(wanted, exact_range_limit);
            int reason = read_ahead ? window_reason_.load(std::memory_order_relaxed) : 4;
            // Playback and conversion reads (start and seek windows, an inflater's input, streaming
            // windows) reach as far as beats another round trip to this host, filling whole cache blocks.
            if (reach_percent.get() > 0 && doujin::reaches(klass)) {
                const auto key = reuse_key();
                const auto reached = doujin::link::reach(
                    doujin::link::registry().estimate(key), !doujin::connection_reuse::registry().reuse(key), at, window,
                    block_size, static_cast<std::uint64_t>(window_max_kib.get()) * 1024,
                    static_cast<double>(reach_percent.get()) / 100.0);
                if (reached > window) {
                    window = static_cast<std::size_t>(reached);
                    reason = 5;
                }
            }
            auto end = start + std::min<std::uint64_t>(limit - start, window) - 1;
            if (at < tail_.first) end = std::min(end, tail_.first - 1);
            {
                std::lock_guard lock(cache_mutex_);
                const auto asked_end = end;
                std::tie(start, end) = spans_.trim(at, start, end);
                // A step back that stops at held bytes: reach back for the next one, to what is not held before it.
                if (stepped_back && end < asked_end && start == at)
                    start = spans_.trim(at, doujin::step_back_start(at, end + 1, *stepped_back), end).first;
                in_flight_.emplace_back(start, end);
            }
            const struct InFlight {
                RangeObject& owner;
                std::pair<std::uint64_t, std::uint64_t> range;
                ~InFlight() {
                    {
                        std::lock_guard lock(owner.cache_mutex_);
                        const auto found = std::find(owner.in_flight_.begin(), owner.in_flight_.end(), range);
                        if (found != owner.in_flight_.end()) owner.in_flight_.erase(found);
                    }
                    owner.in_flight_done_.notify_all();
                }
            } in_flight{*this, {start, end}};
            g_range_transient = false;
            try {
                g_fetch_attempt = attempt;
                record_value(doujin::stats::Kind::window, reason, end - start + 1, 0);
                // A step back that reached back asks for more than its window: the reply may be as long as was asked.
                const auto most = std::max<std::size_t>(window, static_cast<std::size_t>(end - start + 1));
                auto [range, bytes] = fetch("bytes=" + std::to_string(start) + "-" + std::to_string(end), abort, most,
                                            doujin::range_retry::timeouts(attempt, doujin::range_retry::max_attempts));
                g_fetch_attempt = 1;
                if (range.first != start || range.last != end)
                    throw exception_io_data("Archive host returned a mismatched byte range");
                const auto offset = static_cast<std::size_t>(at - start);
                const auto count = std::min(bytes.size() - offset, wanted);
                std::memcpy(out, bytes.data() + offset, count);
                std::lock_guard lock(cache_mutex_);
                g_session_writes.fetch_add(1, std::memory_order_relaxed);
                store_span(start, std::move(bytes), klass == doujin::ReadClass::interactive
                                                           ? doujin::SpanCache::Retention::start
                                                           : doujin::SpanCache::Retention::normal);
                return count;
            } catch (const exception_aborted&) {
                throw;
            } catch (const exception_io_data& error) {
                if (!g_range_transient || attempt >= doujin::range_retry::max_attempts) throw;
                const auto limits = doujin::range_retry::timeouts(attempt, doujin::range_retry::max_attempts);
                console::print(("DoujinStyle: archive range retry " + std::to_string(attempt) + " of " +
                                std::to_string(doujin::range_retry::max_attempts - 1) + " after: " + error.what() +
                                " (that attempt's limits: connect " + std::to_string(limits.connect_ms) +
                                " ms, response start " + std::to_string(limits.first_byte_ms) + " ms)").c_str());
                const auto until = std::chrono::steady_clock::now() + doujin::range_retry::delay(attempt);
                if (!doujin::stop::sleep_until(StopBridge(abort).token(), until)) abort.check();
            }
        }
    }

    std::pair<doujin::ContentRange, Bytes> fetch(const std::string& header, abort_callback& abort,
                                                std::size_t byte_limit = block_size,
                                                const doujin::range_retry::Timeouts& limits = doujin::range_retry::full_timeouts) {
        const auto& validator = etag_.empty() ? modified_ : etag_;
        // Declared before the sample, which reads it on the way out.
        HttpResponse response;
        response.timeouts = limits;
        response.reuse_key = reuse_key();
        struct RequestSample {
            RangeObject& owner;
            const abort_callback& abort;
            Clock::time_point asked = Clock::now();
            const HttpResponse* response = nullptr;
            const std::string* range = nullptr;
            std::uint64_t bytes = 0;
            int exceptions = std::uncaught_exceptions();
            ~RequestSample() {
                const bool retried = g_fetch_attempt > 1;
                const bool fresh = response && response->new_connection;
                g_read_effort = std::max(g_read_effort, retried ? 4 : fresh ? 3 : 2);
                owner.record(doujin::stats::Kind::request, retried ? 3 : fresh ? 1 : 0, asked,
                             outcome_of(std::uncaught_exceptions() > exceptions, abort), bytes);
                if (!response) return;
                try {
                    const auto seconds = std::chrono::duration<double>(Clock::now() - asked).count();
                    const auto& key = response->reuse_key;
                    std::string phases;
                    const auto first_byte = response->headers_at == PlaybackClock::time_point{} ? seconds
                        : std::chrono::duration<double>(response->headers_at - asked).count();
                    if (response->headers_at != PlaybackClock::time_point{} &&
                        std::uncaught_exceptions() == exceptions)
                    {
                        doujin::link::registry().record(key, {fresh, first_byte, std::max(0.0, seconds - first_byte), bytes},
                                                        static_cast<double>(link_weight_percent.get()) / 100.0);
                        owner.record_value(doujin::stats::Kind::first_byte, fresh ? 0 : 1,
                                           static_cast<std::uint64_t>(first_byte * 1e6), bytes);
                        if (bytes >= doujin::link::Estimate::throughput_floor && seconds > first_byte)
                            owner.record_value(doujin::stats::Kind::throughput, fresh ? 0 : 1,
                                               static_cast<std::uint64_t>(static_cast<double>(bytes) / (seconds - first_byte)), bytes);
                    }
                    if (doujin::connection_reuse::registry().record(key, fresh, first_byte)) {
                        const auto health = doujin::connection_reuse::registry().health(key);
                        char text[160];
                        std::snprintf(text, sizeof text, "requests on a reused connection stall (%.1f s, against %.2f s "
                                      "on a new one); a new connection per request this session",
                                      health.stalled_seconds(), health.new_median());
                        console::print(("DoujinStyle: " + key + ": " + text).c_str());
                        timeline_event(Clock::now(), {}, key + ": " + text);
                    }
                    if (seconds >= 2.0) {
#ifdef WINHTTP_OPTION_REQUEST_TIMES
                        WINHTTP_REQUEST_TIMES times{};
                        times.cTimes = WinHttpRequestTimeLast;
                        DWORD times_size = sizeof times;
                        if (response->request.value &&
                            WinHttpQueryOption(response->request.value, WINHTTP_OPTION_REQUEST_TIMES, &times, &times_size))
                            phases = ": " + request_phases(times);
#endif
                        console::print(("DoujinStyle: slow " + key + " archive request " + elapsed_text(asked) +
                                        " (" + (fresh ? "new" : "reused") + " connection, " + response->protocol +
                                        ", " + std::to_string(bytes) + " bytes)" + phases).c_str());
                    }
                    if (response->headers_at != PlaybackClock::time_point{} && seconds > first_byte && bytes) {
                        char transfer[96];
                        const auto rate = static_cast<double>(bytes) / (seconds - first_byte);
                        std::snprintf(transfer, sizeof transfer, " \xc2\xb7 transfer %s at %.2f MiB/s",
                                      doujin::trace_duration(seconds - first_byte).c_str(), rate / 1048576.0);
                        phases = transfer + phases;
                    }
                    if (timeline_pending())
                        timeline_event(asked, Clock::now() - asked,
                                       key + " request " + (range ? *range : std::string{}) + " \xc2\xb7 " +
                                       std::to_string(bytes) + " B \xc2\xb7 " + (fresh ? "new" : "reused") +
                                       " connection \xc2\xb7 " + response->protocol +
                                       (retried ? " \xc2\xb7 retry" : "") +
                                       (std::uncaught_exceptions() > exceptions ? " \xc2\xb7 failed" : "") + phases);
                } catch (...) {}
            }
        } sample{*this, abort};
        sample.response = &response;
        sample.range = &header;
        transport_.begin(header, validator, responses_.load() < 4, abort, response);
        const auto request = response.request.value;
        const auto status = response.status;
        const bool valid_status = status == 206 || (response.mega_range && status == 200);
        if (size_ == 0 || !valid_status || std::string_view(last_protocol_.load()) != response.protocol) {
            console::print(("DoujinStyle: archive " + header + " HTTP " + std::to_string(status) +
                            " via " + response.protocol).c_str());
            last_protocol_ = response.protocol;
        }
        if (!valid_status) g_range_transient = doujin::range_retry::retryable_status(status);
        if (!valid_status && response.mega_range)
            throw exception_io_data(("MEGA archive range returned HTTP " + std::to_string(status)).c_str());
        if (!valid_status)
            throw exception_io_data(("Archive range returned HTTP " + std::to_string(status) + ", expected 206").c_str());
        const auto range = checked_range(response, byte_limit);
        const auto length = range.last - range.first + 1;
        const auto content_length = query_header(request, WINHTTP_QUERY_CONTENT_LENGTH);
        Bytes bytes(static_cast<std::size_t>(length));
        Clock::time_point first;
        std::size_t offset = 0;
        // Bytes that arrived before an interruption (Stop, a dropped connection) are kept for the
        // next reader or the retry, which then fetches only the remainder. (A copy, not a move:
        // `bytes` stays valid on every path; this runs only when a request is interrupted.)
        const auto keep_received = [&] {
            if (!offset) return;
            const auto received = bytes.begin() + static_cast<std::ptrdiff_t>(offset);
            {
                std::lock_guard lock(cache_mutex_);
                store_span(range.first, Bytes(bytes.begin(), received));
            }
            account_fetched(range.first, offset);
        };
        const CloseOnAbort cancelling(abort, response.request);  // a cancel ends a call blocked on this request
        while (offset < bytes.size()) {
            if (abort.is_aborting()) {
                keep_received();
                abort.check();
            }
            DWORD count = 0;
            const auto wanted = static_cast<DWORD>(std::min(bytes.size() - offset, block_size));
            if (!response.read(bytes.data() + offset, wanted, &count)) {
                const auto error = GetLastError();
                keep_received();
                abort.check();
                console::print((response.trace_label + " | body read failed after " +
                                elapsed_text(response.headers_at) + " and " +
                                std::to_string(offset) + " bytes").c_str());
                range_error("range read", error);
            }
            if (!count) {
                g_range_transient = true;  // connection dropped mid-body
                keep_received();
                throw exception_io_data("Archive range body is shorter than Content-Range");
            }
            if (offset == 0 && response.trace) first = Clock::now();
            offset += count;
            body_bytes_.fetch_add(count, std::memory_order_relaxed);
            g_fetched_bytes.fetch_add(count, std::memory_order_relaxed);
        }
        abort.check();
        if (content_length.empty()) {
            unsigned char extra = 0;
            DWORD count = 0;
            if (!response.read(&extra, 1, &count)) range_error("range EOF");
            if (count) throw exception_io_data("Archive range body is longer than Content-Range");
        }
        if(response.live) {
            response.live->range_first=range.first;
            response.live->range_last=range.last;
            response.live->resource_size=range.size;
            response.live->range_sha256=doujin::sha256_key(std::string_view(
                reinterpret_cast<const char*>(bytes.data()),bytes.size()));
            if(response.live->range_sha256.empty()) throw exception_io_data("Live range digest failed");
        }
        report_http_body(response, offset, first);
        sample.bytes = offset;
        account_fetched(range.first, offset);
        if (response.mega_range) transport_.decode_mega_range(range.first, bytes);
        if (header.starts_with("bytes=-"))
            console::print(("DoujinStyle: ZIP tail ready (" + std::to_string(length) + " bytes)").c_str());
        ++responses_;
        if (const auto now = Clock::now(); [&] {
                std::lock_guard lock(progress_mutex_);
                if (now - last_progress_ < std::chrono::seconds(3)) return false;
                last_progress_ = now;
                return true;
            }()) {
            report("ZIP transfer progress");
        }
        return {range, std::move(bytes)};
    }

    std::string reuse_key() const {
        if (stats_host_ != doujin::stats::Host::direct)
            return doujin::stats::host_names[static_cast<std::size_t>(stats_host_)];
        return lower_ascii(hostname(std::string_view(archive_key_).substr(0, archive_key_.find('\n'))));
    }

    using Clock = std::chrono::steady_clock;
    // A sample whose value is not a duration (a rate, a size).
    void record_value(doujin::stats::Kind kind, int category, std::uint64_t value, std::uint64_t bytes,
                      std::uint32_t requests = 1) noexcept {
        try {
            doujin::read_log.record({std::max<std::uint64_t>(value, 1), static_cast<doujin::stats::Prior>(category),
                                     stats_host_,
                                     static_cast<doujin::stats::Storage>(stats_storage_.load(std::memory_order_relaxed)),
                                     static_cast<doujin::stats::Format>(stats_format_.load(std::memory_order_relaxed)), kind,
                                     doujin::stats::Outcome::completed, 0, reading_track(), requests, bytes});
        } catch (...) {
        }
    }

    void record(doujin::stats::Kind kind, int category, Clock::time_point asked, doujin::stats::Outcome outcome,
                std::uint64_t bytes) noexcept {
        record_read(kind, category, Clock::now() - asked, stats_host_,
                    static_cast<doujin::stats::Storage>(stats_storage_.load(std::memory_order_relaxed)),
                    static_cast<doujin::stats::Format>(stats_format_.load(std::memory_order_relaxed)), outcome, bytes);
    }
    const doujin::stats::Host stats_host_;
    std::atomic<std::uint8_t> stats_storage_{static_cast<std::uint8_t>(doujin::stats::Storage::plain)};
    std::atomic<std::uint8_t> stats_format_{static_cast<std::uint8_t>(doujin::stats::Format::other)};
    const Clock::time_point started_ = Clock::now();
    std::atomic<Clock::rep> used_{Clock::now().time_since_epoch().count()};
    Clock::time_point last_progress_ = started_;
    std::mutex progress_mutex_;
    std::atomic<std::uint64_t> body_bytes_ = 0;
    std::atomic<unsigned> responses_ = 0;
    RangeTransport transport_;
    std::string archive_key_;
    std::atomic<const char*> last_protocol_{""};
    std::wstring etag_, modified_;
    std::uint64_t size_ = 0;
    std::atomic<std::size_t> last_sized_{0};
    std::atomic<int> window_reason_{4};  // Window statistics category: link-limited, demand, minimum, maximum, own
    doujin::FetchGate gate_{doujin::archive_lanes};
    doujin::PlaybackFollow follow_;
    std::timed_mutex member_mutex_;
    doujin::ZipMemberCache members_;
    std::mutex cache_mutex_;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> in_flight_;  // inclusive byte ranges being fetched
    std::condition_variable_any in_flight_done_;
    std::list<Stream> streams_;  // fields under cache_mutex_, except abort and thread
    std::atomic<unsigned> stream_failures_{0};
    doujin::FetchedRanges fetched_;  // under cache_mutex_
    std::atomic<std::size_t> readers_{0};

    // Waits while another request is fetching `at`; true when it waited.
    bool await_in_flight(std::uint64_t at, abort_callback& abort) {
        const auto covering = [&] {
            return std::any_of(in_flight_.begin(), in_flight_.end(),
                               [&](const auto& range) { return range.first <= at && at <= range.second; });
        };
        {
            const std::lock_guard lock(cache_mutex_);
            if (!covering()) return false;
        }
        const StopBridge bridge(abort);
        {
            std::unique_lock lock(cache_mutex_);
            doujin::stop::wait(in_flight_done_, lock, bridge.token(), [&] { return !covering(); });
        }
        abort.check();
        return true;
    }
    Span tail_{};
    bool opened_at_member_ = false;  // set while opening
    bool directory_read_ = false;    // under member_mutex_
    // Shared by every reader of this archive: 16 MiB in blocks (more with many readers), 2 MiB of it for run starts.
    static constexpr std::size_t span_floor = units::mebi{16}, span_starts = units::mebi{2};
    doujin::SpanCache spans_{block_size, span_floor, span_starts};
    std::uint64_t span_budget_ = span_floor;  // under cache_mutex_
    bool thinned_ = false;                    // under cache_mutex_: idle, thinned to its run starts
};
