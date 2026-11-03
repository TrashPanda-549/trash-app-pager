@echo off
cd /d "%~dp0.."
echo Starting Trash App screen mirror on COM18...
python tools\screen_mirror.py COM18
echo.
echo Window closed. Press any key to close this.
pause >nul
