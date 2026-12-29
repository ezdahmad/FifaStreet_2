# Player guide

## Easy Setup

The standalone game remembers the ISO location in `settings.toml`. If you move the ISO, select it again at launch. If you use extracted files, put `default.xbe` and the `data` folder in `assets`.

The Windows ZIP includes a RecompLauncher manifest. When launched through RecompLauncher, setup uses the selected ISO and stores settings, saves, logs and the build cache in the launcher data folder. Standalone saves remain in the game folder. To migrate, close the game and back up both folders before copying your `hdd` folder.

## Display & Graphics

Fresh installs use borderless mode at your desktop resolution and 100% render scale. Width and height of zero select the desktop automatically. Borderless mode fits an oversized resolution to your current monitor without changing the saved resolution or aspect ratio. Render scale still applies.

Widescreen mode renders at 16:9 internally. With upscaling off, a 4K display uses 3840 x 2160 at 100% and 5760 x 3240 at 150%. This adds a third more pixels than the previous widescreen renderer at the same scale. If performance drops, try 100% before increasing MSAA. The 4:3 layout and existing texture packs still work.

Open **Options** > **Options** > **Display & Graphics**, or press **F11**. Use the D-pad or arrow keys to move up and down and change values with left and right. Select **Apply & Save** with **A** or **Enter** to preview your changes. Press the same button again within 15 seconds to save. **B** or **Esc** cancels. Unconfirmed changes revert automatically.

