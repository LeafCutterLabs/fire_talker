@echo off
setlocal
set PYTHONPATH=%~dp0
start "" "%~dp0.venv\Scripts\pythonw.exe" -m fire_talker %*
