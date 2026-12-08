#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

class CatalogLookupQueue {
public:
    static CatalogLookupQueue& get() {
        static CatalogLookupQueue queue;
        return queue;
    }

    void configure() {
        stop();
        if (!join_bangumi.get()) return;
        scanning_ = true;
        playlist_ = item_ = 0;
        arm();
    }

    // Discovery can be followed by stronger evidence when the ZIP is indexed.
    void signal(std::string id, unsigned strength = 1) {
        if (closed_ || !join_bangumi.get() || id.empty() || id.size() > 16 ||
            id.find_first_not_of("0123456789") != id.npos) return;
        if (const auto active = active_.find(id); active != active_.end() && strength <= active->second) return;
        if (const auto prior = memo_.find(id); prior != memo_.end() && strength <= prior->second.strength &&
            GetTickCount64() - prior->second.at < 120000) return;
        const auto [next, created] = pending_.try_emplace(std::move(id), strength);
        if (!created) next->second = std::max(next->second, strength);
        arm();
    }

    void signal_track(const metadb_handle_ptr& track) {
        if (track.is_valid() && join_bangumi.get()) signal(doujin::release_id_from_filename(track->get_path()));
    }

    void stop() {
        disarm();
        clear_child();
        pending_.clear();
        memo_.clear();
        scanning_ = false;
    }

    void shutdown() { closed_ = true; stop(); }

private:
    struct Completed { unsigned strength; ULONGLONG at; };

    void arm() {
        if (!timer_) timer_ = SetTimer(nullptr, 0, 150, tick);
    }

    void disarm() {
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
    }

    static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) noexcept {
        auto& queue = get();
        try { queue.run(); }
        catch (const std::exception& error) {
            console::print((std::string("DoujinStyle: background catalog lookup unavailable: ") + error.what()).c_str());
            queue.stop();
        } catch (...) {
            queue.stop();
        }
    }

    void scan_playlists() {
        const auto manager = playlist_manager::get();
        for (unsigned work = 0; work < 512 && pending_.size() < 128; ++work) {
            if (playlist_ >= manager->get_playlist_count()) {
                scanning_ = false;
                return;
            }
            if (item_ >= manager->playlist_get_item_count(playlist_)) {
                ++playlist_;
                item_ = 0;
                continue;
            }
            signal_track(manager->playlist_get_item_handle(playlist_, item_++));
        }
    }

    void run() {
        if (!join_bangumi.get()) {
            stop();
            return;
        }
        if (scanning_) scan_playlists();
        if (process_.value) {
            output_text_ += read_child_output(reader_.value);
            if (WaitForSingleObject(process_.value, 0) != WAIT_OBJECT_0) return;
            output_text_ += read_child_output(reader_.value);
            publish_results();
            for (const auto& [id, strength] : active_) memo_[id] = {strength, GetTickCount64()};
            clear_child();
        }
        if (pending_.empty()) {
            if (!scanning_) disarm();
            return;
        }
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) {
            stop();
            return;
        }
        const auto profile = profile_directory();
        worker_ = catalog_worker(profile);
        std::wstring command = quote_command_arg(worker_.wstring()) + L" --bangumi " +
            quote_command_arg(cache.wstring()) + L" " + quote_command_arg(output_.wstring());
        while (!pending_.empty() && active_.size() < 6) {
            auto entry = pending_.extract(pending_.begin());
            command += L" " + wide(entry.key());
            active_.insert(std::move(entry));
        }
        // Deferred off the playback callback and independent of the Search dialog.
        launch_process(worker_, profile, std::move(command), job_, process_, reader_, true);
    }

    void publish_results() {
        std::string_view all(output_text_);
        metadb_handle_list tracks;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19')) {
                if (!line.empty()) console::print((std::string("DoujinStyle: ") + std::string(line)).c_str());
                continue;
            }
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (!active_.contains(std::string(id)) || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
        }
        if (tracks.get_count())
            metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                                metadb_io_v2::op_flag_silent, nullptr);
    }

    void clear_child() {
        report_job(job_, "lookup");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 100);
        process_.reset();
        reader_.reset();
        worker_.clear();
        active_.clear();
        output_text_.clear();
    }

    UINT_PTR timer_ = 0;
    bool scanning_ = false, closed_ = false;
    t_size playlist_ = 0, item_ = 0;
    std::map<std::string, unsigned> pending_, active_;
    std::unordered_map<std::string, Completed> memo_;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};
