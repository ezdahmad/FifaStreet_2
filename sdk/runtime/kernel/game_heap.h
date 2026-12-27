#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

#include "kernel/memory.h"

// The game loads nearly everything into one heap of its own, first in the table at kTable. [heap+8] is its first block and
// [heap+0xC] its last. A block starts with its signature, flags (kFree when unused) and size, then the next block at +8.
namespace game_heap {
constexpr uint32_t kTable = 0x34D328, kFree = 0x4000, kHeader = 16;

struct Use {
    uint32_t total, free, largest;  // bytes
};

// A load that found no room gets nothing, and the game goes on without looking. Counted for the crash report.
inline std::atomic<uint32_t> refused{}, refused_bytes{};

// Also read while the game runs or after a crash, so every step is checked. False when there is no heap or it is damaged.
inline bool Read(const uint8_t* base, Use& use, uint32_t table = kTable) {
    auto word = [base](uint32_t va) {
        uint32_t v;
        std::memcpy(&v, base + va, 4);
        return v;
    };
    auto mapped = [](uint32_t va, uint32_t size) {
        return va >= mem::kContiguousBase && va <= mem::kContiguousBase + mem::kPhysicalSize - size;
    };
    use = {};
    if (!base || !mem::IsCommitted(table)) return false;
    const uint32_t heap = word(table);
    if (!mapped(heap, kHeader)) return false;
    uint32_t block = word(heap + 8);
    const uint32_t end = word(heap + 12);
    if (!mapped(block, kHeader) || !mapped(end, kHeader) || block >= end) return false;
    use.total = end - block;
    while (block != end) {
        const uint32_t next = word(block + 8);
        if (next <= block || next > end) return false;
        if (word(block) >> 16 & kFree) {
            use.free += next - block;
            if (next - block > use.largest) use.largest = next - block;
        }
        block = next;
    }
    return true;
}
}  // namespace game_heap
