# FIFA Street 2 Remade

This repository tracks [Otavix's port](https://github.com/otavix010/fifa-street-2-pc) from commit 41295d8. The upstream license is preserved. See the original repository for its full documentation. Bring your own game files, generated DLL and mods.

## Build the Remade pair

For v1.0.19 on Windows, open PowerShell at the repository root. Set the path to the local Remade game, then run the following commands.

~~~powershell
$game = 'C:\Games\FIFA Street 2 Remade'
$kit = Join-Path $game '_FS2 4K 128MiB Interpolation Builder\Support'
& "$kit\bin\python.exe" -I -B scripts\remade.py $kit "$game\FIFAStreet2.dll"
~~~

The script reads the portable kit for the compiler, headers, generated support files and libraries. It uses this checkout's runtime and game source. It runs memory and DLL identity tests and writes a fresh EXE and DLL under build. It never installs them. An unknown DLL stops the build. The original build.bat flow alone does not apply the 96 MiB and 4× DLL changes.

Copy both output files to a separate v1.0.19 test installation. Start with a fresh directory without a previous FIFAStreet2.build-id or compiler work cache. Preserve modification times on the first copy. The first launch of an unstamped package checks for a newer DLL. Subsequent launches compare the contents of the EXE, XBE and DLL against the local build identity. Keep this identity with the same pair when moving it.

## Changes and checks

- The runtime provides 128 MiB of guest physical memory. The DLL requests 96 MiB, leaving at most 31 MiB after the kernel reservation. Large allocations log current, free, peak and largest contiguous sizes in KiB. Guest available pages include other memory categories.
- V7 interpolates marker geometry and projected shadows and avoids using the same previous draw twice. Use 60 base FPS with frame interpolation on. Test sprinting, Gamebreaker and goals in Marseille. Check Trick Book, Controls and match exit with the 4× fonts enabled.
- The first enabled mod still wins. Check the game log for conflicting fe and ig archives. Keep the merged HUD pack above the packs it incorporates. Rebuild it after changing those packs. The runtime reports overrides and mismatched index providers without combining archives.
- The 4× renderer needs the local 4× font mods. Textures stay at their installed resolution. No assets, game DLLs, saves or tool kit are distributed here.

## Pull upstream changes

Fetch with git fetch upstream and review git diff main...upstream/main before merging. Recheck the renderer, heap, DLL identity and portable kit compatibility for each release. Push your changes to origin.
