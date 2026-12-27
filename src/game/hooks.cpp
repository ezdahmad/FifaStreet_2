// Hooks for default.xbe. A strong definition replaces the recompiled function at that address, for example:
//
// #include "xdk/hle.h"
//
// X86_EXTERN_FUNC(__imp__sub_00012345);
// X86_FUNC(sub_00012345) {
//     __imp__sub_00012345(ctx, base);  // the original
// }

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <initializer_list>
#include <iterator>

#include "core/log.h"
#include "cpu/x86_ops.h"
#include "kernel/game_heap.h"
#include "kernel/kernel.h"

#include "app/app.h"
#include "common/title_screen.h"
#include <cstring>

namespace {
#include "text_layouts.inc"
#include "options.inc"
#include "buttons.inc"

// At this point the game has located the APT and its constant pool, but
// the movie's pointers are still relative. Only edit known stock layouts.
// Texture mods with 4x text baked in must never receive a second pass.
void ApplyTextScale(uint8_t* archive, uint32_t constants) {
    auto readBE = [](const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    };
    if (std::memcmp(archive, "BIGF", 4) != 0) return;
    const auto offset = readBE(archive + 16), size = readBE(archive + 20);
    if ((offset != 128 && offset != 256) || constants < offset || size > constants - offset) return;
    auto* movie = archive + offset;
    std::string id;
    for (auto& layout : kTextLayouts) {
        if (layout.size > size) break;
        if (layout.size != size) continue;
        if (id.empty()) id = app::Sha1({movie, movie + size});
        if (id != layout.hash) continue;
        // Increase raster sizes and compensate the placement matrices in
        // logical units. The known floats are normal and exactly scalable.
        for (auto* p = kTextEdits + layout.start; *p; ++p) {
            auto* field = movie + std::abs(*p);
            float value;
            std::memcpy(&value, field, 4);
            value *= *p > 0 ? 4.f : 0.25f;
            std::memcpy(field, &value, 4);
        }
        // CommonComponents sets four scale percentages in its script.
        if (id == "f7c807d997dc7c7cb6224e04f4aa4f2bdaeface3")
            for (auto pos : {0x113AA, 0x113B3, 0x113BC, 0x11466}) movie[pos] = 25;
        static std::atomic<unsigned> logged{0};
        if (logged.fetch_add(1) < 12) LOGR("Text: 4x %.64s", archive + 24);
        return;
    }
}
} // namespace

// The game creates one heap for nearly all it loads: 40 MiB on the console, 96 MiB in the compiled code. With a texture mod
// one portrait sheet takes 23 MiB in one piece, and an invitation in Rule The Street needs it beside the next screen's
// pictures. Played matches leave the heap in pieces, so that failed and the game crashed on the missing sheet (issue 6).
void FifaGameHeap(X86Context& ctx, uint8_t* base) {
    X86_MEM32(X86_MEM32(ctx.esp)) = mem::kGameHeapSize;  // the settings' first field
    LOGR("Game heap: %u MiB", mem::kGameHeapSize >> 20);
}

// [ebp+0xC] is the size that found no room in the heap at [ebp-0xC], still locked here. The game's small side heaps fill up
// by design and it then takes the main one, so only that one counts.
void FifaHeapFull(X86Context& ctx, uint8_t* base) {
    if (X86_MEM32(ctx.ebp - 0xCu) != X86_MEM32(game_heap::kTable)) return;
    const uint32_t size = X86_MEM32(ctx.ebp + 0xCu);
    game_heap::refused_bytes = size;
    if (game_heap::refused.fetch_add(1) >= 16) return;
    game_heap::Use use;
    const bool known = game_heap::Read(base, use);
    LOGR("WARNING the game's memory is full: no room for %u KiB (free %u KiB, largest %u KiB%s). Check HD mod usage.",
         size >> 10, use.free >> 10, use.largest >> 10, known ? "" : ", heap not readable");
}

