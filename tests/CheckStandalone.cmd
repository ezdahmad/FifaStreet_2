@echo off
powershell.exe -NoProfile -File "%~dp0CheckStandalone.ps1" -GameFolder "%~1"
exit /b %errorlevel%
