# FIFA Street 2 Remade

**By [Mark Ezdahmad](https://github.com/ezdahmad)** · Windows 10/11 x64

I built Remade to keep the original fonts sharp at 4K and make matches feel smooth at 120 FPS. The standalone edition builds the game code on your PC from your own Xbox copy.

[Download the latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) · [Build from source](REMADE.md)

![Match in the original PC port](docs/partida.jpg)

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
2. Put your **USA Xbox ISO** (English/Spanish) inside **assets**. For extracted games, put **default.xbe** and the **data** folder directly inside **assets**.
3. Open **FIFAStreet2.exe**. When the game is ready, press **Enter** or **A**.

The first launch creates **FIFAStreet2.dll** locally. Later launches reuse it. No previous PC port, downloaded game DLL or separate compiler installation is needed.

Keep at least 1 GB free for compilation. If you already use an older version, keep it as a backup. You can bring over your **hdd** saves and optional **mods** after your first successful launch.

## My settings

The Windows release targets 120 FPS by default. The game runs at 60 FPS and renders one extra frame between each pair. To change this, edit **settings.toml**.

~~~toml
fps_cap = 60
frame_interpolation = true
~~~

If you use my HD packs, put them in this order in **mods/ativos.txt**. The first matching file wins.

~~~text
HD HUD Text 4x
HD HUD Textures 2x
HD Menu Textures 2x
HD Text 4x
~~~

## Backups and troubleshooting (1.2)

- **SaveBackups/hdd** keeps up to five snapshots. On startup, the game copies changed saves before opening them. To restore, close the game, keep a copy of your current **hdd** folder and copy the chosen snapshot�s **E** folder into **hdd**.
- **logs/mod-conflicts.txt** shows which mod wins for each shared file. Overlap can be intentional.
- **logs/fifast2.log** records frame timing and warns when physical memory runs low.
- **CrashDumps** contains local reports and dumps. Review them before sharing.
- Keep **FIFAStreet2.build-id** with the DLL. A missing or mismatched record triggers a rebuild. Keep **compiler** available for repairs.

## Credits

Thanks to [Otavix](https://github.com/otavix010/fifa-street-2-pc) for the PC port and [TGP482](https://github.com/TGP482/XboxXBE-Recomp) for Xbox XBE Recomp. See the [MIT license](LICENSE) and [third-party notices](sdk/THIRD_PARTY.txt).

This is an independent fan project with no affiliation to EA or FIFA.
