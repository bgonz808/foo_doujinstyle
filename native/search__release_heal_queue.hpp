#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// Repairs a whole release (as "Repair track metadata") the first time one of its tracks plays.
class ReleaseHealQueue {
public:
    static ReleaseHealQueue& get() {
        static ReleaseHealQueue queue;
        return queue;
    }

    void signal(std::string release) {
        if (closed_ || release.empty() || release.size() > 16 ||
            release.find_first_not_of("0123456789") != release.npos || !asked_.insert(release).second)
            return;
        auto key = release;
        settle_.signal(std::move(key), std::move(release), std::chrono::steady_clock::now());
        arm();
    }

    void shutdown() {
        closed_ = true;
        disarm();
        settle_.clear();
        clear_child();
        abort_.abort();
        if (decoding_.joinable()) decoding_.join();
    }

private:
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
        if (settle_.empty()) {
            disarm();
            return;
        }
        auto release = settle_.take(std::chrono::steady_clock::now());
        if (!release) return;
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) return;
        current_ = std::move(*release);
        console::print(("DoujinStyle: healing release " + current_ + " from its archive (a track of it played)").c_str());
        launch_child(cache, L" --repair-release " + wide(current_) + L" --output " + quote_command_arg(output_.wstring()) +
                     L" --art-cache " + quote_command_arg((profile_directory() / L"Artwork").wstring()),
                     job_, process_, reader_, worker_, true);
    }

    void finish(bool ok) {
        if (!ok) {
            console::print(("DoujinStyle: release " + current_ + " could not be healed from its archive").c_str());
            return;
        }
        std::string_view all(output_text_);
        std::vector<std::string> paths;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19') && !line.starts_with('\x1c')) continue;
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (id != current_ || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            if (std::find(paths.begin(), paths.end(), path.get_ptr()) == paths.end()) paths.emplace_back(path.get_ptr());
        }
        if (paths.empty()) return;
        if (decoding_.joinable()) decoding_.join();
        decoding_ = std::thread([this, paths = std::move(paths), release = current_] {
            try {
                doujin_heal_track_metadata(paths, abort_);
            } catch (...) {
            }
            fb2k::inMainThread([paths, release] {
                metadb_handle_list tracks;
                for (const auto& path : paths) tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
                console::print(("DoujinStyle: release " + release + " healed | " +
                                std::to_string(tracks.get_count()) + " tracks read by their decoders").c_str());
                metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                                    metadb_io_v2::op_flag_silent, nullptr);
            });
        });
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

    doujin::heal::Settle<std::string> settle_{std::chrono::seconds(8)};
    std::set<std::string> asked_;
    std::thread decoding_;
    abort_callback_impl abort_;
    std::string current_;
    UINT_PTR timer_ = 0;
    bool closed_ = false;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};
