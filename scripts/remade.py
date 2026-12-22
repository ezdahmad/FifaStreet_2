"""Create an offline Windows release from a clean runtime staging directory."""
from pathlib import Path
import hashlib
import zipfile

ROOT = Path(__file__).resolve().parents[1]
VERSION = '2.3.0'
TEXTURE_VERSION = '2.2.0'
NAME = f'FifaStreet2-Remade-{VERSION}-win64.zip'


HD_PACKS = {
    'HD Cinematics': ('movies/eabign.mp4', 'movies/intron.mp4'),
    'HD Texture Mod': ('loadart.big', 'aptanims/fe.bh', 'aptanims/fe.viv', 'aptanims/feart.big',
                       'aptanims/ig.bh', 'aptanims/ig.viv', 'hud/feman.big', 'hud/ingame.big'),
}


def pack_data(root, pack):
    # Older working folders used the UI-only name.
    if pack == 'HD Texture Mod' and not (root / pack).exists():
        pack = 'HD UI Textures'
    return root / pack / 'data'


def package_textures(hd_mods, output):
    """Provide a ready-to-use mod list beside the combined pack."""
    pack = 'HD Texture Mod'
    output.mkdir(parents=True, exist_ok=True)
    version = TEXTURE_VERSION
    path = output / f'FifaStreet2-Remade-{version}-HD-Texture-Mod.zip'
    files = {f'{pack}/data/{item}': pack_data(hd_mods, pack) / item for item in HD_PACKS[pack]}
    for item in HD_PACKS['HD Cinematics']:
        source = pack_data(hd_mods, pack) / item
        if not source.is_file():
            source = pack_data(hd_mods, 'HD Cinematics') / item
        files[f'{pack}/data/{item}'] = source
    for source in files.values():
        if not source.is_file() or not source.stat().st_size:
            raise FileNotFoundError(source)
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for name, source in files.items():
            archive.write(source, name, compress_type=zipfile.ZIP_STORED if name.endswith(".mp4") else zipfile.ZIP_DEFLATED)
        archive.writestr('active.txt', pack + '\r\n')
        archive.writestr('INSTALL-HD-Texture-Mod.txt',
                         f'HD Texture Mod {version} for FIFA Street 2 Remade\n'
                         'Includes HD textures and both 1080p intro videos.\n\n'
                         '1. Close the game and extract the ZIP.\n'
                         '2. Open the folder containing FIFAStreet2.exe. Create a mods folder if needed.\n'
                         '3. Copy the "HD Texture Mod" folder and active.txt into mods.\n'
                         '4. Launch the game and enjoy!\n')
    with zipfile.ZipFile(path) as archive:
        if (archive.testzip() is not None or len(archive.namelist()) != len(files) + 2
                or archive.read('active.txt').decode().splitlines() != [pack]):
            raise ValueError('Texture ZIP verification failed')
    with path.open('rb') as f:
        print(path, hashlib.file_digest(f, 'sha256').hexdigest())