// At 0x1623A8 the archive lookup returned the constants, before APT relocates
// the movie. Recognize the stock and 4x USA layouts and constants. Different
// texture sheets are fine, and a seven-row mod is left alone.
void FifaMainMenu(X86Context& ctx, uint8_t* base) {
    const uint32_t big = X86_MEM32(ctx.esp);
    if (!big || ctx.eax <= big) return;
    auto* archive = base + big;
    // BOOT 0900 is Press Start. Ignore background and shared font archives.
    if (ctx.eax - big >= 64 && !std::memcmp(archive, "BIGF", 4)) {
        const char* name = reinterpret_cast<const char*>(archive + 24);
        if (!std::memcmp(name, "f_", 2) && std::string(name, 32).find("_i_") != std::string::npos) {
            const bool title = !std::memcmp(name, "f_BOOT_i_0900.apt", 18);
            if (game::titleScreen.exchange(title) != title)
                LOGR("Press Start credit: %s (%.31s)", title ? "on" : "off", name);
        }
    }
    DisplayRow(archive, ctx.eax-big);
    ApplyTextScale(archive, ctx.eax - big);  // compares whole movies, so before the buttons
    if (AlignButtons(archive, ctx.eax - big)) LOGR("Buttons: aligned %.24s", archive + 24);
    if (std::memcmp(archive + 24, "f_MAIN_i_0100.apt", 18)) return;
    if (ctx.eax - big != 0x2E00 || X86_MEM32(big+16) != 0x80000000 ||
        X86_MEM32(big+20) != 0x422D0000 || X86_MEM32(big+46) != 0x19080000) return;
    auto* a = archive + 0x80;
    auto* c = base + ctx.eax;
    const auto movie = app::Sha1({a, a + 0x2D42});
    if ((movie != "01b5ea844e1aad2e03d57b0d6471ac50555b1438" &&  // original
         movie != "8cb10602d02987d2203a4cb38af728b781efee45") || // 4x font transforms
        app::Sha1({c, c + 0x819}) != "72f57d2b621fe9e10792357226de8f587eb8cbf3") return;
    auto put = [a](unsigned offset, auto value) {
        static_assert(sizeof(value) == 4);
        std::memcpy(a + offset, &value, 4);
    };
    a[0x201C] = 7;
    put(0xD00, 1.14f);  // stretch the paper down from its top edge
    put(0xD08, -21.f);
    put(0xFC4, 142.f);
    put(0xFC8, 379.f);

    // Share duplicate property strings to fit the new action and label
    // without growing the archive or moving the other menu resources.
    for (unsigned p : {0x2A0C, 0x2A28}) {
        put(p, 0x2C94);
        put(p+8, 0x2CA0);
        put(p+16, 0x2CA4);
    }
    put(0x2A54, 0x2CA4);
    put(0x2A68, 0x2C80);
    std::memcpy(a + 0x2C80, "Exit to Desktop", 16);
    constexpr char url[] = "FSCommand:RemadeExitToDesktop";
    std::memcpy(a + 0x2C38, url, sizeof(url));

    // Move the following frame action to free 32 aligned bytes. Extend
    // TriggerButton's confirm path with an APT GetURL2 for slot six.
    std::memcpy(a + 0x2C14, a + 0x22A4, 32);
    put(0xC88, 0x2C14);
    constexpr uint8_t branch[] = {
        0xAE,6, 0xB5,6, 0x49,0x12, 0x9D,0, 16,0,0,0, // other slots use Click
        0xA1,0,0,0, 0x38,0x2C,0,0, 0x70,0x9A, 0x99,0, 30,0,0,0
    };
    std::memmove(a + 0x2170 + sizeof(branch), a + 0x2170, 0x22A4 - 0x2170);
    std::memcpy(a + 0x2170, branch, sizeof(branch));
    put(0x2144, 0x3Eu + unsigned(sizeof(branch)));
    put(0x216C, 0x1Eu + unsigned(sizeof(branch)));
    LOGR("Main menu: built-in Exit to Desktop ready");
}

// The menu movie sends this command only on confirmation of its final row.
// Match the complete, terminated URL and leave all other commands to the game.
void FifaMenuCommand(X86Context& ctx, uint8_t* base) {
    constexpr char command[] = "FSCommand:RemadeExitToDesktop";
    const uint32_t url = X86_MEM32(ctx.esp + 4u);
    constexpr char display[]="FSCommand:Display";
    if (url && !std::memcmp(base+url, display, sizeof(display))) { app::OpenVideo(); return; }
    for (uint32_t i = 0; i < sizeof(command); ++i)
        if (X86_MEM8(url + i) != command[i]) return;
    LOGR("Main menu: Exit to Desktop");
    kernel::Shutdown(0);
}

namespace {
// calls the game's function at va as the game does (ecx for a method, stack arguments pushed right to left) on the
// guest stack below the hook's frame, and puts every register back after it; returns eax
uint32_t GameCall(X86Context& ctx, uint8_t* base, uint32_t va, uint32_t ecx, std::initializer_list<uint32_t> args) {
    const X86Context saved = ctx;
    for (auto it = std::rbegin(args); it != std::rend(args); ++it) X86_PUSH32(*it);
    X86_PUSH32(0u);  // the callee's ret pops it; nothing jumps there
    ctx.ecx = ecx;
    x86_icall(ctx, base, va);
    uint32_t eax = ctx.eax;
    ctx = saved;
    return eax;
}
}  // namespace

