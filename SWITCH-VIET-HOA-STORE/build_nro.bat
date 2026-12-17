@echo off
set DEVKITPRO=/opt/devkitpro
C:\devkitPro\msys2\usr\bin\bash.exe -lc "cd /c/Users/trant/projects/SWITCH-VIET-HOA-STORE && make 2>&1" > "%~dp0build_log.txt" 2>&1
echo EXIT %ERRORLEVEL% >> "%~dp0build_log.txt"
