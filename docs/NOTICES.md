# FIFA Street 2 Remade

Mark Ezdahmad maintains this edition. The [MIT license](../LICENSE) covers the original PC port and the Remade changes. The game files belong to their respective owners and are supplied by the player.

## Third-party components

- FFmpeg-enabled builds use dynamically linked [FFmpeg 8.1.4](https://ffmpeg.org/) libraries under LGPL 2.1 or later. The **ffmpeg** directory contains the license, corresponding source archive and build script. You can replace the shared libraries with compatible builds.

- [SMAA](https://github.com/iryoku/smaa) provides the anti-aliasing shaders and lookup tables. The package includes the license in **licenses/SMAA.txt**.
- Xbox XBE Recomp by TGP482 and Joshhhuaaa provides the recompiler and runtime. The package includes its MIT notice in **licenses/XboxXBERecomp.txt**.
- See [SDK notices](../sdk/THIRD_PARTY.txt) for SDL, Dear ImGui, toml++ and other components.
- The **licenses** folder contains the NVIDIA DLSS, Intel XeSS, AMD FidelityFX, Zydis and Zycore notices.
- The LLVM and Clang license is in **compiler/LLVM-LICENSE.txt** inside **compiler.zip**.

The runtime adapts Xbox graphics, audio, input and disc access for Windows. Remade adds memory and font changes, interpolation improvements, save backups and diagnostics.
