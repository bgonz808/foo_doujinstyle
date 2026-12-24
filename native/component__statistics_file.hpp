#pragma once
// Part of component.cpp, included there once (#166): not a standalone header.

// Every statistics sample of this session as tab-separated rows in <profile>\DoujinStyle\Statistics,
// one file per session (the last ten kept), rewritten while samples change.
class StatisticsFile {
public:
    void start() {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t name[64];
        swprintf_s(name, L"session-%04u%02u%02u-%02u%02u%02u.tsv", now.wYear, now.wMonth, now.wDay, now.wHour,
                   now.wMinute, now.wSecond);
        name_ = name;
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) thread_.join();
        write();
    }

private:
    void run() {
        std::unique_lock lock(mutex_);
        while (!stopping_) {
            const auto seconds = statistics_file_seconds.get();
            wake_.wait_for(lock, std::chrono::seconds(seconds > 0 ? seconds : 60));
            if (stopping_) break;
            lock.unlock();
            write();
            lock.lock();
        }
    }

    void write() noexcept {
        try {
            if (statistics_file_seconds.get() <= 0) return;
            const auto generation = doujin::start_log.generation() + doujin::read_log.generation() +
                                    doujin::paint_log.generation();
            if (generation == written_) return;
            const auto profile = filesystem::g_get_native_path(core_api::get_profile_path());
            const auto parent = http_wide(profile.c_str()) + L"\\DoujinStyle";
            const auto folder = parent + L"\\Statistics";
            CreateDirectoryW(parent.c_str(), nullptr);
            CreateDirectoryW(folder.c_str(), nullptr);
            const auto header = std::strlen(doujin::stats::export_header);
            const auto text = doujin::stats::export_rows(doujin::start_log, "starts") +
                              doujin::stats::export_rows(doujin::read_log, "reads").substr(header) +
                              doujin::stats::export_rows(doujin::paint_log, "paints").substr(header);
            const auto path = folder + L"\\" + name_;
            const auto temporary = path + L".tmp";
            {
                std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
                file.write(text.data(), static_cast<std::streamsize>(text.size()));
                if (!file) return;
            }
            if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileW(temporary.c_str());
                return;
            }
            written_ = generation;
            // The timelines kept for its starts and seeks, beside it: "<name>.timelines.txt".
            const auto timelines = doujin::stats::export_timelines(doujin::start_log, "starts", [](std::uint32_t id) {
                const auto trace = doujin::timeline::book().find(id);
                return trace ? std::optional<std::string>(trace->text()) : std::nullopt;
            });
            const auto beside = timelines_name(path);
            {
                std::ofstream file(beside + L".tmp", std::ios::binary | std::ios::trunc);
                file.write(timelines.data(), static_cast<std::streamsize>(timelines.size()));
                if (!file) return;
            }
            if (!MoveFileExW((beside + L".tmp").c_str(), beside.c_str(), MOVEFILE_REPLACE_EXISTING))
                DeleteFileW((beside + L".tmp").c_str());
            prune(folder);
        } catch (...) {
        }
    }

    // "session-<n>.tsv" -> "session-<n>.timelines.txt"
    static std::wstring timelines_name(const std::wstring& statistics) {
        const auto dot = statistics.rfind(L'.');
        return statistics.substr(0, dot == std::wstring::npos ? statistics.size() : dot) + L".timelines.txt";
    }

    static void prune(const std::wstring& folder) {
        WIN32_FIND_DATAW found{};
        const auto search = FindFirstFileW((folder + L"\\session-*.tsv").c_str(), &found);
        if (search == INVALID_HANDLE_VALUE) return;
        std::vector<std::wstring> names;
        do {
            names.emplace_back(found.cFileName);
        } while (FindNextFileW(search, &found));
        FindClose(search);
        std::sort(names.begin(), names.end());
        constexpr std::size_t kept = 10;
        for (std::size_t at = 0; at + kept < names.size(); ++at) {
            DeleteFileW((folder + L"\\" + names[at]).c_str());
            DeleteFileW(timelines_name(folder + L"\\" + names[at]).c_str());
        }
    }

    std::wstring name_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::uint64_t written_ = 0;
};
