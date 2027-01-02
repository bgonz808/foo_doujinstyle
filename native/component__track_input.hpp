#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class TrackInput : public input_stubs {
public:
    void open(file::ptr hint, const char* path, t_input_open_reason reason, abort_callback& abort) {
        if (reason == input_open_info_write) throw exception_tagging_unsupported();
        auto file = std::move(hint);
        input_open_file_helper(file, path, reason, abort);
        std::string fingerprint;
        descriptor_ = read_playback_reference(file, path, abort, &fingerprint);
        fingerprint_ = fingerprint;
        descriptor_file_ = file;
        descriptor_path_ = path;
        if (!fingerprint.empty()) {
            const auto profile = filesystem::g_get_native_path(core_api::get_profile_path());
            metadata_path_ = std::filesystem::path(http_wide(profile.c_str())) /
                L"DoujinStyle" / L"PlaybackMetadata" / (http_wide(fingerprint) + L".bin");
        }
    }

    void get_info(file_info& info, abort_callback& abort) {
        info_with_catalog(info, abort, nullptr);
    }

    void info_with_catalog(file_info& info, abort_callback& abort, std::string* raw_catalog) {
        if (load_playback_metadata(metadata_path_, info, abort)) {
            std::string decoded;
            if (const auto saved = info.meta_get(raw_track_catalog, 0)) decoded = saved;
            info.meta_remove_field(raw_track_catalog);
            if (decoded.empty()) decoded = catalog_id_tag(info);
            fill_release_metadata(info);
            apply_catalog_priority(info, descriptor_, decoded);
            if (raw_catalog) *raw_catalog = std::move(decoded);
            return;
        }
        for (const auto& [key, value] : descriptor_.metadata) info.meta_set(key.c_str(), value.c_str());
        for (const auto& [key, values] : descriptor_.multi_metadata) {
            info.meta_set(key.c_str(), values.front().c_str());
            for (std::size_t index = 1; index < values.size(); ++index)
                info.meta_add(key.c_str(), values[index].c_str());
        }
        for (const auto& [key, value] : descriptor_.technical_text) info.info_set(key.c_str(), value.c_str());
        if (is_release_site(descriptor_.referrer)) info.meta_set("DOUJINSTYLE URL", descriptor_.referrer.c_str());
        else if (!descriptor_.release_id.empty()) info.meta_set("DOUJINSTYLE URL", release_url(descriptor_.release_id).c_str());
        if (!info.meta_exists("TITLE")) info.meta_set("TITLE", descriptor_.filename.c_str());
        for (const auto& [key, value] : descriptor_.technical) {
            if (key == "DURATION_MS") info.set_length(static_cast<double>(value) / 1000.0);
            else if (key == "BITRATE_KBPS") info.info_set_bitrate(static_cast<int>(std::min<std::uint64_t>(value, 1000000)));
            else if (key.ends_with("_BYTES")) info.info_set(key.c_str(), std::to_string(value).c_str());
            else info.info_set_int(key.c_str(), std::min<std::uint64_t>(value, 0x7fffffff));  // NOLINT(bugprone-narrowing-conversions): clamped
        }
        fill_release_metadata(info);
        apply_catalog_priority(info, descriptor_, {});
    }

    t_filestats2 get_stats2(std::uint32_t flags, abort_callback& abort) {
        return descriptor_file_->get_stats2_(flags, abort);
    }

    // Every playback open and seek lands in the start log once: at its first audio, or when it ends
    // without any (owner decision 2026-12-04: cancelled or failed, right-censored).
    TrackInput() = default;
    TrackInput(const TrackInput&) = delete;
    TrackInput& operator=(const TrackInput&) = delete;
    TrackInput(TrackInput&&) = delete;
    TrackInput& operator=(TrackInput&&) = delete;
    ~TrackInput() {
        unfollow_seek(&seek_stage_);
        if (sampling_) PlayingSampler::get().decoder_stopped();
        try {
            release_kept_track();
            finish_unfinished_seek();
            finish_unfinished(start_failed_ ? doujin::stats::Outcome::failed : doujin::stats::Outcome::cancelled);
        } catch (...) {
        }
    }

    void release_kept_track() {
        if (kept_track_.empty()) return;
        kept_tracks().close(kept_track_);
        kept_track_.clear();
    }

    void decode_initialize(unsigned flags, abort_callback& abort) {
        const ReadingTrack reading(descriptor_path_);
        finish_unfinished_seek();
        finish_unfinished(doujin::stats::Outcome::cancelled);
        start_failed_ = false;
        stage_trace_.work->close();
        stage_trace_ = {};
        stage_trace_.began = std::chrono::steady_clock::now();
        const StageScope tracing(&stage_trace_);
        try {
            initialize_decoder(flags, abort);
        } catch (const exception_aborted&) {
            throw;
        } catch (...) {
            start_failed_ = true;
            throw;
        }
    }

    void initialize_decoder(unsigned flags, abort_callback& abort) {
        decode_started_ = PlaybackClock::now();
        seek_trace_.reset();
        decoder_.reset();
        playback_deflate_.reset();
        playback_member_.reset();
        budgeted_source_.reset();
        seek_learning_.reset();
        track_kbps_.reset();
        session_reused_ = start_known_ = link_remembered_ = false;
        decoded_seconds_ = 0;
        start_set_key_.clear();
        start_set_size_ = 0;
        start_set_file_.release();
        if (playback_ && !sampling_) {
            sampling_ = true;
            PlayingSampler::get().decoder_started();
        }
        ranges_at_open_ = 0;
        bytes_at_open_ = 0;
        opened_reads_ = {};
        played_bytes_ = 0;
        storage_ = doujin::stats::Storage::plain;
        budgeted_member_.reset();
        release_kept_track();
        archive_resource_.reset();
        first_audio_ = true;
        trace_bitrate_ = trace_decoder_bitrate.get() && (flags & input_flag_playback) != 0;
        reported_native_live_ = false;
        last_reported_bitrate_ = 0;
        sampled_legacy_info_ = false;
        legacy_live_baseline_.reset();
        legacy_live_info_.reset();
        have_legacy_live_baseline_ = false;
        playback_ = (flags & input_flag_playback) != 0;
        metadata_pending_ = playback_ || g_heal_metadata;
        start_pending_ = playback_;
        if (playback_) doujin::host_trace::emit("component.track.open.begin");
        file::ptr source;
        std::string path = descriptor_.filename;
        if (descriptor_.member.empty()) {
            playback_stage("direct audio open", [&] { filesystem::g_open_read(source, descriptor_.url.c_str(), abort); });
        } else {
            auto locator = doujin::encode_hex(descriptor_.url);
            if (!descriptor_.referrer.empty()) locator += "." + doujin::encode_hex(descriptor_.referrer);
            playback_stage("ZIP member open", [&] {
                archive_resource_ = shared_range_object(descriptor_.url, descriptor_.referrer, abort,
                                                        member_opening(descriptor_), playback_,
                                                        &session_reused_, &link_remembered_);
                ranges_at_open_ = static_cast<unsigned>(
                    doujin::stats::counted_from(session_reused_, archive_resource_->range_count()));
                bytes_at_open_ = doujin::stats::counted_from(session_reused_, archive_resource_->body_bytes());
                const auto& resource = archive_resource_;
                // Containers without a central directory (RAR) carry the stored member's data location.
                const auto entry = descriptor_.member_data
                    ? doujin::member_from_data(*descriptor_.member_data, resource->size(), descriptor_.member_coding)
                    : locate_member(*resource, descriptor_.member, abort, descriptor_.zip_locator, descriptor_.member_at);
                if (!entry && (descriptor_.zip_locator || descriptor_.member_data))
                    throw exception_io_data("Archive member locator no longer matches the archive. Reindex the release.");
                const auto* packed = entry ? doujin::packing::of(entry->method) : nullptr;
                const bool streaming = entry && doujin::packing::readable(entry->method, host_deflate_api() != nullptr);
                played_bytes_ = entry ? entry->size : 0;
                if (entry) {
                    locator += "~" + doujin::encode_hex(descriptor_.member);
                    if (descriptor_.zip_locator) locator += "!" + doujin::format_zip_locator(*descriptor_.zip_locator);
                    else if (descriptor_.member_data)
                        locator += "@" + doujin::format_member_place({*descriptor_.member_data, descriptor_.member_coding});
                    const auto detail = streaming ? std::string(packed->name)
                                                  : std::string("member only (host reader fallback)");
                    console::print((std::string("DoujinStyle: ZIP ") + detail +
                                    " (" + std::to_string(entry->packed_size) + " of " +
                                    std::to_string(resource->size()) + " archive bytes)").c_str());
                    if (playback_) {  // its fetched bytes stay while it is open (open_tracks.hpp)
                        kept_track_ = descriptor_.url + "\n" + std::to_string(entry->offset);
                        kept_tracks().open(kept_track_, archive_resource_, entry->offset, entry->packed_size);
                    }
                } else {
                    console::print("DoujinStyle: ZIP layout requires the standard archive reader");
                }
                if (streaming) {
                    start_set_key_ = start_set_key(descriptor_.url, descriptor_.member, entry->size, entry->crc);
                    start_set_size_ = entry->size;
                    path = std::string(member_prefix) + locator + "/" + descriptor_.filename;
                    if (packed->kind == doujin::packing::Kind::deflate && playback_)
                        playback_member_ = shared_deflated_member(resource, *entry, abort);
                    if (playback_member_) playback_member_->describe(member_format_, descriptor_path_);
                    // Bounded decoder startup for every audio format and member storage. CUE tracks
                    // are excluded: their track-start seek is deliberate and bounded by seek points.
                    const auto storage = packed->startup;
                    storage_ = descriptor_.container == "rar"    ? doujin::stats::Storage::rar
                               : descriptor_.container == "file" ? doujin::stats::Storage::plain
                                                                 : packed->stats;
                    {
                        member_format_ = stats_format();
                        archive_resource_->stats_context(storage_, member_format_);
                    }
                    if (metadata_pending_ && !descriptor_.track_frames &&
                        (!packed->decoded || playback_member_) &&
                        doujin::startup_budget_needed(storage, entry->packed_size)) {
                        if (playback_member_) (void)sniff_member(abort);  // logs a content/name conflict
                        budgeted_member_ = *entry;
                        budgeted_path_ = path;
                        budgeted_flags_ = flags;
                        return;
                    }
                    if (playback_member_) {
                        playback_deflate_ = fb2k::service_new<DeflateCursor>(playback_member_);
                        source = playback_deflate_;
                    } else if (packed->exact_ranges && descriptor_.track_frames) {
                        // Playback heals the reference library: the image's map goes to the catalog,
                        // keyed by this reference's URL and MEMBER and this member's identity.
                        SeekMapSaved heal;
                        if (playback_ && !descriptor_.release_id.empty())
                            heal = [release = descriptor_.release_id, url = descriptor_.url,
                                    member = descriptor_.member, crc = entry->crc,
                                    size = entry->size](const std::filesystem::path& map, std::size_t points) {
                                fb2k::inMainThread([=] {
                                    doujin_heal_seek_map(release, map.wstring(), url, member, crc, size, points);
                                });
                            };
                        auto overlay = cue_seek_overlay(*resource, *entry, descriptor_.url + "\n" +
                            std::to_string(entry->offset) + ":" + std::to_string(entry->size) + ":" +
                            std::to_string(entry->crc), *descriptor_.track_frames, abort,
                            doujin::read_class(reader_role(), 0), playback_ ? &seek_learning_ : nullptr,
                            &track_kbps_, heal, &start_known_);
                        RangeCursor::Observer observer;
                        if (seek_learning_)
                            observer = [learning = seek_learning_](std::uint64_t at, std::span<const std::uint8_t> bytes) {
                                learning->observe(at, bytes);
                            };
                        source = fb2k::service_new<RangeCursor>(resource, entry->offset, entry->size,
                                                               doujin::SingleMemberZip{}, std::move(overlay),
                                                               reader_role(), std::move(observer));
                    } else {
                        source = open_member_cursor(resource, *entry, abort, reader_role());
                        describe_deflated_member(resource, *entry, member_format_, descriptor_path_);
                    }
                } else {
                    // Counted apart: foobar2000's archive unpacker (foo_unpack) unpacks this member, whole, before any audio.
                    storage_ = doujin::stats::Storage::host_reader;
                    member_format_ = stats_format();
                    archive_resource_->stats_context(storage_, member_format_);
                    console::print(("DoujinStyle: no reader for this member's packing (ZIP method " +
                                    (entry ? std::to_string(entry->method) : std::string("unknown")) +
                                    "); foobar2000's archive unpacker (foo_unpack) unpacks it").c_str());
                    const auto outer = std::string(archive_prefix) + locator + std::string(zip_container.outer_suffix);
                    pfc::string8 member_path;
                    archive_impl::g_make_unpack_path(member_path, outer.c_str(), descriptor_.member.c_str(),
                                                     std::string(zip_container.unpack_type).c_str());
                    path = member_path.c_str();
                    filesystem::g_open_read(source, path.c_str(), abort);
                }
                resource->report("ZIP member ready");
                if (playback_) doujin::host_trace::emit("component.archive.member.ready");
            });
        }
        if (playback_) doujin::host_trace::emit("component.track.open.end");
        if (budgeted_member_) {
            if (playback_) doujin::host_trace::emit("component.decoder.initialize.begin");
            open_decoder_from(doujin::StartupMode::bounded, abort);
            if (playback_) doujin::host_trace::emit("component.decoder.initialize.end");
            return;
        }
        input_decoder::ptr decoder;
        if (archive_resource_) archive_resource_->report("opening decoder");
        const auto decoder_open_at = PlaybackClock::now();
        if (metadata_pending_ && archive_resource_) {
            try {
                if (const auto buffering = foobar2000_io::read_ahead_tools::tryGet()) {
                    auto buffered = source;
                    buffering->open_file_helper(buffered, path.c_str(), abort);
                    if (buffered.is_valid()) source = std::move(buffered);
                    console::print("DoujinStyle: playback buffering delegated to foobar2000");
                }
            } catch (const exception_aborted&) {
                throw;
            } catch (...) {
                console::print("DoujinStyle: archive playback read-ahead unavailable");
            }
        }
        read_through_start_sets(source, abort);
        playback_stage("audio decoder open", [&] {
            input_entry::g_open_for_decoding(decoder, source, path.c_str(), abort, true);
        });
        if (decoder->get_subsong_count() == 0) throw exception_io_data("Remote audio contains no playable tracks");
        decoder_subsong_ = decoder->get_subsong(0);
        const auto decoder_init_at = PlaybackClock::now();
        if (playback_) doujin::host_trace::emit("component.decoder.initialize.begin");
        playback_stage("decoder initialization", [&] { decoder->initialize(decoder_subsong_, flags, abort); });
        if (playback_) doujin::host_trace::emit("component.decoder.initialize.end");
        if (metadata_pending_) {
            const auto decoder_ready_at = PlaybackClock::now();
            console::print(("DoujinStyle: playback setup | source open " +
                            elapsed_text(decode_started_, decoder_open_at) +
                            " | decoder open " + elapsed_text(decoder_open_at, decoder_init_at) +
                            " | decoder initialize " +
                            elapsed_text(decoder_init_at, decoder_ready_at)).c_str());
        }
        if (archive_resource_) archive_resource_->report("decoder ready");
        decoder_ = decoder;
        range_ = doujin::track_range::Window(descriptor_.track_frames);
        if (descriptor_.track_frames && descriptor_.track_frames->start)
            playback_stage("CUE track start", [&] { decoder_->seek(range_.start_seconds(), abort); });
        if (trace_bitrate_) {
            try {
                t_int32 rate = 0;
                config_object::g_get_data_int32(standard_config_objects::int32_dynamic_bitrate_display_rate, rate);
                console::print(("DoujinStyle: foobar2000 VBR updates/sec = " + std::to_string(rate)).c_str());
            } catch (const std::exception&) {
                console::print("DoujinStyle: VBR update-rate readback unavailable");
            }
        }
    }

    bool decode_run(audio_chunk& chunk, abort_callback& abort) {
        const ReadingTrack reading(descriptor_path_);
        const StageScope tracing(start_pending_ ? &stage_trace_ : seek_trace_ ? &seek_stage_ : nullptr);
        // Steady playback: a decode that waited on the network is a buffer headroom sample.
        const bool steady = playback_ && !start_pending_;
        const auto decoded_before = decoded_seconds_;
        g_decode_effort = 0;
        const auto began = std::chrono::steady_clock::now();
        try {
            const bool more = run_decoder(chunk, abort);
            if (more) decoded_seconds_ += chunk.get_duration();
            if (more && start_set_file_.is_valid() && (runway_seconds_ += chunk.get_duration()) >= start_runway_seconds) {
                start_set_file_->stop_learning();
                start_set_file_.release();
                request_prewarm();
            }
            if (steady && g_decode_effort > 0) record_headroom(decoded_before, std::chrono::steady_clock::now() - began);
            return more;
        } catch (const exception_aborted&) {
            throw;
        } catch (...) {
            if (start_pending_) start_failed_ = true;
            throw;
        }
    }

    bool run_decoder(audio_chunk& chunk, abort_callback& abort) {
        if (range_.ended()) return false;
        auto run = [&] {
            const auto result = playback_stage("audio decode", [&] { return decoder_->run(chunk, abort); });
            if (first_audio_ && budgeted_source_.is_valid() && budgeted_source_->rejected())
                throw IoBudgetExceeded("Decoder startup reached its probe limit");
            return result;
        };
        bool result = false;
        for (;;) {
            try { result = run(); break; }
            catch (const exception_aborted&) { throw; }
            catch (...) {
                if (!first_audio_ || !budgeted_source_.is_valid() || !budgeted_source_->rejected()) throw;
                const auto next = doujin::next_startup_mode(startup_mode_);
                if (!next) throw;
                open_decoder_from(*next, abort);
            }
        }
        if (result) sampled_legacy_info_ = false;
        if (result) {
            // CUE track window: truncate the chunk that crosses the track end, then end the stream.
            const auto count = chunk.get_sample_count();
            const auto kept = range_.keep(count, chunk.get_sample_rate());
            if (kept == 0 && range_.ended()) return false;
            if (kept < count) chunk.set_sample_count(static_cast<t_size>(kept));
        }
        if (seek_trace_) {
            if (result && chunk.get_sample_count() != 0) {
                if (playback_) doujin::host_trace::emit("component.decoder.seek.first_pcm", chunk.get_sample_count());
                const auto [started, seconds, bytes, ranges, before] = *seek_trace_;
                const auto after = playback_member_ ? playback_member_->restores() : DeflatedMember::Restores{};
                const auto restored = after.count - before.count;
                const auto advanced = after.compressed_advance - before.compressed_advance;
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(PlaybackClock::now() - started).count();
                doujin::archive_playback_stats.seek(static_cast<std::uint64_t>(ms), bool(playback_member_),
                                                    after.queries > before.queries, restored != 0, advanced);
                if (playback_) {
                    // Start log: a seek served from cache, or one a checkpoint restore made direct.
                    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(PlaybackClock::now() - started).count();
                    const bool cached = archive_resource_ && archive_resource_->range_count() == ranges;
                    unfollow_seek(&seek_stage_);
                    seek_stage_.work->close();
                    record_start(static_cast<std::uint64_t>(us), doujin::stats::prior_of(cached, restored != 0, true),
                                 doujin::stats::Kind::seek, doujin::stats::Outcome::completed, ranges, bytes);
                    if (playback_member_) {  // Seek by cursor: what its distant read started from, if it had one
                        int category = 4;
                        for (const int which : {0, 1, 3, 2})
                            if (after.distant[static_cast<std::size_t>(which)] > before.distant[static_cast<std::size_t>(which)]) {
                                category = which;
                                break;
                            }
                        record_start(static_cast<std::uint64_t>(us), static_cast<doujin::stats::Prior>(category),
                                     doujin::stats::Kind::seek_cursor, doujin::stats::Outcome::completed, ranges, bytes);
                    }
                }
                console::print(("DoujinStyle: seek to first decoded audio | target " + doujin::trace_duration(seconds) +
                                " | " + elapsed_text(started) +
                                " | " + std::to_string(archive_resource_->body_bytes() - bytes) +
                                " archive response bytes in " + std::to_string(archive_resource_->range_count() - ranges) +
                                " ranges | " + std::to_string(restored) + " checkpoint restores | " +
                                std::to_string(advanced) + " compressed member bytes bypassed").c_str());
                seek_trace_.reset();
            } else if (!result) {
                seek_trace_.reset();
            }
        }
        if (first_audio_ && result && chunk.get_sample_count() != 0) {
            if (playback_) doujin::host_trace::emit("component.decoder.first_pcm", chunk.get_sample_count());
            first_audio_ = false;
            start_pending_ = false;  // recorded below as completed
            stage_trace_.work->close();
            record_start_cache();
            if (playback_deflate_.is_valid()) playback_deflate_->start_coalescing();
            if (budgeted_source_.is_valid()) budgeted_source_->permit_playback_reads();
            if (archive_resource_ && metadata_pending_) archive_resource_->report("first decoded audio");
            bool familiar = false;
            if (archive_resource_ && playback_) {
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(PlaybackClock::now() - decode_started_).count();
                std::error_code error;
                const auto saved_metadata = std::filesystem::is_regular_file(metadata_path_, error);
                familiar = doujin::archive_playback_stats.start(
                    fingerprint_.empty() ? descriptor_path_ : fingerprint_, saved_metadata, static_cast<std::uint64_t>(ms));
                console::print((std::string("DoujinStyle: archive startup | ") + (familiar ? "familiar" : "new") +
                                " reference | " + elapsed_text(decode_started_) + " to first decoded audio").c_str());
            }
            if (playback_) {
                // Start log (start_stats.hpp): a CUE track's start is known when no search was
                // needed; a whole file's when its reference is familiar (metadata already saved).
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(PlaybackClock::now() - decode_started_).count();
                const bool cached = archive_resource_ && archive_resource_->range_count() == ranges_at_open_;
                const bool known = descriptor_.track_frames ? start_known_ : familiar;
                record_start(static_cast<std::uint64_t>(us), doujin::stats::prior_of(cached, known, session_reused_),
                             descriptor_.track_frames ? doujin::stats::Kind::cue_track : doujin::stats::Kind::file_start,
                             doujin::stats::Outcome::completed, ranges_at_open_, bytes_at_open_);
            }
            if (playback_)
                console::print(("DoujinStyle: decode start to first audio " +
                                elapsed_text(decode_started_)).c_str());
            if (playback_ && !descriptor_.release_id.empty())
                fb2k::inMainThread([id = descriptor_.release_id] { doujin_lookup_on_playback(id); });
        } else if (!first_audio_ && metadata_pending_) {
            metadata_pending_ = false;
            if (budgeted_source_.is_valid()) {
                // The metadata query runs under a fresh allowance: a cheap tail read (stored
                // member) succeeds; a deep scan is refused and the query skipped.
                budgeted_source_->arm_metadata_query();
                publish_metadata(decoder_, decoder_subsong_, abort);
                if (budgeted_source_->rejected())
                    console::print("DoujinStyle: decoder metadata query skipped (beyond the startup limit)");
                budgeted_source_->permit_playback_reads();
                try { budgeted_source_->install_buffering(abort); }
                catch (const exception_aborted&) { throw; }
                catch (...) { console::print("DoujinStyle: bounded decoder read-ahead unavailable"); }
            } else {
                publish_metadata(decoder_, decoder_subsong_, abort);
            }
        }
        return result;
    }
    // The release's other tracks in this archive, predicted from this start's learned start set (Prewarm).
    void request_prewarm() {
        if (!archive_resource_ || start_set_key_.empty() || !start_set_size_ || descriptor_.release_id.empty()) return;
        pfc::string8 native;
        if (!filesystem::g_get_native_path(descriptor_path_.c_str(), native)) return;
        Prewarm::get().request({archive_resource_,
                                std::filesystem::path(reinterpret_cast<const char8_t*>(native.c_str())).parent_path(),
                                descriptor_.release_id, descriptor_.url, descriptor_.member,
                                doujin::start_sets().extents(start_set_key_), start_set_size_});
    }

    // Start cache statistics: this start's time to first audio by how much of its reads the start cache served.
    void record_start_cache() {
        if (!start_set_file_.is_valid()) return;
        const auto served = start_set_file_->served(), below = start_set_file_->below();
        g_start_cache_counts[served && !below ? 0 : served ? 1 : 2].fetch_add(1, std::memory_order_relaxed);
        record_read(doujin::stats::Kind::prewarm_used, !served ? 2 : start_held_.played ? 1 : start_held_.warmed ? 0 : 2,
                    PlaybackClock::now() - decode_started_, host_of(descriptor_.url), storage_,
                    stats_format(),
                    doujin::stats::Outcome::completed, served);
        record_read(doujin::stats::Kind::start_cache, served && !below ? 0 : served ? 1 : 2,
                    PlaybackClock::now() - decode_started_, host_of(descriptor_.url), storage_,
                    stats_format(),
                    doujin::stats::Outcome::completed, served);
    }

    // During playback, the decoder reads its file through the start sets (StartSetFile).
    void read_through_start_sets(file::ptr& source, abort_callback& abort) {
        if (!playback_) return;
        const auto size = source->get_size(abort);
        auto key = start_set_key_.empty() ? descriptor_.url + "\n" + descriptor_.member + "\n" + std::to_string(size)
                                          : start_set_key_;
        start_held_ = doujin::start_sets().held(key);
        start_set_file_ = fb2k::service_new<StartSetFile>(source, std::move(key), size == filesize_invalid ? UINT64_MAX : size,
                                                          descriptor_path_);
        source = start_set_file_;
        runway_seconds_ = 0;
    }

    void decode_seek(double seconds, abort_callback& abort) {
        const ReadingTrack reading(descriptor_path_);
        decoded_seconds_ = seconds;
        if (!first_audio_ && start_set_file_.is_valid()) {  // the listener's seek, not part of a start
            start_set_file_->stop_learning();
            start_set_file_.release();
        }
        if (budgeted_source_.is_valid() && budgeted_source_->can_seek()) budgeted_source_->permit_playback_reads();
        finish_unfinished_seek();
        seek_trace_.reset();
        unfollow_seek(&seek_stage_);
        seek_stage_.work->close();
        seek_stage_ = {};
        seek_stage_.began = std::chrono::steady_clock::now();
        if (playback_ && archive_resource_) follow_seek(&seek_stage_);  // what the read-ahead thread fetches for it
        const StageScope tracing(playback_ && archive_resource_ ? &seek_stage_ : nullptr);
        const auto started = PlaybackClock::now();
        if (playback_) doujin::host_trace::emit("component.decoder.seek.begin");
        const auto bytes = archive_resource_ ? archive_resource_->body_bytes() : 0;
        const auto ranges = archive_resource_ ? archive_resource_->range_count() : 0;
        seek_reads_ = {};
        const auto restores = playback_member_ ? playback_member_->restores() : DeflatedMember::Restores{};
        playback_stage("audio seek", [&] { decoder_->seek(range_.seek_target(seconds), abort); });
        range_.on_seek(seconds);
        sampled_legacy_info_ = false;
        legacy_live_info_.copy(legacy_live_baseline_);
        if (playback_ && archive_resource_) seek_trace_ = SeekTrace{started, seconds, bytes, ranges, restores};
    }
    bool decode_can_seek() { return (!budgeted_source_.is_valid() || budgeted_source_->can_seek()) && decoder_->can_seek(); }
    bool decode_get_dynamic_info(file_info& info, double& delta) {
        if (sampled_legacy_info_) return false;
        sampled_legacy_info_ = true;
        const auto changed = decoder_->get_dynamic_info(info, delta);
        if (changed && trace_bitrate_) {
            const auto bitrate = info.info_get_bitrate_vbr();
            if (bitrate > 0 && bitrate != last_reported_bitrate_) {
                last_reported_bitrate_ = bitrate;
                console::print(("DoujinStyle: decoder reported " + std::to_string(bitrate) + " kbps (legacy VBR)").c_str());
            }
        }
        return changed;
    }
    bool decode_get_dynamic_info_track(file_info& info, double& delta) { return decoder_->get_dynamic_info_track(info, delta); }
    void decode_poll_live_info(pfc::list_base_t<input_live_info_t>& info, abort_callback& abort) {
        input_decoder_v5::ptr live;
        if (!(live &= decoder_)) {
            // The host may call both callbacks after one chunk. Sample the inner legacy callback once.
            abort.check();
            if (sampled_legacy_info_) return;
            if (!have_legacy_live_baseline_) {
                get_info(legacy_live_baseline_, abort);
                legacy_live_info_.copy(legacy_live_baseline_);
                have_legacy_live_baseline_ = true;
            }
            double delta = 0;
            if (decode_get_dynamic_info(legacy_live_info_, delta)) {
                auto apply = fb2k::service_base_new<LegacyInfoDelta>(legacy_live_baseline_, legacy_live_info_);
                info.add_item({.payload = std::move(apply), .scope = input_live_info_t::scope_info, .deltaTime = delta});
            }
            return;
        }
        live->poll_live_info(info, abort);
        if (!trace_bitrate_ || reported_native_live_) return;
        for (const auto& event : info) {
            if (event.scope == input_live_info_t::scope_info) {
                reported_native_live_ = true;
                console::print("DoujinStyle: forwarded a 2.25 decoder live technical update");
                break;
            }
        }
    }
    void decode_on_idle(abort_callback& abort) { decoder_->on_idle(abort); }
    void retag(const file_info&, abort_callback&) { throw exception_tagging_unsupported(); }
    void remove_tags(abort_callback&) { throw exception_tagging_unsupported(); }

    static bool g_is_our_content_type(const char*) { return false; }
    static bool g_is_our_path(const char*, const char* extension) { return stricmp_utf8(extension, "djt") == 0; }
    static GUID g_get_guid() { return track_input_id; }
    static const char* g_get_name() { return "DoujinStyle track reference"; }

