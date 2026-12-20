# FIFA Street 2 Remade

**By [Mark Ezdahmad](https://github.com/ezdahmad)** | Windows 10/11 x64

FIFA Street 2 Remade is a fork and continuation of [FIFA Street 2 PC](https://github.com/otavix010/fifa-street-2-pc) by [otavix010](https://github.com/otavix010). Thank you, otavix010, for bringing the game to PC and sharing the work that made Remade possible.

Remade keeps the original fonts sharp at 4K and supports smoother motion at 120 FPS. The standalone edition builds the game code on your PC from your own Xbox copy.

[Download the latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) | [Update](#how-to-update) | [Mods](#mods) | [Roadmap](#roadmap) | [Build from source](REMADE.md)

![Main menu with Exit to Desktop selected](docs/main-menu.png)

*4x text and Exit to Desktop are built in. HD textures are optional.*

## What changed

| Feature | Remade |
| --- | --- |
| Text | 4x menus, overlays and HUD fonts |
| Motion | V7 interpolation reduces shadow flicker and keeps the player circle clear |
| Memory | 128 MiB of guest memory with a 96 MiB game heap |
| Saves | Automatic backups of the last five changed save sets |
| Diagnostics | Local crash summaries, memory warnings and a mod conflict report |

## Play

1. Extract the [Windows ZIP](https://github.com/ezdahmad/FifaStreet_2/releases/latest) into a writable folder with 1 GB free.
2. Put your **USA Xbox ISO** in **assets**.
3. Run **FIFAStreet2.exe**. Press **Enter** or **A** when ready.

The first launch builds the game locally. Keep **compiler.zip** and **compiler.sha256** in the folder for automatic repairs.

## How to update

1. Close the game and keep your old folder as a backup. Extract the latest Windows ZIP into a new folder.
2. Copy `assets`, `hdd` (saves), `SaveBackups`, `mods` and `settings.toml` from the old folder if present. If you use the optional startup font, copy only `resources/fonts/startup.bgra` from the old resources.
3. Run the new `FIFAStreet2.exe` and let it rebuild. Keep the new executable, libraries and compiler files together. Check your saves before removing the backup.

## Display & Graphics

Open **Options** > **Options** > **Display & Graphics**, or press **F11**. Use the D-pad or arrow keys to move up and down and change values with left and right. Select **Apply & Save** with **A** or **Enter** to preview your changes. Press the same button again within 15 seconds to save. **B** or **Esc** cancels. Unconfirmed changes revert automatically.

- Choose windowed, borderless or fullscreen and a resolution supported by your monitor. Borderless keeps the desktop mode.
- Switch between 60 and 120 FPS with frame interpolation. VRR overrides VSync and needs adaptive sync enabled on your display.
- Adjust render scale and anisotropic filtering. On compatible hardware, try DLSS, FSR or XeSS. Upscaler quality controls render scale when enabled. FSR also has a sharpness setting.

### Default frame rate

The Windows release targets 120 FPS by default. The game runs at 60 FPS and renders one extra frame between each pair. The default **settings.toml** values are shown below.

~~~toml
fps_cap = 60
frame_interpolation = true
~~~

## Mods

Remade loads optional packs from the `mods` folder beside `FIFAStreet2.exe`. The Windows release includes the mod loader and built-in 4x text. Install the packs separately.

| Pack | What it changes |
| --- | --- |
| **HD UI Textures** | Menu backgrounds, button prompts, portraits, loading artwork and the in-match HUD |
| **HD Cinematics** | Opening videos, with the original audio and skip controls |

### Install and enable packs

1. Close the game. Create a `mods` folder beside `FIFAStreet2.exe` if needed.
2. Extract each pack into its own folder. Check that `data` is directly inside the pack folder, for example `mods/HD UI Textures/data/`.
3. Open or create `mods/active.txt`. Add one folder name per line, keeping any other packs you use. With both packs installed, the file can look like this.

~~~text
HD Cinematics
HD UI Textures
~~~

Start the game. If multiple packs replace the same file, **the first pack listed wins**. Check `logs/mod-conflicts.txt` for conflicts.

To disable a pack, put `#` at the start of its line and restart. To test without any mods, set the environment variable `FS2_MODS=0` before launching.

### HD UI Textures

Keep the menu and HUD files together. If you are upgrading from the separate `HD Menu Textures 2x` and `HD HUD Textures 2x` packs, disable both old entries before enabling `HD UI Textures`. The combined pack changes 2D artwork and leaves the player models unchanged.

Keep `resources/fonts/` beside the executable even when mods are disabled. It contains the built-in HUD fonts. The game also uses `startup.bgra` there if you have the optional high-resolution startup font.

### HD Cinematics

The game preloads the intro during the gap after EA BIG. Startup stays black until the first movie frame. To restore the original loading artwork, set `FS2_SHOW_LOADING=1` before launching.

Place your own H.264 MP4 files in `mods/HD Cinematics/data/movies/`. You can replace either movie independently.

| Movie | MP4 filename | Frames at 30000/1001 fps |
| --- | --- | ---: |
| EA Sports BIG (English) | `eabign.mp4` | 157 |
| Intro before Press Start | `intron.mp4` | 1800 |

Use 1920 x 1080 progressive video, square pixels, 8-bit 4:2:0, and a constant 30000/1001 fps. Match the original running time. The original VP6 controls sound and skipping, so the MP4 can be silent. Keep `LaunchVideo.dll` beside the game executable. The decoder uses Windows Media Foundation with a hardware path and a software fallback. If no replacement is active or decoding fails, the game can still display the original video.

Check `logs/fifast2.log` for `Movie mod:` lines showing the selected file, decoder and frame count. The release includes playback support. Supply movie files separately.

## Backups and troubleshooting

- **SaveBackups/hdd** keeps up to five snapshots. The game checks for changed saves at startup and on a clean exit. Failed writes skip the exit backup. To restore, close the game, keep a copy of your current **hdd** folder and copy the chosen snapshot's **E** folder into **hdd**.
- **logs/mod-conflicts.txt** shows which mod wins for each shared file. It also checks combined button archives against the active source packs recorded in **prompts.json**. Rebuild the combined pack if its source changed.
- **logs/fifast2.log** records frame timing and warns when physical memory runs low.
- **CrashDumps** contains local reports and dumps. Review them before sharing.
- Keep **FIFAStreet2.build-id** with the DLL. A missing or mismatched record triggers a rebuild. Keep **compiler.zip** and **compiler.sha256** in the game folder for offline repairs.

## Roadmap

- **Next up** - Finish testing and package the optional remade UI textures and 16:9 cinematic clips. The texture work covers menu backgrounds, controller prompts, loading artwork and the HUD. The clips cover the EA Sports BIG logo and the intro before Press Start.
- **Later** - Remake the textures used on 3D models, keeping the original game's visual style.

The 2.0.0 download includes the mod loader and video player. The optional packs are separate.

## License

See the [MIT license](LICENSE) and [third-party notices](docs/NOTICES.md).

This is an independent fan project with no affiliation to EA or FIFA.
