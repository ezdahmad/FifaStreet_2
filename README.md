# FIFA Street 2 Remade

**Native Windows port** | **Smooth motion at any refresh rate** | **4x text** | **[Optional HD Texture Mod](#hd-texture-mod)**

FIFA Street 2 Remade brings the original Xbox game to Windows. It builds the game locally from your own disc image on first launch and reuses that build each time you play.

**[Download 2.4.0 for Windows](https://github.com/ezdahmad/FifaStreet_2/releases/download/remade-v2.4.0/FifaStreet2-Remade-2.4.0-win64.zip)** for steadier motion on slower graphics cards and busy PCs, a faster start, and sound that comes back when your headphones do. It also includes everything from 2.3.0 to 2.3.7, with smooth motion at any refresh rate. The [HD Texture Mod](#hd-texture-mod) stays at 2.3.6.

[Download the game](https://github.com/ezdahmad/FifaStreet_2/releases/latest) | [HD Texture Mod](#hd-texture-mod) | [Update](#how-to-update) | [Graphics](#display--graphics) | [Keyboard controls](#keyboard-controls) | [Mods](#mods) | [Roadmap](#roadmap)

Windows 10/11 x64 | Maintained by [Mark Ezdahmad](https://github.com/ezdahmad)

## Play

1. Download the Windows game ZIP ending in `-win64.zip` from the [latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) and extract it.
2. Open **FIFAStreet2.exe** and select your **FIFA Street 2 USA Xbox ISO**.

Easy Setup remembers your ISO and starts the game automatically after the first build. Keep the ISO in place. If you already have it in `assets`, the game finds it automatically.

## Features

| Feature | What you get |
| --- | --- |
| **True 16:9 rendering (2.3.0)** | Full 3840 × 2160 rendering at 4K and 100% scale with upscaling off. Menus and HUD keep their layout. Original 4:3 mode remains available. |
| **Frame rate** | 60 FPS gameplay. **Smooth**, on by default, draws a picture for every refresh of your screen, from 60 to 240 Hz and beyond. |
| **Anti-aliasing** | SMAA 1x, MSAA 2x, 4x or 8x, and Off. MSAA 4x is the default on supported hardware. |
| **Upscaling** | NVIDIA DLSS, AMD FSR and Intel XeSS on compatible hardware, with quality presets and adjustable FSR sharpness. |
| **[Display & Graphics](#display--graphics)** | Fullscreen, borderless and windowed modes, 50–150% render scale, anisotropic filtering, VSync and variable refresh rate (VRR). Unconfirmed changes revert after 15 seconds. |
| **Menus and HUD** | Built-in 4x fonts, Xbox button prompts, a clearer player indicator and an Exit to Desktop option. |
| **[Optional HD Texture Mod](#hd-texture-mod)** | Menu, HUD and loading screen textures remade from scratch, plus all 359 player portraits. |
| **HD videos** | The mod includes the EA Sports BIG and game intros in 1080p widescreen. Built-in FFmpeg playback keeps the original audio and skip controls. |
| **Controls** | Xbox, PlayStation and Switch controllers, [keyboard-only play](#keyboard-controls) and optional mouse controls for tricks. |
| **Visual fixes** | Less shadow flicker, a fix for flashing banners at Barra Beach and a fix for the diagonal seam in London. |
| **Setup and saves** | Automatic ISO detection, offline compiler repair, RecompLauncher support and up to five backups of changed saves. |
| **[Mod support](#mods)** | Enable multiple packs, set their load order and check a conflict report. |
| **Stability (2.3.0)** | Matches wait for stadium and player assets. Oversized borderless resolutions fit the desktop. Graphics errors include troubleshooting steps. |

![FIFA Street 2 Remade main menu](docs/fs2-1.jpg)

![Brazil versus England in FIFA Street 2 Remade](docs/fs2-2.jpg)

## HD Texture Mod

**[Download the optional HD Texture Mod 2.3.6](https://github.com/ezdahmad/FifaStreet_2/releases/download/remade-v2.3.6/FifaStreet2-Remade-2.3.6-HD-Texture-Mod.zip)** (647 MB, textures and both clips)

1. Close the game and extract the ZIP.
2. Open the folder containing `FIFAStreet2.exe`. Create a `mods` folder if needed.
3. Copy the `HD Texture Mod` folder and `active.txt` into `mods`.
4. Launch the game and enjoy!

The mod aligns the shadows behind the copyright and maintainer credit on the title screen. It also refreshes all 359 menu portraits, including Kaká, and softens the main menu highlight. It fixes the yellow Adidas top thumbnail, portrait placement in Upgrade Skills and the Trick Book highlight.

The 2.3.6 mod gives the buttons smooth shadows, redraws the sticks and the L and R keys after the original game, and makes the Gamebreaker text in a match sharp.

![Buttons, sticks and Gamebreaker text before and after 2.3.6](docs/changes-2.3.6.jpg)

The mod also adds space between the Skill Bills and Player labels and their numbers in the career menus. It keeps the large player portraits inside their frames and moves the bottom bar clear of the lineup and player stats in Starting Four. The game ZIP already includes 4x text. Textures for 3D models are planned.

## Display & Graphics

**Render scale** controls how much detail the game draws before fitting the picture to your screen. At 4K with upscaling off, 100% renders at 3840 × 2160 and 150% renders at 5760 × 3240. Both show the same 16:9 view. Start at 100% and try 150% if your GPU has room to spare.

Press **F11** or open **Options > Options > Display & Graphics**. Use the arrow keys or D-pad to change resolution, render scale, texture filtering, frame rate and screen sync. Compatible systems can also use DLSS, FSR or XeSS.

**Anti-Aliasing** defaults to **MSAA 4x**. If your GPU lacks the selected level, the game uses the next lower one it supports, then Off. Choose **SMAA 1x** for lower GPU load or **MSAA 8x** for smoother edges. Set **Upscaler** to **Off** to choose anti-aliasing separately.

The **Notes** strip explains the highlighted setting. Options that have no effect with your other choices are hidden. [What frame rate and VSync do](docs/Player-guide.md#frame-rate-and-vsync).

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

Each pack has its own folder in `mods`. List one folder name per line in `mods/active.txt`. If two packs replace the same file, the first entry wins. Check `logs/mod-conflicts.txt` for conflicts. If a mod doesn't load, `logs/fifast2.log` says which line was left out and why.

The **HD Texture Mod** includes both opening videos in 16:9. The game keeps its original audio and skip controls. See the [cinematic guide](docs/Player-guide.md#hd-cinematics) for filenames, timing and setup.

## How to update

**Upgrading from 2.2.x or 2.3.x?** Download the Windows game ZIP. HD Texture Mod 2.3.6 hasn't changed, so keep it if you have it. If yours is older, it still works, or download the 2.3.6 ZIP and replace the `HD Texture Mod` folder in `mods`. The game rebuilds its local files on first launch.

Close the game and extract the new game ZIP into a fresh folder. Copy **hdd**, **SaveBackups**, **settings.toml**, **mods** and **assets** from your old folder if present. Open **FIFAStreet2.exe** and check your saves before removing the backup.

## Saves and troubleshooting

- **Restore a save** - Close the game and back up `hdd`. Copy the `E` folder from a snapshot in `SaveBackups/hdd` into `hdd`.
- **Repair a build** - Keep `compiler.zip`, `compiler.sha256` and the `resources` folder beside the EXE. The game can restore missing compiler files offline.
- **Find a problem** - Check `logs/fifast2.log` for runtime details or `logs/compile.log` if setup fails. After a crash, report it with the newest `.txt` file from `CrashDumps` and the `logs` folder. Keep the `.dmp` files unless a developer asks for one. They can hold private data.

## Roadmap

- Refine the HD textures and other in-game videos.
- Remake textures for 3D models.
- Explore native versions for **Linux**, **Android** and **iOS**.

[Settings, mods and saves](docs/Player-guide.md) | [Build from source](REMADE.md) | [License](LICENSE) | [Third-party notices](docs/NOTICES.md)

Remade is a fork and continuation of [FIFA Street 2 PC](https://github.com/otavix010/fifa-street-2-pc). Thank you to [otavix010](https://github.com/otavix010) for bringing the game to PC and sharing the original project.

This independent fan project is unaffiliated with EA or FIFA.