- Choose windowed, borderless or fullscreen and a resolution supported by your monitor. Borderless keeps the desktop mode.
- **Frame rate** has two choices. **Smooth** draws a picture for every refresh of your screen, at any refresh rate: 60, 75, 144, 165, 240 Hz and others. **Original** shows the game's own 60 FPS. The game's speed is the same in both. Smooth shows the action slightly later, because it needs the next game frame before it can draw the motion towards it. For the lowest delay, choose Original with G-SYNC / FreeSync or Off.
- **Screen sync** has three choices. See [Frame rate and VSync](#frame-rate-and-vsync).
- **Anti-Aliasing** defaults to **MSAA 4x**. If your GPU lacks the selected level, the game uses the next lower one it supports, then **Off**. Try **MSAA 8x** for smoother edges, or **SMAA 1x** for lower GPU load. Higher MSAA settings use more graphics memory. Use the preview to check compatibility.
- When an upscaler is active, it handles anti-aliasing. Set **Upscaler** to **Off** to choose a separate anti-aliasing mode.
- Adjust render scale and anisotropic filtering. On compatible hardware, try DLSS, FSR or XeSS. Upscaler quality controls render scale when enabled. FSR also has a sharpness setting.

### Default frame rate

The Windows release uses **Smooth** by default. The default **settings.toml** values are shown below.

~~~toml
display_mode = "borderless"
width = 0
height = 0
render_percent = 100
fps_cap = 60
frame_interpolation = true
~~~

### Frame rate and VSync

Frame rate and VSync do different jobs. The frame rate sets how many pictures the game makes. VSync sets when your screen switches to the next one. Without it, the switch can happen halfway down the screen, which shows as a horizontal tear.

| Screen sync | What it does |
| --- | --- |
| **VSync** | Each picture appears at a refresh. No tearing. Best with **Smooth**. |
| **G-SYNC / FreeSync** | The screen refreshes when a picture is ready. No tearing within the monitor's range. Turn it on in the monitor and the graphics driver first. Best with **Original**. |
| **Off** | Pictures appear at once. Lowest delay, but the picture can tear. |

With **Original** and **VSync**, 60 FPS looks even only on screens that are a multiple of 60 Hz, such as 60, 120, 180 or 240 Hz. On a 144 Hz screen, some pictures stay for two refreshes and others for three, so motion looks choppy. **Smooth** avoids this because it draws the right moment for each refresh. If your graphics card cannot draw every refresh, Smooth uses every second or third one and stays even. If that is still too much for it, Smooth shows the game's own 60 FPS.

## Mods

Remade loads optional packs from the `mods` folder beside `FIFAStreet2.exe`. The game ZIP includes 4x text. Texture and video replacements are optional.

| Pack | What it changes |
| --- | --- |
| **HD Texture Mod** | Menu backgrounds, button prompts, portraits, loading artwork, the in-match HUD and both 1080p opening videos |
| **HD Cinematics** (legacy) | Separate video pack. Disable it when using the combined mod. |

### HD Texture Mod

1. Close the game and extract the ZIP.
2. Open the folder containing `FIFAStreet2.exe`. Create a `mods` folder if needed.
3. Copy the `HD Texture Mod` folder and `active.txt` into `mods`.
4. Launch the game and enjoy!

### Load order

If multiple packs replace the same file, **the first pack listed wins**. Check `logs/mod-conflicts.txt` for conflicts.

Each line of `active.txt` is the name of a folder in `mods`. Other paths are left out, and `logs/fifast2.log` names them.

To disable a pack, put `#` at the start of its line and restart. To test without any mods, set the environment variable `FS2_MODS=0` before launching.

Keep the menu and HUD files together. If you are upgrading from the separate `HD Menu Textures 2x` and `HD HUD Textures 2x` packs, disable both old entries before enabling `HD Texture Mod`. The pack changes 2D artwork and opening videos. Player models are unchanged.

Keep `resources/fonts/` beside the executable even when mods are disabled. It contains the built-in HUD fonts. Keep `resources/pipelines.bin` too. It lets the game prepare its graphics before they are needed. The game adds to `pipelines.cache` as you play. You can delete that file at any time.

### HD Cinematics

The game preloads the intro during the gap after EA BIG. Startup stays black until the first movie frame. To restore the original loading artwork, set `FS2_SHOW_LOADING=1` before launching.

Both upscaled 1080p clips are included in `mods/HD Texture Mod/data/movies/`. No second download or activation entry is needed. To use your own videos, replace either file using the specifications below.

| Movie | MP4 filename | Frames at 30000/1001 fps |
| --- | --- | ---: |
| EA Sports BIG (English) | `eabign.mp4` | 157 |
| Intro before Press Start | `intron.mp4` | 1800 |

Use 1920 x 1080 progressive video, square pixels, 8-bit 4:2:0, and a constant 30000/1001 fps. Match the original running time. The original VP6 controls sound and skipping, so the MP4 can be silent. Keep `LaunchVideo.dll` beside the game executable. FFmpeg is the only MP4 decoder. Keep the entire `ffmpeg` folder beside `LaunchVideo.dll`. Check `logs/video.log` for “first frame decoded” and the clip filename. If an MP4 is unavailable or fails to decode, the original VP6 video can still appear.

Check `logs/fifast2.log` for `Movie mod:` lines showing the selected file, decoder and frame count.

## Backups and troubleshooting

- **SaveBackups/hdd** keeps up to five snapshots. The game checks for changed saves at startup and on a clean exit. Failed writes skip the exit backup. To restore, close the game, keep a copy of your current **hdd** folder and copy the chosen snapshot's **E** folder into **hdd**.
- **logs/mod-conflicts.txt** shows which mod wins for each shared file. It also checks combined button archives against the active source packs recorded in **prompts.json**. Rebuild the combined pack if its source changed.
- **logs/fifast2.log** records frame timing and warns when the game's memory runs low. After a crash, the next logs also include its details, so you can send this file even if you have started the game again.
- **logs/fifast2.1.log** to **fifast2.3.log** are the three sessions before it.
- **CrashDumps** keeps the five newest crash reports. Each **.txt** file tells where the game crashed, your system, graphics card and mods. To report a crash, put the newest **.txt** file and the **logs** folder in one ZIP. The **.dmp** file of the same name can hold private data, so send it only to a developer who asks for it. The logs show your Windows user folder as **%USERPROFILE%**. Other folder names stay readable, so look through them before sharing.
- If a line in **settings.toml** can't be read, the game tells you which one, sets that setting back to its default and keeps all others. **settings.broken.toml** is your file as it was.
- Keep **FIFAStreet2.build-id** with the DLL. A missing or mismatched record triggers a rebuild. Keep **compiler.zip** and **compiler.sha256** in the game folder for offline repairs.
- The first launch after this update rebuilds the game DLL once. The launcher verifies the compiler before using it and checks the generated DLL before loading it. If verification fails, extract the Windows ZIP into a clean folder and select your USA Xbox image again. Keep your original folder until you have transferred your saves.

