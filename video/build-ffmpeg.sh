#!/bin/bash
# Run from the repository root on Linux with MinGW-w64, nasm, make, curl and xz.
set -eu
out="$PWD/build/ffmpeg"
mkdir -p "$out"
archive=ffmpeg-8.1.4.tar.xz
if [ ! -f "$out/$archive" ]; then
    curl -fSL "https://ffmpeg.org/releases/$archive" -o "$out/$archive"
fi
echo "8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac  $out/$archive" | sha256sum -c -
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar xf "$out/$archive" -C "$work"
cd "$work/ffmpeg-8.1.4"
./configure --prefix="$work/sdk" --arch=x86_64 --target-os=mingw32 \
    --cross-prefix=x86_64-w64-mingw32- --enable-cross-compile \
    --disable-autodetect --disable-static --enable-shared --disable-programs \
    --disable-doc --disable-debug --disable-network --disable-avdevice \
    --disable-avfilter --disable-swresample --disable-everything \
    --enable-decoder=h264 --enable-parser=h264 --enable-demuxer=mov \
    --enable-protocol=file --enable-swscale
make -j8 install
cp -r "$work/sdk/." "$out/"
cp COPYING.LGPLv2.1 "$out/"
