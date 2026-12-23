@echo off
setlocal
set "GAME_TITLE=FIFA Street 2 Remade"
set "GAME_XBE=default.xbe"
set "GAME_EXE=FIFAStreet2"
title %GAME_TITLE% - Build
cd /d "%~dp0"
echo.
echo   %GAME_TITLE% - build
echo   ================================================
echo.

set "PF86=%ProgramFiles(x86)%"
set "VSINST=%PF86%\Microsoft Visual Studio\Installer"
set "VSWHERE=%VSINST%\vswhere.exe"
rem "build.bat runtime" is release.bat's half: the runtime alone, with the release pins on, in a folder of its own.
rem A plain build.bat makes a developer build, which accepts the tools and game code built here.
set "PRESET_DIR=release"
set "CUSTOM=ON"
if /i "%~1"=="runtime" (
    set "PRESET_DIR=package"
    set "CUSTOM=OFF"
)
set "OUT=%CD%\out\build\%PRESET_DIR%"

if not exist assets\%GAME_XBE% goto :nogame

rem toolchain
echo [1/3] Toolchain
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo       Visual Studio with the C++ workload was not found.
    echo       Install Visual Studio Community and tick "Desktop development with C++".
    goto :fail
)
call :setuptools
rem CI is set on GitHub Actions: no prompts there.
if not defined TOOLS_OK if defined CI goto :byhand
if not defined TOOLS_OK (
    choice /c YN /n /m "      Let Visual Studio install the missing components? [Y/N] "
    if errorlevel 2 goto :byhand
    echo       Close Visual Studio if it is open, it will be shut down anyway.
    echo       Installing. Accept the admin prompt, then wait for the installer.
    powershell -NoProfile -Command "Start-Process -Verb RunAs -Wait -FilePath '%VSINST%\setup.exe' -ArgumentList 'modify','--installPath','%VSDIR%','--add','Microsoft.VisualStudio.Component.VC.Llvm.Clang','--add','Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset','--add','Microsoft.VisualStudio.Component.VC.CMake.Project','--passive','--norestart','--force'"
    echo       Press a key once the Visual Studio Installer window has closed.
    pause >nul
    call :setuptools
    if not defined TOOLS_OK goto :byhand
)
for /f "tokens=*" %%v in ('clang++ --version ^| findstr /i version') do echo       %%v

rem symbols
echo [2/3] XDK symbols
cmake --preset release -B "%OUT%" -DFS2_CUSTOM_TOOLCHAIN=%CUSTOM% >nul || goto :fail
findstr /b /l /c:"[symbols]" config\game.toml >nul 2>nul && echo       config\game.toml already written && goto :game
cmake --build "%OUT%" --target xbe_symbols >nul || goto :fail
rem the configure step wrote where the SDK is
if not exist "%OUT%\sdk_dir.txt" echo       %OUT%\sdk_dir.txt was not written, update the SDK. && goto :fail
set /p SDK=<"%OUT%\sdk_dir.txt"
if not exist config mkdir config
"%OUT%\xbe_symbols.exe" assets\%GAME_XBE% "%SDK%\xdk" --library %GAME_EXE%.dll --out config\game.toml || goto :fail

rem game
:game
if "%CUSTOM%"=="OFF" goto :runtime
echo [3/3] Game code
echo       first build recompiles %GAME_XBE%, expect 30 to 90 minutes ...
cmake --build "%OUT%" || goto :fail
rem Pair the developer DLL with its runtime and Xbox input, as on standalone first launch: SHA-256 for the runtime and
rem the DLL, SHA-1 for the Xbox executable (StampFor in sdk\runtime\app\build_identity.inc).
powershell -NoProfile -Command "$ErrorActionPreference='Stop'; $base='%OUT%\%GAME_EXE%'; $ids=foreach($file in ((($base+'.exe'),'SHA256'),('assets\%GAME_XBE%','SHA1'),(($base+'.dll'),'SHA256'))){(Get-FileHash -LiteralPath $file[0] -Algorithm $file[1]).Hash.ToLowerInvariant()}; Set-Content -LiteralPath ($base+'.build-id') -Encoding ASCII -Value ($ids -join ' ')" || goto :fail

echo.
echo   %GAME_TITLE% built.
echo   out\build\release\%GAME_EXE%.exe
echo.
if defined CI exit /b 0
choice /c YN /n /m "  Play now? [Y/N] "
if not errorlevel 2 (start "" /d "%OUT%" "%OUT%\%GAME_EXE%.exe") else (pause)
exit /b 0

rem the player's PC builds the game code, so a release needs neither the DLL nor its build record
:runtime
echo [3/3] Release runtime
cmake --build "%OUT%" --target %GAME_EXE% LaunchVideo || goto :fail
exit /b 0

rem helpers
:setuptools
set TOOLS_OK=
set MISSING=
call "%VSDIR%\Common7\Tools\VsDevCmd.bat" -arch=amd64 -host_arch=amd64 >nul
set "VSCMAKE=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake"
set "PATH=%VSCMAKE%\CMake\bin;%VSCMAKE%\Ninja;%VSDIR%\VC\Tools\Llvm\x64\bin;%PATH%"
if exist "%ProgramFiles%\LLVM\bin\clang++.exe" set "PATH=%ProgramFiles%\LLVM\bin;%PATH%"
where clang++ >nul 2>nul || set MISSING=%MISSING% clang++
where cmake   >nul 2>nul || set MISSING=%MISSING% cmake
where ninja   >nul 2>nul || set MISSING=%MISSING% ninja
where git     >nul 2>nul || set MISSING=%MISSING% git
if defined MISSING (
    echo       missing:%MISSING%
    exit /b 0
)
set TOOLS_OK=1
exit /b 0

:byhand
echo.
echo       Install by hand, then run this again:
echo         clang++ / cmake / ninja  -  Visual Studio Installer, Modify, Individual
echo                                     components: "C++ Clang tools for Windows"
echo                                     and "C++ CMake tools for Windows"
echo         git                      -  https://git-scm.com/download/win
goto :fail

:nogame
echo   Put the full game files in the assets folder first:
echo     %CD%\assets
echo   It needs %GAME_XBE% with the game's folders beside it.
goto :fail

:fail
echo.
echo   BUILD FAILED. Read the last message above.
echo.
if not defined CI pause
exit /b 1
