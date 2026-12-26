// The place, access and callers of a real crash, read in the exception filter as the game does.
#include "app/crash_place.h"

#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); std::fflush(stdout); TerminateProcess(GetCurrentProcess(), 1); } } while (0)

static char memory[64];
static void* const kBad = reinterpret_cast<void*>(0x10);

__declspec(noinline) void Crash(int how) {
    if (how == 1) *static_cast<volatile int*>(kBad) = 1;
    else if (how == 2) (void)*static_cast<volatile int*>(kBad);
    else reinterpret_cast<void (*)()>(kBad)();
    std::puts("");
}
__declspec(noinline) void Outer(int how) { Crash(how); std::puts("not reached"); }
static int g_how;

static bool Inside(const void* at, void (*fn)(int)) {  // same function in the unwind table
    DWORD64 a = 0, b = 0;
    auto* x = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(at), &a, nullptr);
    auto* y = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(fn), &b, nullptr);
    return x && x == y;
}

LONG WINAPI Filter(EXCEPTION_POINTERS* e) {
    auto* r = e->ExceptionRecord;
    char text[96];
    crash::Access(text, sizeof(text), *r, nullptr);
    CHECK(!std::strcmp(text, g_how == 1 ? "Tried to write 0000000000000010" : g_how == 2 ? "Tried to read 0000000000000010"
                                                                             : "Tried to run code at 0000000000000010"));
    auto at = crash::Locate(r->ExceptionAddress);
    const void* calls[24];
    int n = crash::Callers(*e->ContextRecord, calls, 24);
    CHECK(n >= 4 && n < 24 && calls[0] == r->ExceptionAddress);
    int first = 0;
    if (g_how == 3) {
        CHECK(!std::strcmp(at.module, "?") && at.offset == 0x10);  // no module there: the bare address
        first = 1;
    } else {
        CHECK(!_stricmp(at.module, "crash_place.exe"));
        CHECK(at.offset == uint64_t(static_cast<const char*>(r->ExceptionAddress) - reinterpret_cast<const char*>(GetModuleHandleW(nullptr))));
    }
    CHECK(Inside(calls[first], Crash) && Inside(calls[first + 1], Outer));
    CHECK(!_stricmp(crash::Locate(calls[n - 1]).module, "ntdll.dll"));  // down to the thread's start
    CONTEXT broken = *e->ContextRecord;
    broken.Rsp = 0x1234;  // a damaged stack pointer ends it, without a second crash
    CHECK(crash::Callers(broken, calls, 24) == 1);
    std::printf("crash place %d passed\n", g_how);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 0);
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char** argv) {
    g_how = argc > 1 ? std::atoi(argv[1]) : 0;
    if (g_how) {
        SetUnhandledExceptionFilter(Filter);
        Outer(g_how);
        return 1;
    }
    CHECK(!crash::Repeated(1, kBad) && crash::Repeated(1, kBad));               // the same thread again
    CHECK(!crash::Repeated(2, kBad) && !crash::Repeated(2, memory) && !crash::Repeated(1, memory));
    EXCEPTION_RECORD r{};
    char text[96];
    r.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    r.NumberParameters = 2;
    r.ExceptionInformation[1] = reinterpret_cast<uintptr_t>(memory + 0x2C);
    crash::Access(text, sizeof(text), r, memory);
    CHECK(std::strstr(text, "Tried to read ") && std::strstr(text, " (game memory 0000002C)"));
    r.ExceptionInformation[1] = ~0ull - 1;  // far outside the game's memory
    crash::Access(text, sizeof(text), r, memory);
    CHECK(!std::strcmp(text, "Tried to read FFFFFFFFFFFFFFFE"));
    r.ExceptionInformation[1] = ~0ull;
    crash::Access(text, sizeof(text), r, memory);
    CHECK(!std::strcmp(text, "Tried to read an invalid or misaligned address"));
    r.ExceptionCode = EXCEPTION_ILLEGAL_INSTRUCTION;
    crash::Access(text, sizeof(text), r, memory);
    CHECK(!*text);
    std::puts("crash place checks passed");
}
