#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// A played track's release has its references written again from the catalog (no request leaves the machine).
// A repair that was asked for, or turned on for played tracks, also re-reads the archive and opens each track
// with its decoder. The main thread only starts work and collects its result: it never waits for either.
class ReleaseHealQueue {
public:
    enum class Depth { republish, repair };

    static ReleaseHealQueue& get() {
        static ReleaseHealQueue queue;
        return queue;
    }

    void signal(std::string release, Depth depth) {
        // A repair runs once a session for a release; a republication costs little and may be asked for again
        // (a reference in use the first time is free later).
        if (closed_ || release.empty() || release.size() > 16 ||
            release.find_first_not_of("0123456789") != release.npos ||
            (depth == Depth::repair && !asked_.insert(release).second))
            return;
        auto key = release + (depth == Depth::repair ? "!" : "");
        // A repair waits for its release to go quiet; a republication asks nothing of the network and goes soon.
        (depth == Depth::repair ? settle_ : soon_).signal(std::move(key), Ask{std::move(release), depth},
                                                           std::chrono::steady_clock::now());
        arm();
    }

    void shutdown() {
        closed_ = true;
        disarm();
        settle_.clear();
        soon_.clear();
        clear_child();
        abort_.abort();
        {
            std::lock_guard lock(mutex_);
            batches_.clear();
        }
        if (decoding_.joinable()) decoding_.join();
    }

private:
    struct Ask {
        std::string release;
        Depth depth = Depth::republish;
    };
    struct Batch {
        std::string release;
        std::vector<std::string> paths;
    };

    void arm() {
        if (!timer_) timer_ = SetTimer(nullptr, 0, 500, tick);
    }

    void disarm() {
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
    }

    static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) noexcept {
        auto& queue = get();
        try { queue.run(); }
        catch (const std::exception& error) {
            console::print((std::string("DoujinStyle: release heal unavailable: ") + error.what()).c_str());
            queue.clear_child();
        } catch (...) {
            queue.clear_child();
        }
    }

    void run() {
        if (process_.value) {
            output_text_ += read_child_output(reader_.value);
            if (WaitForSingleObject(process_.value, 0) != WAIT_OBJECT_0) return;
            output_text_ += read_child_output(reader_.value);
            DWORD code = 1;
            if (!GetExitCodeProcess(process_.value, &code)) code = 1;
            finish(code == 0);
            clear_child();
        }
        if (settle_.empty() && soon_.empty()) {
            disarm();
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        auto ask = soon_.take(now);
        if (!ask) ask = settle_.take(now);
        if (!ask) return;
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) return;
        current_ = std::move(*ask);
        if (current_.depth == Depth::repair) {
            console::print(("DoujinStyle: healing release " + current_.release + " from its archive").c_str());
            launch_child(cache, L" --repair-release " + wide(current_.release) + L" --output " +
                         quote_command_arg(output_.wstring()) + L" --art-cache " +
                         quote_command_arg((profile_directory() / L"Artwork").wstring()),
                         job_, process_, reader_, worker_, true);
        } else {
            launch_child(cache, L" --republish-release " + wide(current_.release) + L" --output " +
                         quote_command_arg(output_.wstring()), job_, process_, reader_, worker_, true);
        }
    }

    void finish(bool ok) {
        const bool repair = current_.depth == Depth::repair;
        if (!ok) {
            console::print(("DoujinStyle: release " + current_.release +
                            (repair ? " could not be healed from its archive" : " could not be republished")).c_str());
            return;
        }
        std::string_view all(output_text_);
        std::vector<std::string> changed, listed;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19') && !line.starts_with('\x1c')) continue;
            const bool rewritten = line.front() == '\x19';
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (id != current_.release || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            auto& into = rewritten ? changed : listed;
            if (std::find(into.begin(), into.end(), path.get_ptr()) == into.end()) into.emplace_back(path.get_ptr());
        }
        if (!repair) {
            // Republished: the player reads again the references whose contents changed.
            if (changed.empty()) return;
            console::print(("DoujinStyle: release " + current_.release + " republished from the catalog | " +
                            std::to_string(changed.size()) + " references changed").c_str());
            reload(changed);
            return;
        }
        for (auto& path : changed)
            if (std::find(listed.begin(), listed.end(), path) == listed.end()) listed.push_back(std::move(path));
        if (listed.empty()) return;
        {
            std::lock_guard lock(mutex_);
            batches_.push_back({current_.release, std::move(listed)});
            if (decoding_running_) return;
            decoding_running_ = true;
        }
        if (decoding_.joinable()) decoding_.join();  // it has left its loop: it ends at once
        decoding_ = std::thread([this] { decode(); });
    }

    // Each waiting release's tracks through their decoders, one release after another.
    void decode() {
        for (;;) {
            Batch batch;
            {
                std::lock_guard lock(mutex_);
                if (batches_.empty() || abort_.is_aborting()) {
                    decoding_running_ = false;
                    return;
                }
                batch = std::move(batches_.front());
                batches_.pop_front();
            }
            try {
                doujin_heal_track_metadata(batch.paths, abort_);
            } catch (...) {
            }
            fb2k::inMainThread([paths = std::move(batch.paths), release = std::move(batch.release)] {
                console::print(("DoujinStyle: release " + release + " healed | " +
                                std::to_string(paths.size()) + " tracks read by their decoders").c_str());
                reload(paths);
            });
        }
    }

    static void reload(const std::vector<std::string>& paths) {
        metadb_handle_list tracks;
        for (const auto& path : paths) tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
        metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                            metadb_io_v2::op_flag_silent, nullptr);
    }

    void clear_child() {
        report_job(job_, "release heal");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 100);
        process_.reset();
        reader_.reset();
        worker_.clear();
        output_text_.clear();
    }

    doujin::heal::Settle<Ask> settle_{std::chrono::seconds(8)};
    doujin::heal::Settle<Ask> soon_{std::chrono::seconds(2)};
    std::set<std::string> asked_;
    std::mutex mutex_;
    std::deque<Batch> batches_;
    bool decoding_running_ = false;  // under mutex_
    std::thread decoding_;
    abort_callback_impl abort_;
    Ask current_;
    UINT_PTR timer_ = 0;
    bool closed_ = false;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};
