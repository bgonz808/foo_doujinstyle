#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class TrackCover : public album_art_extractor_instance {
public:
    explicit TrackCover(doujin::Descriptor track) : track_(std::move(track)) {}

    album_art_data_ptr query(const GUID& what, abort_callback& abort) override {
        static ArchivePictureCache pictures;
        abort.check();
        const auto key = doujin::sha256_key(track_.url + "\n" + track_.referrer + "\n" + track_.member + "\n" +
                                    std::string(reinterpret_cast<const char*>(&what), sizeof what));
        if (auto cached = pictures.lookup(key); cached.is_valid()) return cached;
        static doujin::art_policy::Misses misses;
        if (misses.known(key)) throw exception_album_art_not_found();
        if (!core_api::is_main_thread()) {
            static doujin::log_limit::Limiter probes;
            if (const auto say = probes.allow(); say.print)
                console::print(("DoujinStyle: album art lookup reads the archive | " + track_.filename +
                                doujin::log_limit::suffix(say)).c_str());
            bool failed = false;
            try {
                const auto container = track_.member.empty() ? doujin::art::Container::direct
                    : track_.member_data ? doujin::art::Container::member_data : doujin::art::Container::zip;
                std::shared_ptr<RangeObject> resource;
                if (!track_.member.empty())
                    resource = shared_range_object(track_.url, track_.referrer, abort, member_opening(track_.member_data));
                // Less specific pictures are looked for only while the best is under the floor.
                album_art_data_ptr best;
                std::optional<std::uint32_t> best_side;
                const auto consider = [&](const album_art_data_ptr& found) {
                    if (!found.is_valid()) return;
                    const auto side = doujin::art_policy::long_side(
                        {static_cast<const char*>(found->data()), found->size()});
                    if (!best.is_valid() || doujin::art_policy::replaces(best_side, side)) {
                        best = found;
                        best_side = side;
                    }
                };
                const auto settled = [&] {
                    return best.is_valid() && (!best_side || *best_side >= doujin::art_policy::floor_px);
                };
                for (const auto source : doujin::art::sources(container, art_kind(what))) {
                    if (settled()) break;
                    if (source == doujin::art::Source::embedded) {
                        consider(extract_member_picture(track_, resource, what, abort));
                    } else if (source == doujin::art::Source::archive_folder) {
                        if (const auto type = archive_art_type(what); resource && type)
                            consider(extract_folder_picture(track_, resource, *type, abort));
                    } else {
                        consider(indexed_archive_cover(track_.release_id, abort));
                    }
                }
                // Least specific: the release page's covers already on disk (no network).
                if (best.is_valid() && !settled() && what == album_art_ids::cover_front && !track_.release_id.empty()) {
                    album_art_data_ptr site;
                    std::optional<std::uint32_t> site_side;
                    for (const auto* suffix : {"-full.img", "-page.img", ".jpg"}) {
                        const auto found = cached_site_picture((track_.release_id + suffix).c_str(), false, abort);
                        if (!found.is_valid()) continue;
                        const auto side = doujin::art_policy::long_side(
                            {static_cast<const char*>(found->data()), found->size()});
                        if (!site.is_valid() || (side && (!site_side || *side > *site_side))) {
                            site = found;
                            site_side = side;
                        }
                    }
                    if (site.is_valid() && doujin::art_policy::replaces(best_side, site_side)) best = site;
                }
                if (best.is_valid()) return pictures.remember(key, best);
            } catch (const exception_aborted&) {
                throw;
            } catch (const std::exception&) {
                failed = true;
            }
            misses.remember(key, failed);
        }
        throw exception_album_art_not_found();
    }

private:
    doujin::Descriptor track_;
};
