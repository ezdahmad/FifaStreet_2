# Replacement video decoder

LaunchVideo.dll loads ffmpeg/Decoder.dll and passes it a UTF-8 filename. FFmpeg returns tightly packed, top-down BGRA frames. The original VP6 supplies sound and timing. Check logs/video.log for a decoded frame before counting playback as successful.

## Windows and Proton builds

From the repository root on Linux or WSL, install the build prerequisites (Debian package names are gcc-mingw-w64-x86-64-win32, make, nasm, curl, ca-certificates and xz-utils). Run this command.

    bash video/build-ffmpeg.sh

The script verifies the source archive and builds the Windows x64 shared SDK. If building in another checkout, copy build/ffmpeg to the same location in your Windows checkout. Configure CMake again after adding the SDK. The Windows build requires this SDK.

To build only the playback components in a Visual Studio developer prompt with Ninja, run the following commands.

    cmake -G Ninja -S video -B build/video -DCMAKE_BUILD_TYPE=Release
    cmake --build build/video
    py tests/movie_decode.py build/video/LaunchVideo.dll "path/to/data/movies"

Keep LaunchVideo.dll and the ffmpeg directory together. Use a clean build directory when switching configurations. Both release packagers include the FFmpeg license, source and build script.

## Native Linux decoder test

Install the development packages for libavformat, libavcodec, libavutil and libswscale, plus pkg-config, CMake and a C++17 compiler.

    cmake -S video -B build/video-linux
    cmake --build build/video-linux
    python3 tests/movie_decode.py build/video-linux/libDecoder.so /path/to/data/movies

The test expects the two shipped 1080p H.264 clips. It checks frame counts, a reference frame, end of stream and early close. This tests the portable decoder independently of the Windows game and Proton.
