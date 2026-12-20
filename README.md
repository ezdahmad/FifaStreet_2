# FIFA Street 2 Remade

**By [Mark Ezdahmad](https://github.com/ezdahmad)** · Windows 10/11 x64

I built Remade to keep the original fonts sharp at 4K and make matches feel smooth at 120 FPS. The standalone edition builds the game code on your PC from your own Xbox copy.

[Download the latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) · [Build from source](REMADE.md)

![Main menu with Exit to Desktop selected](docs/main-menu.png)

*4× text and Exit to Desktop are built in. HD textures are optional.*

## What changed

| Feature | Remade |
| --- | --- |
| Text | 4× menus, overlays and HUD fonts |
| Motion | V7 interpolation reduces shadow flicker and keeps the player circle clear |
| Memory | 128 MiB of guest memory with a 96 MiB game heap |
| Saves | Automatic backups of the last five changed save sets |
| Diagnostics | Local crash summaries, memory warnings and a mod conflict report |

## Play

1. Extract the [Windows ZIP](https://github.com/ezdahmad/FifaStreet_2/releases/latest) into a writable folder with 1 GB free.
2. Put your **USA Xbox ISO** in **assets**.
3. Run **FIFAStreet2.exe**. Press **Enter** or **A** when ready.

The first launch builds the game locally. Keep **compiler.zip** and **compiler.sha256** in the folder for automatic repairs.

## Display & Graphics

Open **Options → Options → Display & Graphics**, or press **F11**. Use the D-pad or arrow keys to move up and down and change values with left and right. Select **Apply & Save** with **A** or **Enter** to preview your changes. Press the same button again within 15 seconds to save. **B** or **Esc** cancels. Unconfirmed changes revert automatically.

- Choose windowed, borderless or fullscreen and a resolution supported by your monitor. Borderless keeps the desktop mode.
- Switch between 60 and 120 FPS with frame interpolation. VRR overrides VSync and needs adaptive sync enabled on your display.
- Adjust render scale and anisotropic filtering. On compatible hardware, try DLSS, FSR or XeSS. Upscaler quality controls render scale when enabled. FSR also has a sharpness setting.

## Defaults

The Windows release targets 120 FPS by default. The game runs at 60 FPS and renders one extra frame between each pair. The default **settings.toml** values are shown below.

~~~toml
fps_cap = 60
frame_interpolation = true
~~~

Keep **resources** beside the EXE. You can remove **HD Text 4x** from **mods/active.txt**. If you use the optional HD texture packs, list them in this order.

~~~text
HD HUD Textures 2x
HD Menu Textures 2x
~~~

## Cinematic mods

Place your own H.264 MP4s under `mods/HD Cinematics/data/movies/` and add `HD Cinematics` on its own line in `mods/active.txt`. Restart the game. The first active folder providing a given movie wins. Remove the line to disable the pack.

| Movie | MP4 filename | Frames at 30000/1001 fps |
| --- | --- | ---: |
| EA Sports BIG (English) | `eabign.mp4` | 157 |
| Intro before Press Start | `intron.mp4` | 1800 |

Use 1920�1080 progressive video, square pixels, 8-bit 4:2:0, and a constant 30000/1001 fps. Match the original running time. The original VP6 controls sound and skipping, so the MP4 can be silent. Keep `LaunchVideo.dll` beside the game executable. The decoder uses Windows Media Foundation with a hardware path and a software fallback. If no replacement is active or decoding fails, the game can still display the original video.

Check `logs/fifast2.log` for `Movie mod:` lines showing the selected file, decoder and frame count. The release includes playback support. Supply movie files separately.

## Backups and troubleshooting (1.3)

- **SaveBackups/hdd** keeps up to five snapshots. The game checks for changed saves at startup and on a clean exit. Failed writes skip the exit backup. To restore, close the game, keep a copy of your current **hdd** folder and copy the chosen snapshot's **E** folder into **hdd**.
- **logs/mod-conflicts.txt** shows which mod wins for each shared file. It also checks combined button archives against the active source packs recorded in **prompts.json**. Rebuild the combined pack if its source changed.
- **logs/fifast2.log** records frame timing and warns when physical memory runs low.
- **CrashDumps** contains local reports and dumps. Review them before sharing.
- Keep **FIFAStreet2.build-id** with the DLL. A missing or mismatched record triggers a rebuild. Keep **compiler.zip** and **compiler.sha256** in the game folder for offline repairs.

## License

See the [MIT license](LICENSE) and [third-party notices](docs/NOTICES.md).

This is an independent fan project with no affiliation to EA or FIFA.
