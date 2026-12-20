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
                auto open = (void *(*)(const wchar_t *))GetProcAddress(dll, "MovieOpenFFmpeg");
                auto next = (int (*)(void *, uint8_t *))GetProcAddress(dll, "MovieNext");
                auto close = (void (*)(void *))GetProcAddress(dll, "MovieClose");
                void *source = open && next && close ? open(file.c_str()) : nullptr;
                if (source) {
                    int n = 0;
                    for (;; n++) {
                        {
                            std::unique_lock guard(lock);
                            ready.wait(guard, [this] { return stop || frames.size() < 4; });
                            if (stop)
                                break;
                        }
                        Frame frame{n, std::vector<uint8_t>(1920 * 1080 * 4)};
                        if (!next(source, frame.pixels.data()))
                            break;
                        if (n == 0)
                            LOGR("Movie mod: FFmpeg decoded first 1080p frame");
                        {
                            std::lock_guard guard(lock);
                            frames.push_back(std::move(frame));
                        }
                    }
                    close(source);
                } else {
                    LOGR("Movie mod: FFmpeg unavailable or MP4 rejected");
                }
                FreeLibrary(dll);
            } else {
                LOGR("Movie mod: could not load LaunchVideo.dll");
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
