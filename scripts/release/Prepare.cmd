@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Prepare.ps1"
if errorlevel 1 (echo Preparation stopped. & pause & exit /b 1)
pause
