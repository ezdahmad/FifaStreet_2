// Compile as a standalone translation unit. The injection is test-only.
#define FS2_MEMORY_TEST
#include "kernel/memory.cpp"
#include "kernel/game_heap.h"
#include <cstdio>
namespace logx {
void Write(Level, const char*, ...) {}
}
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    using namespace mem;
    CHECK(Init());
    constexpr uint32_t mib = 1u << 20;
    CHECK(Query().available_pages == 191 * mib / kPage);
    fail_commit = true;
    uint32_t base = 0, size = 12345;
    CHECK(AllocateVirtual(base, size, kMemCommit, 4) == 0xC0000017);
    CHECK(!base && size == 12345 && Query().virtual_committed == 0);
    CHECK(!AllocSystem(4096) && !AllocStack(65536));
    CHECK(!ReserveImage(kUserLow, 65536));
    CHECK(!AllocateVirtual(base, size, kMemReserve, 4) && base == kUserLow);
    CHECK(AllocateVirtual(base, size, kMemCommit, 4) == 0xC0000017);
    CHECK(Query().virtual_committed == 0);
    fail_commit = false;
    CHECK(!AllocateVirtual(base, size, kMemCommit, 4));
    CHECK(IsCommitted(base) && !FreeVirtual(base, size, kMemRelease));
    auto sys = AllocSystem(4096);
    auto stack = AllocStack(65536);
    CHECK(sys == kSystemBase && stack == kStackBase + 0x20000);
    FreeSystem(sys);
    FreeStack(stack);
    auto alloc = [](uint32_t n) { return AllocContiguous(n, 0, UINT32_MAX, kPage); };
    auto heap = alloc(kGameHeapSize);
    CHECK(heap && QueryContiguous().free == 31 * mib);
    // the heap ends above the 128 MiB of a development console: both views and the physical address must agree there
    const uint32_t last = heap + kGameHeapSize - 4;
    CHECK(last == kContiguousBase + kPhysicalSize - 4 && PhysicalFromVirtual(last) == kPhysicalSize - 4);
    CHECK(VirtualFromPhysical(kPhysicalSize - 4) == last && PhysicalFromVirtual(last + (kWriteCombineBase - kContiguousBase)) == kPhysicalSize - 4);
    std::memcpy(Base() + last, "end", 4);
    CHECK(!std::memcmp(Base() + kWriteCombineBase + kPhysicalSize - 4, "end", 4));
    CHECK(!AllocContiguous(32 * mib, 0, 0x7FFFFFF, kPage) && QueryContiguous().free == 31 * mib);  // the old limit still counts
    auto a = alloc(8 * mib), b = alloc(8 * mib);
    CHECK(a && b);
    FreeContiguous(a);
    auto stats = QueryContiguous();
    CHECK(stats.free == 23 * mib && stats.largest == 15 * mib && stats.peak == 176 * mib);
    CHECK(!alloc(16 * mib));
    auto pressure = alloc(15 * mib);
    CHECK(pressure && !health::pressure);
    auto extra = alloc(5 * mib);
    CHECK(extra && health::pressure && health::free_kib == 3072);
    FreeContiguous(extra);
    CHECK(!health::pressure);
    FreeContiguous(pressure);
    FreeContiguous(b);
    FreeContiguous(heap);
    CHECK(QueryContiguous().largest == 191 * mib);

    // The game's heap: a used block of 1 MiB between two free ones of 2 and 3 MiB, as its allocator lays them out.
    auto put = [](uint32_t va, uint32_t v) { std::memcpy(Base() + va, &v, 4); };
    auto block = [&](uint32_t va, bool free, uint32_t next) { put(va, (free ? 0x40004246u : 0x0000424Du)); put(va + 8, next); };
    const uint32_t table = kUserLow, first = alloc(8 * mib), object = first + 6 * mib + 64;
    game_heap::Use use;
    CHECK(!game_heap::Read(Base(), use, table) && !game_heap::Read(nullptr, use, table));  // no image yet
    CHECK(Commit(table, kPage) && !game_heap::Read(Base(), use, table));                   // no heap yet
    put(table, object);
    put(object + 8, first);
    put(object + 12, first + 6 * mib);
    block(first, true, first + 2 * mib);
    block(first + 2 * mib, false, first + 3 * mib);
    block(first + 3 * mib, true, first + 6 * mib);
    CHECK(game_heap::Read(Base(), use, table) && use.total == 6 * mib && use.free == 5 * mib && use.largest == 3 * mib);
    for (uint32_t bad : {0u, first, first + 7 * mib, 0xFFFFFFFFu}) {  // damaged links end the walk
        put(first + 2 * mib + 8, bad);
        CHECK(!game_heap::Read(Base(), use, table));
    }
    for (uint32_t bad : {0x10u, 0x7FFFFFFFu, kContiguousBase + kPhysicalSize - 8, 0xFFFFFFF8u}) {
        put(table, bad);
        CHECK(!game_heap::Read(Base(), use, table));
    }
    std::puts("Memory tests passed");
}
