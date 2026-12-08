#pragma once
// Part of search.cpp, included there once (#166): not a standalone header.

class CoverDecoder {
public:
    struct Job {
        std::wstring id;
        fs::path folder;
        UINT size, list_size, tile_size;
        COLORREF background;
        int have;  // the rank already shown; only better sources are tried
    };
    struct Done {
        std::wstring id;
        Bitmap cover, list, tile;
        UINT list_size = 0, tile_size = 0;
        int rank = 0;
    };

    ~CoverDecoder() { stop(); }

    void ask(HWND window, Job job) {
        {
            std::lock_guard lock(mutex_);
            window_ = window;
            if (!asked_.insert(job.id).second) return;  // asked already; one decode at a time per release
            jobs_.push_back(std::move(job));
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        }
        ready_.notify_one();
    }

    std::vector<Done> take() {
        std::lock_guard lock(mutex_);
        posted_ = false;
        return std::exchange(done_, {});
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_all();
        if (thread_.joinable()) thread_.join();
        std::lock_guard lock(mutex_);
        stopping_ = false;
        jobs_.clear();
        done_.clear();
        asked_.clear();
    }

private:
    void run() noexcept {
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        pfc::com_ptr_t<IWICImagingFactory> wic;
        static constexpr std::array<const wchar_t*, 3> sources{L"-page.img", L".jpg", L"-archive.img"};
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
                if (stopping_) break;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            Done result;
            result.id = job.id;
            try {
                // Best first: the release page's own, the site's thumbnail, the archive's.
                for (int at = 0; at < static_cast<int>(sources.size()) && 3 - at > job.have; ++at) {
                    const auto file = job.folder / (job.id + sources[static_cast<std::size_t>(at)]);
                    result.cover = decode_image(wic, file, job.size, job.background);
                    if (!result.cover) continue;
                    result.rank = 3 - at;
                    if (job.list_size) result.list = decode_image(wic, file, job.list_size, job.background);
                    if (job.tile_size) result.tile = decode_image(wic, file, job.tile_size, job.background);
                    result.list_size = job.list_size;
                    result.tile_size = job.tile_size;
                    break;
                }
            } catch (...) {
            }
            std::lock_guard lock(mutex_);
            asked_.erase(job.id);
            if (!result.cover) continue;
            done_.push_back(std::move(result));
            if (!posted_ && window_ && PostMessageW(window_, cover_ready_message, 0, 0)) posted_ = true;
        }
        wic.release();
        if (com) CoUninitialize();
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> jobs_;
    std::vector<Done> done_;
    std::set<std::wstring> asked_;
    std::thread thread_;
    HWND window_ = nullptr;
    bool stopping_ = false, posted_ = false;
};
