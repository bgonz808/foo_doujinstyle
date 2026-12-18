#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// One of the site's addresses opened in foobar2000 (File > Open location, a link dropped on a playlist, the command
// line) becomes the tracks it names. foobar2000 fetches a web address itself and offers the page to playlist
// loaders by content type; this one takes web pages, and declines every address site_links.hpp does not read, so
// any other page goes on as if this loader were not here.
class SiteLinkLoader : public playlist_loader {
public:
    void open(const char* path, const service_ptr_t<file>&, playlist_loader_callback::ptr callback, abort_callback& abort) override {
        const auto link = doujin::discovery::read_link(path ? path : "");
        if (!link) throw exception_io_unsupported_format();
        if (link->kind != doujin::discovery::SiteLink::Kind::release) {
            say("This DoujinStyle address lists several releases. Paste it into DoujinStyle Search to see them.");
            return;
        }
        const auto references = release_references(tracks_folder(abort), std::to_string(link->release), abort);
        if (references.empty()) {
            say("Release " + std::to_string(link->release) + " is not in your catalog yet. Find it in DoujinStyle Search first.");
            return;
        }
        for (const auto& reference : references) {
            pfc::string8 location;
            filesystem::g_get_canonical_path(utf8(reference.wstring()).c_str(), location);
            metadb_handle_ptr track;
            callback->handle_create(track, make_playable_location(location, 0));
            callback->on_entry(track, playlist_loader_callback::entry_from_playlist, filestats_invalid, false);
        }
    }

    void write(const char*, const service_ptr_t<file>&, metadb_handle_list_cref, abort_callback&) override {
        throw pfc::exception_not_implemented();
    }
    const char* get_extension() override { return "doujinstyle-link"; }  // no file has it: addresses arrive by content type
    bool can_write() override { return false; }
    bool is_our_content_type(const char* type) override { return type && std::string_view(type).starts_with("text/html"); }
    bool is_associatable() override { return false; }

private:
    // The published tracks folder is a setting, read on the main thread.
    static fs::path tracks_folder(abort_callback& abort) {
        if (core_api::is_main_thread()) return configured_path(export_path, default_output);
        const auto answer = std::make_shared<std::promise<fs::path>>();
        auto waiting = answer->get_future();
        fb2k::inMainThread([answer] {
            try {
                answer->set_value(configured_path(export_path, default_output));
            } catch (...) {
                answer->set_exception(std::current_exception());
            }
        });
        while (waiting.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) abort.check();
        return waiting.get();
    }

    // A release's references in playing order: disc, track, then name.
    static std::vector<fs::path> release_references(const fs::path& folder, const std::string& release, abort_callback& abort) {
        struct Placed {
            std::pair<unsigned, unsigned> at;
            fs::path path;
        };
        std::vector<Placed> found;
        const auto prefix = wide(release) + L"-";
        std::error_code error;
        for (fs::recursive_directory_iterator at(folder, fs::directory_options::skip_permission_denied, error), end;
             !error && at != end; at.increment(error)) {
            abort.check();
            const auto& candidate = at->path();
            if (candidate.extension() != L".djt" || !candidate.filename().wstring().starts_with(prefix)) continue;
            std::pair<unsigned, unsigned> place{};
            try {
                std::ifstream text(candidate, std::ios::binary);
                const std::string content((std::istreambuf_iterator<char>(text)), std::istreambuf_iterator<char>());
                place = doujin::disc_and_track(doujin::parse_descriptor(content));
            } catch (const std::exception&) {
                continue;  // not one of ours after all
            }
            found.push_back({place, candidate});
        }
        std::ranges::sort(found, [](const Placed& a, const Placed& b) {
            return a.at != b.at ? a.at < b.at : a.path.filename() < b.path.filename();
        });
        std::vector<fs::path> out;
        out.reserve(found.size());
        for (auto& item : found) out.push_back(std::move(item.path));
        return out;
    }

    static void say(std::string text) {
        fb2k::inMainThread([text = std::move(text)] { popup_message::g_show(text.c_str(), "DoujinStyle"); });
    }
};
