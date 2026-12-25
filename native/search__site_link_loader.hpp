#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

// One of the site's addresses opened in foobar2000 (File > Open location, a link dropped on a playlist, the command
// line) becomes the tracks it names. foobar2000 fetches a web address itself and offers the page to playlist
// loaders by content type; this one takes web pages, and declines every address site_links.hpp does not read, so
// any other page goes on as if this loader were not here.
//
// A release already published is listed from its references. Anything else (a release not seen before, a search,
// a listing page, the random page) is handed to the worker as a search for that address: it lists, indexes and
// publishes, inside foobar2000's own progress window, and stops when the listener cancels.
// The published tracks folder and the catalog.
struct SiteLinkLoaderFolders {
    fs::path tracks, catalog;
};

namespace entries {
std::vector<std::string> plan(const doujin::discovery::SiteLink& link, const std::string& address, const std::string& page,
                              const SiteLinkLoaderFolders& places, abort_callback& abort);
}

class SiteLinkLoader : public playlist_loader {
public:
    using Folders = SiteLinkLoaderFolders;

    void open(const char* path, const service_ptr_t<file>& page, playlist_loader_callback::ptr callback, abort_callback& abort) override {
        const auto link = doujin::discovery::read_link(path ? path : "");
        if (!link) throw exception_io_unsupported_format();
        const auto places = folders(abort);
        // What is published arrives as tracks; what is not arrives as an entry that becomes its tracks when indexed
        // (search__playlist_entries.hpp). A page that cannot be read that way is indexed here, as before.
        std::string body(4u << 20, ' ');
        body.resize(page.is_valid() ? page->read(body.data(), body.size(), abort) : 0);
        {  // the player fetched this page itself before asking: that request is recorded too (site_ledger.hpp)
            const auto address = doujin::discovery::link_url(*link);
            doujin::site_ledger::Request fetched;
            fetched.started = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            fetched.who = "player";
            fetched.process = GetCurrentProcessId();
            fetched.method = "GET";
            fetched.kind = doujin::site_ledger::kind("GET", address);
            fetched.status = body.empty() ? 0 : 200;
            fetched.bytes = static_cast<std::int64_t>(body.size());
            fetched.target = doujin::site_ledger::target(address);
            if (places.catalog.is_absolute()) doujin::site_ledger::append(places.catalog.parent_path() / "site-requests.tsv", fetched);
        }
        if (const auto planned = entries::plan(*link, doujin::discovery::link_url(*link), body, places, abort); !planned.empty()) {
            for (const auto& location : planned) {
                metadb_handle_ptr item;
                callback->handle_create(item, make_playable_location(location.c_str(), 0));
                callback->on_entry(item, playlist_loader_callback::entry_from_playlist, filestats_invalid, false);
            }
            return;
        }
        std::vector<fs::path> references;
        if (link->kind == doujin::discovery::SiteLink::Kind::release && link->release)
            references = release_references(places.tracks, std::to_string(link->release), abort);
        const auto address = doujin::discovery::link_url(*link);
        if (references.empty()) references = indexed(places, address, callback, abort);
        if (references.empty()) {
            say("No tracks could be added from this address:\n\n" + address +
                "\n\nNothing playable was found there. DoujinStyle Search shows what it lists and why a release has no tracks.");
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

    // The published tracks folder and the catalog are settings, read on the main thread.
    static Folders folders(abort_callback& abort) {
        const auto read = [] {
            return Folders{configured_path(export_path, default_output), configured_path(cache_path, default_catalog)};
        };
        if (core_api::is_main_thread()) return read();
        const auto answer = std::make_shared<std::promise<Folders>>();
        auto waiting = answer->get_future();
        fb2k::inMainThread([answer, read] {
            try {
                answer->set_value(read());
            } catch (...) {
                answer->set_exception(std::current_exception());
            }
        });
        while (waiting.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) abort.check();
        return waiting.get();
    }

    struct Placed {
        std::tuple<std::string, unsigned, unsigned, std::string> at;
        fs::path path;
    };

    static std::optional<Placed> placed(const fs::path& reference) {
        try {
            std::ifstream text(reference, std::ios::binary);
            const std::string content((std::istreambuf_iterator<char>(text)), std::istreambuf_iterator<char>());
            return Placed{doujin::playing_place(doujin::parse_descriptor(content)), reference};
        } catch (const std::exception&) {
            return std::nullopt;  // not one of ours after all
        }
    }

    // Playing order: folder in the archive, disc, track, then place in the archive; names as the player sorts them.
    static std::vector<fs::path> ordered(std::vector<Placed> found) {
        std::ranges::sort(found, [](const Placed& a, const Placed& b) {
            if (doujin::plays_before(a.at, b.at, pfc::naturalSortCompare)) return true;
            if (doujin::plays_before(b.at, a.at, pfc::naturalSortCompare)) return false;
            return a.path.filename() < b.path.filename();
        });
        std::vector<fs::path> out;
        out.reserve(found.size());
        for (auto& item : found) out.push_back(std::move(item.path));
        return out;
    }

    static std::vector<fs::path> release_references(const fs::path& folder, const std::string& release, abort_callback& abort) {
        std::vector<Placed> found;
        const auto prefix = wide(release) + L"-";
        std::error_code error;
        for (fs::recursive_directory_iterator at(folder, fs::directory_options::skip_permission_denied, error), end;
             !error && at != end; at.increment(error)) {
            abort.check();
            const auto& candidate = at->path();
            if (candidate.extension() != L".djt" || !candidate.filename().wstring().starts_with(prefix)) continue;
            if (auto reference = placed(candidate)) found.push_back(std::move(*reference));
        }
        return ordered(std::move(found));
    }

    // The worker searches for the address, indexes what it lists and publishes; the references it reports, release
    // by release in the order listed, each in playing order. Cancelling ends the worker.
    static std::vector<fs::path> indexed(const Folders& places, const std::string& address,
                                         const playlist_loader_callback::ptr& callback, abort_callback& abort) {
        if (!places.catalog.is_absolute() || !places.tracks.is_absolute()) return {};
        Handle job, process, reader;
        fs::path worker;
        launch_child(places.catalog,
                     L" --output " + quote_command_arg(places.tracks.wstring()) + L" --art-cache " +
                         quote_command_arg((profile_directory() / L"Artwork").wstring()) + L" --result-rows " +
                         quote_command_arg(L"--query=" + wide(address)) + L" --pages 1",
                     job, process, reader, worker);
        std::string output, shown;
        for (;;) {
            output += read_child_output(reader.value);
            // The progress window shows the address and how far along it is.
            if (auto now = doujin::link_progress(address, output); now != shown) {
                shown = std::move(now);
                callback->on_progress(shown.c_str());
            }
            if (WaitForSingleObject(process.value, 100) == WAIT_OBJECT_0) break;
            if (abort.is_aborting()) {
                job.reset();  // ends the worker and anything it started
                abort.check();
            }
        }
        output += read_child_output(reader.value);
        report_job(job, "link");
        std::vector<std::string> releases;
        std::map<std::string, std::vector<Placed>> by_release;
        std::set<std::string> seen;
        for (std::string_view rest(output); !rest.empty();) {
            const auto end = rest.find('\n');
            auto line = rest.substr(0, end);
            rest.remove_prefix(end == rest.npos ? rest.size() : end + 1);
            if (line.ends_with('\r')) line.remove_suffix(1);
            if (!line.starts_with('\x1c')) continue;
            line.remove_prefix(1);
            const auto tab = line.find('\t');
            if (tab == line.npos) continue;
            const std::string release(line.substr(0, tab)), name(line.substr(tab + 1));
            if (doujin::release_id_from_reference_path(name) != release || !seen.insert(name).second) continue;
            auto reference = placed(places.tracks / wide(name));
            if (!reference) continue;
            if (!by_release.contains(release)) releases.push_back(release);
            by_release[release].push_back(std::move(*reference));
        }
        std::vector<fs::path> out;
        for (const auto& release : releases)
            for (auto& reference : ordered(std::move(by_release[release]))) out.push_back(std::move(reference));
        return out;
    }

private:
    static void say(std::string text) {
        fb2k::inMainThread([text = std::move(text)] { popup_message::g_show(text.c_str(), "DoujinStyle"); });
    }
};
