"""Add the seventh main menu row to a combined Remade FE archive.

Run after rebuilding the HUD prompts, using the unmodified combined archive.
Pass the path to fe.viv and a separate staging directory. Install both outputs
with the executable and compiler bundle containing FifaMenuCommand.
"""

import hashlib
import struct as st
import sys
from pathlib import Path


def entries(b):
    pos = 16
    for _ in range(st.unpack_from(">I", b, 8)[0]):
        a, l = st.unpack_from(">II", b, pos)
        end = b.index(0, pos + 8)
        yield b[pos + 8 : end].decode(), b[a : a + l]
        pos = end + 1


def unpack(b):
    if b[:2] != b"\x10\xfb":
        return b
    o = bytearray()
    i = 5
    while True:
        a = b[i]
        i += 1
        if a >= 224:
            n = (a & 3) if a >= 252 else (a - 223) * 4
            o += b[i : i + n]
            i += n
            if a >= 252:
                break
            continue
        x, y, z = b[i : i + 3] if i + 3 <= len(b) else (*b[i:], 0, 0)[:3]
        if a < 128:
            n, l, d = a & 3, 3 + ((a >> 2) & 7), 1 + x + ((a & 96) << 3)
            i += 1
        elif a < 192:
            n, l, d = x >> 6, 4 + (a & 63), 1 + y + ((x & 63) << 8)
            i += 2
        else:
            n, l, d = (
                a & 3,
                5 + z + ((a & 12) << 6),
                1 + y + (x << 8) + ((a & 16) << 12),
            )
            i += 3
        o += b[i : i + n]
        i += n
        for _ in range(l):
            o.append(o[-d])
    assert len(o) == int.from_bytes(b[2:5], "big")
    return bytes(o)


def pack(b):
    out = bytearray(b"\x10\xfb" + len(b).to_bytes(3, "big"))
    last = {}
    i = start = 0

    def flush():
        nonlocal start
        while i - start >= 4:
            n = min(112, (i - start) & ~3)
            out.append(223 + n // 4)
            out.extend(b[start : start + n])
            start += n

    while i + 3 < len(b):
        key = b[i : i + 4]
        j = last.get(key, -200000)
        last[key] = i
        d = i - j - 1
        if d >= 131072:
            i += 1
            continue
        l = 4
        while l < 1028 and i + l < len(b) and b[i + l] == b[j + l]:
            l += 1
        if l == 4 and d >= 16384:
            i += 1
            continue
        flush()
        n = i - start
        if l <= 10 and d < 1024:
            out.extend([(d >> 8) * 32 + (l - 3) * 4 + n, d & 255])
        elif l <= 67 and d < 16384:
            out.extend([128 + l - 4, n * 64 + (d >> 8), d & 255])
        else:
            out.extend(
                [
                    192 + (d >> 16) * 16 + ((l - 5) >> 8) * 4 + n,
                    (d >> 8) & 255,
                    d & 255,
                    (l - 5) & 255,
                ]
            )
        out.extend(b[start:i])
        i += l
        start = i
    i = len(b)
    flush()
    out.append(252 + i - start)
    out.extend(b[start:])
    assert unpack(out) == b
    return out


def patch(a):
    a = bytearray(a)
    if (
        hashlib.sha256(a).hexdigest()
        != "c412a9aa9e8606616ef3838c823042891df764a45315af93fafcf0f705be51d9"
    ):
        raise ValueError("Expected the original six-row USA main menu APT")
    # Grow the paper downward, keeping its top edge under the logo. Use r_6.
    a[0x201C] = 7
    st.pack_into("<f", a, 0xCE4 + 28, 1.14)
    st.pack_into("<f", a, 0xCE4 + 36, -21.0)
    st.pack_into("<ff", a, 0xFA4 + 32, 142.0, 379.0)
    a += bytes(-len(a) % 4)
    st.pack_into("<I", a, 0x2A68, len(a))
    a += b"Exit to Desktop\0"
    url = len(a)
    a += b"FSCommand:RemadeExitToDesktop\0"
    a += bytes(-len(a) % 4)
    # TriggerButton handles "next". For slot 6 send GetURL2 and skip Click.
    # Keep all other slots on the original audio and Click path.
    ext = (
        bytes.fromhex("ae 06 b5 06 49 12 9d 00 10 00 00 00 a1 00 00 00")
        + st.pack("<I", url)
        + bytes.fromhex("70 9a 99 00 1e 00 00 00")
    )
    st.pack_into("<I", a, 0xC80, len(a))
    # Relocate the frame action so that movie offsets remain valid. Adjust
    # the function size and the existing non-confirmation branch together.
    block = a[0x2124:0x2170] + ext + a[0x2170:0x22A4]
    for o in (0x2144, 0x216C):
        st.pack_into("<I", block, o - 0x2124, st.unpack_from("<I", a, o)[0] + len(ext))
    a += block
    return a


def build(src, dest):
    fe = src.read_bytes()
    bh = bytearray(src.with_suffix(".bh").read_bytes())
    main = unpack(dict(entries(fe))["f_MAIN_i_0100.big"])
    a, c, _, _ = dict(entries(main)).values()
    if (
        hashlib.sha256(c).hexdigest()
        != "25b35636936a41b464864155fab7c45dd77bf61c43400ff221f63d1e1b214d12"
    ):
        raise ValueError("Unknown menu constant table")
    f = dest / "fe.viv"
    if f.resolve() == src.resolve():
        raise ValueError("Choose a separate staging directory")
    new = bytearray(main)
    aa = patch(a)
    extra = (len(aa) - 0x2D80 + 127) // 128 * 128
    new[0x2E00:0x2E00] = bytes(extra)
    for j in (0x2A, 0x46, 0x5E):
        st.pack_into(">I", new, j, st.unpack_from(">I", main, j)[0] + extra)
    st.pack_into("<I", new, 4, len(new))
    assert list(entries(new))[1:] == list(entries(main))[1:]
    new[128 : 128 + len(aa)] = aa
    st.pack_into(">I", new, 20, len(aa))
    result = bytearray(fe[: st.unpack_from(">I", fe, 16)[0]])
    pos = 16
    for i, (n, b) in enumerate(entries(fe)):
        if st.unpack_from(">II", bh, 16 + i * 16) != (
            st.unpack_from(">I", fe, pos)[0],
            len(b),
        ):
            raise ValueError("Mismatched fe.bh")
        result += bytes(-len(result) % 128)
        if n == "f_MAIN_i_0100.big":
            b = pack(bytes(new))
            assert unpack(b) == new
            st.pack_into(">I", bh, 24 + i * 16, len(new))
        st.pack_into(">II", result, pos, len(result), len(b))
        st.pack_into(">II", bh, 16 + i * 16, len(result), len(b))
        result += b
        pos += 9 + len(n)
    st.pack_into("<I", result, 4, len(result))
    st.pack_into(">I", bh, len(bh) - 16, len(result))
    for (n, b), (name, data) in zip(entries(fe), entries(result), strict=True):
        if n != name or (
            unpack(data) != new if n == "f_MAIN_i_0100.big" else b != data
        ):
            raise ValueError("Archive verification failed")
    dest.mkdir(parents=True, exist_ok=True)
    f.write_bytes(result)
    f.with_suffix(".bh").write_bytes(bh)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(
            "Usage: py scripts/exit_menu.py path/to/fe.viv output_directory"
        )
    build(Path(sys.argv[1]), Path(sys.argv[2]))
