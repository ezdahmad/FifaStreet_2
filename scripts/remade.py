"""Create an offline Windows release from a clean runtime staging directory."""
from pathlib import Path
import hashlib
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]
NAME = 'FifaStreet2-Remade-1.6.1-win64.zip'


def package(stage, output):
    files = {}

    def include(name, source):
        if not source.is_file() or not source.stat().st_size:
            raise FileNotFoundError(source)
        files[name] = source

    for name in ('FIFAStreet2.exe', 'LaunchVideo.dll', 'amd_fidelityfx_loader_dx12.dll', 'amd_fidelityfx_upscaler_dx12.dll',
                 'nvngx_dlss.dll', 'libxess.dll', 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll',
                 'compiler/FIFAStreet2.lib', 'compiler/clang.exe', 'compiler/lld-link.exe',
                 'compiler/xbe_recomp.exe', 'compiler/LLVM-LICENSE.txt', 'compiler/msvcp140.dll',
                 'compiler/vcruntime140.dll', 'compiler/vcruntime140_1.dll', 'compiler/config/game.toml'):
        include(name, stage / name)
    for pattern in ('compiler/include/cpu/*.h', 'compiler/include/freestanding/*', 'compiler/xdk/*/layout.toml'):
        for p in (stage / 'compiler').glob(pattern.removeprefix('compiler/')):
            if p.is_file():
                include(p.relative_to(stage).as_posix(), p)
    for name in ('README.md', 'REMADE.md', 'LICENSE', 'docs/main-menu.png', 'docs/NOTICES.md', 'sdk/THIRD_PARTY.txt'):
        include(name, ROOT / name)
    for name in ('resources/fonts/fonts.big', 'resources/fonts/widescrn.big'):
        include(name, ROOT / name)
    include('INSTALL.txt', ROOT / 'scripts/release/INSTALL.txt')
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
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for name, src in sorted(files.items()):
            if name.lower().endswith(('.iso', '.xbe', 'fifastreet2.dll', '.raw', '.obj')):
                raise ValueError(name)
            archive.write(src, name, compress_type=zipfile.ZIP_STORED if name == "compiler.zip" else zipfile.ZIP_DEFLATED)
        archive.writestr('settings.toml', 'fps_cap = 60\nframe_interpolation = true\n')
        archive.writestr('assets/README.txt', 'Place your own USA Xbox disc image (.iso) here, or default.xbe with its data folder.\n')
    with zipfile.ZipFile(path) as archive:
        if archive.testzip() is not None or len(archive.namelist()) != len(files) + 2:
            raise ValueError('ZIP verification failed')
    with path.open('rb') as f:
        print(path, hashlib.file_digest(f, 'sha256').hexdigest())


if __name__ == '__main__':
    package(Path(sys.argv[1]).resolve(), ROOT / 'build')