private:
    // Content kind of the selected member from its first bytes (the decoder reads them next anyway).
    doujin::content::Sniffed sniff_member(abort_callback& abort) {
        std::string prefix;
        if (playback_member_) {
            prefix.resize(static_cast<std::size_t>(std::min<std::uint64_t>(playback_member_->size(), 4096)));
            prefix.resize(playback_member_->read_at(0, prefix.data(), prefix.size(), abort));
        }
        const auto sniffed = doujin::content::sniff(prefix, descriptor_.filename);
        if (sniffed.extension_conflict())
            console::print(("DoujinStyle: member content is " + std::string(doujin::content::name(sniffed.kind)) +
                            " but its name suggests " + std::string(doujin::content::name(sniffed.extension_kind))).c_str());
        return sniffed;
    }

    // Opens the decoder at `mode`, escalating (sequential, then unbounded) while the budget trips.
    void open_decoder_from(doujin::StartupMode mode, abort_callback& abort) {
        for (std::optional<doujin::StartupMode> step = mode; step; step = doujin::next_startup_mode(*step)) {
            try {
                open_decoder_with_policy(*step, abort);
                return;
            } catch (const exception_aborted&) {
                throw;
            } catch (...) {
                if (*step == doujin::StartupMode::unbounded || !budgeted_source_.is_valid() ||
                    !budgeted_source_->rejected()) throw;
            }
        }
    }

    void open_decoder_with_policy(doujin::StartupMode mode, abort_callback& abort) {
        decoder_.reset();
        startup_mode_ = mode;
        file::ptr source;
        if (mode == doujin::StartupMode::unbounded) {
            // Every format's ordinary open: the bounded attempts' bytes stay in the shared cache.
            budgeted_source_.reset();
            console::print("DoujinStyle: decoder startup exceeded its limit as a stream too; opening unbounded");
            if (playback_member_) {
                playback_deflate_ = fb2k::service_new<DeflateCursor>(playback_member_);
                source = playback_deflate_;
            } else {
                source = open_member_cursor(archive_resource_, *budgeted_member_, abort);  // NOLINT(bugprone-unchecked-optional-access): set before a budgeted start
                describe_deflated_member(archive_resource_, *budgeted_member_, member_format_, descriptor_path_);  // NOLINT(bugprone-unchecked-optional-access): set before a budgeted start
            }
        } else {
            const bool seekable = mode == doujin::StartupMode::bounded;
            budgeted_source_ = fb2k::service_new<BudgetedMemberFile>(archive_resource_, *budgeted_member_,  // NOLINT(bugprone-unchecked-optional-access): set before a budgeted start
                                                                     playback_member_, seekable);
            source = budgeted_source_;
            console::print(seekable ? "DoujinStyle: bounded decoder startup" :
                "DoujinStyle: decoder startup probe exceeded its limit; retrying as a sequential stream");
        }
        const bool seekable = mode != doujin::StartupMode::sequential;
        input_decoder::ptr decoder;
        read_through_start_sets(source, abort);
        playback_stage("audio decoder open", [&] {
            input_entry::g_open_for_decoding(decoder, source, budgeted_path_.c_str(), abort, true);
        });
        if (!decoder->get_subsong_count()) throw exception_io_data("Remote audio contains no playable track");
        decoder_subsong_ = decoder->get_subsong(0);
        playback_stage("decoder initialization", [&] {
            decoder->initialize(decoder_subsong_, budgeted_flags_ | (seekable ? 0u : input_flag_no_seeking), abort);
        });
        if (budgeted_source_.is_valid() && budgeted_source_->rejected())
            throw IoBudgetExceeded("Decoder startup reached its probe limit");
        decoder_ = std::move(decoder);
    }

    void publish_metadata(const input_decoder::ptr& decoder, unsigned subsong, abort_callback& abort) {
        try {
            file_info_impl actual;
            decoder->get_info(subsong, actual, abort);
            file_info_impl combined;
            std::string previous_catalog;
            info_with_catalog(combined, abort, &previous_catalog);
            stream_writer_buffer_simple prior;
            combined.to_stream(&prior, abort);
            fill_release_metadata(actual);
            std::string decoded_catalog;
            if (const auto value = actual.meta_get("CATALOGNUMBER", 0)) decoded_catalog = value;
            if (const auto events = actual.meta_find("RELEASE EVENT"); events != static_cast<t_size>(pfc_infinite))
                for (t_size index = 0; index < actual.meta_enum_value_count(events); ++index)
                    append_release_event(combined, doujin::release_event_from_tag(actual.meta_enum_value(events, index)));
            for (t_size field = 0; field < actual.meta_get_count(); ++field) {
                const auto name = actual.meta_enum_name(field);
                if (stricmp_utf8(name, "DOUJINSTYLE URL") == 0) continue;
                if (stricmp_utf8(name, raw_track_catalog) == 0) continue;
                if (stricmp_utf8(name, "DOUJINSTYLE DATE ADDED") == 0 ||
                    stricmp_utf8(name, "DOUJINSTYLE TAG") == 0 ||
                    stricmp_utf8(name, "RELEASE GENRE") == 0 || stricmp_utf8(name, "RELEASE EVENT") == 0 ||
                    stricmp_utf8(name, "BANGUMI URL") == 0 || stricmp_utf8(name, "DATE SOURCE") == 0) continue;
                if (stricmp_utf8(name, "RELEASE YEAR") == 0 && combined.meta_exists("DATE")) continue;
                if (descriptor_.track_frames && (stricmp_utf8(name, "TITLE") == 0 || stricmp_utf8(name, "ARTIST") == 0 ||
                    stricmp_utf8(name, "TRACKNUMBER") == 0 || stricmp_utf8(name, "TOTALTRACKS") == 0 ||
                    stricmp_utf8(name, "DISCNUMBER") == 0 || stricmp_utf8(name, "TOTALDISCS") == 0 ||
                    stricmp_utf8(name, "ISRC") == 0 || stricmp_utf8(name, "COMPOSER") == 0)) continue;
                const auto destination = stricmp_utf8(name, "ALBUMARTIST") == 0 ? "ALBUM ARTIST" : name;
                const auto count = actual.meta_enum_value_count(field);
                if (!count || !*actual.meta_enum_value(field, 0)) continue;
                combined.meta_set(destination, actual.meta_enum_value(field, 0));
                if (stricmp_utf8(name, "DATE") == 0) combined.meta_set("DATE SOURCE", "Embedded");
                for (t_size value = 1; value < count; ++value)
                    combined.meta_add(destination, actual.meta_enum_value(field, value));
            }
            for (t_size field = 0; field < actual.info_get_count(); ++field)
                combined.info_set(actual.info_enum_name(field), actual.info_enum_value(field));
            if (actual.get_length() > 0 && !descriptor_.track_frames) combined.set_length(actual.get_length());
            // CUE tracks: the decoder reports the whole image's average; use the track's own once known.
            if (descriptor_.track_frames && track_kbps_) {
                combined.info_set_bitrate(*track_kbps_);
                combined.info_set("BITRATE_SOURCE", "track");
            }
            auto replaygain = combined.get_replaygain();
            replaygain.overwrite(actual.get_replaygain());
            combined.set_replaygain(replaygain);
            apply_catalog_priority(combined, descriptor_, decoded_catalog);
            stream_writer_buffer_simple snapshot;
            combined.to_stream(&snapshot, abort);
            const auto equal = [&](const stream_writer_buffer_simple& candidate) {
                return snapshot.m_buffer.get_size() == candidate.m_buffer.get_size() &&
                    std::memcmp(snapshot.m_buffer.get_ptr(), candidate.m_buffer.get_ptr(),
                                snapshot.m_buffer.get_size()) == 0;
            };
            pfc::string8 canonical;
            filesystem::g_get_canonical_path(descriptor_path_.c_str(), canonical);
            const auto item = metadb::get()->handle_create(canonical.c_str(), 0);
            file_info_impl indexed;
            if (item->get_info(indexed)) {
                stream_writer_buffer_simple current;
                indexed.to_stream(&current, abort);
                if (equal(current) && equal(prior) && decoded_catalog == previous_catalog) return;
            }
            if (!equal(prior) || decoded_catalog != previous_catalog) {
                if (descriptor_.has_catalog_sources && !decoded_catalog.empty())
                    combined.meta_set(raw_track_catalog, decoded_catalog.c_str());
                stream_writer_buffer_simple persisted;
                combined.to_stream(&persisted, abort);
                combined.meta_remove_field(raw_track_catalog);
                if (!save_playback_metadata(metadata_path_, persisted))
                    console::print("DoujinStyle: could not persist decoder metadata to the profile cache");
            }
            const auto original_stats = descriptor_file_->get_stats(abort);
            t_filestats current_stats;
            bool writable = false;
            filesystem::g_get_stats(canonical.c_str(), current_stats, writable, abort);
            if (original_stats.m_timestamp != current_stats.m_timestamp ||
                original_stats.m_size != current_stats.m_size) return;
            const auto hints = metadb_hint_list_v3::create();
            hints->add_hint_forced(item, combined, original_stats, true);
            fb2k::inMainThread([hints] {
                hints->on_done();
                console::print("DoujinStyle: decoder metadata applied to the media database");
            });
        } catch (const exception_aborted&) {
            throw;
        } catch (...) {
            console::print("DoujinStyle: decoder metadata update failed");
        }
    }

    doujin::Descriptor descriptor_;
    std::string descriptor_path_;
    std::string fingerprint_;
    std::filesystem::path metadata_path_;
    file::ptr descriptor_file_;
    input_decoder::ptr decoder_;
    std::shared_ptr<RangeObject> archive_resource_;
    PlaybackClock::time_point decode_started_;
    // What this thread had read, not already held, when a start or seek began: its own reads are on its thread.
    struct ReadMark {
        std::uint64_t read = g_read_tally.total - g_read_tally.cached;
        std::thread::id thread = std::this_thread::get_id();
        std::optional<std::uint64_t> since() const {
            if (thread != std::this_thread::get_id()) return std::nullopt;
            return g_read_tally.total - g_read_tally.cached - read;
        }
    };
    ReadMark opened_reads_, seek_reads_;
    struct SeekTrace {
        PlaybackClock::time_point started;
        double seconds;
        std::uint64_t bytes;
        unsigned ranges;
        DeflatedMember::Restores restores;
    };
    std::optional<SeekTrace> seek_trace_;
    unsigned decoder_subsong_ = 0;
    std::optional<doujin::ZipMember> budgeted_member_;
    std::shared_ptr<DeflatedMember> playback_member_;
    service_ptr_t<DeflateCursor> playback_deflate_;
    service_ptr_t<BudgetedMemberFile> budgeted_source_;
    doujin::StartupMode startup_mode_ = doujin::StartupMode::bounded;
    std::string budgeted_path_;
    unsigned budgeted_flags_ = 0;
    bool first_audio_ = true, metadata_pending_ = false, playback_ = false;
    doujin::track_range::Window range_{std::nullopt};  // CUE track window (whole member when absent)
    std::shared_ptr<SeekLearning> seek_learning_;  // saved into the image's seek map when released
    std::optional<std::uint32_t> track_kbps_;      // CUE track's own average bitrate, when resolved
    // One start or seek in the session's start log, with this reference's host, storage, format and
    // track, and the archive requests and bytes it took since `ranges_before` / `bytes_before`.
    void record_start(std::uint64_t us, doujin::stats::Prior prior, doujin::stats::Kind kind,
                      doujin::stats::Outcome outcome, unsigned ranges_before, std::uint64_t bytes_before) const {
        const auto track = doujin::start_log.track(descriptor_path_);  // the list looks up the rest
        const auto requests = archive_resource_ ? archive_resource_->range_count() - ranges_before : 0U;
        const auto bytes = archive_resource_ ? archive_resource_->body_bytes() - bytes_before : 0;
        const auto host = mediafire_share(descriptor_.url) ? doujin::stats::Host::mediafire
                        : mega_share(descriptor_.url)      ? doujin::stats::Host::mega
                                                           : doujin::stats::Host::direct;
        doujin::stats::Start start{us, prior, host, storage_,
                                   stats_format(),
                                   kind, outcome, 0, track, requests, bytes};
        const bool sought = kind == doujin::stats::Kind::seek || kind == doujin::stats::Kind::seek_cursor;
        if (const auto used = archive_resource_ ? (sought ? seek_reads_ : opened_reads_).since() : std::nullopt)
            start.used(*used);
        // A CUE track is a stretch of its image, whose own size is not known here: its share is not judged.
        start.unit(descriptor_.track_frames ? 0 : played_bytes_);
        // What the link explains of it, beside what it took: a start on a session it did not find open began on a
        // new connection.
        if (archive_resource_ && requests) {
            const bool fresh = kind != doujin::stats::Kind::seek && !session_reused_;
            if (const auto seconds = archive_resource_->explained_seconds(fresh, requests, bytes))
                start.explained = doujin::stats::time_code(static_cast<std::uint64_t>(*seconds * 1e6));
        }
        // Other is the rest of the start's time.
        if (kind == doujin::stats::Kind::file_start || kind == doujin::stats::Kind::cue_track) {
            constexpr std::uint64_t most = UINT32_MAX - 1;
            std::uint64_t accounted = 0;
            for (std::size_t stage = 0; stage + 1 < doujin::stats::priors; ++stage) {
                start.stages[stage] = static_cast<std::uint32_t>(std::min(stage_trace_.own[stage], most));
                accounted += stage_trace_.own[stage];
            }
            start.stages[doujin::stats::priors - 1] = static_cast<std::uint32_t>(std::min(us > accounted ? us - accounted : 0, most));
        }
        const bool opening = kind == doujin::stats::Kind::file_start || kind == doujin::stats::Kind::cue_track;
        const auto& trace = opening ? stage_trace_ : seek_stage_;
        if ((opening || kind == doujin::stats::Kind::seek) && !trace.events.empty()) {
            auto events = trace.events;
            events.add(us, 0, outcome == doujin::stats::Outcome::completed ? "first audio"
                            : outcome == doujin::stats::Outcome::cancelled ? "cancelled" : "failed");
            using Shelf = doujin::timeline::Book::Shelf;
            start.timeline = doujin::timeline::book().keep(std::move(events), opening ? Shelf::starts : Shelf::seeks);
        }
        doujin::start_log.record(start);
        if (outcome == doujin::stats::Outcome::completed && playback_ && !descriptor_.release_id.empty() &&
            (kind == doujin::stats::Kind::file_start || kind == doujin::stats::Kind::cue_track))
            fb2k::inMainThread([id = descriptor_.release_id, repair = repair_played_release.get()] {
                if (repair) doujin_heal_release(id);
                else doujin_republish_release(id);
            });
        if (outcome == doujin::stats::Outcome::completed &&
            (kind == doujin::stats::Kind::file_start || kind == doujin::stats::Kind::cue_track))
            check_golden_path(start.stages);
    }

    void check_golden_path(const std::array<std::uint32_t, doujin::stats::priors>& stages) const {
        const doujin::StartSituation situation{archive_resource_ != nullptr,
                                               host_of(descriptor_.url) != doujin::stats::Host::direct,
                                               session_reused_, link_remembered_,
                                               descriptor_.track_frames && descriptor_.track_frames->start};
        const auto check = doujin::check_path(situation, stages);
        ++doujin::paths_checked;
        if (check.ok()) return;
        ++doujin::paths_mismatched;
        console::print(("DoujinStyle: start left its golden path: " + doujin::describe(check) + " (" +
                        (situation.archived ? "archived" : "plain file") +
                        (situation.resolves_links ? ", link host" : "") + (situation.warm ? ", warm session" : ", cold") +
                        (situation.link_remembered ? ", remembered link" : "") +
                        (situation.cue_seek ? ", CUE track mid-image" : "") + ")").c_str());
    }

    // A playback open that ended before its first audio: cancelled or failed, at its elapsed time.
    void finish_unfinished(doujin::stats::Outcome outcome) {
        if (!start_pending_) return;
        start_pending_ = false;
        stage_trace_.work->close();
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(PlaybackClock::now() - decode_started_).count();
        const bool cached = archive_resource_ && archive_resource_->range_count() == ranges_at_open_;
        std::error_code error;
        const bool known = descriptor_.track_frames ? start_known_ : std::filesystem::is_regular_file(metadata_path_, error);
        record_start(static_cast<std::uint64_t>(us), doujin::stats::prior_of(cached, known, session_reused_),
                     descriptor_.track_frames ? doujin::stats::Kind::cue_track : doujin::stats::Kind::file_start, outcome,
                     ranges_at_open_, bytes_at_open_);
    }

    // A seek superseded (or closed) before its first audio: cancelled, at its elapsed time.
    void finish_unfinished_seek() {
        if (!seek_trace_ || !playback_) return;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(PlaybackClock::now() - seek_trace_->started).count();
        const bool cached = archive_resource_ && archive_resource_->range_count() == seek_trace_->ranges;
        const auto ranges = seek_trace_->ranges;
        const auto bytes = seek_trace_->bytes;
        seek_trace_.reset();
        unfollow_seek(&seek_stage_);
        seek_stage_.work->close();
        record_start(static_cast<std::uint64_t>(us), doujin::stats::prior_of(cached, false, true), doujin::stats::Kind::seek,
                     doujin::stats::Outcome::cancelled, ranges, bytes);
    }

    // For the start log (start_stats.hpp): what was known before this start.
    bool session_reused_ = false, start_known_ = false;
    bool start_pending_ = false, start_failed_ = false;  // a playback open not yet at its first audio
    StageTrace stage_trace_;  // the pending start's stages
    StageTrace seek_stage_;   // the pending seek's timeline
    double decoded_seconds_ = 0;  // track position of the audio decoded so far
    std::string start_set_key_;     // the audio file and its revision, for the start sets
    std::string kept_track_;        // its key in the open-track tier while open for playback
    doujin::StartSets::Held start_held_;  // where the start cache's bytes for it came from, as it opened
    doujin::stats::Format member_format_ = doujin::stats::Format::other;
    std::uint64_t start_set_size_ = 0;  // that member's size
    service_ptr_t<StartSetFile> start_set_file_;  // while the start's reads are still learned
    double runway_seconds_ = 0;     // audio decoded since the start, while learning
    bool sampling_ = false;       // holds the playing sampler while this decoder plays
    bool link_remembered_ = false;  // a remembered direct link stood in for resolution

    // Decoded audio ahead of the listener when this decode began, and whether the wait outlasted it.
    void record_headroom(double decoded_before, std::chrono::steady_clock::duration waited) const {
        const auto headroom = doujin::headroom_seconds(decoded_before, PlayingSampler::get().playing(descriptor_path_));
        if (!headroom) return;
        record_read(doujin::stats::Kind::headroom, g_decode_effort - 1,
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(*headroom)),
                    host_of(descriptor_.url), storage_,
                    stats_format(),
                    doujin::underrun(std::chrono::duration<double>(waited).count(), *headroom), 0);
    }
    unsigned ranges_at_open_ = 0;
    std::uint64_t bytes_at_open_ = 0;
    std::uint64_t played_bytes_ = 0;  // the member's size, for the share of it a start fetched
    doujin::stats::Storage storage_ = doujin::stats::Storage::plain;
    // Decoders opened without the playback flag (waveform seekbars, ReplayGain, scanners) never
    // compete with playback for the archive's one transport.
    doujin::ReaderRole reader_role() const { return playback_ ? doujin::ReaderRole::playback : doujin::ReaderRole::bulk; }
    doujin::stats::Format stats_format() const {
        const auto codec = descriptor_.technical_text.find("CODEC");
        return doujin::stats::format_of(
            codec == descriptor_.technical_text.end() ? std::string_view{} : std::string_view(codec->second),
            descriptor_.member.empty() ? descriptor_.filename : descriptor_.member);
    }
    bool trace_bitrate_ = false, reported_native_live_ = false;
    bool sampled_legacy_info_ = false, have_legacy_live_baseline_ = false;
    file_info_impl legacy_live_baseline_, legacy_live_info_;
    t_int64 last_reported_bitrate_ = 0;
};
