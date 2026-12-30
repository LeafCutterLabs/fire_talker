@echo off
setlocal enabledelayedexpansion
title FireTalker — Simple Windows Installer (ESP32-S3)

echo ==================================================
echo   FireTalker — Simple Installer (ESP32-S3 Mode)
echo   Zero drivers required — just plug in the ESP32!
echo ==================================================
echo.

cd /d "%~dp0"

:: 1. Find Python 3
set "PY_CMD="
where python >nul 2>&1
if not errorlevel 1 (
    set "PY_CMD=python"
) else (
    where py >nul 2>&1
    if not errorlevel 1 (
        set "PY_CMD=py -3"
    )
)

if "%PY_CMD%"=="" (
    echo [!] Python 3 was not found in PATH.
    echo     Install Python 3.12 or 3.13 from https://www.python.org/downloads/
    echo     ^(Check "Add python.exe to PATH" during install^), then re-run this installer.
    echo.
    pause
    exit /b 1
)

for /f "delims=" %%v in ('%PY_CMD% --version 2^>^&1') do set PYVER=%%v
echo [1/4] Found %PYVER%

:: 2. Create virtual environment
if not exist ".venv\Scripts\python.exe" (
    echo [2/4] Creating virtual environment in software\.venv ...
    %PY_CMD% -m venv .venv
    if errorlevel 1 (
        echo [!] Failed to create virtual environment.
        pause
        exit /b 1
    )
) else (
    echo [2/4] Virtual environment already exists.
)

:: 3. Install lightweight ESP32-mode dependencies (no WinUSB, no Bumble, no drivers)
echo [3/4] Installing lightweight dependencies...
".venv\Scripts\python.exe" -m pip install --upgrade pip >nul 2>&1
".venv\Scripts\python.exe" -m pip install -r requirements-esp32.txt
if errorlevel 1 (
    echo [!] pip install failed.
    pause
    exit /b 1
)

:: 4. Configure ESP32 plug-and-play backend & create Desktop + Start Menu shortcuts
echo [4/4] Setting ESP32 plug-and-play mode and creating shortcuts...
".venv\Scripts\python.exe" -c "import json, pathlib; p = pathlib.Path('config.json'); src = pathlib.Path('config.example.json'); data = json.loads((p if p.exists() else src).read_text(encoding='utf-8')); data.setdefault('transport', {})['backend'] = 'esp32'; p.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')"

powershell -NoProfile -Command "$ws = New-Object -ComObject WScript.Shell; foreach ($dir in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('Programs'))) { $s = $ws.CreateShortcut($dir + '\FireTalker.lnk'); $s.TargetPath = '%~dp0run_tray.cmd'; $s.WorkingDirectory = '%~dp0'; $s.Description = 'FireTalker (ESP32-S3 Remote Controller)'; $s.Save() }" >nul 2>&1

echo.
echo ==================================================
echo   FireTalker installed! (No drivers needed)
echo ==================================================
echo.
echo How to use:
echo   1. Plug in your flashed ESP32-S3 dongle.
echo      Windows automatically detects "FireTalker Remote Mic" + HID keys.
echo   2. Double-click "FireTalker" on your Desktop ^(or software\run_tray.cmd^).
echo   3. Open http://127.0.0.1:47622 to view/edit button mappings ^& macros.
echo.
pause
