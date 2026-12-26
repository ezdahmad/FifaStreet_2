// where a crash happened, for its report: read in the exception filter, so without locks or allocations of its own
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>

namespace crash {

// The module of a code address and the offset in it. The file name alone: a report is often posted in public, and the
// folders before it can hold the player's name.
struct Place {
    char module[80] = "?";
    uint64_t offset = 0;
};

inline Place Locate(const void* at) {
    Place p;
    p.offset = reinterpret_cast<uintptr_t>(at);
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(at), &mod) || !mod)
        return p;
    p.offset -= reinterpret_cast<uintptr_t>(mod);
    DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    path[MAX_PATH - 1] = 0;
    const wchar_t* slash = n ? std::wcsrchr(path, L'\\') : nullptr;
    const wchar_t* name = slash ? slash + 1 : path;
    if (!*name || !WideCharToMultiByte(CP_UTF8, 0, name, -1, p.module, sizeof(p.module), nullptr, nullptr))
        std::snprintf(p.module, sizeof(p.module), "?");
    return p;
}

// The code addresses from the crash outwards, the crash's own first. Unwound from its registers and not from here: the
// dispatcher's frames stay out, and it does not depend on how Windows or Wine calls the filter.
inline int Callers(CONTEXT c, const void** out, int max) {
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    int n = 0;
    while (n < max) {
        out[n++] = reinterpret_cast<const void*>(c.Rip);
        if (c.Rsp < low || c.Rsp + 8 > high || (c.Rsp & 7)) break;  // no stack left to read
        const DWORD64 before = c.Rsp;
        DWORD64 base = 0;
        if (auto* f = c.Rip ? RtlLookupFunctionEntry(c.Rip, &base, nullptr) : nullptr) {
            void* data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &frame, nullptr);
        } else {  // a leaf function, or a call to an address without code
            c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp);
            c.Rsp += 8;
        }
        if (!c.Rip || c.Rsp <= before) break;
    }
    return n;
}

// Wine calls the filter a second time for the same exception, which gave two reports of one crash. Only the thread's own
// repeat counts: returning early for another thread would end the process while the first one still writes.
inline bool Repeated(uint32_t thread, const void* at) {
    static std::atomic<uint32_t> last_thread{};
    static std::atomic<const void*> last_at{};
    bool same = last_thread.exchange(thread) == thread;
    return (last_at.exchange(at) == at) && same;
}

// "Tried to write 0000000012345678 (game memory 12345678)", empty for other exceptions
inline void Access(char* to, size_t size, const EXCEPTION_RECORD& r, const void* game_memory) {
    *to = 0;
    if ((r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r.ExceptionCode != EXCEPTION_IN_PAGE_ERROR) || r.NumberParameters < 2)
        return;
    const uint64_t va = r.ExceptionInformation[1], base = reinterpret_cast<uintptr_t>(game_memory);
    const char* what = r.ExceptionInformation[0] == 8 ? "run code at" : r.ExceptionInformation[0] ? "write" : "read";
    if (va == UINT64_MAX) {  // the processor names no address for these
        std::snprintf(to, size, "Tried to %s an invalid or misaligned address", what);
        return;
    }
    int n = std::snprintf(to, size, "Tried to %s %016llX", what, static_cast<unsigned long long>(va));
    if (base && va >= base && va - base <= UINT32_MAX && n > 0 && size_t(n) < size)
        std::snprintf(to + n, size - size_t(n), " (game memory %08X)", uint32_t(va - base));
}

}  // namespace crash
