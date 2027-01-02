#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

class ArchiveFilesystem : public filesystem {
public:
    bool is_our_path(const char* path) override {
        return path && (std::string_view(path).starts_with(archive_prefix) || std::string_view(path).starts_with(member_prefix));
    }
    bool get_canonical_path(const char* path, pfc::string_base& out) override {
        if (!is_our_path(path)) return false;
        out = path;
        return true;
    }
    bool get_display_path(const char* path, pfc::string_base& out) override {
        if (!is_our_path(path)) return false;
        out = "DoujinStyle remote ZIP";
        return true;
    }
    void open(file::ptr& out, const char* path, t_open_mode mode, abort_callback& abort) override {
        if ((mode & open_mode_mask) != open_mode_read) throw exception_io_denied();
        const bool inner = std::string_view(path).starts_with(member_prefix);
        const auto [url, referrer, member, zip_locator, member_data, member_coding] = as_io([&] {
            std::string_view locator(path);
            if (inner) {
                locator.remove_prefix(member_prefix.size());
                const auto slash = locator.find('/');
                if (slash == locator.npos || slash + 1 == locator.size())
                    throw std::runtime_error("invalid remote audio member address");
                locator = locator.substr(0, slash);
            } else {
                const auto* format = doujin::content::archive_format_of_address(locator);
                if (!locator.starts_with(archive_prefix) || !format)
                    throw std::runtime_error("invalid remote archive address");
                locator.remove_prefix(archive_prefix.size());
                locator.remove_suffix(format->outer_suffix.size());
            }
            const auto member_separator = locator.find('~');
            const auto member_address = member_separator == locator.npos ? std::string_view{} :
                                        locator.substr(member_separator + 1);
            // '!' = ZIP locator, '@' = published container member place (a RAR member: its data, and its coding).
            const auto locator_separator = member_address.find_first_of("!@");
            auto member = doujin::decode_hex(member_address.substr(0, locator_separator));
            std::optional<doujin::ZipLocator> zip_locator;
            std::optional<doujin::MemberData> member_data;
            std::optional<doujin::MemberCoding> member_coding;
            if (locator_separator != member_address.npos) {
                if (member.empty()) throw std::runtime_error("missing remote audio member name");
                const auto tail = member_address.substr(locator_separator + 1);
                if (member_address[locator_separator] == '!') zip_locator = doujin::parse_zip_locator(tail);
                else {
                    const auto place = doujin::parse_member_place(tail);
                    member_data = place.data;
                    member_coding = place.coding;
                }
            }
            locator = locator.substr(0, member_separator);
            const auto dot = locator.find('.');
            auto value = doujin::decode_hex(locator.substr(0, dot));
            auto source = dot == locator.npos ? std::string() : doujin::decode_hex(locator.substr(dot + 1));
            doujin::validate_archive_url(value);
            if (!source.empty()) doujin::validate_url(source);
            if (inner && member.empty()) throw std::runtime_error("missing remote audio member name");
            return std::tuple{std::move(value), std::move(source), std::move(member), std::move(zip_locator),
                              member_data, member_coding};
        });
        auto resource = as_io([&] { return shared_range_object(url, referrer, abort, member_opening(member_data, member_coding.has_value())); });
        if (member.empty()) {
            doujin::host_trace::emit("component.archive.whole_outer.open");
            out = fb2k::service_new<RangeCursor>(resource, 0, resource->size());
        } else {
            const auto entry = member_data ? doujin::member_from_data(*member_data, resource->size(), member_coding)
                                           : locate_member(*resource, member, abort, zip_locator);
            if (!entry) throw exception_io_data("Archive member no longer matches the archive");
            if (inner) {
                out = open_member_cursor(resource, *entry, abort);
            } else {
                auto envelope = as_io([&] { return doujin::make_single_member_zip(*entry, member); });
                out = fb2k::service_new<RangeCursor>(resource, entry->offset, entry->packed_size, std::move(envelope));
            }
        }
    }
    void get_stats(const char* path, t_filestats& stats, bool& writable, abort_callback& abort) override {
        file::ptr reader;
        open(reader, path, open_mode_read, abort);
        stats = reader->get_stats(abort);
        writable = false;
    }
    bool is_remote(const char*) override { return true; }
    bool supports_content_types() override { return false; }
    void list_directory(const char*, directory_callback&, abort_callback&) override {
        throw exception_io_denied();
    }
    void remove(const char*, abort_callback&) override { throw exception_io_denied(); }
    void move(const char*, const char*, abort_callback&) override { throw exception_io_denied(); }
    void create_directory(const char*, abort_callback&) override { throw exception_io_denied(); }
};
