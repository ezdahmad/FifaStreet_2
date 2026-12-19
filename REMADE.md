# Building Remade

Players only need the [standalone release](https://github.com/ezdahmad/FifaStreet_2/releases/latest). These instructions are for developers.

## Windows source build

1. Install Visual Studio C++ Build Tools with Clang, CMake and Ninja, plus Git and Python 3.11 or newer.
2. From the checkout, run the SDK download script below and place your own USA Xbox executable at **assets/default.xbe**.
3. Run **build.bat** and **release.bat** from the repository root.

~~~powershell
powershell -ExecutionPolicy Bypass -File scripts\baixar-sdks.ps1
.\build.bat
.\release.bat
~~~

The developer build has a local game DLL. The Windows release omits that DLL, compiler work files, Xbox data, saves and mods. It includes the runtime, compiler tools, import library, dependencies and licenses.

## First launch

The runtime reads default.xbe from the ISO or extracted files. The recompiler validates the title, entry point and expected operands before emitting the 96 MiB heap request and logical XFN texture coordinates. It leaves the Xbox image unchanged.

Keep the generated DLL and build identity together. Use a fresh folder for new releases. The optional FS2_START_AFTER_BUILD environment variable skips the final Start prompt during automated tests.

Compile tests/memory.cpp and tests/identity.cpp separately as C++20 console programs with sdk/runtime on the include path. Run them in a disposable directory. Check an extracted release with only the ISO first, then verify the second launch reuses the DLL.

## Changes and checks

- The runtime provides 128 MiB of guest physical memory. The DLL requests 96 MiB, leaving at most 31 MiB after the kernel reservation. Large allocations log current, free, peak and largest contiguous sizes in KiB. Guest available pages include other memory categories.
- V7 interpolates marker geometry and projected shadows and avoids using the same previous draw twice. Use 60 base FPS with frame interpolation on. Test sprinting, Gamebreaker and goals in Marseille. Check Trick Book, Controls and match exit with the 4× fonts enabled.
- The first enabled mod still wins. Check the game log for conflicting fe and ig archives. Keep the merged HUD pack above the packs it incorporates. Rebuild it after changing those packs. The runtime reports overrides and mismatched index providers without combining archives.
- The 4× renderer needs the local 4× font mods. Textures stay at their installed resolution. The game DLL, Xbox files, HD mods and saves stay local.

## Pull upstream changes

Fetch with git fetch upstream and review git diff main...upstream/main before merging. Recheck the renderer, heap, DLL identity and compiler compatibility for each release. Push your changes to origin.
