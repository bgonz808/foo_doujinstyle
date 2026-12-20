#pragma once
// Part of search.cpp, included there once (#166), after search__site_link_loader.hpp.
//
// A release that is not indexed yet stands on the playlist as one entry (playlist_entry.hpp). It is indexed behind
// the entry and becomes its tracks, in place, in every playlist that holds it. Asked to play, it is wanted first.
// The playlist is not checkpointed here: undo returns to before the entries landed.
namespace entries {

using doujin::entry::State;

struct Row {
    State state = State::waiting;
    std::string album, artist;
};

// The fields of an entry's row.
inline void fill(file_info& info, const Row& row, const std::string& address) {
    info.meta_set("title", doujin::entry::title(row.state, row.album, address).c_str());
    if (!row.album.empty()) info.meta_set("album", row.album.c_str());
    if (!row.artist.empty()) info.meta_set("artist", row.artist.c_str());
    info.meta_set("doujinstyle address", address.c_str());
    info.meta_set("doujinstyle status", row.state == State::waiting ? "waiting" : row.state == State::indexing ? "indexing" : "will retry");
    info.set_length(0);
}

inline std::int64_t release_of(const char* path) {
    const auto link = doujin::entry::read(path ? path : "");
    return link && link->kind == doujin::discovery::SiteLink::Kind::release ? link->release : 0;
}

class Service {
public:
    static Service& get() {
        static Service service;
        return service;
    }

    struct Wanted {
        std::int64_t release;
        std::string album, artist;
    };

    // The releases of one address that are not ready, with the page the player fetched for it (empty: none).
    void want(std::string address, std::string page, const std::vector<Wanted>& releases, const SiteLinkLoader::Folders& places) {
        if (releases.empty()) return;
        {
            const std::lock_guard lock(guard_);
            Batch batch{std::move(address), std::move(page), {}, places};
            for (const auto& wanted : releases) {
                batch.releases.push_back(wanted.release);
                auto& row = rows_[wanted.release];
                if (!wanted.album.empty()) row.album = wanted.album;
                if (!wanted.artist.empty()) row.artist = wanted.artist;
            }
            batches_.push_back(std::move(batch));
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        }
        wake_.notify_all();
    }

    // Main thread: the listener just asked the player to play something (not playback rolling on by itself).
    void asked_to_play() {
        const std::lock_guard lock(guard_);
        asked_at_ = std::chrono::steady_clock::now();
    }

    // Playback reached this release's entry. It is wanted now only when the listener asked for it: playback rolling
    // from one entry onto the next must not index a whole playlist.
    void play(std::int64_t release) {
        {
            const std::lock_guard lock(guard_);
            if (std::chrono::steady_clock::now() - asked_at_ > std::chrono::seconds(2)) return;
            asked_at_ = {};  // one request, one release
            play_ = release;
            const auto queued = std::any_of(batches_.begin(), batches_.end(), [&](const Batch& batch) {
                return std::find(batch.releases.begin(), batch.releases.end(), release) != batch.releases.end();
            });
            const bool running = std::find(running_.begin(), running_.end(), release) != running_.end();
            if (!queued && !running) {  // an entry left from an earlier run: indexed from its own page
                if (places_.tracks.empty()) return;
                batches_.push_front({doujin::discovery::release_url(release), {}, {release}, places_});
                if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
            }
        }
        wake_.notify_all();
    }

    std::optional<Row> row(std::int64_t release) {
        const std::lock_guard lock(guard_);
        const auto at = rows_.find(release);
        return at == rows_.end() ? std::nullopt : std::optional(at->second);
    }

    // Main thread, as the player starts: where things are, for entries left from an earlier run.
    void places(const SiteLinkLoader::Folders& places) {
        const std::lock_guard lock(guard_);
        places_ = places;
    }