// The scene of a match (vtable 0x2C1260, the object the reports call "Player 822DA880") gets its stadium camera at
// [scene+0x62C] from sub_000F2490, which sub_000F1790 fills with a 0x1EC object it builds with sub_00086A00 while it
// loads the stadium ("FifastCameraPosition"). When that load stops early the field stays null, and sub_0013F1A0, which
// the scene's constructor sub_000AA7C0 calls right after (0xAB33F), reads [[scene+0x62C]+0x48] with no check
// (0x13F1E9: reports 1516, 1517 and 1521, all the same player, at 105 s, 503 s and 2729 s). [[hook]] at 0x13F1E3 in
// config/game.toml: a scene without one gets a camera the game's own way, its allocator sub_0015B660 and the
// constructor sub_00086A00, so every later reader finds the fields and pointers it expects (a block of zeros got past
// 0x13F1E9 and then crashed 5 s later on a pointer inside it, bench of 27/11). FS2_TEST_NO_SCENE_CAMERA=1 drops the
// camera the game made, for the bench.
void FifaSceneCamera(X86Context& ctx, uint8_t* base) {
    uint32_t scene = ctx.ecx;
    static const bool test = std::getenv("FS2_TEST_NO_SCENE_CAMERA") != nullptr;
    if (test && X86_MEM32(scene + 0x62Cu)) {
        LOGR("FS2_TEST_NO_SCENE_CAMERA: dropping the camera %08X of scene %08X", X86_MEM32(scene + 0x62Cu), scene);
        X86_MEM32(scene + 0x62Cu) = 0;
    }
    if (X86_MEM32(scene + 0x62Cu)) return;
    uint32_t camera = GameCall(ctx, base, 0x15B660u, ctx.ecx, {0x1ECu, 0x08u, 0u});
    if (camera) camera = GameCall(ctx, base, 0x86A00u, camera, {});
    static std::atomic<uint32_t> told{0};
    if (told.fetch_add(1) < 8)
        LOGR("Scene %08X has no stadium camera (+0x62C null): %s %08X, reports 1516/1517/1521", scene,
             camera ? "made a default one at" : "could not make one,", camera);
    if (camera) X86_MEM32(scene + 0x62Cu) = camera;
}

// sub_0004FBA0 (from the player's constructor sub_000AA7C0 by way of sub_00050ED0) scales the player's body matrix by
// the "cpfa" block of cpfa%04d.xsh, which [player+0x62C] holds by the appearance id. With a third party roster that
// block was never loaded and 0x4FDE6 read through a null pointer (reports 550/551). [[hook]] at 0x4FDE0 in
// config/game.toml: true skips to 0x4FEDA, the path the game takes for any other [player+0x5AC], so the matrix keeps
// the zeros 0x4FD3E..0x4FDCC stored.
bool FifaCpfaMissing(X86Context& ctx, uint8_t* base) {
    uint32_t player = ctx.eax;
    if (X86_MEM32(player + 0x62Cu)) return false;
    static std::atomic<bool> told{false};
    if (!told.exchange(true))
        LOGR("Player %08X has no appearance block (+0x62C null, +0x5AC %u): scale skipped, reports 550/551", player,
             X86_MEM32(player + 0x5ACu));
    return true;
}

// The scene's constructor queues the stadium's load ([0x33CC10], sub_000EA950) and waits in sub_000E1960 until the queue's
// two lists, "reading" at +4 and "ready" at +0x3C, are both empty. The callback of a finished read (sub_000EA740; the same
// code for [0x33CC0C] in sub_000EA6E0) runs on the file thread: it takes the element off the first list, then puts it on
// the second. Between the two both are empty, and a wait that looked right then went on with the load still to be done:
// every field the stadium fills stayed null ([scene+0x624], [scene+0x62C]...), and the first reader crashed (reports 1675,
// 1516/1517/1521, 550/551). The console's single core all but hid it. The moves under way are counted, and the wait only
// ends with none, looking at the lists once more after that (a move that ended since has its element on the second).
// FS2_TEST_QUEUE_GAP=<ms>, for the bench, holds the element between the lists.
namespace {
std::atomic<int> g_moving{0};
}

void FifaMoveBegin(X86Context&, uint8_t*) { g_moving.fetch_add(1); }

void FifaMoveBetween(X86Context& ctx, uint8_t*) {
#ifdef FS2_STABILITY_TESTS
    static const int gap = std::getenv("FS2_TEST_QUEUE_GAP") ? std::atoi(std::getenv("FS2_TEST_QUEUE_GAP")) : 0;
    if (gap <= 0 || gap > 1000) return;
    LOGR("FS2_TEST_QUEUE_GAP: element %08X held %d ms between the lists, thread %lu", ctx.eax, gap, GetCurrentThreadId());
    Sleep(gap);
#endif
}

void FifaMoveEnd(X86Context&, uint8_t*) { g_moving.fetch_sub(1); }

// at the wait's way out, ebx the first list and edi the second; true goes back to its first check
bool FifaStillLoading(X86Context& ctx, uint8_t* base) {
    bool moving = g_moving.load() != 0;
    bool waits = moving || X86_MEM32(ctx.ebx) || X86_MEM32(ctx.edi);
    if (!waits) return false;
    LOG_FIRST(4, "Load queue %08X still transferring assets, waiting", ctx.ebx - 4);
    if (moving) Sleep(0);
    return true;
}
