#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class DeflatedMember : public MemberReader {
    struct Lane {
        Lane(const doujin::DeflateApi& api, const doujin::ZipMember& entry, const doujin::DeflateCheckpoint* point,
             abort_callback& abort) :
            decoder(api, entry, point), first(point ? point->output : 0), ready(first),
            fetched(point ? point->input : 0) {
            abort.check();
        }

        std::uint64_t kept_first() const { return first + store.first_kept(); }
        bool contains(std::uint64_t at, std::uint64_t end, std::uint64_t member_size) const {
            return kept_first() <= at && end <= ready && (end < member_size || decoder.finished());
        }

        doujin::DeflateStream decoder;
        doujin::MemoryWindow store{lane_window};  // inflated output from `first`, its latest bytes kept
        std::uint64_t first, ready, fetched, next_checkpoint = 0;
        std::uint64_t jump_target = 0;  // where to take a point for a distant read (ArchiveCursors::plan)
        std::uint64_t opened = fetched;  // compressed offset this lane started at
        Bytes input;
        std::size_t input_used = 0, input_size = 0;
    };

public:
    DeflatedMember(std::shared_ptr<RangeObject> resource, doujin::ZipMember entry, const doujin::DeflateApi& api,
                   abort_callback& abort) :
        resource_(std::move(resource)), entry_(entry), member_key_(doujin::member_key(resource_->size(), entry_)), api_(api),
        checkpoints_(entry, api, api.supports_checkpoints() ? resource_->checkpoint_directory(entry) : std::filesystem::path{},
                     "-" + std::to_string(GetCurrentProcessId()), &seek_cache_budget,
                     doujin::normalize_checkpoint_mib(checkpoint_spacing.get()) * doujin::checkpoint_mib),
        prefix_(api, entry, nullptr, abort) {
        resource_->reader_opened();
    }
    ~DeflatedMember() {
        resource_->reader_closed();
        resource_->end_stream(&prefix_);
        for (const auto& lane : resumed_)
            if (lane) resource_->end_stream(lane.get());
        resource_->record_saved(tally_);
    }

    std::uint64_t size() const override { return entry_.size; }
    doujin::PlaybackFollow& follow() override { return follow_; }
    t_size read(std::uint64_t at, void* to, t_size bytes, abort_callback& abort, const MemberAsk& ask,
                bool& from_memory) override {
        return read_at(at, to, bytes, abort, nullptr, ask.playing, ask.sequential, ask.klass, &from_memory);
    }
    // Lookups, restores, compressed bytes skipped, and distant reads by category (Archive cursor's).
    struct Restores {
        std::uint64_t queries = 0, count = 0, compressed_advance = 0;
        std::array<std::uint64_t, 4> distant{};
    };
    Restores restores() const {
        Restores out{lookup_count_.load(), restore_count_.load(), compressed_advance_.load()};
        for (std::size_t category = 0; category < out.distant.size(); ++category) out.distant[category] = distant_[category].load();
        return out;
    }

    void build_checkpoints(threaded_process_status& progress, abort_callback& abort) {
        if (!checkpoints_.can_persist()) throw exception_io_data("Archive supplied no strong revision validator");
        std::vector<unsigned char> buffer(units::kibi{64});
        std::uint64_t checked = 0;
        for (;;) {
            abort.check();
            std::uint64_t target;
            {
                std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
                wait_for_lock(lock, abort, "waited for the member's decompressor (checkpoints)");
                checkpoints_.apply_retention();
                target = checkpoints_.next_missing_after(checked);
            }
            if (target == size()) break;
            const auto end = std::min(size(), target + checkpoints_.disk_spacing());
            for (auto at = target; at < end;) {
                progress.poll_pause();
                progress.set_progress_float(static_cast<double>(at) / static_cast<double>(size()));
                at += read_at(at, buffer.data(), static_cast<t_size>(std::min<std::uint64_t>(buffer.size(), end - at)), abort);
                std::lock_guard lock(mutex_);
                if (checkpoints_.have_saved_at(target)) break;
            }
            checked = target;
        }
    }

    // A read of any length: served in pieces a lane can hold whole (memory_window.hpp, lane_read_piece).
    t_size read_at(std::uint64_t at, void* data, t_size bytes, abort_callback& abort,
                   doujin::DecoderIoBudget* budget = nullptr, bool playback = false, bool sequential = false,
                   doujin::ReadClass klass = doujin::ReadClass::interactive, bool* from_memory = nullptr) {
        const auto wanted = static_cast<t_size>(std::min<std::uint64_t>(bytes, size() - std::min(at, size())));
        t_size done = 0;
        bool all_from_memory = true;
        while (done < wanted) {
            const auto piece = static_cast<t_size>(doujin::lane_read_piece(wanted - done, lane_window));
            bool piece_from_memory = false;
            const auto got = read_piece(at + done, static_cast<unsigned char*>(data) + done, piece, abort, budget, playback,
                                        sequential || done != 0, klass, &piece_from_memory);
            if (!got) break;
            all_from_memory = all_from_memory && piece_from_memory;
            done += got;
        }
        if (from_memory) *from_memory = done != 0 && all_from_memory;
        return done;
    }

    t_size read_piece(std::uint64_t at, void* data, t_size bytes, abort_callback& abort, doujin::DecoderIoBudget* budget,
                      bool playback, bool sequential, doujin::ReadClass klass, bool* from_memory) {
        const auto wanted = static_cast<t_size>(std::min<std::uint64_t>(bytes, size() - at));
        if (!wanted) return 0;
        const auto end = at + wanted;
        bool worked = false;  // inflated or waited before the bytes were there
        std::optional<DistantRead> distant;
        for (;;) {
            abort.check();
            std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
            const auto lock_asked = std::chrono::steady_clock::now();
            worked |= wait_for_lock(lock, abort, "waited for the member's decompressor (another reader)");
            if (distant) distant->wait_ns += elapsed_ns(lock_asked);
            if (failure_) std::rethrow_exception(failure_);
            if (head_.covers(at, end)) {
                head_.read(at, static_cast<unsigned char*>(data), wanted);
                if (from_memory) *from_memory = !worked;
                if (distant) record_distant(*distant);
                return wanted;
            }
            auto* cached = prefix_.contains(at, end, size()) ? &prefix_ : nullptr;
            for (std::size_t slot = 0; !cached && slot < resumed_.size(); ++slot)
                if (resumed_[slot] && resumed_[slot]->contains(at, end, size())) {
                    cached = resumed_[slot].get();
                    resumed_used_[slot] = ++lane_uses_;
                }
            if (cached) {
                cached->store.read(at - cached->first, static_cast<unsigned char*>(data), wanted);
                if (from_memory) *from_memory = !worked;
                if (distant) record_distant(*distant);
                return wanted;
            }
            worked = true;
            try {
                auto& lane = lane_for(at, abort, distant ? nullptr : &distant, klass);
                if (at > lane.ready + 4 * stream_block_size && logged_distant_read_ != at) {
                    logged_distant_read_ = at;
                    console::print(("DoujinStyle: uncached DEFLATE read at member byte " + std::to_string(at) +
                        " needs inflation from byte " + std::to_string(lane.ready)).c_str());
                }
                pump(lane, end, abort, budget, playback, sequential, klass, distant ? &*distant : nullptr);
            } catch (const IoBudgetExceeded&) { throw; }
            catch (const exception_aborted&) { throw; }
            catch (...) { failure_ = std::current_exception(); throw; }
        }
    }

    // What this member's distant reads are recorded as: its format and the track that opened it.
    void describe(doujin::stats::Format format, const std::string& track) {
        format_.store(static_cast<std::uint8_t>(format), std::memory_order_relaxed);
        const std::lock_guard lock(about_mutex_);
        track_ = track;
    }

