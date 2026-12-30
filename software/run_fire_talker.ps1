$ErrorActionPreference = "Stop"
$env:PYTHONPATH = Join-Path $PSScriptRoot "."
& (Join-Path $PSScriptRoot ".venv\Scripts\python.exe") -m fire_talker @args
