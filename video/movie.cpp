// Windows bridge for the existing game ABI. No system codec dependencies.
#define NOMINMAX
#include <windows.h>
#include <memory>
#include <string>

extern "C" IMAGE_DOS_HEADER __ImageBase;
namespace {
struct Movie {
    HMODULE module = nullptr;
    void *stream = nullptr;
    int (*next)(void *, unsigned char *) = nullptr;
    void (*close)(void *) = nullptr;
    std::wstring logPath;
    std::string file;
    unsigned frames = 0;

    ~Movie() {
        if (stream)
            close(stream);
        if (module)
            FreeLibrary(module);
    }

    void log(const char *event) const noexcept {
        char line[1024];
        SYSTEMTIME now;
        GetSystemTime(&now);
        int n = _snprintf_s(line, sizeof(line), _TRUNCATE,
            "%04u-%02u-%02uT%02u:%02u:%02uZ FFmpeg: %s (frames=%u) %.640s\r\n",
            now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
            event, frames, file.c_str());
        if (n <= 0)
            return;
        OutputDebugStringA(line);
        HANDLE out = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (out != INVALID_HANDLE_VALUE) {
            DWORD written;
            WriteFile(out, line, DWORD(n), &written, nullptr);
            CloseHandle(out);
        }
    }
};
}

extern "C" __declspec(dllexport) void *MovieOpenFFmpeg(const wchar_t *path) try {
    if (!path)
        return nullptr;
    std::wstring dir(32768, L'\0');
    DWORD size = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), dir.data(), DWORD(dir.size()));
    if (!size || size >= dir.size())
        return nullptr;
    dir.resize(size);
    dir.resize(dir.find_last_of(L"\\/") + 1);
    auto m = std::make_unique<Movie>();
    CreateDirectoryW((dir + L"logs").c_str(), nullptr);
    m->logPath = dir + L"logs\\video.log";
    int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(len, '\0');
    if (!len || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, utf8.data(), len, nullptr, nullptr)) {
        m->log("ERROR invalid file path");
        return nullptr;
    }
    m->file = utf8.substr(utf8.find_last_of("\\/") + 1);
    m->module = LoadLibraryExW((dir + L"ffmpeg\\Decoder.dll").c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m->module) {
        m->log("ERROR cannot load Decoder.dll or its dependencies");
        return nullptr;
    }
    auto open = reinterpret_cast<void *(*)(const char *)>(GetProcAddress(m->module, "FFOpen"));
    m->next = reinterpret_cast<decltype(m->next)>(GetProcAddress(m->module, "MovieNext"));
    m->close = reinterpret_cast<decltype(m->close)>(GetProcAddress(m->module, "MovieClose"));
    if (!open || !m->next || !m->close) {
        m->log("ERROR incompatible decoder");
        return nullptr;
    }
    m->stream = open(utf8.c_str());
    if (!m->stream) {
        m->log("ERROR could not open or validate MP4");
        return nullptr;
    }
    m->log("initialized");
    return m.release();
} catch (...) {
    return nullptr;
}

// Older executables retry with 0 if the first attempt fails. Never retry.
extern "C" __declspec(dllexport) void *MovieOpen(const wchar_t *path, int firstAttempt) {
    return firstAttempt ? MovieOpenFFmpeg(path) : nullptr;
}
extern "C" __declspec(dllexport) int MovieNext(Movie *m, unsigned char *dst) {
    if (!m || !dst)
        return 0;
    int result = m->next(m->stream, dst);
    if (result <= 0) {
        m->log(result < 0 || !m->frames ? "ERROR decode failed" : "end of stream");
        return 0;
    }
    if (++m->frames == 1)
        m->log("first frame decoded");
    return 1;
}
extern "C" __declspec(dllexport) void MovieClose(Movie *m) { delete m; }
