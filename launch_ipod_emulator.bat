@echo off
title iPod Emulator Launcher
cd /d "%~dp0"
echo Starting iPod Video 5G Emulator...
start "iPod Emulator" "emulator\build\ipodemu.exe" --assets-root "user-assets\apple_of_5g_executable" --disk "user-assets\official-updater\iPod20060628.img" --ui-fastlane --frontend win32
