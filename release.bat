@echo off
setlocal
set "GAME_EXE=FIFAStreet2"
rem The approved compiler.zip ships unchanged: the runtime only accepts the archives and tools pinned in
rem sdk\runtime\app\release_integrity.h. Pass its path, or leave it in build\compiler.zip.
set "TOOLS=%~f1"
cd /d "%~dp0"
if not defined TOOLS set "TOOLS=%CD%\build\compiler.zip"
py -3 scripts\remade.py --check-compiler "%TOOLS%" || exit /b 1
set "OUT=out\build\package"
rem the Visual C++ runtime beside the executable, so a fresh Windows install needs nothing more
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSDIR=%%i"
for /d %%v in ("%VSDIR%\VC\Redist\MSVC\1*") do for /d %%c in ("%%v\x64\Microsoft.VC*.CRT") do set "VCRUNTIME=%%c"
if not exist "%VCRUNTIME%\vcruntime140.dll" (echo Visual C++ runtime not found: install Visual Studio with the C++ workload & exit /b 1)
rem always built, so a release never picks up an old or a developer runtime
call "%~dp0build.bat" runtime || exit /b 1
rem the configure step writes where the SDK is
if not exist "%OUT%\sdk_dir.txt" echo %OUT%\sdk_dir.txt was not written, update the SDK. && exit /b 1
set /p SDK=<"%OUT%\sdk_dir.txt"
del /q "%GAME_EXE%.zip" "%GAME_EXE%-linux-x64.zip" 2>nul
rem the package, gathered in one folder: the exe, the compiler folder without its work folder (no game code goes in
rem the zip, the first start builds it), an empty assets folder for the game, the upscalers and every licence
set "P=%OUT%\pacote"
rd /s /q "%P%" 2>nul
mkdir "%P%\assets" "%P%\licenses"
copy /y "%OUT%\%GAME_EXE%.exe" "%P%\" >nul || exit /b 1
robocopy "%OUT%\compiler" "%P%\compiler" /e /xd work /njh /njs /nfl /ndl >nul
copy /y "%OUT%\LaunchVideo.dll" "%P%\" >nul || exit /b 1
mkdir "%P%\ffmpeg"
for %%f in (Decoder.dll avcodec-62.dll avformat-62.dll avutil-60.dll swscale-9.dll COPYING.LGPLv2.1 ffmpeg-8.1.4.tar.xz build-ffmpeg.sh) do (
    copy /y "%OUT%\ffmpeg\%%f" "%P%\ffmpeg\" >nul || exit /b 1
)
for %%f in (nvngx_dlss.dll amd_fidelityfx_loader_dx12.dll amd_fidelityfx_upscaler_dx12.dll libxess.dll) do copy /y "%OUT%\%%f" "%P%\" >nul
for %%f in (msvcp140 msvcp140_atomic_wait vcruntime140 vcruntime140_1) do (
    copy /y "%VCRUNTIME%\%%f.dll" "%P%\" >nul || exit /b 1
)
copy /y README.md "%P%\" >nul
copy /y LICENSE "%P%\LICENSE.txt" >nul
copy /y "%SDK%\THIRD_PARTY.txt" "%P%\" >nul
copy /y third_party\dlss\LICENSE.txt "%P%\licenses\NVIDIA-DLSS.txt" >nul
copy /y third_party\xess\LICENSE.txt "%P%\licenses\Intel-XeSS.txt" >nul
copy /y third_party\ffx\readme.md "%P%\licenses\AMD-FidelityFX.md" >nul
copy /y sdk\LICENSE "%P%\licenses\XboxXBERecomp.txt" >nul || exit /b 1
copy /y "%OUT%\_deps\zydis-src\LICENSE" "%P%\licenses\Zydis.txt" >nul || exit /b 1
copy /y "%OUT%\_deps\zydis-src\dependencies\zycore\LICENSE" "%P%\licenses\Zycore.txt" >nul || exit /b 1
py -3 scripts\remade.py "%P%" --compiler "%TOOLS%" || exit /b 1
rem the tools built here only served to check the archive is current: ship the approved ones
rd /s /q "%P%\compiler"
"%SystemRoot%\System32\tar.exe" -xf "%TOOLS%" -C "%P%" || exit /b 1
copy /y scripts\release\INSTALL.txt "%P%\" >nul || exit /b 1
echo Put your own USA Xbox disc image here.> "%P%\assets\README.txt"
> "%P%\settings.toml" echo fps_cap = 60
>> "%P%\settings.toml" echo frame_interpolation = true
copy /y docs\NOTICES.md "%P%\" >nul || exit /b 1
rem the built-in 4x text
xcopy /y /i /q resources\fonts "%P%\resources\fonts" >nul || exit /b 1
copy /y resources\pipelines.bin "%P%\resources\" >nul || exit /b 1
rem on Linux/SteamOS the launcher runs "bash play.sh", which opens the same exe through Proton
copy /y scripts\linux\play.sh "%P%\" >nul || exit /b 1
rem Windows' own tar (libarchive) writes zip
"%SystemRoot%\System32\tar.exe" -a -c -f "%GAME_EXE%.zip" -C "%P%" * || exit /b 1
rem the same zip under a second name: the launcher on Linux only takes a release asset with "linux" in its name
copy /y "%GAME_EXE%.zip" "%GAME_EXE%-linux-x64.zip" >nul || exit /b 1
echo Created Windows and Linux packages.