private:
    struct DistantRead {
        int category = 2;
        std::uint64_t distance = 0;
        unsigned ranges = 0;     // the session's range requests when it began
        std::uint64_t bytes = 0; // and response bytes
        doujin::stats::Reader reader = doujin::stats::Reader::none;
        std::uint64_t from = 0, target = 0;  // where inflating started, the read's member byte
        std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
        std::uint64_t restore_ns = 0, fetch_ns = 0, inflate_ns = 0, wait_ns = 0;
    };

    static std::uint64_t elapsed_ns(std::chrono::steady_clock::time_point since) {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - since).count());
    }

    static doujin::stats::Reader reader_of(doujin::ReadClass klass) {
        using doujin::stats::Reader;
        switch (klass) {
        case doujin::ReadClass::interactive:
        case doujin::ReadClass::streaming: return Reader::playback;
        case doujin::ReadClass::bulk: return Reader::decode;
        case doujin::ReadClass::metadata: return Reader::metadata;
        case doujin::ReadClass::background: return Reader::background;
        }
        return Reader::none;
    }

    void record_distant(const DistantRead& read) {
        if (read.category >= 0 && read.category < 4) ++distant_[static_cast<std::size_t>(read.category)];
        std::string track;
        {
            const std::lock_guard lock(about_mutex_);
            track = track_;
        }
        const auto id = g_reading_path ? reading_track()
                      : track.empty()  ? doujin::stats::no_track
                                       : doujin::read_log.track(track);
        const auto requests = resource_->range_count() - read.ranges;
        const auto fetched = resource_->body_bytes() - read.bytes;
        const auto us = [](std::uint64_t ns) { return ns / 1000; };
        constexpr std::uint64_t most = UINT32_MAX - 1;
        std::array<std::uint32_t, doujin::stats::priors> stages{};
        stages[0] = static_cast<std::uint32_t>(std::min(us(read.restore_ns), most));
        stages[1] = static_cast<std::uint32_t>(std::min(us(read.fetch_ns), most));
        stages[2] = static_cast<std::uint32_t>(std::min(us(read.inflate_ns), most));
        stages[3] = static_cast<std::uint32_t>(std::min(us(read.wait_ns), most));
        // Its timeline: where it started, what it fetched and inflated, how long until the bytes were there.
        std::uint32_t timeline = 0;
        try {
            doujin::timeline::Trace trace;
            const auto start = read.category == 0 ? "restored from a sticky cursor at member byte "
                             : read.category == 1 ? "restored from a grid cursor at member byte "
                             : read.category == 3 ? "no cursor (missed): inflating from member byte "
                                                  : "no cursor (first pass): inflating from member byte ";
            trace.add(0, us(read.restore_ns), start + doujin::timeline::grouped(read.from));
            trace.add(us(read.restore_ns), us(read.fetch_ns),
                      "fetched " + doujin::iec_label(static_cast<double>(fetched)) + " in " + doujin::count_of(requests, "request"));
            trace.add(us(read.restore_ns), us(read.inflate_ns),
                      "inflated " + doujin::iec_label(static_cast<double>(read.target - std::min(read.target, read.from))) +
                          " to member byte " + doujin::timeline::grouped(read.target));
            if (read.wait_ns) trace.add(us(read.restore_ns), us(read.wait_ns), "waited for another reader of this member");
            trace.add(us(elapsed_ns(read.began)), 0, std::string("bytes there for the ") +
                                                         doujin::stats::reader_names[static_cast<std::size_t>(read.reader)] +
                                                         " reader");
            timeline = doujin::timeline::book().keep(std::move(trace), doujin::timeline::Book::Shelf::distant_reads);
        } catch (...) {
        }
        resource_->record_archive_cursor(read.category, read.distance, requests, fetched,
                                         static_cast<doujin::stats::Format>(format_.load(std::memory_order_relaxed)), id,
                                         stages, read.reader, timeline);
    }

    Lane& lane_for(std::uint64_t at, abort_callback& abort, std::optional<DistantRead>* distant = nullptr,
                   doujin::ReadClass klass = doujin::ReadClass::interactive) {
        const auto span = [](const Lane& lane) { return doujin::LaneSpan{lane.kept_first(), lane.ready}; };
        std::array<std::optional<doujin::LaneSpan>, 2> spans;
        for (std::size_t slot = 0; slot < resumed_.size(); ++slot)
            if (resumed_[slot]) spans[slot] = span(*resumed_[slot]);
        auto own = doujin::best_resumed(at, spans);
        const auto choice = doujin::choose_lane(at, span(prefix_), own ? spans[*own] : std::nullopt);
        if (choice != doujin::LaneChoice::resumed) own.reset();
        auto* lane = own ? resumed_[*own].get() : &prefix_;
        if (own) resumed_used_[*own] = ++lane_uses_;
        const bool behind = choice == doujin::LaneChoice::rebuild;  // no lane keeps `at` any more
        // Preserve both the sequential prefix and one recent seek region for other readers.
        if (behind || (api_.supports_checkpoints() && at > lane->ready + block_size)) {
            const doujin::DeflateCheckpoint* point = nullptr;
            std::optional<doujin::DeflateCheckpoint> jump;
            auto tier = doujin::ArchiveCursors::Tier::grid;
            const auto otherwise = behind ? 0 : lane->ready;  // where inflating starts without a cursor
            const auto inflated_before = doujin::archive_cursors().inflated_until(member_key_);
            if (api_.supports_checkpoints()) {
                ++lookup_count_;
                checkpoints_.apply_retention();
                point = checkpoints_.at_or_before(at);
                // The archive cursor cache answers only with a point past the reader's own.
                jump = doujin::archive_cursors().at_or_before(member_key_, at, &tier,
                                                            point ? std::optional(point->output) : std::nullopt);
                if (jump) point = &*jump;
            }
            const bool sticky = jump && tier != doujin::ArchiveCursors::Tier::grid;
            bool restored = false;
            std::uint64_t restore_ns = 0;
            if (behind || (point && point->output > lane->ready + block_size)) {
                // Artwork and tag probes give way: past a few restarts from the start they fail, and playback reads on.
                if (!point && klass == doujin::ReadClass::metadata && !metadata_restarts_.allow().print)
                    throw IoBudgetExceeded("A metadata reader restarted the member's decompressor too often");
                if (!point) {
                    g_inflater_restarts.fetch_add(1, std::memory_order_relaxed);
                    if (klass == doujin::ReadClass::metadata)
                        g_inflater_restarts_metadata.fetch_add(1, std::memory_order_relaxed);
                }
                const auto prior_input = lane->fetched;
                // A reader's rebuilt lane replaces its own, never the lane another reader is on.
                auto& place = resumed_[doujin::lane_to_replace(own, resumed_used_)];
                if (place) resource_->end_stream(place.get());
                const auto restore_began = std::chrono::steady_clock::now();
                place = as_io([&] { return std::make_unique<Lane>(api_, entry_, point, abort); });
                resumed_used_[static_cast<std::size_t>(&place - resumed_.data())] = ++lane_uses_;
                restore_ns = elapsed_ns(restore_began);
                if (point && point->input > prior_input) compressed_advance_.fetch_add(point->input - prior_input);
                ++restore_count_;
                static doujin::log_limit::Limiter restores, restarts;
                if (const auto say = (point ? restores : restarts).allow(); say.print)
                    console::print(((point ? "DoujinStyle: restored DEFLATE checkpoint at member byte " + std::to_string(point->output) +
                                                 ", compressed byte " + std::to_string(point->input)
                                           : "DoujinStyle: re-inflating from the member's start for member byte " +
                                                 std::to_string(at)) +
                                    " | " + doujin::read_class_name(klass) + " reader" + doujin::log_limit::suffix(say)).c_str());
                lane = place.get();
                restored = point != nullptr;
                if (restored && sticky) doujin::timeline::note_sticky_restore();
                if (restored && jump && point->output > otherwise) doujin::archive_cursors().saved(point->output - otherwise);
            }
            // Archive cursor statistics, recorded once the read has its bytes (read_at).
            // Without a cursor: missed when the member was inflated past `at` before, else the first pass.
            const int category = restored ? (sticky ? 0 : 1) : at < inflated_before ? 3 : 2;
            if (distant) {
                *distant = DistantRead{category, at > lane->ready ? at - lane->ready : 0, resource_->range_count(),
                                       resource_->body_bytes()};
                (*distant)->reader = reader_of(klass);
                (*distant)->from = lane->ready;
                (*distant)->target = at;
                (*distant)->restore_ns = restore_ns;
            }
            if (const auto plan = doujin::ArchiveCursors::plan(lane->ready, at); plan && !lane->jump_target)
                lane->jump_target = *plan;
        }
        return *lane;
    }

    void pump(Lane& lane, std::uint64_t end, abort_callback& abort, doujin::DecoderIoBudget* budget,
              bool playback, bool sequential, doujin::ReadClass klass, DistantRead* distant = nullptr) {
        if (lane.input_used == lane.input_size && lane.fetched < entry_.packed_size) {
            // The inflater needs a small compressed input window even for a short decoder read.
            const auto need = end > lane.ready ? end - lane.ready : 0;
            auto input_window = doujin::deflate_input_window(need, playback, sequential, lane.fetched - lane.opened);
            if (klass == doujin::ReadClass::background) input_window = std::min(input_window, doujin::background_window);
            input_window = resource_->sized_window(static_cast<std::size_t>(input_window), klass);
            const auto demand = entry_.size ? static_cast<std::uint64_t>(static_cast<double>(need) *
                                                                         static_cast<double>(entry_.packed_size) /
                                                                         static_cast<double>(entry_.size))
                                            : need;
            if (doujin::stream::reports(RangeObject::stream_settings(), klass, playback, budget != nullptr, demand))
                resource_->stream_reader(&lane, entry_.offset + lane.fetched, lane.fetched - lane.opened, klass,
                                         entry_.offset + entry_.packed_size, demand, input_window);
            const auto available = budget ? budget->compressed_available() : UINT64_MAX;
            if (!available) {
                budget->reject();
                throw IoBudgetExceeded("Decoder startup compressed-input limit reached");
            }
            const auto wanted = static_cast<std::size_t>(std::min({input_window, entry_.packed_size - lane.fetched, available}));
            lane.input.resize(wanted);
            const auto before = g_read_tally;
            const auto fetch_began = std::chrono::steady_clock::now();
            const auto got = resource_->read_at(entry_.offset + lane.fetched, lane.input.data(), wanted, abort,
                                                0, entry_.offset + entry_.packed_size, wanted, klass);
            if (distant) distant->fetch_ns += elapsed_ns(fetch_began);
            tally_.cached += g_read_tally.cached - before.cached;
            tally_.joined += g_read_tally.joined - before.joined;
            tally_.total += g_read_tally.total - before.total;
            tally_.reads += g_read_tally.reads - before.reads;
            if (got != wanted) throw exception_io_data("Short read from compressed ZIP member");
            if (budget) budget->consumed_compressed(wanted);
            lane.fetched += wanted;
            lane.input_size = wanted;
            lane.input_used = 0;
        }
        abort.check();
        const auto output = lane.store.reserve(doujin::MemoryWindow::chunk);  // inflate straight into the window
        const auto next = checkpoints_.next_after(lane.ready);
        // The archive cursor cache's grid: one point a slot of the host's spacing, taken while inflating anyway.
        const auto spacing = doujin::grid_spacing_for(resource_->throughput_estimate(), resource_->first_byte_estimate());
        const auto due = std::min(next, (lane.ready / spacing + 1) * spacing);
        if (api_.supports_checkpoints() && lane.next_checkpoint == 0) {
            if (lane.jump_target && lane.ready + output.size() >= lane.jump_target) lane.next_checkpoint = lane.jump_target;
            else if (due < entry_.size && lane.ready + output.size() >= due) lane.next_checkpoint = due;
        }
        const auto inflate_began = std::chrono::steady_clock::now();
        const auto chunk = as_io([&] {
            return lane.decoder.step(std::span(lane.input).subspan(lane.input_used, lane.input_size - lane.input_used),
                                     output, lane.next_checkpoint != 0);
        });
        if (distant) distant->inflate_ns += elapsed_ns(inflate_began);
        // Publish the output and inflater state together. Cancellation is checked before the next step.
        if (chunk.produced) {
            if (lane.first == 0) head_.inflated(lane.ready, std::span<const unsigned char>(output.data(), chunk.produced));
            lane.store.commit(chunk.produced);
            lane.ready += chunk.produced;
            doujin::archive_cursors().note_inflated(member_key_, lane.ready);
        }
        lane.input_used += chunk.consumed;
        if (lane.next_checkpoint != 0) {
            if (auto point = lane.decoder.checkpoint(lane.next_checkpoint)) {
                if (lane.jump_target && point->output >= lane.jump_target) {
                    // Within the member's last 2 MiB: a tail (metadata at the end); elsewhere a start.
                    const auto tier = point->output + units::mebi{2} >= entry_.size ? doujin::ArchiveCursors::Tier::tail
                                                                                     : doujin::ArchiveCursors::Tier::start;
                    doujin::archive_cursors().remember(member_key_, std::move(*point), tier);
                    lane.jump_target = 0;
                } else {
                    doujin::archive_cursors().remember_grid(member_key_, *point, spacing);
                    checkpoints_.apply_retention();
                    checkpoints_.upsert(std::move(*point));
                }
                lane.next_checkpoint = 0;
            }
        }
    }

    std::shared_ptr<RangeObject> resource_;
    ReadTally tally_{};  // under the member's decompressor lock
    doujin::ZipMember entry_;
    std::string member_key_;  // for the process's jump points
    doujin::DeflateApi api_;
    doujin::CheckpointIndex checkpoints_;
    Lane prefix_;
    // Two readers away from the prefix (playback after a seek, and one other) each keep a lane.
    std::array<std::unique_ptr<Lane>, 2> resumed_;
    std::array<std::uint64_t, 2> resumed_used_{};  // 0: empty
    std::uint64_t lane_uses_ = 0;
    doujin::MemberHead head_{member_head_keep};
    doujin::log_limit::Limiter metadata_restarts_{8, std::chrono::seconds(10)};
    std::uint64_t logged_distant_read_ = 0;
    std::atomic<std::uint8_t> format_{static_cast<std::uint8_t>(doujin::stats::Format::other)};
    std::array<std::atomic<std::uint64_t>, 4> distant_{};  // distant reads by category
    std::mutex about_mutex_;
    std::string track_;  // under about_mutex_
    std::atomic<std::uint64_t> lookup_count_{0}, restore_count_{0}, compressed_advance_{0};
    std::timed_mutex mutex_;
    std::exception_ptr failure_;
    doujin::PlaybackFollow follow_;
};
