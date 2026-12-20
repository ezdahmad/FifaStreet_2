#include <thread>
#include <condition_variable>
#include <atomic>
#include "kernel/movie_mod.h"
struct MovieStream {
    struct Frame {
        int index;
        std::vector<uint8_t> pixels;
    };
    std::deque<Frame> frames;
    std::mutex lock;
    std::condition_variable ready;
    std::thread worker;
    bool stop = false, done = false;
    explicit MovieStream(const std::filesystem::path &file) {

        if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES || worker.joinable())
            return;
        worker = std::thread([this, file] {
            auto dll = LoadLibraryExW((app::ExeDir() / L"LaunchVideo.dll").c_str(), nullptr,
                                      LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
            if (dll) {
                auto open = (void *(*)(const wchar_t *, int))GetProcAddress(dll, "MovieOpen");
                auto next = (int (*)(void *, uint8_t *))GetProcAddress(dll, "MovieNext");
                auto close = (void (*)(void *))GetProcAddress(dll, "MovieClose");
                if (open && next && close)
                    for (int hw = 1; hw >= 0; --hw) {
                        void *source = open(file.c_str(), hw);
                        if (!source)
                            continue;
                        int n = 0;
                        for (;; n++) {
                            {
                                std::unique_lock guard(lock);
                                ready.wait(guard, [this] { return stop || frames.size() < 4; });
                                if (stop)
                                    break;
                            }
                            Frame frame{n, std::vector<uint8_t>(1920 * 1080 * 4)};
                            int mode = next(source, frame.pixels.data());
                            if (!mode)
                                break;
                            if (n == 0)
                                LOGR("Movie mod: 1080p ready (%s)", mode == 2 ? "DXGI" : "CPU");
                            {
                                std::lock_guard guard(lock);
                                frames.push_back(std::move(frame));
                            }
                        }
                        close(source);
                        if (n)
                            break;
                    }
                FreeLibrary(dll);
            }
            std::lock_guard guard(lock);
            done = true;
        });
    }
    bool take(int index, Frame &out) {
        std::lock_guard guard(lock);
        while (!frames.empty() && frames.front().index <= index) {
            out = std::move(frames.front());
            frames.pop_front();
        }
        ready.notify_one();
        return !done || !frames.empty() || out.index >= 0;
    }
    void release() {
        std::lock_guard guard(lock);
        stop = true;
        frames.clear();
        ready.notify_all();
    }
    ~MovieStream() {
        release();
        if (worker.joinable())
            worker.join();
    }
};
