# FIFA Street 2 Remade

**By [Mark Ezdahmad](https://github.com/ezdahmad)** · Windows 10/11 x64

I built Remade to keep the original fonts sharp at 4K and make matches feel smooth at 120 FPS. The standalone edition builds the game code on your PC from your own Xbox copy.

[Download the latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) · [Build from source](REMADE.md)

![Main menu with Exit to Desktop selected](docs/main-menu.png)

*Exit to Desktop with the updated HD HUD Textures 2x menu.*

## What changed

| Feature | Remade |
| --- | --- |
| Text | 4× rendering with the HD font mods |
| Motion | V7 interpolation reduces shadow flicker and keeps the player circle clear |
| Memory | 128 MiB of guest memory with a 96 MiB game heap |
| Saves | Automatic backups of the last five changed save sets |
| Diagnostics | Local crash summaries, memory warnings and a mod conflict report |

## Play

1. Download the **Remade win64 ZIP** from [Releases](https://github.com/ezdahmad/FifaStreet_2/releases/latest). Extract it into a new writable folder.
2. Put your **USA Xbox ISO** inside **assets**. For extracted games, put **default.xbe** and the **data** folder directly inside **assets**.
3. Open **FIFAStreet2.exe**. When the game is ready, press **Enter** or **A**.

The Windows release includes the compiler in **compiler.zip**. The first launch creates **FIFAStreet2.dll** locally. Later launches reuse it. No previous PC port, downloaded game DLL or separate compiler installation is needed.

Keep at least 1 GB free for compilation. If you already use an older version, keep it as a backup. You can bring over your **hdd** saves and optional **mods** after your first successful launch.

## My settings

The Windows release targets 120 FPS by default. The game runs at 60 FPS and renders one extra frame between each pair. To change this, edit **settings.toml**.

~~~toml
fps_cap = 60
frame_interpolation = true
~~~

If you use my HD packs, put them in this order in **mods/active.txt**. HD Text 4x includes the standard and widescreen HUD fonts. The first matching file wins. Existing mod lists still work if you keep their original filename.

~~~text
HD HUD Textures 2x
HD Menu Textures 2x
HD Text 4x
~~~

## Exit to Desktop (1.4)

With the updated HD HUD Textures 2x mod enabled, select **Exit to Desktop** below Radio Stations. It exits immediately and runs the normal save backup check. If you already see the row, no patch is needed.

For an older six-row **HD HUD Textures 2x** pack, close the game. With Python 3.11 or newer installed, run this from the game folder in PowerShell.

~~~powershell
py scripts\exit_menu.py "mods\HD HUD Textures 2x\data\aptanims\fe.viv" menu-update
~~~

Back up **fe.viv** and **fe.bh** from that same mod folder, then replace both with the files in **menu-update**. Repeat after rebuilding the combined HUD archive. The unmodified Xbox menu retains its six rows.

![Match preview](docs/match.jpg)

## Backups and troubleshooting (1.3)

- **SaveBackups/hdd** keeps up to five snapshots. The game checks for changed saves at startup and on a clean exit. Failed writes skip the exit backup. To restore, close the game, keep a copy of your current **hdd** folder and copy the chosen snapshot's **E** folder into **hdd**.
- **logs/mod-conflicts.txt** shows which mod wins for each shared file. It also checks combined button archives against the active source packs recorded in **prompts.json**. Rebuild the combined pack if its source changed.
- **logs/fifast2.log** records frame timing and warns when physical memory runs low.
- **CrashDumps** contains local reports and dumps. Review them before sharing.
- Keep **FIFAStreet2.build-id** with the DLL. A missing or mismatched record triggers a rebuild. Keep **compiler.zip** and **compiler.sha256** in the game folder for offline repairs.

## License

See the [MIT license](LICENSE) and [third-party notices](docs/NOTICES.md).

This is an independent fan project with no affiliation to EA or FIFA.
