#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class BuildSeekIndexMenu : public contextmenu_item_simple {
    GUID get_parent() override { return doujin_menu_id; }
    unsigned get_num_items() override { return 1; }
    GUID get_item_guid(unsigned) override { return {0x14731de4, 0xf352, 0x4006, {0xad,0xc8,0x57,0x7e,0x1a,0x18,0x6f,0x52}}; }
    void get_item_name(unsigned, pfc::string_base& out) override { out = doujin::menu_label::build_seek_index.data(); }
    bool get_item_description(unsigned, pfc::string_base& out) override {
        out = "Fill missing seek checkpoints for the compressed (DEFLATE) ZIP members of the selected tracks.";
        return true;
    }
    bool context_get_display(unsigned item, metadb_handle_list_cref items, pfc::string_base& out,
                             unsigned& flags, const GUID& caller) override {
        return !paths(items).empty() && contextmenu_item_simple::context_get_display(item, items, out, flags, caller);
    }
    void context_command(unsigned, metadb_handle_list_cref items, const GUID&) override {
        auto selected = paths(items);
        if (selected.empty()) return;
        auto callback = threaded_process_callback_lambda::create(
            [selected = std::move(selected)](threaded_process_status& progress, abort_callback& abort) {
                static std::mutex job;
                std::unique_lock lock(job, std::try_to_lock);
                if (!lock.owns_lock()) {
                    console::print("DoujinStyle: a seek index job is already running");
                    return;
                }
                const auto started = PlaybackClock::now();
                std::vector<doujin::MemberKey> keys;
                std::vector<std::pair<std::string, doujin::Descriptor>> tracks;
                for (const auto& path : selected) {
                    abort.check();
                    try {
                        file::ptr file;
                        filesystem::g_open_read(file, path.c_str(), abort);
                        auto track = read_playback_reference(file, path.c_str(), abort);
                        if (track.member.empty()) continue;
                        keys.push_back({track.url, track.member});
                        tracks.emplace_back(path, std::move(track));
                    } catch (const exception_aborted&) { throw; }
                    catch (const std::exception& error) {
                        console::print(("DoujinStyle: seek index | " + path + " | " + error.what()).c_str());
                    }
                }
                const auto members = doujin::distinct_members(keys);
                std::size_t built = 0, skipped = 0;
                std::uint64_t fetched = 0;
                for (std::size_t index = 0; index < members.size(); ++index) {
                    abort.check();
                    const auto found = std::find_if(tracks.begin(), tracks.end(), [&](const auto& entry) {
                        return doujin::MemberKey{entry.second.url, entry.second.member} == members[index];
                    });
                    const auto& [path, track] = *found;
                    progress.set_item_path(path.c_str());
                    progress.set_progress_secondary(index, members.size());
                    try {
                        const auto resource = shared_range_object(track.url, track.referrer, abort);
                        const auto body_at_start = resource->body_bytes();
                        const auto entry = locate_member(*resource, track.member, abort, track.zip_locator);
                        const auto* packed = entry ? doujin::packing::of(entry->method) : nullptr;
                        if (!packed || packed->restore_points != doujin::packing::Support::yes) {
                            ++skipped;
                            console::print(("DoujinStyle: seek index | " + track.member +
                                            " | not a compressed ZIP member; it seeks without an index").c_str());
                            continue;
                        }
                        if (entry->packed_size > 128 * doujin::checkpoint_mib || entry->size > 256 * doujin::checkpoint_mib) {
                            ++skipped;
                            console::print(("DoujinStyle: seek index | " + track.member +
                                            " | over the job's 128 MiB packed or 256 MiB output limit").c_str());
                            continue;
                        }
                        shared_deflated_member(resource, *entry, abort)->build_checkpoints(progress, abort);
                        fetched += resource->body_bytes() - body_at_start;
                        ++built;
                    } catch (const exception_aborted&) { throw; }
                    catch (const std::exception& error) {
                        ++skipped;
                        console::print(("DoujinStyle: seek index | " + track.member + " | " + error.what()).c_str());
                    }
                }
                progress.set_progress_secondary(members.size(), std::max<std::size_t>(members.size(), 1));
                console::print(("DoujinStyle: seek index pass complete | " + std::to_string(built) + " of " +
                                std::to_string(members.size()) + " members indexed, " + std::to_string(skipped) +
                                " skipped | " + elapsed_text(started) + " | " + std::to_string(fetched) +
                                " archive response bytes").c_str());
            });
        threaded_process::g_run_modeless(callback, threaded_process::flag_show_abort |
            threaded_process::flag_show_delayed | threaded_process::flag_show_progress |
            threaded_process::flag_show_progress_dual,
            core_api::get_main_window(), "Build DoujinStyle seek index");
    }
    // The selected DoujinStyle tracks (others are ignored).
    static std::vector<std::string> paths(metadb_handle_list_cref items) {
        std::vector<std::string> found;
        const auto count = std::min<t_size>(items.get_count(), 5000);
        for (t_size index = 0; index < count; ++index)
            if (std::string_view path = items[index]->get_path(); path.ends_with(".djt")) found.emplace_back(path);
        return found;
    }
};
