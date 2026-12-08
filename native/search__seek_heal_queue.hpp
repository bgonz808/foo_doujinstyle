#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

class SeekHealQueue {
public:
    static SeekHealQueue& get() {
        static SeekHealQueue queue;
        return queue;
    }

    void signal(SeekHeal heal) {
        if (closed_ || heal.release.empty() || heal.release.size() > 16 ||
            heal.release.find_first_not_of("0123456789") != heal.release.npos || heal.url.empty() ||
            heal.member.empty() || heal.map.empty() || !heal.points)
            return;
        auto key = utf8(heal.map.wstring());
        if (const auto healed = healed_.find(key); healed != healed_.end() && healed->second == heal.points) return;
        settle_.signal(std::move(key), std::move(heal), std::chrono::steady_clock::now());
        arm();
    }

    void shutdown() {
        closed_ = true;
        disarm();
        settle_.clear();
        clear_child();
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
            console::print((std::string("DoujinStyle: reference heal unavailable: ") + error.what()).c_str());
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
        auto heal = settle_.take(std::chrono::steady_clock::now());
        if (!heal) return;
        const auto cache = configured_path(cache_path, default_catalog);
        output_ = configured_path(export_path, default_output);
        if (!cache.is_absolute() || !output_.is_absolute() || !fs::exists(cache)) return;
        const auto profile = profile_directory();
        worker_ = catalog_worker(profile);
        current_ = std::move(*heal);
        std::wstring command = quote_command_arg(worker_.wstring()) + L" --heal-seek-map --cache " +
            quote_command_arg(cache.wstring()) + L" --output " + quote_command_arg(output_.wstring()) +
            L" --release " + wide(current_.release) + L" --map " + quote_command_arg(current_.map.wstring()) +
            L" --crc " + std::to_wstring(current_.crc) + L" --size " + std::to_wstring(current_.size) +
            L" --url " + quote_command_arg(wide(current_.url)) + L" --member " + quote_command_arg(wide(current_.member));
        launch_process(worker_, profile, std::move(command), job_, process_, reader_, true);
    }

    void finish(bool ok) {
        if (!ok) {
            console::print("DoujinStyle: reference heal from playback could not complete");
            return;
        }
        healed_[utf8(current_.map.wstring())] = current_.points;
        std::string_view all(output_text_);
        metadb_handle_list tracks;
        while (!all.empty()) {
            const auto end = all.find('\n');
            auto line = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x19')) continue;
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const auto id = line.substr(0, tab), name = line.substr(tab + 1);
            if (id != current_.release || doujin::release_id_from_reference_path(name) != id) continue;
            pfc::string8 path;
            filesystem::g_get_canonical_path(utf8((output_ / wide(name)).wstring()).c_str(), path);
            tracks.add_item(metadb::get()->handle_create(path.c_str(), 0));
        }
        if (!tracks.get_count()) return;
        console::print(("DoujinStyle: references healed from playback | " + std::to_string(tracks.get_count()) +
                        " updated").c_str());
        metadb_io_v2::get()->load_info_async(tracks, metadb_io::load_info_force, core_api::get_main_window(),
                                            metadb_io_v2::op_flag_silent, nullptr);
    }

    void clear_child() {
        report_job(job_, "heal");
        job_.reset();
        if (process_.value) WaitForSingleObject(process_.value, 100);
        process_.reset();
        reader_.reset();
        worker_.clear();
        output_text_.clear();
    }

    doujin::heal::Settle<SeekHeal> settle_{std::chrono::seconds(8)};
    std::map<std::string, std::size_t> healed_;
    SeekHeal current_;
    UINT_PTR timer_ = 0;
    bool closed_ = false;
    Handle job_, process_, reader_;
    fs::path worker_, output_;
    std::string output_text_;
};
