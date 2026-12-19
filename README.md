# FIFA Street 2 Remade

**By [Mark Ezdahmad](https://github.com/ezdahmad)** · Windows 10/11 x64 · Based on the v1.0.19 PC port

I built Remade to keep the original fonts sharp at 4K and make matches feel smooth at 120 FPS. It also gives HD mods more room in memory.

[Download the latest release](https://github.com/ezdahmad/FifaStreet_2/releases/latest) · [Build from source](REMADE.md)

![Match in the original PC port](docs/partida.jpg)

## What changed

| Feature | Remade |
| --- | --- |
| Text | 4× rendering with the HD font mods |
| Motion | V7 interpolation reduces shadow flicker and keeps the player circle clear |
| Memory | 128 MiB of guest memory with a 96 MiB game heap |
| Diagnostics | The game log shows memory usage and which mod supplies each overlapping UI archive |

## Play

You need your own Xbox copy of FIFA Street 2 and a working v1.0.19 PC installation. Launch the port once to generate **FIFAStreet2.dll**, then close it. Keep your original installation as a backup.

1. Make a separate copy of your working game folder.
2. Download **FifaStreet2-Remade-1.0.0-win64.zip** from [Releases](https://github.com/ezdahmad/FifaStreet_2/releases/latest) and extract it outside the game folder.
3. Copy **FIFAStreet2.dll** into the extracted folder beside **Prepare.cmd**. Double-click **Prepare.cmd**.
4. Copy both files from **Ready** into your separate game folder and replace the existing pair.
5. Start **FIFAStreet2.exe** from that copy.

The ZIP contains the runtime and setup tools. Your DLL stays on your PC. Game files, saves, fonts and texture packs are separate.

## My settings

For a 120 Hz display, set these two lines in **settings.toml** and keep the game running at its original speed.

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

## Credits

Thanks to [Otavix](https://github.com/otavix010/fifa-street-2-pc) for the PC port and [TGP482](https://github.com/TGP482/XboxXBE-Recomp) for Xbox XBE Recomp. See the [MIT license](LICENSE) and [third-party notices](sdk/THIRD_PARTY.txt).

This is an independent fan project with no affiliation to EA or FIFA.