def package(stage, output, hd_mods=None):
    files = {}

    def include(name, source):
        if not source.is_file() or not source.stat().st_size:
            raise FileNotFoundError(source)
        files[name] = source

    for name in ('FIFAStreet2.exe', 'LaunchVideo.dll', 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll',
                 'nvngx_dlss.dll', 'libxess.dll', 'msvcp140.dll', 'msvcp140_atomic_wait.dll',
                 'vcruntime140.dll', 'vcruntime140_1.dll',
                 'compiler/FIFAStreet2.lib', 'compiler/clang.exe', 'compiler/lld-link.exe',
                 'compiler/xbe_recomp.exe', 'compiler/LLVM-LICENSE.txt', 'compiler/msvcp140.dll',
                 'compiler/vcruntime140.dll', 'compiler/vcruntime140_1.dll', 'compiler/config/game.toml'):
        include(name, stage / name)
    for name in ('Decoder.dll', 'avcodec-62.dll', 'avformat-62.dll', 'avutil-60.dll', 'swscale-9.dll',
                 'COPYING.LGPLv2.1', 'ffmpeg-8.1.4.tar.xz', 'build-ffmpeg.sh'):
        include('ffmpeg/' + name, stage / 'ffmpeg' / name)
    for pattern in ('compiler/include/cpu/*.h', 'compiler/include/freestanding/*', 'compiler/xdk/*/layout.toml'):
        for p in (stage / 'compiler').glob(pattern.removeprefix('compiler/')):
            if p.is_file():
                include(p.relative_to(stage).as_posix(), p)
    for name in ('README.md', 'REMADE.md', 'LICENSE', 'docs/fs2-1.jpg', 'docs/fs2-2.jpg', 'docs/Player-guide.md', 'docs/NOTICES.md', 'sdk/THIRD_PARTY.txt'):
        include(name, ROOT / name)
    for name in ('resources/fonts/fonts.big', 'resources/fonts/widescrn.big', 'resources/fonts/startup.bgra'):
        include(name, ROOT / name)
    if files['resources/fonts/startup.bgra'].stat().st_size != 2048 * 824 * 4:
        raise ValueError('Invalid startup font dimensions')
    include('INSTALL.txt', ROOT / 'scripts/release/INSTALL.txt')
    include('licenses/SMAA.txt', ROOT / 'sdk/runtime/gpu/smaa/LICENSE.txt')
    licenses = stage / 'licenses'
    for name in ('NVIDIA-DLSS.txt', 'AMD-FidelityFX.md', 'Intel-XeSS.txt', 'XboxXBERecomp.txt',
                 'Zydis.txt', 'Zycore.txt'):
        include('licenses/' + name, licenses / name)
    if files['compiler/config/game.toml'].read_bytes() != (ROOT / 'config/game.toml').read_bytes():
        raise ValueError('Compiler configuration is stale')
    if b'Remade: compiling 96 MiB' not in files['compiler/xbe_recomp.exe'].read_bytes():
        raise ValueError('Rebuild the Remade compiler')
    if not {'compiler/include/cpu/x86_ops.h', 'compiler/include/cpu/x86_context.h',
            'compiler/include/freestanding/cstdint', 'compiler/xdk/5849/layout.toml'} <= files.keys():
        raise ValueError('Missing compiler headers or XDK layout')
    output.mkdir(parents=True, exist_ok=True)
    # Ship the compiler once. Windows extracts this archive only on a rebuild.
    tools = output / 'compiler.zip'
    with zipfile.ZipFile(tools, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as bundle:
        for name in sorted(list(files)):
            if name.startswith('compiler/'):
                bundle.write(files.pop(name), name)
    with zipfile.ZipFile(tools) as bundle:
        if bundle.testzip() is not None:
            raise ValueError('Compiler archive verification failed')
    digest = output / 'compiler.sha256'
    digest.write_text(hashlib.sha256(tools.read_bytes()).hexdigest() + '\n', encoding='ascii')
    include('compiler.sha256', digest)
    include('compiler.zip', tools)
    path = output / NAME
    include('recomplauncher.json', ROOT / 'recomplauncher.json')
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for name, src in sorted(files.items()):
            if name.lower().endswith(('.iso', '.xbe', 'fifastreet2.dll', '.raw', '.obj')):
                raise ValueError(name)
            archive.write(src, name, compress_type=zipfile.ZIP_STORED if name == "compiler.zip" else zipfile.ZIP_DEFLATED)
        archive.writestr('settings.toml', 'display_mode = "borderless"\nwidth = 0\nheight = 0\n'
                         'render_percent = 100\nanti_aliasing = "msaa4"\nfps_cap = 60\nframe_interpolation = true\n')
        archive.writestr('assets/README.txt', 'Select your USA Xbox ISO on launch or place it here. Extracted copies need default.xbe and the data folder.\n')
    with zipfile.ZipFile(path) as archive:
        if archive.testzip() is not None or len(archive.namelist()) != len(files) + 2:
            raise ValueError('ZIP verification failed')
    with path.open('rb') as f:
        print(path, hashlib.file_digest(f, 'sha256').hexdigest())
    if hd_mods is not None:
        package_textures(hd_mods, output)


if __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser()
    parser.add_argument('stage', type=Path)
    parser.add_argument('--hd-mods', type=Path, help='Also create the separate texture and video ZIP from this mods folder')
    args = parser.parse_args()
    package(args.stage.resolve(), ROOT / 'build', args.hd_mods)
