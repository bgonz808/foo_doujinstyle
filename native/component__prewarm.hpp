#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class Prewarm {
public:
    static Prewarm& get() {
        static auto& prewarm = *new Prewarm;  // never destroyed; stop() ends its thread at quit
        return prewarm;
    }

    void request(PrewarmJob job) {
        {
            const std::lock_guard lock(mutex_);
            if (stopping_ || !done_.insert(job.url + "\n" + job.release).second) return;
            next_ = std::move(job);
            abort_.abort();
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        }
        wake_.notify_one();
    }

    void stop() {
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
            abort_.abort();
        }
        wake_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

private:
    static constexpr std::uint64_t budget = units::mebi{4};

    void run() {
        doujin::thread_name::set("prewarm");
        for (;;) {
            PrewarmJob job;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return stopping_ || next_.has_value(); });
                if (stopping_) return;
                job = std::move(*next_);  // NOLINT(bugprone-unchecked-optional-access): waited for above
                next_.reset();
                abort_.reset();
            }
            try {
                fill(job, abort_);
            } catch (const exception_aborted&) {
            } catch (const std::exception& error) {
                console::print((std::string("DoujinStyle: pre-warm stopped: ") + error.what()).c_str());
            }
        }
    }

    // The release's other references in the same archive, by member.
    struct Sibling {
        doujin::Descriptor descriptor;
        std::string path;  // its reference, as foobar2000 names it
    };
    // `own`: the release's other tracks that are files at addresses of their own (a host folder's files).
    static std::map<std::string, Sibling> siblings(const PrewarmJob& job, std::map<std::string, Sibling>* own = nullptr) {
        std::map<std::string, Sibling> found;
        std::error_code error;
        for (std::filesystem::directory_iterator it(job.folder, error), end; !error && it != end; it.increment(error)) {
            const auto name = it->path().filename().u8string();
            const std::string_view text_name(reinterpret_cast<const char*>(name.data()), name.size());
            if (!text_name.ends_with(".djt") || doujin::release_id_from_filename(text_name) != job.release) continue;
            std::ifstream file(it->path(), std::ios::binary);
            std::string text(units::kibi{256}, '\0');
            file.read(text.data(), static_cast<std::streamsize>(text.size()));
            text.resize(static_cast<std::size_t>(file.gcount()));
            try {
                auto descriptor = doujin::parse_descriptor(text);
                const bool same = descriptor.url == job.url;
                const bool apart = own && !same && descriptor.container == "file" && descriptor.member_data;
                if ((same || apart) && !descriptor.member.empty() && descriptor.member != job.member) {
                    const auto native = it->path().u8string();
                    pfc::string8 canonical;
                    filesystem::g_get_canonical_path(reinterpret_cast<const char*>(native.c_str()), canonical);
                    auto member = descriptor.member;
                    (same ? found : *own).emplace(std::move(member), Sibling{std::move(descriptor), canonical.get_ptr()});
                }
            } catch (...) {
            }
        }
        return found;
    }

    // The tracks that follow at addresses of their own: each one's host is asked for it now and its start is
    // fetched, so that it starts as a track of an open archive does. Its session is held until the next job.
    static constexpr std::size_t files_ahead = 1;

    unsigned fill_files(const PrewarmJob& job, const std::map<std::string, Sibling>& files, std::uint64_t& fetched,
                        abort_callback& abort) {
        std::vector<std::string> members;
        members.reserve(files.size());
        for (const auto& [member, file] : files) members.push_back(member);
        std::vector<std::shared_ptr<RangeObject>> held;
        unsigned warmed = 0;
        for (const auto& member : doujin::prewarm_order(job.member, members, 24, files_ahead)) {
            abort.check();
            const auto& [descriptor, reference] = files.at(member);
            doujin::member_keys::keep(descriptor.url, descriptor.member_key);
            const auto began = std::chrono::steady_clock::now();
            const auto file = shared_range_object(descriptor.url, descriptor.referrer, abort,
                                                  member_opening(descriptor.member_data));
            held.push_back(file);
            const auto entry = doujin::member_from_data(*descriptor.member_data, file->size(), descriptor.member_coding);  // NOLINT(bugprone-unchecked-optional-access): siblings() takes only files with member data
            if (!entry) continue;
            const auto key = start_set_key(descriptor.url, member, entry->size, entry->crc);
            if (doujin::start_sets().ranges(key)) continue;
            const auto codec = descriptor.technical_text.find("CODEC");
            const auto format = doujin::stats::format_of(codec == descriptor.technical_text.end()
                                                             ? std::string_view{} : std::string_view(codec->second));
            bool any = false, tail_warmed = false;
            for (const auto& extent : doujin::predict_sibling(job.learned, job.size, entry->size)) {
                if (fetched + extent.size > budget) break;
                std::vector<unsigned char> bytes(static_cast<std::size_t>(extent.size));
                for (std::size_t done = 0; done < bytes.size();) {
                    const auto got = file->read_at(entry->offset + extent.at + done, bytes.data() + done, bytes.size() - done,
                                                   abort, 0, entry->offset + entry->size, stream_block_size,
                                                   doujin::ReadClass::background);
                    if (!got) throw exception_io_data("Short read while pre-warming");
                    done += got;
                }
                doujin::start_sets().learn(key, extent.at, bytes, doujin::StartSets::Source::warmed);
                fetched += extent.size;
                tail_warmed |= extent.at > 0;
                any = true;
            }
            if (any)
                file->record_prewarm(tail_warmed ? 1 : 0, std::chrono::steady_clock::now() - began, file->range_count(),
                                     file->body_bytes(), doujin::stats::Storage::plain, format, doujin::read_log.track(reference));
            warmed += any;
        }
        const std::lock_guard lock(mutex_);
        held_ = std::move(held);
        return warmed;
    }

    void fill(const PrewarmJob& job, abort_callback& abort) {
        std::map<std::string, Sibling> files;
        const auto references = siblings(job, &files);
        std::vector<std::string> members;
        members.reserve(references.size());
        for (const auto& [member, descriptor] : references) members.push_back(member);
        std::uint64_t fetched = 0;
        unsigned warmed = 0, heads = 0, tails = 0, skipped = 0;
        for (const auto& member : doujin::prewarm_order(job.member, members)) {
            abort.check();
            const auto& [descriptor, reference] = references.at(member);
            const auto entry = descriptor.member_data
                ? doujin::member_from_data(*descriptor.member_data, job.archive->size(), descriptor.member_coding)
                : locate_member(*job.archive, member, abort, descriptor.zip_locator, descriptor.member_at);
            const auto* packed = entry ? doujin::packing::of(entry->method) : nullptr;
            if (!packed || packed->prewarm != doujin::packing::Support::yes ||
                !doujin::packing::readable(entry->method, host_deflate_api() != nullptr)) {
                ++skipped;
                continue;
            }
            const auto key = start_set_key(job.url, member, entry->size, entry->crc);
            if (doujin::start_sets().ranges(key)) continue;
            // Pre-warm statistics: this file's time, what was warmed, and the session's requests and bytes meanwhile.
            const auto began = std::chrono::steady_clock::now();
            const auto ranges_before = job.archive->range_count();
            const auto bytes_before = job.archive->body_bytes();
            const auto codec = descriptor.technical_text.find("CODEC");
            const auto format = doujin::stats::format_of(codec == descriptor.technical_text.end()
                                                             ? std::string_view{} : std::string_view(codec->second));
            const auto storage = packed->stats;
            const auto record = [&](int category) {
                job.archive->record_prewarm(category, std::chrono::steady_clock::now() - began,
                                            job.archive->range_count() - ranges_before,
                                            job.archive->body_bytes() - bytes_before, storage, format,
                                            doujin::read_log.track(reference));
            };
            bool any = false, warmed_tail = false;
            try {
                const auto deflated = packed->kind == doujin::packing::Kind::deflate
                    ? shared_deflated_member(job.archive, *entry, abort) : nullptr;
                for (const auto& extent : doujin::predict_sibling(job.learned, job.size, entry->size)) {
                    if (fetched + extent.size > budget) break;
                    const bool tail = extent.at > 0;
                    if (deflated && tail) {  // only from a restore point near the tail, never by inflating the whole track
                        const auto nearest = doujin::archive_cursors().nearest_output(
                            doujin::member_key(job.archive->size(), *entry), extent.at);
                        if (!nearest || extent.at - *nearest > 2 * doujin::ArchiveCursors::margin) {
                            ++skipped;
                            continue;
                        }
                    }
                    std::vector<unsigned char> bytes(static_cast<std::size_t>(extent.size));
                    if (deflated) {
                        deflated->read_at(extent.at, bytes.data(), static_cast<t_size>(bytes.size()), abort, nullptr, false,
                                          false, doujin::ReadClass::background);
                    } else {
                        for (std::size_t done = 0; done < bytes.size();) {
                            const auto got = job.archive->read_at(entry->offset + extent.at + done, bytes.data() + done,
                                                                  bytes.size() - done, abort, 0, entry->offset + entry->size,
                                                                  stream_block_size, doujin::ReadClass::background);
                            if (!got) throw exception_io_data("Short read while pre-warming");
                            done += got;
                        }
                    }
                    doujin::start_sets().learn(key, extent.at, bytes, doujin::StartSets::Source::warmed);
                    fetched += extent.size;
                    ++(tail ? tails : heads);
                    warmed_tail |= tail;
                    any = true;
                }
            } catch (const exception_aborted&) {
                throw;
            } catch (...) {
                record(2);
                throw;
            }
            if (any) record(warmed_tail ? 1 : 0);
            warmed += any;
        }
        if (!files.empty()) warmed += fill_files(job, files, fetched, abort);
        if (warmed || skipped)
            console::print(("DoujinStyle: pre-warmed " + std::to_string(warmed) + " tracks of release " + job.release +
                            " (" + std::to_string(heads) + " heads, " + std::to_string(tails) + " tails, " +
                            std::to_string(skipped) + " skipped, " + doujin::iec_label(static_cast<double>(fetched)) +
                            ")").c_str());
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<PrewarmJob> next_;
    std::set<std::string> done_;  // url and release pre-warmed this session
    std::vector<std::shared_ptr<RangeObject>> held_;  // the sessions of the files warmed last, until the next job
    abort_callback_impl abort_;
    bool stopping_ = false;
    std::thread thread_;
};
