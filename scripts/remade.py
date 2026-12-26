"""Create an offline Windows release from a clean runtime staging directory."""
from pathlib import Path
import hashlib
import re
import shutil
import zipfile

try:
    from scripts import pipelines
except ImportError:  # run as a script
    import pipelines

ROOT = Path(__file__).resolve().parents[1]
VERSION = '2.3.6'
TEXTURE_VERSION = '2.3.6'
NAME = f'FifaStreet2-Remade-{VERSION}-win64.zip'


# Reviewed Windows x64 tools. Verify replacements against their upstream
# distribution or a source rebuild before changing these SHA-256 pins.
COMPILER_SHA256 = {
    # LLVM-20.1.8-win64.exe from llvmorg-20.1.8
    'clang.exe': '57e32b1ea2456f12f97bf802453171bbff12d56b2c486b4eca0c75343c0cda2c',
    'lld-link.exe': '6590ac0122cd5e11fcd05cc9cd5b7ad01cb89961487b9b81c4330fb59abcb5d9',
    # sdk/tools/recomp 1.1.0, linked with /timestamp:1798093034
    'xbe_recomp.exe': '0bf852e4d0c8f24279afd427bfbb91182fb85689a024704463802194b3b83b0f',
    # Microsoft VC runtime 14.44.35211.0, verified via Windows catalog
    'msvcp140.dll': '0f885b509a685d2bbfa652fed26b5fb31d88fbdab0a978c641d1c7b8aa460aa9',
    'vcruntime140.dll': 'd5e4d9a3e835fa679450145d6a7d94e36573a509317111904d9b3712c30d9066',
    'vcruntime140_1.dll': '1f2d41c4aa5db0bc33ebf7b66d72943a817d7ce6cbe880502a9403823633093f',
}


def verify_compiler(bundle):
    expected = {'compiler/' + name: digest for name, digest in COMPILER_SHA256.items()}
    for entry in bundle.infolist():
        if not entry.filename.lower().endswith(('.exe', '.dll')):
            continue
        digest = expected.pop(entry.filename, None)
        if digest is None:
            raise ValueError(f'Unexpected or duplicate compiler binary: {entry.filename}')
        with bundle.open(entry) as binary:
            if hashlib.file_digest(binary, 'sha256').hexdigest() != digest:
                raise ValueError(f'Unverified compiler binary: {entry.filename}')
    if expected:
        raise ValueError(f'Missing compiler binaries: {sorted(expected)}')


def release_pins():
    """The digests the runtime accepts, read from the header it is compiled with."""
    text = (ROOT / 'sdk/runtime/app/release_integrity.h').read_text(encoding='utf-8')
    inputs = dict(re.findall(r'\{"([^"]+)", "([0-9a-f]{64})"\}', text))
    code = re.search(r'kCodeSha256\[\] = "([0-9a-f]{64})"', text)
    main = re.search(r'kArchiveSha256\[\] = "([0-9a-f]{64})"', text)
    if not inputs or not code or not main:
        raise ValueError('Cannot read the pins in release_integrity.h')
    archives = {main[1], *re.findall(r'digest == "([0-9a-f]{64})"', text)}
    return inputs, archives, code[1]


def verify_inputs(bundle, inputs):
    """Match every file with the pins the runtime checks before it runs the compiler."""
    expected = {'compiler/' + name: digest for name, digest in inputs.items()}
    for entry in bundle.infolist():
        if not entry.is_dir() and hashlib.sha256(bundle.read(entry)).hexdigest() != expected.pop(entry.filename, None):
            raise ValueError(f'{entry.filename} does not match release_integrity.h')
    if expected:
        raise ValueError(f'Missing compiler files: {sorted(expected)}')


def check_compiler(path):
    """Accept only an archive the runtime will accept; returns its digest."""
    if not path.is_file():
        raise FileNotFoundError(f'{path}: pass the compiler.zip from the latest Windows release')
    inputs, archives, _ = release_pins()
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if digest not in archives:
        raise ValueError(f'{path} is not an approved compiler archive ({digest})')
    with zipfile.ZipFile(path) as bundle:
        verify_compiler(bundle)
        verify_inputs(bundle, inputs)
    return digest


def verify_current(bundle, built):
    """The approved archive must still fit this source: same exports, configuration, headers and layouts."""
    def lines(data):
        return data.replace(b'\r\n', b'\n')

    known = set(bundle.namelist())
    for source in built.rglob('*'):
        name = 'compiler/' + source.relative_to(built).as_posix()
        if source.is_file() and source.suffix.lower() not in ('.exe', '.dll') and name not in known:
            raise ValueError(f'{name} is not in the approved compiler archive. See "Changing the compiler" in REMADE.md')
    for name in known:
        source = built / name.removeprefix('compiler/')
        if name.endswith(('.exe', '.dll', '/')):
            continue
        if not source.is_file():
            raise FileNotFoundError(source)
        ours, theirs = source.read_bytes(), bundle.read(name)
        if ours != theirs and (name.endswith('.lib') or lines(ours) != lines(theirs)):
            raise ValueError(f'{name} changed since the compiler archive was approved. '
                             'See "Changing the compiler" in REMADE.md')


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


