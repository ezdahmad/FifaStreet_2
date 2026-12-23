#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>

namespace health {
// Last observed values. The exception handler must not acquire renderer or allocator locks.
inline std::atomic<uint32_t> free_kib{}, peak_kib{}, largest_kib{}, pressure{}, conflicts{};
inline std::atomic<uint32_t> frames{}, late{}, max_gap_us{}, max_overshoot_us{}, interpolated{}, pictures{}, skipped{};
inline bool Pool(uint32_t available, uint32_t peak, uint32_t largest) {
    free_kib = available >> 10;
    peak_kib = peak >> 10;
    largest_kib = largest >> 10;
    auto before = pressure.load();
    if (available <= (4u << 20) || largest <= (2u << 20)) pressure = 1;
    else if (available >= (6u << 20) && largest >= (3u << 20)) pressure = 0;
    return !before && pressure;
}

inline void Summary(FILE* out, uint32_t code, const void* address, uint32_t thread, bool aborted) {
    std::fprintf(out, "FIFA Street 2 Remade 2.3.3\n%s 0x%08X at %p, thread %u\n"
        "Physical pool KiB (last sample): free %u, largest %u, peak used %u, low memory %u\n"
        "File overrides %u\nGame frames %u, interpolated %u, late %u, max gap %u us, max pacing overshoot %u us\n"
        "See the matching dump and the session log in logs. No report is uploaded.\n",
        aborted ? "Abort" : "Exception", code, address, thread, free_kib.load(), largest_kib.load(),
        peak_kib.load(), pressure.load(), conflicts.load(), frames.load(), interpolated.load(),
        late.load(), max_gap_us.load(), max_overshoot_us.load());
}
} // namespace health
