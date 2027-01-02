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
    double seconds = 0;  // the lengths of the release's tracks whose headers have been read so far
    std::string why;     // why it has no tracks yet, once that is known
};

// The fields of an entry's row.
inline void fill(file_info& info, const Row& row, const std::string& address) {
    info.meta_set("title", doujin::entry::title(row.state, row.album, address, row.why).c_str());
    if (!row.album.empty()) info.meta_set("album", row.album.c_str());
    if (!row.artist.empty()) info.meta_set("artist", row.artist.c_str());
    info.meta_set("doujinstyle address", address.c_str());
    std::string status = row.state == State::waiting ? "waiting" : row.state == State::indexing ? "indexing" : "will retry";
    if (row.state == State::retry && !row.why.empty()) status += ": " + row.why;
    if (row.seconds > 0) {  // how much of the release is known so far
        const auto whole = static_cast<long long>(row.seconds);
        status += ", " + std::to_string(whole / 60) + ":" + (whole % 60 < 10 ? "0" : "") + std::to_string(whole % 60) + " read";
    }
    info.meta_set("doujinstyle status", status.c_str());
    info.set_length(row.seconds);
}

inline std::int64_t release_of(const char* path) { return doujin::entry::release(path ? path : ""); }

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
            Batch batch;
            batch.address = std::move(address);
            batch.page = std::move(page);
            batch.places = places;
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
        asked_for_.asked();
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
            asked_for_.wait(release);
            wait_here();
            const auto queued = std::any_of(batches_.begin(), batches_.end(), [&](const Batch& batch) {
                return std::find(batch.releases.begin(), batch.releases.end(), release) != batch.releases.end();
            });
            const bool running = std::find(running_.begin(), running_.end(), release) != running_.end();
            if (!queued && !running) {  // an entry left from an earlier run: indexed from its own page
                if (places_.tracks.empty()) return;
                Batch batch;
                batch.address = doujin::discovery::release_url(release);
                batch.releases = {release};
                batch.places = places_;
                batch.again = true;  // asked for by playing it: what failed lately is tried again now
                (void)rows_[release];  // so that its row follows the work, as a dropped link's does
                batches_.push_front(std::move(batch));
                if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
            }
        }
        wake_.notify_all();
    }

    // The listener asked for a page entry, by playing it or by a command: its releases take its place, and are indexed.
    void open_page(const std::string& path, bool by_command = false) {
        {
            const std::lock_guard lock(guard_);
            if (!by_command) {
                if (std::chrono::steady_clock::now() - asked_at_ > std::chrono::seconds(2)) return;
                asked_at_ = {};
                wait_here();
            }
            if (places_.tracks.empty() || !opening_.insert(path).second) return;
            Batch batch;
            batch.address = doujin::entry::address(path);
            batch.places = places_;
            batch.page_entry = path;
            batches_.push_front(std::move(batch));
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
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
        listing_stop_.set();
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

private:
    struct Batch {
        std::string address, page;
        std::vector<std::int64_t> releases;
        SiteLinkLoader::Folders places;
        std::wstring allowance = doujin_site_allowance_arguments();  // the listener's settings when it was asked for
        std::string page_entry;  // the page entry this batch opens: its releases are learned from the worker
        bool again = false;      // the listener asked for it again
    };

    void set(std::int64_t release, State state, std::string why = {}) {
        {
            const std::lock_guard lock(guard_);
            auto& row = rows_[release];
            if (row.state == state && row.why == why) return;
            row.state = state;
            row.why = std::move(why);
        }
        fb2k::inMainThread([release] { Service::get().refresh(release); });
    }

    // One more track's length is known: the release's entries show the sum so far as their duration.
    void add_length(std::int64_t release, double seconds) {
        {
            const std::lock_guard lock(guard_);
            const auto at = rows_.find(release);
            if (at == rows_.end()) return;
            at->second.seconds += seconds;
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
        if (std::optional<Place> first; expand(release, references, &first)) return play_if_asked(release, first);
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
        std::optional<Place> first;
        if (references && expand(release, *references, &first)) play_if_asked(release, first);
    }

private:
    struct Place {
        t_size list, at;
    };

    // The player would go on to the next row, and the one after: it stops at the row that was asked for instead.
    static void wait_here() {
        fb2k::inMainThread([] { playback_control::get()->stop(); });
    }

    // Main thread: the release the listener asked to play has its tracks now, and plays from its first.
    void play_if_asked(std::int64_t release, const std::optional<Place>& first) {
        {
            const std::lock_guard lock(guard_);
            if (!asked_for_.ready(release)) return;
        }
        if (first && !playback_control::get()->is_playing())
            playlist_manager::get()->playlist_execute_default_action(first->list, first->at);
    }

    // Main thread: every entry `ours` picks, in every playlist, becomes `rows` where it stands. False when no
    // playlist held such an entry.
    template <class Ours>
    static bool swap(const Ours& ours, const metadb_handle_list& rows, std::optional<Place>* first = nullptr) {
        bool held = false;
        const auto playlists = playlist_manager::get();
        for (t_size list = 0; list < playlists->get_playlist_count(); ++list) {
            metadb_handle_list items;
            playlists->playlist_get_all_items(list, items);
            for (t_size at = items.get_count(); at-- > 0;) {
                if (!ours(items[at]->get_path())) continue;
                held = true;
                if (!playlists->playlist_insert_items(list, at + 1, rows, pfc::bit_array_false())) continue;  // a playlist that takes no changes
                playlists->playlist_remove_items(list, pfc::bit_array_one(at));
                if (first && (!*first || (*first)->list == list)) *first = Place{list, at};  // the earliest in the first playlist
            }
        }
        return held;
    }

    // Main thread: every entry of the release becomes the release's tracks. False when no playlist held one.
    static bool expand(std::int64_t release, const std::vector<fs::path>& references, std::optional<Place>* first = nullptr) {
        metadb_handle_list tracks;
        for (const auto& reference : references) {
            pfc::string8 location;
            filesystem::g_get_canonical_path(utf8(reference.wstring()).c_str(), location);
            metadb_handle_ptr track;
            metadb::get()->handle_create(track, make_playable_location(location, 0));
            tracks.add_item(track);
        }
        const bool held = swap([release](const char* path) { return release_of(path) == release; }, tracks, first);
        // Their rows show their tags at once, not their file names until something else reads them.
        if (held)
            metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                                metadb_io_v2::op_flag_silent, nullptr);
        return held;
    }

    // Main thread: a page entry becomes what its page lists.
    static void replace(const std::string& page_entry, const std::vector<std::string>& locations) {
        metadb_handle_list rows;
        for (const auto& location : locations) {
            metadb_handle_ptr row;
            metadb::get()->handle_create(row, make_playable_location(location.c_str(), 0));
            rows.add_item(row);
        }
        (void)swap([&](const char* path) { return page_entry == path; }, rows);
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
            // An archive only foobar2000's archive unpacker reads: it lists it, and the worker publishes what it listed.
            for (const auto release : left) {
                const auto told = outcomes_.find(release);
                if (told == outcomes_.end() || told->second.kind != doujin::entry_outcome::Kind::unpack) continue;
                set(release, State::indexing);
                std::string why;
                try {
                    why = list_with_unpacker(release, told->second, batch.places);
                } catch (const std::exception& error) {
                    why = std::string("its archive could not be listed: ") + error.what();
                }
                if (stopping()) return;
                told->second = why.empty() ? doujin::entry_outcome::Outcome{doujin::entry_outcome::Kind::gone,
                                                                            "its archive holds nothing that can be played"}
                                           : doujin::entry_outcome::Outcome{doujin::entry_outcome::Kind::retry, why};
            }
            // What the worker did not report: ready after all, or to be tried again.
            std::size_t retry = 0;
            std::vector<std::int64_t> gone;
            std::string reasons;
            for (const auto release : left) {
                auto references = SiteLinkLoader::release_references(batch.places.tracks, std::to_string(release), quiet_);
                const auto told = outcomes_.find(release);
                if (!references.empty()) {
                    fb2k::inMainThread([release, references] { Service::get().place(release, references); });
                    forget(release);
                } else if (told != outcomes_.end() && told->second.kind == doujin::entry_outcome::Kind::gone) {
                    // It can never have tracks: its entries are taken off the playlists, and the reason is said.
                    gone.push_back(release);
                    if (gone.size() <= 20) reasons += "\n  release " + std::to_string(release) + ": " + told->second.reason;
                    forget(release);
                } else {
                    ++retry;
                    if (told != outcomes_.end() && retry <= 20)
                        reasons += "\n  release " + std::to_string(release) + " (kept): " + told->second.reason;
                    set(release, State::retry, told != outcomes_.end() ? told->second.reason : std::string{});
                }
            }
            if (!gone.empty())
                fb2k::inMainThread([gone] {
                    const metadb_handle_list nothing;
                    for (const auto release : gone)
                        (void)swap([release](const char* path) { return release_of(path) == release; }, nothing);
                });
            if (retry || !gone.empty()) {
                auto summary = "DoujinStyle: of " + std::to_string(batch.releases.size()) + " releases from " + batch.address + ", ";
                if (!gone.empty()) summary += std::to_string(gone.size()) + " cannot be played and their entries were removed";
                if (retry && !gone.empty()) summary += "; ";
                if (retry) summary += std::to_string(retry) + " have no tracks yet, and their entries stay and are tried again when played";
                summary += "." + reasons;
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
    // Has foobar2000's archive unpacker list the archive through our session, and the worker keep the list and
    // publish the tracks. Says why when it could not; says nothing when the worker took the list.
    std::string list_with_unpacker(std::int64_t release, const doujin::entry_outcome::Outcome& told,
                                   const SiteLinkLoader::Folders& places) {
        const auto* format = doujin::content::archive_format_named(told.format);
        const auto address = doujin::unpacker_listing::address(told.format, told.address, doujin::discovery::release_url(release));
        const auto unread = "its archive is a " + told.format + ", which ";
        if (!format || address.empty()) return unread + "cannot be read";
        archive::ptr unpacker;
        service_enum_t<filesystem> each;
        for (filesystem::ptr one; !unpacker.is_valid() && each.next(one);) {
            archive_v3::ptr lists;
            if (!one->cast(lists)) continue;
            pfc::string8 types;
            lists->list_extensions(types);
            for (std::string_view rest = types.c_str(); !rest.empty();) {
                const auto end = rest.find_first_of(",:");
                if (rest.substr(0, end) == format->unpack_type) unpacker = lists;
                rest.remove_prefix(end == rest.npos ? rest.size() : end + 1);
            }
        }
        if (!unpacker.is_valid()) return unread + "foobar2000's archive unpacker (foo_unpack) does not read here";
        std::vector<doujin::unpacker_listing::Member> members;
        unpacker->archive_list_(address.c_str(), nullptr, [&](const char* url, const t_filestats& stats, const file::ptr&) {
            pfc::string8 outer, member;
            if (members.size() >= doujin::unpacker_listing::most_members || !url ||
                !archive_impl::g_parse_unpack_path(url, outer, member) || !doujin::unpacker_listing::named(member.c_str()))
                return;
            members.push_back({member.c_str(), stats.m_size == filesize_invalid ? 0 : stats.m_size});
        }, false, listing_stop_);
        if (members.empty()) return unread + "foobar2000's archive unpacker (foo_unpack) found nothing in";
        const auto list_file = profile_directory() / (L"archive-listing-" + std::to_wstring(release) + L".txt");
        struct Removed {
            const fs::path& file;
            ~Removed() {
                std::error_code ignored;
                fs::remove(file, ignored);
            }
        } removed{list_file};
        {
            const auto text = doujin::unpacker_listing::text(members);
            std::ofstream out(list_file, std::ios::binary | std::ios::trunc);
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            out.close();
            if (!out) return std::string("the list of its archive could not be kept for the worker");
        }
        const auto profile = profile_directory();
        const auto worker = catalog_worker(profile);
        auto command = quote_command_arg(worker.wstring()) + L" --archive-listing --cache " + quote_command_arg(places.catalog.wstring()) +
                       L" --output " + quote_command_arg(places.tracks.wstring()) + L" --release " + std::to_wstring(release) +
                       L" --url " + quote_command_arg(wide(told.address)) + L" --format " + quote_command_arg(wide(told.format)) +
                       L" --members " + quote_command_arg(list_file.wstring());
        Handle job, running, reader;
        launch_process(worker, profile, std::move(command), job, running, reader, false);
        std::string said;
        while (WaitForSingleObject(running.value, 100) == WAIT_TIMEOUT) {
            said += read_child_output(reader.value);
            if (stopping()) return {};
        }
        said += read_child_output(reader.value);
        DWORD code = 1;
        if (GetExitCodeProcess(running.value, &code) && code == 0) return {};
        // The worker's own line says the kind of failure, and names no value.
        const auto line = said.substr(0, said.find_first_of("\r\n"));
        return "the worker did not take the list of its archive" + (line.empty() ? std::string() : " (" + line.substr(0, 160) + ")");
    }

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
            const auto line = std::string(batch.again ? "again " : "search ") + utf8(page_file.wstring()) + "\t" + batch.address + "\n";
            DWORD written = 0;
            if (!WriteFile(control.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr))
                throw std::runtime_error("The indexing worker stopped taking addresses.");
        } else {
            let_worker_go();
            auto arguments = L" --output " + quote_command_arg(batch.places.tracks.wstring()) + L" --art-cache " +
                             quote_command_arg((profile_directory() / L"Artwork").wstring()) + L" --result-rows " +
                             quote_command_arg(L"--query=" + wide(batch.address)) + L" --pages 1" + batch.allowance + L" --stay" +
                             (batch.again ? L" --again" : L"");
            if (!page_file.empty()) arguments += L" " + quote_command_arg(L"--page-body=" + page_file.wstring());
            fs::path worker;
            launch_child(batch.places.catalog, arguments, job, process, reader, worker, false, &control);
            worker_catalog_ = batch.places.catalog;
            worker_tracks_ = batch.places.tracks;
            worker_allowance_ = batch.allowance;
        }
        bool ended = false;  // the worker's mark that this search is over
        auto& outcomes = outcomes_;
        outcomes.clear();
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
        auto releases = batch.releases;
        const auto wanted = [&](std::int64_t release) {
            return std::find(releases.begin(), releases.end(), release) != releases.end();
        };
        // A page entry: what the page lists is learned from the worker's rows, and takes the entry's place.
        std::vector<Wanted> listed;
        std::optional<std::int64_t> matches;
        bool placed_page = batch.page_entry.empty();
        const auto place_page = [&] {
            placed_page = true;
            std::vector<std::string> locations;
            for (const auto& release : listed) {
                const auto references = SiteLinkLoader::release_references(batch.places.tracks, std::to_string(release.release), quiet_);
                if (references.empty()) {
                    locations.push_back(doujin::entry::make(doujin::discovery::release_url(release.release)));
                    releases.push_back(release.release);
                    const std::lock_guard lock(guard_);
                    rows_[release.release] = {State::waiting, release.album, release.artist, 0, {}};
                    continue;
                }
                for (const auto& reference : references) {
                    pfc::string8 location;
                    filesystem::g_get_canonical_path(utf8(reference.wstring()).c_str(), location);
                    locations.emplace_back(location.c_str());
                }
            }
            if (const auto link = doujin::entry::read(batch.page_entry); link && doujin::entry::onward(batch.page_entry)) {
                const auto pages_in_all = matches ? std::optional((*matches + page_size - 1) / page_size)
                                                  : listed.size() >= static_cast<std::size_t>(page_size) ? std::nullopt
                                                                                                         : std::optional(link->page + 1);
                const auto more = doujin::entry::pages_after(*link, pages_in_all, page_entries);
                locations.insert(locations.end(), more.pages.begin(), more.pages.end());
                if (!more.onward.empty()) locations.push_back(more.onward);
            }
            {
                const std::lock_guard lock(guard_);
                running_ = releases;
            }
            fb2k::inMainThread([entry = batch.page_entry, locations] { replace(entry, locations); });
        };
        // A release's tracks, once all of them have been named, are its entry's replacement.
        doujin::entry::Gathered gathered;
        const auto take = [&](doujin::entry::Gathered::Tracks complete) {
            for (auto& [release, names] : complete) {
                if (!wanted(release)) continue;
                for (auto& name : names)
                    if (doujin::release_id_from_reference_path(name) == std::to_string(release) && seen.insert(name).second)
                        reported[release].push_back(std::move(name));
            }
        };
        const auto read_lines = [&] {
            output += read_child_output(reader.value);
            for (auto end = output.find('\n'); end != output.npos; end = output.find('\n')) {
                std::string_view line(output.data(), end);
                if (line.ends_with('\r')) line.remove_suffix(1);
                if (line.starts_with('\x18')) {
                    ended = true;
                } else if (const auto told = doujin::entry_outcome::read(line)) {
                    if (wanted(told->first)) outcomes[told->first] = told->second;
                } else if (const auto heard = doujin::entry::read_heard(line)) {
                    if (wanted(heard->first)) add_length(heard->first, heard->second);
                } else if (!line.empty() && static_cast<unsigned char>(line.front()) < 0x20 && line.front() != '\x1e' && line.front() != '\x16') {
                    // A track of a release, or another note of the worker's: gathered, finishing nothing by itself.
                    take(gathered.line(line, std::chrono::steady_clock::now()));
                } else if (!placed_page && line.starts_with('\x1e')) {
                    // "<release>\t<album>\t<artist>\t..."
                    line.remove_prefix(1);
                    std::vector<std::string_view> fields;
                    for (auto rest = line; fields.size() < 3;) {
                        const auto tab = rest.find('\t');
                        fields.push_back(rest.substr(0, tab));
                        if (tab == rest.npos) break;
                        rest.remove_prefix(tab + 1);
                    }
                    std::int64_t number = 0;
                    if (!fields.empty()) std::from_chars(fields[0].data(), fields[0].data() + fields[0].size(), number);
                    const auto known = std::any_of(listed.begin(), listed.end(), [&](const Wanted& one) { return one.release == number; });
                    if (number > 0 && !known)
                        listed.push_back({number, std::string(fields.size() > 1 ? fields[1] : ""), std::string(fields.size() > 2 ? fields[2] : "")});
                } else if (!placed_page && line.starts_with("Page ")) {
                    // "Page 1  ...  20 results of 1234 matches  ..."
                    if (const auto of = line.find(" results of "); of != line.npos) {
                        std::int64_t total = 0;
                        const auto digits = line.substr(of + 12);
                        const auto [stop, error] = std::from_chars(digits.data(), digits.data() + digits.size(), total);
                        if (error == std::errc{} && stop != digits.data() && total > 0) matches = total;
                    }
                } else {
                    if (!placed_page && !listed.empty() && !line.empty() && !line.starts_with('\x16')) place_page();
                    if (!line.starts_with('\x16')) take(gathered.line(line, std::chrono::steady_clock::now()));
                    swap_reported();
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
            take(gathered.settled(std::chrono::steady_clock::now()));
            swap_reported();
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
        if (!placed_page && !listed.empty()) place_page();
        take(gathered.all());
        swap_reported();
        if (!batch.page_entry.empty()) {
            const std::lock_guard lock(guard_);
            opening_.erase(batch.page_entry);
        }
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
    std::map<std::int64_t, doujin::entry_outcome::Outcome> outcomes_;  // of the batch in hand; the service's thread only
    Handle job_, process_, reader_, control_;
    fs::path worker_catalog_, worker_tracks_;
    std::wstring worker_allowance_;
    std::mutex guard_;
    std::condition_variable wake_;
    std::deque<Batch> batches_;
    std::map<std::int64_t, Row> rows_;
    std::vector<std::int64_t> running_;
    std::set<std::string> opening_;
    static constexpr std::int64_t page_size = 20;  // releases on one of the site's list pages
    static constexpr int page_entries = 10;        // later pages given an entry each before one entry stands for the rest
    SiteLinkLoader::Folders places_;
    std::int64_t play_ = 0;
    doujin::entry::AskedFor asked_for_;
    std::chrono::steady_clock::time_point asked_at_{};
    bool stopping_ = false;
    abort_callback_dummy quiet_;
    abort_callback_impl listing_stop_;  // set when the service stops: ends a listing under way
    std::thread thread_;
};

// The loader's answer for an address: the tracks of what is published, and an entry for each release that is not.
// Empty when the page gives no releases: the caller then indexes the address the older way.
inline std::vector<std::string> plan(const doujin::discovery::SiteLink& link, const std::string& address, const std::string& page,
                                     const SiteLinkLoader::Folders& places, abort_callback& abort) {
    std::vector<Service::Wanted> listed;
    std::optional<std::int64_t> pages_in_all;  // unknown: more pages, however many
    const auto text = [](const nlohmann::ordered_json& row, const char* key) {
        return row.contains(key) && row.at(key).is_string() ? row.at(key).get<std::string>() : std::string{};
    };
    try {
        if (link.kind == doujin::discovery::SiteLink::Kind::release) {
            // An address by name holds no id: the page says which release it is.
            const auto id = link.release ? link.release : doujin::discovery::release_of(page).value_or(0);
            if (!id) throw std::runtime_error("DoujinStyle did not return a recognizable release page");
            const auto read = doujin::discovery::detail(page, id, doujin::discovery::release_url(id), "");
            listed.push_back({id, text(read.at("row"), "album"), text(read.at("row"), "artist")});
        } else {
            const auto rows = doujin::discovery::listing(page, 100, false);
            for (const auto& row : rows.at("releases"))
                listed.push_back({row.at("id").get<std::int64_t>(), text(row, "album"), text(row, "artist")});
            const auto total = rows.value("total_results", nlohmann::ordered_json());
            const auto pages = rows.value("pages", nlohmann::ordered_json());
            if (pages.is_number_integer() && pages.get<std::int64_t>() > 0) pages_in_all = pages.get<std::int64_t>();
            else if (total.is_number_integer() && total.get<std::int64_t>() > 0) pages_in_all = (total.get<std::int64_t>() + 19) / 20;
            else if (listed.size() < 20) pages_in_all = link.page + 1;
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
    // A list address with more pages: each later page is an entry of its own, opened when asked for.
    if (link.kind == doujin::discovery::SiteLink::Kind::search || link.kind == doujin::discovery::SiteLink::Kind::listing) {
        const auto more = doujin::entry::pages_after(link, pages_in_all, 10);
        entries.insert(entries.end(), more.pages.begin(), more.pages.end());
        if (!more.onward.empty()) entries.push_back(more.onward);
    }
    return entries;
}

// The player asks this about every name that starts with our prefix, and fetches nothing for it.
class Input : public input_stubs {
public:
    void open(const file::ptr&, const char* path, t_input_open_reason reason, abort_callback&) {
        if (reason == input_open_info_write) throw exception_tagging_unsupported();
        path_ = path ? path : "";
        link_ = doujin::entry::read(path_);
        if (!link_) throw exception_io_unsupported_format();
        release_ = release_of(path);
        address_ = doujin::entry::address(path_);
    }
    void get_info(file_info& info, abort_callback&) {
        if (release_) return fill(info, Service::get().row(release_).value_or(Row{}), address_);
        if (!link_) throw exception_io_unsupported_format();
        info.meta_set("title", doujin::entry::page_title(*link_, doujin::entry::onward(path_), address_).c_str());
        info.meta_set("doujinstyle address", address_.c_str());
        info.set_length(0);
    }
    t_filestats2 get_stats2(std::uint32_t, abort_callback&) { return {}; }
    void decode_initialize(unsigned, abort_callback&) {
        if (release_) Service::get().play(release_);
        else Service::get().open_page(path_);
        if (link_) throw exception_io_data("DoujinStyle is indexing this; it becomes its tracks when ready.");
    }
    bool decode_run(audio_chunk&, abort_callback&) { return false; }
    bool decode_run_raw(audio_chunk& chunk, mem_block_container&, abort_callback& abort) { return decode_run(chunk, abort); }
    void decode_seek(double, abort_callback&) {}
    bool decode_can_seek() { return false; }
    void retag(const file_info&, abort_callback&) { throw exception_tagging_unsupported(); }
    void remove_tags(abort_callback&) { throw exception_tagging_unsupported(); }
    static bool g_is_our_content_type(const char*) { return false; }
    static bool g_is_our_path(const char* path, const char*) { return doujin::entry::read(path ? path : "").has_value(); }
    static GUID g_get_guid() { return {0x8c2f6d3a, 0x51be, 0x4f07, {0xa6, 0x1d, 0x3e, 0x90, 0x7b, 0x44, 0xc2, 0x15}}; }
    static const char* g_get_name() { return "DoujinStyle release not indexed yet"; }

private:
    std::int64_t release_ = 0;
    std::optional<doujin::discovery::SiteLink> link_;
    std::string path_, address_;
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
