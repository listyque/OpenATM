@echo off
setlocal
cd /d "%~dp0" || exit /b 1
if not "%~1"=="" set "OPENATM_WSL=%~1"
python -B build.py
if errorlevel 1 goto failed
echo Ready in ..\downloads
if not defined OPENATM_BATCH pause
exit /b 0
:failed
echo Check Python, WSL and Zig in README.md
if not defined OPENATM_BATCH pause
exit /b 1