def pack_compiler(stage, path):
    """Pack the staged tools into a new archive; returns its digest."""
    built = stage / 'compiler'
    files = {}
    for name in ('FIFAStreet2.lib', 'LLVM-LICENSE.txt', 'config/game.toml', *COMPILER_SHA256):
        files[name] = built / name
    for pattern in ('include/cpu/*.h', 'include/freestanding/*', 'xdk/*/layout.toml'):
        files.update((p.relative_to(built).as_posix(), p) for p in built.glob(pattern) if p.is_file())
    for source in files.values():
        if not source.is_file() or not source.stat().st_size:
            raise FileNotFoundError(source)
    if files['config/game.toml'].read_bytes() != (ROOT / 'config/game.toml').read_bytes():
        raise ValueError('Compiler configuration is stale')
    if not {'include/cpu/x86_ops.h', 'include/cpu/x86_context.h',
            'include/freestanding/cstdint', 'xdk/5849/layout.toml'} <= files.keys():
        raise ValueError('Missing compiler headers or XDK layout')
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as bundle:
        for name in sorted(files):
            bundle.writestr(zipfile.ZipInfo('compiler/' + name), files[name].read_bytes(), zipfile.ZIP_DEFLATED, 6)
    with zipfile.ZipFile(path) as bundle:
        verify_compiler(bundle)
        if bundle.testzip() is not None:
            raise ValueError('Compiler archive verification failed')
    return hashlib.sha256(path.read_bytes()).hexdigest()


def package(stage, output, hd_mods=None, compiler=None):
    files = {}

    def include(name, source):
        if not source.is_file() or not source.stat().st_size:
            raise FileNotFoundError(source)
        files[name] = source

    for name in ('FIFAStreet2.exe', 'LaunchVideo.dll', 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll',
                 'nvngx_dlss.dll', 'libxess.dll', 'msvcp140.dll', 'msvcp140_atomic_wait.dll',
                 'vcruntime140.dll', 'vcruntime140_1.dll'):
        include(name, stage / name)
    for name in ('Decoder.dll', 'avcodec-62.dll', 'avformat-62.dll', 'avutil-60.dll', 'swscale-9.dll',
                 'COPYING.LGPLv2.1', 'ffmpeg-8.1.4.tar.xz', 'build-ffmpeg.sh'):
        include('ffmpeg/' + name, stage / 'ffmpeg' / name)
    for name in ('README.md', 'REMADE.md', 'LICENSE', 'docs/fs2-1.jpg', 'docs/fs2-2.jpg', 'docs/changes-2.3.6.jpg',
                 'docs/Player-guide.md', 'docs/NOTICES.md', 'sdk/THIRD_PARTY.txt'):
        include(name, ROOT / name)
    for name in ('resources/fonts/fonts.big', 'resources/fonts/widescrn.big', 'resources/fonts/startup.bgra',
                 'resources/pipelines.bin'):
        include(name, ROOT / name)
    if files['resources/fonts/startup.bgra'].stat().st_size != 2048 * 824 * 4:
        raise ValueError('Invalid startup font dimensions')
    # recipes only: compiled shaders come from the game
    if any(kind > pipelines.PIPELINE for kind, _ in pipelines.read(files['resources/pipelines.bin'])[1]):
        raise ValueError('The pipeline list holds compiled shaders')
    include('INSTALL.txt', ROOT / 'scripts/release/INSTALL.txt')
    include('licenses/SMAA.txt', ROOT / 'sdk/runtime/gpu/smaa/LICENSE.txt')
    licenses = stage / 'licenses'
    for name in ('NVIDIA-DLSS.txt', 'AMD-FidelityFX.md', 'Intel-XeSS.txt', 'XboxXBERecomp.txt',
                 'Zydis.txt', 'Zycore.txt'):
        include('licenses/' + name, licenses / name)
    output.mkdir(parents=True, exist_ok=True)
    # Ship the compiler once. Windows extracts this archive only on a rebuild.
    tools = output / 'compiler.zip'
    if compiler is None:
        pack_compiler(stage, tools)
    else:
        check_compiler(compiler)
        with zipfile.ZipFile(compiler) as bundle:
            verify_current(bundle, stage / 'compiler')
        if compiler.resolve() != tools.resolve():
            shutil.copyfile(compiler, tools)
    archive_hash = hashlib.sha256(tools.read_bytes()).hexdigest()
    # A developer runtime (FS2_CUSTOM_TOOLCHAIN) carries neither pin.
    runtime = files['FIFAStreet2.exe'].read_bytes()
    if archive_hash.encode() not in runtime or release_pins()[2].encode() not in runtime:
        raise ValueError(f'The Windows executable does not pin this compiler archive ({archive_hash})')
    digest = output / 'compiler.sha256'
    digest.write_text(archive_hash + '\n', encoding='ascii')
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
    parser.add_argument('stage', type=Path, nargs='?')
    parser.add_argument('--hd-mods', type=Path, help='Also create the separate texture and video ZIP from this mods folder')
    parser.add_argument('--compiler', type=Path, help='Ship this approved compiler.zip instead of packing the staged tools')
    parser.add_argument('--check-compiler', type=Path, metavar='ZIP', help='Only check that a compiler.zip is approved')
    parser.add_argument('--pack-compiler', type=Path, metavar='ZIP', help='Only pack the staged tools, to review and approve them')
    args = parser.parse_args()
    if not args.check_compiler and not args.stage:
        parser.error('a staging folder is required')
    try:
        if args.check_compiler:
            print('Approved compiler archive', check_compiler(args.check_compiler))
        elif args.pack_compiler:
            print(args.pack_compiler, pack_compiler(args.stage.resolve(), args.pack_compiler))
        else:
            package(args.stage.resolve(), ROOT / 'build', args.hd_mods, args.compiler)
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        raise SystemExit(f'Release stopped: {error}')
