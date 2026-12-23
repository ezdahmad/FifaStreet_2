"""Merges the pipelines played runs needed into the list a release ships.

    py -3 scripts/pipelines.py <folder or pipelines.cache> ...

Each argument is a pipelines.cache, or a folder searched for them. The list in resources/pipelines.bin is kept and
added to; --fresh starts it again, as after a change of kRecipeVersion or of the recipes' fields. Only recipes are
taken. They name the game's shaders by hash. The compiled shaders in a cache come from the game and stay out.
"""
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
LIST = ROOT / 'resources/pipelines.bin'
MAGIC = b'FS2RECS1'
VERTEX, PIXEL, PIPELINE = 1, 2, 3
MASK = (1 << 64) - 1


def fnv(data, h=1469598103934665603):
    for b in data:
        h = (h ^ b) * 1099511628211 & MASK
    return h


def read(path):
    """The layout and the good records of a file, damage left out as the game does."""
    data = path.read_bytes()
    if data[:8] != MAGIC or len(data) < 16:
        raise ValueError(f'{path} is not a pipeline file')
    layout, at, records = data[8:16], 16, []
    while len(data) - at >= 16:
        kind, size, check = struct.unpack_from('<IIQ', data, at)
        body = data[at + 16:at + 16 + size]
        if len(body) != size or fnv(data[at:at + 8] + body) != check:
            break
        records.append((kind, body))
        at += 16 + size
    return layout, records


def write(layout, records):
    out = bytearray(MAGIC + layout)
    for kind, body in records:
        head = struct.pack('<II', kind, len(body))
        out += head + struct.pack('<Q', fnv(head + body)) + body
    return bytes(out)


def merge(files):
    layout, kept = None, {VERTEX: set(), PIXEL: set(), PIPELINE: set()}
    for path in files:
        this, records = read(path)
        if layout not in (None, this):
            raise ValueError(f'{path} is from another version of the renderer')
        layout = this
        for kind, body in records:
            if kind in kept:
                kept[kind].add(body)
    if layout is None:
        raise ValueError('No pipeline files')
    # shaders first: the game drops a pipeline whose shaders it has not read yet
    return write(layout, [(kind, body) for kind in kept for body in sorted(kept[kind])]), {k: len(v) for k, v in kept.items()}


def main(args):
    fresh = '--fresh' in args
    files = [] if fresh or not LIST.exists() else [LIST]
    for arg in (pathlib.Path(a) for a in args if a != '--fresh'):
        files += sorted(arg.rglob('pipelines.cache')) if arg.is_dir() else [arg]
    data, counts = merge(files)
    LIST.write_bytes(data)
    print(f'{counts[PIPELINE]} pipelines from {counts[VERTEX]} vertex and {counts[PIXEL]} pixel shaders, {len(data)} bytes')


if __name__ == '__main__':
    main(sys.argv[1:])
