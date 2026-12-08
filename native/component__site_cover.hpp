#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class SiteCover : public album_art_extractor_instance_v2 {
public:
    explicit SiteCover(std::vector<std::string> releases = {}) : releases_(std::move(releases)) {}

    album_art_data_ptr query(const GUID& what, abort_callback& abort) override {
        if (releases_.empty() || what != album_art_ids::cover_front) throw exception_album_art_not_found();
        for (const auto& id : releases_) {
            abort.check();
            // Largest first: the full cover, the page's own, the thumbnail.
            const auto name = id + ".jpg";
            const auto referrer = release_url(id);
            if (auto picture = cached_site_picture((id + "-full.img").c_str(), false, abort); picture.is_valid())
                return picture;
            // The site's default cover means the release has no art.
            const auto link = recorded_cover_link(id);
            if (!link || !link->starts_with("covers/default_cover.")) {
                std::vector<std::string> paths;
                if (link) paths.push_back("/" + *link);
                else paths = {"/covers/" + id + ".jpg", "/covers/" + id + ".png"};
                for (const auto& at : paths)
                    if (auto picture = remote_site_picture(at, referrer, false, abort); picture.is_valid()) {
                        keep_site_picture(id + "-full.img", picture);
                        return picture;
                    }
            }
            if (auto picture = cached_site_picture((id + "-page.img").c_str(), false, abort); picture.is_valid())
                return picture;
            if (auto picture = cached_site_picture(name.c_str(), false, abort); picture.is_valid()) return picture;
            if (auto picture = remote_site_picture("/thumbs/" + name, referrer, false, abort); picture.is_valid())
                return picture;
        }
        // Never the site icon.
        throw exception_album_art_not_found();
    }

    album_art_path_list::ptr query_paths(const GUID&, abort_callback&) override {
        return fb2k::service_new<album_art_path_list_dummy>();
    }
private:
    std::vector<std::string> releases_;
};
