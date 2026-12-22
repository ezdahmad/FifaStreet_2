# FIFA Street 2 Remade

**[Optional HD Texture Mod](#hd-texture-mod)** | **Built-in 4x text** | **Up to 120 FPS**

**Every HD texture in the mod was remade from scratch.** The optional mod also includes two remastered 1080p opening clips in 16:9.

FIFA Street 2 Remade brings the original Xbox game to Windows. It builds the game locally from your own disc image on first launch and reuses that build each time you play.

[Download the game](https://github.com/ezdahmad/FifaStreet_2/releases/latest) | [HD Texture Mod](#hd-texture-mod) | [Update](#how-to-update) | [Graphics](#display--graphics) | [Keyboard controls](#keyboard-controls) | [Mods](#mods) | [Roadmap](#roadmap)

Windows 10/11 x64 | Maintained by [Mark Ezdahmad](https://github.com/ezdahmad)

## Play

1. Download the Windows game ZIP ending in `-win64.zip` from the [latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) and extract it.
2. Open **FIFAStreet2.exe** and select your **FIFA Street 2 USA Xbox ISO**.

Easy Setup remembers your ISO and starts the game automatically after the first build. Keep the ISO in place. If you already have it in `assets`, the game finds it automatically.

**Optional upgrade** - [Install the HD Texture Mod](#hd-texture-mod) for sharper menus, button prompts, portraits, loading screens and HUD artwork. It also includes **two 1080p clips**, EA Sports BIG and the FIFA Street 2 intro.

![FIFA Street 2 Remade main menu](docs/fs2-1.jpg)

![Brazil versus England in FIFA Street 2 Remade](docs/fs2-2.jpg)

## What changed

| Feature | What you get |
| --- | --- |
| Stability | Match startup waits for stadium and player assets. Graphics failures show troubleshooting steps. Oversized borderless resolutions fit the desktop. |
| Text | Built-in 4x fonts for menus, overlays and the HUD, including widescreen layouts |
| Motion | 60 FPS gameplay with optional interpolation to 120 FPS, a clearer player indicator and less shadow flicker |
| Display | Borderless at desktop resolution by default, plus windowed and fullscreen modes |
| Anti-aliasing | MSAA 4x by default on supported GPUs, with MSAA 2x, MSAA 8x, SMAA 1x and Off available |
| Venues | Fixes for the flashing banners at Barra Beach and the diagonal seam in London |
| Menus | Xbox button prompts and Exit to Desktop below Radio Stations |
| Startup | A clean transition to EA Sports BIG and support for 1080p replacement videos |
| Saves | Up to five automatic backups of changed saves |

## HD Texture Mod

**[Download the optional HD Texture Mod 2.2.0](https://github.com/ezdahmad/FifaStreet_2/releases/download/remade-v2.2.0/FifaStreet2-Remade-2.2.0-HD-Texture-Mod.zip)** (647 MB, textures and both clips)

1. Close the game and extract the ZIP.
2. Open the folder containing `FIFAStreet2.exe`. Create a `mods` folder if needed.
3. Copy the `HD Texture Mod` folder and `active.txt` into `mods`.
4. Launch the game and enjoy!

The mod aligns the shadows behind the copyright and maintainer credit on the title screen. It also refreshes all 359 menu portraits, including Kaká, and softens the main menu highlight. It fixes the yellow Adidas top thumbnail, portrait placement in Upgrade Skills and the Trick Book highlight.

The 2.2.0 mod adds space between the Skill Bills and Player labels and their numbers in the career menus. It also keeps the large player portraits inside their frames and moves the bottom bar clear of the lineup and player stats in Starting Four. The game ZIP already includes 4x text. Textures for 3D models are planned.

## Display & Graphics

The 2.3.0 source build renders widescreen gameplay at 16:9 internally. At 4K and 100% render scale, the game draws 3840 x 2160 pixels. The existing HD Texture Mod works without changes.

Press **F11** or open **Options > Options > Display & Graphics**. Use the arrow keys or D-pad to change resolution, render scale, texture filtering, VSync, VRR and frame interpolation. Compatible systems can also use DLSS, FSR or XeSS.

**Anti-Aliasing** defaults to **MSAA 4x**. If 4x is unavailable, the game uses 2x where supported, then Off. Choose **SMAA 1x** for lower GPU load or **MSAA 8x** for smoother edges. Set **Upscaler** to **Off** to choose anti-aliasing separately.

The **Notes** strip explains the highlighted setting. VRR requires a compatible monitor with adaptive sync enabled and overrides VSync.

Choose **Apply & Save** with **A** or **Enter**. Confirm again within 15 seconds to keep your changes. Press **B** or **Esc** to revert, or let the timer expire.

## Keyboard controls

You can play with just a keyboard. Press **Esc** at the **Press Start** screen. In menus, use the arrow keys to navigate, **Enter** to select and **Backspace** to go back.

| Xbox control | Default keyboard keys |
| --- | --- |
| Left stick (movement) | W (up), A (left), S (down), D (right) |
| Right stick (tricks) | Numpad 8 (up), 4 (left), 2 (down), 6 (right) |
| D-pad | Arrow keys |
| A | K or Enter |
| B | L or Backspace |
| X | J or F |
| Y | I or R |
| Left trigger | Space |
| Right trigger | Left Shift |
| Black | E |
| White | Q |
| Left stick click | Z |
| Right stick click | C |
| Start | Esc |
| Back | Tab |

If your keyboard has no number pad, you can use the mouse for tricks with `mouse = true` in `settings.toml`. For keyboard-only play, set `keyboard = true` and `mouse = false`.

## Mods

Each pack has its own folder in `mods`. List one folder name per line in `mods/active.txt`. If two packs replace the same file, the first entry wins. Check `logs/mod-conflicts.txt` for conflicts.

The **HD Texture Mod** includes both opening videos in 16:9. The game keeps its original audio and skip controls. See the [cinematic guide](docs/Player-guide.md#hd-cinematics) for filenames, timing and setup.

## How to update

**Upgrading from 2.2.x?** Once 2.3.0 is available, download only the Windows game ZIP. Keep HD Texture Mod 2.2.0. The game rebuilds its local files on first launch.

Close the game and extract the new game ZIP into a fresh folder. Copy **hdd**, **SaveBackups**, **settings.toml**, **mods** and **assets** from your old folder if present. Open **FIFAStreet2.exe** and check your saves before removing the backup.

## Saves and troubleshooting

- **Restore a save** - Close the game and back up `hdd`. Copy the `E` folder from a snapshot in `SaveBackups/hdd` into `hdd`.
- **Repair a build** - Keep `compiler.zip`, `compiler.sha256` and the `resources` folder beside the EXE. The game can restore missing compiler files offline.
- **Find a problem** - Check `logs/fifast2.log` for runtime details or `logs/compile.log` if setup fails. Review crash reports in `CrashDumps` before sharing them.

## Roadmap

- Refine the HD textures and other in-game videos.
- Remake textures for 3D models.
- Explore native versions for **Linux**, **Android** and **iOS**.

[Settings, mods and saves](docs/Player-guide.md) | [Build from source](REMADE.md) | [License](LICENSE) | [Third-party notices](docs/NOTICES.md)

Remade is a fork and continuation of [FIFA Street 2 PC](https://github.com/otavix010/fifa-street-2-pc). Thank you to [otavix010](https://github.com/otavix010) for bringing the game to PC and sharing the original project.

This independent fan project is unaffiliated with EA or FIFA.
