// Compile as a standalone translation unit. The injection is test-only.
#define FS2_MEMORY_TEST
#include "kernel/memory.cpp"
#include <cstdio>
namespace logx {
void Write(Level, const char*, ...) {}
}
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    using namespace mem;
    CHECK(Init());
    constexpr uint32_t mib = 1u << 20;
    CHECK(Query().available_pages == 127 * mib / kPage);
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
    auto heap = alloc(96 * mib);
    CHECK(heap && QueryContiguous().free == 31 * mib);
    auto a = alloc(8 * mib), b = alloc(8 * mib);
    CHECK(a && b);
    FreeContiguous(a);
    auto stats = QueryContiguous();
    CHECK(stats.free == 23 * mib && stats.largest == 15 * mib && stats.peak == 112 * mib);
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
    CHECK(QueryContiguous().largest == 127 * mib);
    std::puts("Memory tests passed");
}
