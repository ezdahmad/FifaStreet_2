#pragma once
// A file of checked records that only grows. A crash or a full disk can only damage its end, and reading stops there:
// every record before it stays good, and the next one is written over the damage. No D3D here: tests/records.cpp.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <vector>

namespace gpu {

class RecordFile {
public:
    struct Header {
        char magic[8] = {'F', 'S', '2', 'R', 'E', 'C', 'S', '1'};
        uint64_t layout = 0;  // the format of the records' contents
    };
    struct Head {
        uint32_t type = 0, size = 0;
        uint64_t check = 0;  // over type, size and contents
    };
    static constexpr uint32_t kMaxRecord = 1u << 20;

    static uint64_t Check(uint32_t type, const void* data, uint32_t size) {
        uint64_t h = 1469598103934665603ull;
        auto add = [&](const void* p, size_t n) {
            for (size_t i = 0; i < n; i++) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
        };
        add(&type, 4);
        add(&size, 4);
        add(data, size);
        return h;
    }

    // f(type, data, size) for every good record; returns where the good part ends, 0 when the file is another format
    template <class F>
    static size_t Parse(const std::vector<uint8_t>& b, uint64_t layout, F&& f) {
        Header want;
        want.layout = layout;
        if (b.size() < sizeof(Header) || std::memcmp(b.data(), &want, sizeof(want))) return 0;
        size_t at = sizeof(Header);
        while (b.size() - at >= sizeof(Head)) {
            Head h;
            std::memcpy(&h, b.data() + at, sizeof(h));
            if (h.size > kMaxRecord || h.size > b.size() - at - sizeof(h)) break;
            const uint8_t* data = b.data() + at + sizeof(h);
            if (Check(h.type, data, h.size) != h.check) break;
            f(h.type, data, h.size);
            at += sizeof(h) + h.size;
        }
        return at;
    }

    // Reads a file that is never written.
    template <class F>
    static bool Read(const std::filesystem::path& path, uint64_t layout, F&& f) {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        std::vector<uint8_t> b;
        bool ok = Load(h, b, ~0ull >> 1) && Parse(b, layout, f);
        CloseHandle(h);
        return ok;
    }

    // Reads the file and keeps it open to add to. One past `limit` bytes or in another format starts again. While
    // another copy of the game has it, or the folder is read only, this one only reads.
    template <class F>
    void Open(const std::filesystem::path& path, uint64_t layout, uint64_t limit, F&& f) {
        Close();
        limit_ = limit;
        file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) {
            Read(path, layout, f);
            return;
        }
        std::vector<uint8_t> b;
        end_ = Load(file_, b, limit) ? Parse(b, layout, f) : 0;
        if (!end_) {
            Header h;
            h.layout = layout;
            Put(&h, sizeof(h));
        }
    }

    // False when nothing more can be written. The part before the record stays good.
    bool Add(uint32_t type, const void* data, uint32_t size) {
        if (file_ == INVALID_HANDLE_VALUE || size > kMaxRecord || end_ + sizeof(Head) + size > limit_) return false;
        Head h{type, size, Check(type, data, size)};
        std::vector<uint8_t> b(sizeof(h) + size);
        std::memcpy(b.data(), &h, sizeof(h));
        if (size) std::memcpy(b.data() + sizeof(h), data, size);
        return Put(b.data(), b.size());
    }

    bool writable() const { return file_ != INVALID_HANDLE_VALUE; }

    RecordFile() = default;
    RecordFile(const RecordFile&) = delete;
    RecordFile& operator=(const RecordFile&) = delete;
    ~RecordFile() { Close(); }

private:
    static bool Load(HANDLE h, std::vector<uint8_t>& b, uint64_t limit) {
        LARGE_INTEGER n{};
        if (!GetFileSizeEx(h, &n) || uint64_t(n.QuadPart) > limit || uint64_t(n.QuadPart) > (256ull << 20)) return false;
        b.resize(size_t(n.QuadPart));
        DWORD got = 0;
        return b.empty() || (ReadFile(h, b.data(), DWORD(b.size()), &got, nullptr) && got == b.size());
    }
    // written at the end of the good part, and nothing kept behind it
    bool Put(const void* data, size_t size) {
        LARGE_INTEGER at{};
        at.QuadPart = LONGLONG(end_);
        DWORD wrote = 0;
        if (!SetFilePointerEx(file_, at, nullptr, FILE_BEGIN) || !SetEndOfFile(file_) ||
            !WriteFile(file_, data, DWORD(size), &wrote, nullptr) || wrote != size) {
            Close();
            return false;
        }
        end_ += size;
        return true;
    }
    void Close() {
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
        end_ = 0;
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    uint64_t end_ = 0, limit_ = 0;
};

}  // namespace gpu
