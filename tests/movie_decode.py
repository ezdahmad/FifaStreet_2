"""Decode both replacement clips through the Windows bridge or portable backend."""
import ctypes as c
import hashlib
from pathlib import Path
import sys
import time

dll, movies = map(Path, sys.argv[1:3])
windows = dll.name.lower() == 'launchvideo.dll'
lib = c.CDLL(str(dll.resolve()))
if windows:
    lib.MovieOpen.argtypes = [c.c_wchar_p, c.c_int]
    lib.MovieOpen.restype = c.c_void_p
    lib.MovieOpenFFmpeg.argtypes = [c.c_wchar_p]
    lib.MovieOpenFFmpeg.restype = c.c_void_p
    def start(path):
        return lib.MovieOpenFFmpeg(str(path))
else:
    lib.FFOpen.argtypes = [c.c_char_p]
    lib.FFOpen.restype = c.c_void_p
    def start(path):
        return lib.FFOpen(str(path).encode())
lib.MovieNext.argtypes = [c.c_void_p, c.c_void_p]
lib.MovieClose.argtypes = [c.c_void_p]
lib.MovieClose.restype = None
assert not start(movies / 'missing.mp4')
size = 1920 * 1080 * 4
pixels = c.create_string_buffer(size + 16)
# Frame 80 of each shipped clip, decoded independently as raw BGRA.
for name, count, digest in [
    ('eabign.mp4', 157, 'a7c010e480845f2ed49ba077f51821204e1449dafdbf2ac53312f5f58152d954'),
    ('intron.mp4', 1800, 'a10ef69a24b9c318b048a96e7d7ad482f915b84fab2d18e5def46117facc57e1'),
]:
    path = (movies / name).resolve()
    begin = time.monotonic()
    source = start(path)
    assert source, path
    try:
        if windows:
            assert c.windll.kernel32.GetModuleHandleW('Decoder.dll'), 'Unexpected fallback'
        for i in range(count):
            assert lib.MovieNext(source, pixels) == 1, (name, i)
            if i == 80:
                assert hashlib.sha256(pixels[:size]).hexdigest() == digest, name
        assert not lib.MovieNext(source, pixels)
        assert pixels[size:] == bytes(16)
    finally:
        lib.MovieClose(source)
    print(count, 'frames at', round(count / (time.monotonic() - begin)), 'fps')
    if windows:
        assert not lib.MovieOpen(str(path), 0)
        source = lib.MovieOpen(str(path), 1)
    else:
        source = start(path)
    assert source and lib.MovieNext(source, pixels)
    lib.MovieClose(source)
