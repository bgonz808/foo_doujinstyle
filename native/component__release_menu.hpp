#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class ReleaseMenu : public contextmenu_item_simple {
    GUID get_parent() override { return doujin_menu_id; }
    unsigned get_num_items() override { return 2; }
    GUID get_item_guid(unsigned item) override {
        if (item == 1) return {0x066f609b, 0xaad1, 0x403d, {0x9f,0xe1,0xf3,0xbe,0x89,0x29,0xee,0x74}};
        return {0xaccd21f5, 0xaba6, 0x4de1, {0x84,0x1d,0xb5,0xaa,0x08,0xc3,0x99,0xd2}};
    }
    void get_item_name(unsigned item, pfc::string_base& out) override {
        out = (item == 1 ? doujin::menu_label::repair_metadata : doujin::menu_label::open_release).data();
    }
    bool get_item_description(unsigned item, pfc::string_base& out) override {
        out = item == 1 ? "Re-read the selected tracks' releases from their archives and republish their tracks."
                        : "Open the DoujinStyle listing of the selected tracks' release in the default browser.";
        return true;
    }
    bool context_get_display(unsigned item, metadb_handle_list_cref data, pfc::string_base& out,
                             unsigned& flags, const GUID& caller) override {
        const bool shown = item == 1 ? !release_ids(data).empty() : !url(data).empty();
        return shown && contextmenu_item_simple::context_get_display(item, data, out, flags, caller);
    }
    void context_command(unsigned item, metadb_handle_list_cref data, const GUID&) override {
        if (item == 1) {
            for (auto& release : release_ids(data)) {
                console::print(("DoujinStyle: repair requested for release " + release).c_str());
                doujin_heal_release(std::move(release));
            }
            return;
        }
        const auto link = url(data);
        if (!link.empty()) {
            const auto target = http_wide(link);
            ShellExecuteW(core_api::get_main_window(), L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    // The release when every selected item is a DoujinStyle track, or an entry, of the same one.
    static std::string url(metadb_handle_list_cref data) {
        const auto count = data.get_count();
        if (!count || count > 5000) return {};
        std::vector<std::string> releases;
        for (t_size index = 0; index < count; ++index) {
            releases.push_back(release_of(data[index]));
            if (releases.back().empty() || releases.back() != releases.front()) return {};
        }
        return doujin::common_release(releases);
    }
    // Every distinct DoujinStyle release among the selected tracks (at most 64).
    static std::vector<std::string> release_ids(metadb_handle_list_cref data) {
        std::vector<std::string> ids;
        const auto count = std::min<t_size>(data.get_count(), 5000);
        for (t_size index = 0; index < count && ids.size() < 64; ++index) {
            auto id = doujin::release_id_from_filename(data[index]->get_path());
            if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(std::move(id));
        }
        return ids;
    }
    static std::string release_of(const metadb_handle_ptr& item) {
        // An entry not indexed yet stands for its release's address.
        if (auto pending = doujin::entry::release_address(item->get_path()); !pending.empty()) return pending;
        if (!std::string_view(item->get_path()).ends_with(".djt")) return {};
        file_info_impl info;
        if (item->get_info(info)) {
            const auto* value = info.meta_get("DOUJINSTYLE URL", 0);
            if (value && is_release_site(value)) return value;
        }
        const auto id = doujin::release_id_from_filename(item->get_path());
        return id.empty() ? std::string() : release_url(id);
    }
};
