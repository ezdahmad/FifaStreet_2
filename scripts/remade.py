"""Build the checked-out Remade runtime using the local v1.0.19 tool kit."""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
STOCK = 'd8d9c2cdc2e932e53a1729c660367cf90ce95f3e9db2e150ddb65b47f3bf5be5'
REMADE = '2eeae9b89faeed8d903a61f649ffa590c4b69e45ca7364dca5f0fda3af14a21c'


def game_dll(data):
    """Only accept the known stock, text-only, 48 MiB and Remade variants."""
    digest = hashlib.sha256(data).hexdigest()
    if digest == REMADE:
        return data
    if digest == STOCK:
        old = bytes.fromhex('448d427c468b0407448987f85b3400448d4278468b0407448987fc5b3400')
        new = bytes.fromhex('448d4240468b0407448987f85b3400448d4244468b0407448987fc5b3400')
        data = data.replace(old, new)
    elif digest not in {
        '3514e6c53adfb40d163d34714325b013e99b3140835b7ef8546af71ed0da85e1',
        '5d16b49cf4dde174b1eae2179fb53d5f498dea20d30ac68bd813b19f632e0235',
    }:
        raise ValueError('Unrecognized DLL. Review the new release before building.')
    result = data[:0x5f4c0f] + struct.pack('<I', 96 << 20) + data[0x5f4c13:]
    if hashlib.sha256(result).hexdigest() != REMADE:
        raise ValueError('Unexpected 4x text or heap patch result.')
    return result


def build(support, dll):
    patched = game_dll(dll.read_bytes())
    tools = support / 'bin'
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        with zipfile.ZipFile(support / 'kit.zip') as kit:
            for entry in kit.infolist():
                if not entry.filename.startswith(('sdk/runtime/', 'src/')):
                    kit.extract(entry, work)
        for folder in ('sdk/runtime', 'src', 'tests'):
            shutil.copytree(ROOT / folder, work / folder, dirs_exist_ok=True)

        def run(*args):
            subprocess.run(args, cwd=work, check=True)

        includes = ('src sdk/runtime inc/gen inc/dlss/include inc/ffx/api/include '
                    'inc/ffx/upscalers/include inc/xess/include imgui-src tomlplusplus-src/include '
                    'inc/clang inc/vc inc/ucrt inc/shared inc/um inc/winrt').split()
        flags = ('--target=x86_64-pc-windows-msvc -nostdinc -DFIFAStreet2_EXPORTS -DUNICODE '
                 '-D_CRT_SECURE_NO_WARNINGS -D_UNICODE -march=x86-64-v2 -O3 -DNDEBUG -D_DLL '
                 '-D_MT -Xclang --dependent-lib=msvcrt -fno-strict-aliasing').split()
        for folder in includes:
            flags += ['-isystem', folder]

        def compile_one(source):
            obj = source.replace('/', '_') + '.obj'
            extra = ['-std=gnu++20'] if source.endswith('.cpp') else []
            if source.endswith('/input.cpp'):
                extra.append('-Isdl3-src/include')
            run(tools/'clang.exe', *flags, *extra, '-c', source, '-o', obj)
            return obj

        linker = tools/'lld-link.exe'
        for name in ('memory', 'identity'):
            test = compile_one('tests/' + name + '.cpp')
            run(linker, '/machine:x64', '/subsystem:console', '/libpath:lib', '/out:' + name + '.exe',
                test, 'lib/kernel32.lib', 'lib/oldnames.lib')
            run(work/(name + '.exe'))
        patterns = ['sdk/runtime/*/*.cpp', 'src/*/*.cpp', 'imgui-src/**/*.cpp',
                    'image.cpp', 'src/common/otavix_osd.c']
        sources = [p.relative_to(work).as_posix() for pat in patterns for p in sorted(work.glob(pat))]
        with ThreadPoolExecutor(max_workers=min(os.cpu_count() or 2, 8)) as pool:
            objs = list(pool.map(compile_one, sources))
        libs = ('SDL3-static d3d12 dxgi dxguid d3dcompiler xaudio2 ole32 windowscodecs dbghelp '
                'winmm dwmapi ws2_32 code delayimp pdh user32 gdi32 nvsdk_ngx_d kernel32 imm32 '
                'oleaut32 version uuid advapi32 setupapi shell32 dinput8 winspool comdlg32 oldnames').split()
        run(linker, '/machine:x64', '/subsystem:windows', '/delayload:FIFAStreet2.dll',
            '/manifest:embed', '/version:0.0', '/libpath:lib', '/out:FIFAStreet2.exe',
            *objs, *['lib/' + lib + '.lib' for lib in libs])
        exe = (work/'FIFAStreet2.exe').read_bytes()
        if not all(marker in exe for marker in (b'V7 projected:', b'circle-test:', b'memory: pool KiB')):
            raise RuntimeError('Missing Remade runtime features')
        output = ROOT/'build'
        output.mkdir(exist_ok=True)
        dest = Path(tempfile.mkdtemp(prefix='Remade-', dir=output))
        (dest/'FIFAStreet2.exe').write_bytes(exe)
        result = dest/'FIFAStreet2.dll'
        result.write_bytes(patched)
        stamp = (dest/'FIFAStreet2.exe').stat().st_mtime + 2
        os.utime(result, (stamp, stamp))
        print('Verified build', dest)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit('Usage: remade.py <portable builder Support folder> <v1.0.19 DLL>')
    build(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
