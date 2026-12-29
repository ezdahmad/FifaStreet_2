# Building Remade

Players only need the [standalone release](https://github.com/ezdahmad/FifaStreet_2/releases/latest). These instructions are for developers.

## Windows source build

1. Install Visual Studio C++ Build Tools with Clang, CMake and Ninja, plus Git and Python 3.11 or newer.
2. From the checkout, run the SDK download script below and place your own USA Xbox executable at **assets/default.xbe**.
3. [Build the required FFmpeg SDK](video/README.md) in Linux or WSL and place it in **build/ffmpeg**.
4. Run **build.bat** from the repository root to build and play.
5. To package a release, extract **compiler.zip** from the [latest Windows release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) and pass it to **release.bat**. Without a path it uses **build/compiler.zip**.

~~~powershell
powershell -ExecutionPolicy Bypass -File scripts\download-sdks.ps1
.\build.bat
.\release.bat path\to\compiler.zip
~~~

The developer build has a local game DLL. The Windows release omits that DLL, compiler work files, Xbox data, saves and mods. It includes the runtime, compiler tools, import library, dependencies and licenses.

**build.bat** turns on `FS2_CUSTOM_TOOLCHAIN`, so its runtime accepts the tools and game code built on your PC. Do not distribute that build. **release.bat** builds a second runtime in **out/build/package** with the option off. That runtime accepts only the files pinned in `sdk/runtime/app/release_integrity.h`, so the approved archive ships unchanged.

## Changing the compiler

**release.bat** stops if the exports, `config/game.toml`, compiler headers or XDK layouts no longer match the approved archive. It cannot detect changes to `sdk/tools/recomp`. Approve a new archive after changing any of these.

1. Stage a **compiler** folder with the reviewed tools, import library and Visual C++ runtime DLLs. Update `COMPILER_SHA256` in `scripts/remade.py` if a tool changed.
2. Run `py scripts/remade.py STAGE --pack-compiler build/compiler.zip`. It prints the archive's SHA-256. Keep this file, since packing again with another Python version can change the hash.
3. Update `kCompilerInputs` and `kArchiveSha256` in `release_integrity.h`, and remove older archives from `ApprovedArchive` if their contents differ.
4. If the generated DLL changes, reproduce it from the USA image in two clean folders before updating `kCodeSha256`.
5. Run **release.bat** with the new archive.

## First launch

The runtime reads default.xbe from the ISO or extracted files. The recompiler validates the title, entry point and expected operands before emitting the larger heap request and logical XFN texture coordinates. `FifaGameHeap` in `src/game/hooks.cpp` then sets its final size from `kGameHeapSize`. It leaves the Xbox image unchanged.

Keep the generated DLL and build identity together. Use a fresh folder for new releases. The optional FS2_START_AFTER_BUILD environment variable skips the final Start prompt during automated tests.

Compile tests/memory.cpp, tests/identity.cpp, tests/maintenance.cpp, tests/pacing.cpp and tests/records.cpp separately as C++20 console programs with sdk/runtime on the include path. Run them in a disposable directory. Compile tests/settings.cpp the same way with toml++ on the include path too. Compile tests/shader_code.cpp the same way and link it with d3dcompiler. Compile tests/buttons.cpp with src on the include path too. Compile tests/crash_place.cpp the same way and run it without an argument, then with 1, 2 and 3, which each cause a crash and check its report. Compile tests/integrity.cpp the same way, link it with advapi32 and pass it a release folder that has finished its first launch. It checks the release pins. Check an extracted release with only the ISO first, then verify the second launch reuses the DLL.

## 1.3 checks

- Launch with only the packaged compiler archive and checksum. Windows extracts the tools on a rebuild. Interrupt compilation and restart to regenerate all objects. A valid DLL loads without extraction. If both recovery files are lost, restore them from the same release.
- On startup, the mod report checks the active fe.viv and ig.viv sources against base_hash in the combined pack's prompts.json. It checks load order and warns if an index comes from another pack. This does not merge archives.
- Test a changed save and a clean exit. Unchanged bytes should reuse the snapshot even when timestamps change. The maintenance test simulates a failed disk commit and checks that backup rotation is skipped. Link the test with advapi32.

## Widescreen checks for 2.3.0

With upscaling off, check the display log for 3840 x 2160 at 4K and 5760 x 3240 at 150%. Compare the menus, HUD and pitch with a second launch using `FS2_LEGACY_RASTER=1`. The fallback keeps the original narrower buffer. Switch between 960 x 720 and 1280 x 720 to check an aspect change at the same height.

## Stability checks for 2.2.1

The loading and graphics fixes adapt [upstream v1.0.20](https://github.com/otavix010/fifa-street-2-pc/releases/tag/v1.0.20). Regenerate the hook exports and import library after changing `config/game.toml`. Ship the matching configuration inside `compiler.zip`.

For isolated developer builds, define `FS2_STABILITY_TESTS`. Set `FS2_TEST_QUEUE_GAP=40` to delay the file callbacks during match loading. Check that the game waits and enters the match. In separate runs, set `FS2_TEST_NO_DEVICE=1` or `FS2_TEST_GPU_LOST=1` to check startup and presentation error dialogs. The latter simulates a failed presentation without resetting the physical GPU. Set `FS2_TEST_SCREEN` to a refresh rate such as `59.94`, `75` or `240` to run the picture timing for that screen on any monitor. With `FS2_TEST_CADENCE=1`, `shots.tsv` lists when each picture was planned and handed over and which game moment it shows, and `screen.tsv` when it reached the screen. The pacing lines in the log must stay near 60 game frames a second.

## Graphics checks for 2.2.0

Use F11 to preview anti-aliasing. Check the default MSAA 4x setting, the fallback to 2x or Off, and the saved setting after restart. Check SMAA 1x in a match and verify that enabling an upscaler disables separate anti-aliasing. The SMAA shader and lookup tables are in `sdk/runtime/gpu/smaa`.

## Runtime checks

- The EXE, Xbox executable and generated DLL must all match the build record. File dates alone never authorize reuse. Linking writes a pending file beside the DLL. A failed replacement restores the previous record when possible. If interrupted, a mismatch forces another build.
- Save snapshots cover E/UDATA and E/TDATA per instance. Only completed snapshots count toward retention. Startup and clean exit skip unchanged content and internal relaunches. A crash can still lose progress since the previous snapshot.
- The physical pool warning starts at 4 MiB free or a largest block of 2 MiB. It resets after recovery to 6 MiB free and a 3 MiB block. It does not measure usage inside the game heap. When that is full, the log warns with the size that found no room, and crash reports have a "Game memory" line.
- Every 600 game frames the log reports cumulative counters. Late means a game frame interval over 1.5 times the target. Loading and pauses count. Overshoot measures the wait past the scheduled midpoint, not monitor display latency.
- The 60 FPS cap schedules the second presentation 8.33 ms after the first submission starts. Blocking presentation time counts toward that interval. V7 geometry matching is unchanged.

## Changes and checks

- The runtime provides 192 MiB of guest physical memory. The game heap takes 160 MiB, leaving at most 31 MiB after the kernel reservation. With the HD Texture Mod it needs up to 76 MiB in Rule The Street, 23 MiB of it in one piece for the portraits. Both sizes are in `sdk/runtime/kernel/memory.h`. Large allocations log current, free, peak and largest contiguous sizes in KiB. Guest available pages include other memory categories.
- V7 interpolates marker geometry and projected shadows and avoids using the same previous draw twice. Use 60 base FPS with frame interpolation on. Test sprinting, Gamebreaker and goals in Marseille. Check Trick Book, Controls and match exit with the 4× fonts enabled.
- The first enabled mod still wins. Check the game log for conflicting fe and ig archives. Keep the merged HUD pack above the packs it incorporates. Rebuild it after changing those packs. The runtime reports overrides and mismatched index providers without combining archives.
- The runtime scales recognized stock APT layouts in memory. The two HUD atlases ship in resources/fonts. Explicit mod files take priority. The generated game DLL, ISO, optional texture mods and saves stay local.

## Shaders and pipelines

Making a shader or pipeline inside a frame stops the game, so they are made ahead on background threads.

- `resources/pipelines.bin` lists the pipelines the game is known to need. It names the game's shaders by hash and holds none of their code. The game completes each entry once it has loaded that shader, for the current resolution, anti-aliasing and upscaler.
- `pipelines.cache` beside the EXE (in the launcher's cache folder there) adds what this player's runs needed, with the compiled shaders. It is safe to delete, stays local and must never be shipped. Damage costs only the records behind it.
- To extend the list, play the missing scenes, then run `py -3 scripts/pipelines.py <game folder>`. Raise `kRecipeVersion` in `sdk/runtime/gpu/pipeline_builder.inc` when a recipe field changes meaning, and rebuild the list with `--fresh`.
- With `FS2_LOG=1` and `XBE_PERF=1` in a developer build, the log counts the shaders and pipelines a frame had to wait for. After startup, a first launch must show none at a Gamebreaker.
- The game waits inside the frame for a visibility test during a Gamebreaker shot. It gets the last finished count. The log must not show a flush wait there.

## Pull upstream changes

Fetch with git fetch upstream and review git diff main...upstream/main before merging. Recheck the renderer, heap, DLL identity and compiler compatibility for each release. Push your changes to origin.