    void stop() {
        {
            const std::lock_guard lock(guard_);
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

private:
    struct Batch {
        std::string address, page;
        std::vector<std::int64_t> releases;
        SiteLinkLoader::Folders places;
        std::wstring allowance = doujin_site_allowance_arguments();  // the listener's settings when it was asked for
    };

    void set(std::int64_t release, State state) {
        {
            const std::lock_guard lock(guard_);
            auto& row = rows_[release];
            if (row.state == state) return;
            row.state = state;
        }
        fb2k::inMainThread([release] { Service::get().refresh(release); });
    }

    // Main thread: the rows of a release's entries say what is known now.
    void refresh(std::int64_t release) {
        auto now = row(release);
        if (!now) return;
        const auto playlists = playlist_manager::get();
        for (t_size list = 0; list < playlists->get_playlist_count(); ++list) {
            metadb_handle_list items;
            playlists->playlist_get_all_items(list, items);
            for (t_size at = 0; at < items.get_count(); ++at) {
                if (release_of(items[at]->get_path()) != release) continue;
                file_info_impl info;
                if (now->album.empty() && items[at]->get_info(info)) {  // left from an earlier run: keep what it showed
                    if (const auto* album = info.meta_get("album", 0)) now->album = album;
                    if (const auto* artist = info.meta_get("artist", 0)) now->artist = artist;
                }
                file_info_impl shown;
                fill(shown, *now, doujin::entry::address(items[at]->get_path()));
                metadb_io_v2::get()->hint_async(items[at], shown, filestats_invalid, true);
            }
        }
    }

public:
    // Main thread: the release's entries become its tracks; with no entry on a playlist yet, the tracks are held
    // for its arrival.
    void place(std::int64_t release, const std::vector<fs::path>& references) {
        if (expand(release, references)) return;
        const std::lock_guard lock(guard_);
        awaited_.keep(release, references, std::chrono::steady_clock::now());
    }
    // Main thread: an entry was added to a playlist.
    void arrived(std::int64_t release) {
        std::optional<std::vector<fs::path>> references;
        {
            const std::lock_guard lock(guard_);
            references = awaited_.take(release, std::chrono::steady_clock::now());
        }
        if (references) (void)expand(release, *references);
    }

private:
    // Main thread: every entry of the release, in every playlist, becomes the release's tracks where it stands.
    // False when no playlist held an entry of it.
    static bool expand(std::int64_t release, const std::vector<fs::path>& references) {
        bool held = false;
        metadb_handle_list tracks;
        for (const auto& reference : references) {
            pfc::string8 location;
            filesystem::g_get_canonical_path(utf8(reference.wstring()).c_str(), location);
            metadb_handle_ptr track;
            metadb::get()->handle_create(track, make_playable_location(location, 0));
            tracks.add_item(track);
        }
        const auto playlists = playlist_manager::get();
        for (t_size list = 0; list < playlists->get_playlist_count(); ++list) {
            metadb_handle_list items;
            playlists->playlist_get_all_items(list, items);
            for (t_size at = items.get_count(); at-- > 0;) {
                if (release_of(items[at]->get_path()) != release) continue;
                held = true;
                if (!playlists->playlist_insert_items(list, at + 1, tracks, pfc::bit_array_false())) continue;  // a playlist that takes no changes
                playlists->playlist_remove_items(list, pfc::bit_array_one(at));
            }
        }
        return held;
    }

    void run() {
        for (;;) {
            Batch batch;
            {
                std::unique_lock lock(guard_);
                // A worker kept between batches is let go after a quiet while: closing its input ends it.
                while (!wake_.wait_for(lock, std::chrono::seconds(60), [&] { return stopping_ || !batches_.empty(); })) {
                    lock.unlock();
                    let_worker_go();
                    lock.lock();
                }
                if (stopping_) {
                    lock.unlock();
                    job_.reset();
                    let_worker_go();
                    return;
                }
                auto next = std::find_if(batches_.begin(), batches_.end(), [&](const Batch& candidate) {
                    return std::find(candidate.releases.begin(), candidate.releases.end(), play_) != candidate.releases.end();
                });
                if (next == batches_.end()) next = batches_.begin();
                batch = std::move(*next);
                batches_.erase(next);
                running_ = batch.releases;
            }
            try {
                index(batch);
            } catch (const std::exception& error) {
                const std::string reason = error.what();
                fb2k::inMainThread([reason] { console::print(("DoujinStyle: a dropped address could not be indexed: " + reason).c_str()); });
            }
            std::vector<std::int64_t> left;
            {
                const std::lock_guard lock(guard_);
                left = std::move(running_);
                running_.clear();
            }
            if (stopping()) return;
            // What the worker did not report: ready after all, or to be tried again.
            std::size_t retry = 0;
            for (const auto release : left) {
                auto references = SiteLinkLoader::release_references(batch.places.tracks, std::to_string(release), quiet_);
                if (references.empty()) {
                    ++retry;
                    set(release, State::retry);
                } else {
                    fb2k::inMainThread([release, references] { Service::get().place(release, references); });
                    forget(release);
                }
            }
            if (retry) {
                const auto summary = "DoujinStyle: " + std::to_string(retry) + " of " + std::to_string(batch.releases.size()) +
                                     " releases from " + batch.address + " have no tracks yet; their entries stay and are tried again when played.";
                fb2k::inMainThread([summary] { console::print(summary.c_str()); });
            }
        }
    }

    bool stopping() {
        const std::lock_guard lock(guard_);
        return stopping_;
    }
    void forget(std::int64_t release) {
        const std::lock_guard lock(guard_);
        rows_.erase(release);
        running_.erase(std::remove(running_.begin(), running_.end(), release), running_.end());
    }

    // The worker lists the batch's address (from the page given), indexes under the queue and publishes; each
    // release is swapped in as its references are reported. One worker serves every batch, asked to stay between
    // them, so that all of them ask the site as one visitor on one connection; it is let go after a quiet while.
    void index(const Batch& batch) {
        if (!batch.places.catalog.is_absolute() || !batch.places.tracks.is_absolute()) return;
        fs::path page_file;
        struct Removed {
            fs::path& file;
            ~Removed() {
                std::error_code ignored;
                if (!file.empty()) fs::remove(file, ignored);
            }
        } removed{page_file};
        if (!batch.page.empty()) {
            page_file = profile_directory() / (L"dropped-page-" + std::to_wstring(GetTickCount64()) + L".html");
            std::ofstream out(page_file, std::ios::binary | std::ios::trunc);
            out.write(batch.page.data(), static_cast<std::streamsize>(batch.page.size()));
            out.close();
            if (!out) throw std::runtime_error("The dropped page could not be kept for indexing.");
        }
        auto& job = job_;
        auto& process = process_;
        auto& reader = reader_;
        auto& control = control_;
        const bool running = process.value && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT &&
                             batch.places.catalog == worker_catalog_ && batch.places.tracks == worker_tracks_ &&
                             batch.allowance == worker_allowance_;
        if (running) {
            // The worker that served the last batch takes this one.
            const auto line = "search " + utf8(page_file.wstring()) + "\t" + batch.address + "\n";
            DWORD written = 0;
            if (!WriteFile(control.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr))
                throw std::runtime_error("The indexing worker stopped taking addresses.");
        } else {
            let_worker_go();
            auto arguments = L" --output " + quote_command_arg(batch.places.tracks.wstring()) + L" --art-cache " +
                             quote_command_arg((profile_directory() / L"Artwork").wstring()) + L" --result-rows " +
                             quote_command_arg(L"--query=" + wide(batch.address)) + L" --pages 1" + batch.allowance + L" --stay";
            if (!page_file.empty()) arguments += L" " + quote_command_arg(L"--page-body=" + page_file.wstring());
            fs::path worker;
            launch_child(batch.places.catalog, arguments, job, process, reader, worker, false, &control);
            worker_catalog_ = batch.places.catalog;
            worker_tracks_ = batch.places.tracks;
            worker_allowance_ = batch.allowance;
        }
        bool ended = false;  // the worker's mark that this search is over
        std::string output;
        std::map<std::int64_t, std::vector<std::string>> reported;
        std::set<std::string> seen;
        std::int64_t asked = 0;
        const auto swap_reported = [&] {
            for (auto& [release, names] : reported) {
                std::vector<SiteLinkLoader::Placed> found;
                for (const auto& name : names)
                    if (auto reference = SiteLinkLoader::placed(batch.places.tracks / wide(name))) found.push_back(std::move(*reference));
                auto references = SiteLinkLoader::ordered(std::move(found));
                if (references.empty()) continue;
                fb2k::inMainThread([release = release, references] { Service::get().place(release, references); });
                forget(release);
            }
            reported.clear();
        };
        const auto wanted = [&](std::int64_t release) {
            return std::find(batch.releases.begin(), batch.releases.end(), release) != batch.releases.end();
        };
        const auto read_lines = [&] {
            output += read_child_output(reader.value);
            for (auto end = output.find('\n'); end != output.npos; end = output.find('\n')) {
                std::string_view line(output.data(), end);
                if (line.ends_with('\r')) line.remove_suffix(1);
                if (line.starts_with('\x18')) {
                    ended = true;
                } else if (line.starts_with('\x1c')) {
                    line.remove_prefix(1);
                    const auto tab = line.find('\t');
                    const std::string release(line.substr(0, tab == line.npos ? 0 : tab)), name(tab == line.npos ? "" : line.substr(tab + 1));
                    if (!name.empty() && doujin::release_id_from_reference_path(name) == release && seen.insert(name).second) {
                        std::int64_t number = 0;
                        std::from_chars(release.data(), release.data() + release.size(), number);
                        if (wanted(number)) reported[number].push_back(name);
                    }
                } else {
                    swap_reported();  // a release's references are reported together
                    if (line.starts_with("  ")) {  // "  <release>   <what happened to it>"
                        std::int64_t number = 0;
                        const auto [stop, error] = std::from_chars(line.data() + 2, line.data() + line.size(), number);
                        if (error == std::errc{} && stop != line.data() + 2 && wanted(number) && row(number)) set(number, State::indexing);
                    }
                }
                output.erase(0, end + 1);
            }
        };
        for (;;) {
            read_lines();
            std::int64_t play = 0;
            {
                const std::lock_guard lock(guard_);
                if (stopping_) {
                    job.reset();  // ends the worker and anything it started
                    process.reset();
                    reader.reset();
                    control.reset();
                    return;
                }
                play = play_;
            }
            if (play && play != asked && wanted(play)) {
                asked = play;
                const auto line = "raise " + std::to_string(play) + " play\n";
                DWORD written = 0;
                WriteFile(control.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
            }
            if (ended) break;
            if (WaitForSingleObject(process.value, 100) == WAIT_OBJECT_0) {
                read_lines();
                report_job(job, "entries");
                let_worker_go();
                break;
            }
        }
        swap_reported();
    }

    // Only the service's own thread touches the worker.
    void let_worker_go() {
        control_.reset();  // the end of its input: a worker asked to stay finishes and exits
        if (process_.value) (void)WaitForSingleObject(process_.value, 2000);
        if (job_.value) report_job(job_, "entries");
        job_.reset();
        process_.reset();
        reader_.reset();
    }

    doujin::entry::Awaited<fs::path> awaited_;
    Handle job_, process_, reader_, control_;
    fs::path worker_catalog_, worker_tracks_;
    std::wstring worker_allowance_;
    std::mutex guard_;
    std::condition_variable wake_;
    std::deque<Batch> batches_;
    std::map<std::int64_t, Row> rows_;
    std::vector<std::int64_t> running_;
    SiteLinkLoader::Folders places_;
    std::int64_t play_ = 0;
    std::chrono::steady_clock::time_point asked_at_{};
    bool stopping_ = false;
    abort_callback_dummy quiet_;
    std::thread thread_;
};

// The loader's answer for an address: the tracks of what is published, and an entry for each release that is not.
// Empty when the page gives no releases: the caller then indexes the address the older way.
inline std::vector<std::string> plan(const doujin::discovery::SiteLink& link, const std::string& address, const std::string& page,
                                     const SiteLinkLoader::Folders& places, abort_callback& abort) {
    std::vector<Service::Wanted> listed;
    const auto text = [](const nlohmann::ordered_json& row, const char* key) {
        return row.contains(key) && row.at(key).is_string() ? row.at(key).get<std::string>() : std::string{};
    };
    try {
        if (link.kind == doujin::discovery::SiteLink::Kind::release) {
            const auto read = doujin::discovery::detail(page, link.release, doujin::discovery::release_url(link.release), "");
            listed.push_back({link.release, text(read.at("row"), "album"), text(read.at("row"), "artist")});
        } else {
            const auto rows = doujin::discovery::listing(page, 100, false);
            for (const auto& row : rows.at("releases"))
                listed.push_back({row.at("id").get<std::int64_t>(), text(row, "album"), text(row, "artist")});
        }
    } catch (const std::exception&) {
        return {};
    }
    std::vector<std::string> entries;
    std::vector<Service::Wanted> pending;
    for (const auto& release : listed) {
        const auto references = SiteLinkLoader::release_references(places.tracks, std::to_string(release.release), abort);
        if (references.empty()) {
            entries.push_back(doujin::entry::make(doujin::discovery::release_url(release.release)));
            pending.push_back(release);
            continue;
        }
        for (const auto& reference : references) {
            pfc::string8 location;
            filesystem::g_get_canonical_path(utf8(reference.wstring()).c_str(), location);
            entries.emplace_back(location.c_str());
        }
    }
    Service::get().want(address, pending.empty() ? std::string{} : page, pending, places);
    return entries;
}

// The player asks this about every name that starts with our prefix, and fetches nothing for it.
class Input : public input_stubs {
public:
    void open(const file::ptr&, const char* path, t_input_open_reason reason, abort_callback&) {
        if (reason == input_open_info_write) throw exception_tagging_unsupported();
        release_ = release_of(path);
        address_ = doujin::entry::address(path ? path : "");
        if (!release_) throw exception_io_unsupported_format();
    }
    void get_info(file_info& info, abort_callback&) {
        fill(info, Service::get().row(release_).value_or(Row{}), address_);
    }
    t_filestats2 get_stats2(std::uint32_t, abort_callback&) { return {}; }
    void decode_initialize(unsigned, abort_callback&) {
        Service::get().play(release_);
        if (release_) throw exception_io_data("DoujinStyle is indexing this release; it becomes its tracks when ready.");
    }
    bool decode_run(audio_chunk&, abort_callback&) { return false; }
    bool decode_run_raw(audio_chunk& chunk, mem_block_container&, abort_callback& abort) { return decode_run(chunk, abort); }
    void decode_seek(double, abort_callback&) {}
    bool decode_can_seek() { return false; }
    void retag(const file_info&, abort_callback&) { throw exception_tagging_unsupported(); }
    void remove_tags(abort_callback&) { throw exception_tagging_unsupported(); }
    static bool g_is_our_content_type(const char*) { return false; }
    static bool g_is_our_path(const char* path, const char*) { return release_of(path) != 0; }
    static GUID g_get_guid() { return {0x8c2f6d3a, 0x51be, 0x4f07, {0xa6, 0x1d, 0x3e, 0x90, 0x7b, 0x44, 0xc2, 0x15}}; }
    static const char* g_get_name() { return "DoujinStyle release not indexed yet"; }

private:
    std::int64_t release_ = 0;
    std::string address_;
};

// An entry reaching a playlist after its release was ready becomes its tracks then; the change is made after the
// player has finished adding.
class Arrivals : public playlist_callback_impl_base {
public:
    Arrivals() : playlist_callback_impl_base(flag_on_items_added) {}
    void on_items_added(t_size, t_size, metadb_handle_list_cref data, const bit_array&) override {
        try {
            for (const auto& item : data)
                if (const auto release = release_of(item->get_path()))
                    fb2k::inMainThread([release] { Service::get().arrived(release); });
        } catch (...) {
        }
    }
};

class Lifetime : public initquit {
public:
    void on_init() override {
        try {
            arrivals_.emplace();
            Service::get().places({configured_path(export_path, default_output), configured_path(cache_path, default_catalog)});
        } catch (const std::exception&) {
        }
    }
    void on_quit() override {
        arrivals_.reset();
        Service::get().stop();
    }

private:
    std::optional<Arrivals> arrivals_;
};

// The player says when the listener asks for playback (play, next, previous, a chosen track); it says nothing when
// playback rolls from one track onto the next.
class Asked : public play_callback_static {
public:
    unsigned get_flags() override { return flag_on_playback_starting; }
    void on_playback_starting(play_control::t_track_command, bool) override { Service::get().asked_to_play(); }
    void on_playback_new_track(metadb_handle_ptr) override {}
    void on_playback_stop(play_control::t_stop_reason) override {}
    void on_playback_seek(double) override {}
    void on_playback_pause(bool) override {}
    void on_playback_edited(metadb_handle_ptr) override {}
    void on_playback_dynamic_info(const file_info&) override {}
    void on_playback_dynamic_info_track(const file_info&) override {}
    void on_playback_time(double) override {}
    void on_volume_change(float) override {}
};

play_callback_static_factory_t<Asked> asked_factory;
input_singletrack_factory_t<Input> input_factory;
initquit_factory_t<Lifetime> lifetime_factory;

}  // namespace entries
