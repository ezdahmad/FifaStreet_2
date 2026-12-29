#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>

namespace health {
// Last observed values. The exception handler must not acquire renderer or allocator locks.
inline std::atomic<uint32_t> free_kib{}, peak_kib{}, largest_kib{}, pressure{}, conflicts{};
inline std::atomic<uint32_t> frames{}, late{}, max_gap_us{}, max_overshoot_us{}, interpolated{}, pictures{}, skipped{};
// What the run is on, noted once at its start, so that a crash only reads it. Reports are posted in public: no folders, no
// names of saves.
inline char system[256], machine[160], graphics[160], mods[256];
template <size_t N, class... A>
void Note(char (&to)[N], const char* format, A... values) { std::snprintf(to, N, format, values...); }
inline const auto started = std::chrono::steady_clock::now();

// The last files the game opened tell which screen or match it was in. One writer at a time (the file system's lock).
constexpr uint32_t kOpened = 8;
inline char opened[kOpened][64];
inline std::atomic<uint32_t> opens{};
inline void Opened(const char* name) {
    const uint32_t n = opens.load();
    if (n && !std::strncmp(opened[(n - 1) % kOpened], name, sizeof(opened[0]) - 1)) return;  // the same file again
    std::snprintf(opened[n % kOpened], sizeof(opened[0]), "%s", name);
    opens = n + 1;
}

inline bool Pool(uint32_t available, uint32_t peak, uint32_t largest) {
    free_kib = available >> 10;
    peak_kib = peak >> 10;
    largest_kib = largest >> 10;
    auto before = pressure.load();
    if (available <= (4u << 20) || largest <= (2u << 20)) pressure = 1;
    else if (available >= (6u << 20) && largest >= (3u << 20)) pressure = 0;
    return !before && pressure;
}

// place: the lines that tell where it happened, each with its line end
inline void Summary(FILE* out, uint32_t code, const void* address, uint32_t thread, bool aborted, const char* place = "") {
    std::fprintf(out, "FIFA Street 2 Remade 2.4.0\n%s 0x%08X at %p, thread %u\n%s", aborted ? "Abort" : "Exception", code,
                 address, thread, place);
    const long long played = std::chrono::duration_cast<std::chrono::minutes>(std::chrono::steady_clock::now() - started).count();
    std::fprintf(out, "Running for %lld h %02lld min\n", played / 60, played % 60);
    const std::pair<const char*, const char*> notes[] = {
        {"System", system}, {"Processor", machine}, {"Graphics card", graphics}, {"Mods", mods}};
    for (auto [name, text] : notes)
        if (*text) std::fprintf(out, "%s: %s\n", name, text);
    if (const uint32_t n = opens.load()) {
        std::fputs("Last game files, newest first:", out);
        for (uint32_t i = 1; i <= n && i <= kOpened; ++i)
            std::fprintf(out, "%s %.63s", i > 1 ? "," : "", opened[(n - i) % kOpened]);
        std::fputc('\n', out);
    }
    std::fprintf(out, "Physical pool KiB (last sample): free %u, largest %u, peak used %u, low memory %u\n"
        "Files in more than one mod %u\nGame frames %u, interpolated %u, late %u, max gap %u us, max pacing overshoot %u us\n",
        free_kib.load(), largest_kib.load(), peak_kib.load(), pressure.load(), conflicts.load(), frames.load(),
        interpolated.load(), late.load(), max_gap_us.load(), max_overshoot_us.load());
}

// The last lines, after whatever else the caller adds.
inline void SummaryEnd(FILE* out) {
    std::fputs("To report it, put this file and the logs folder in one ZIP. The .dmp file of the same name can hold private data, so send "
               "it only to a developer who asks for it. Nothing is sent by itself.\n", out);
}
} // namespace health
