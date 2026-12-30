@echo off
setlocal
set IDF_TOOLS_PATH=C:\Espressif\tools
set IDF_PATH=C:\Espressif\esp-idf-v5.3.2\v5.3.2\esp-idf
set ESP_ROM_ELF_DIR=C:\Espressif\tools\esp-rom-elfs\20240305
set IDF_PYTHON_ENV_PATH=C:\Espressif\tools\python\v5.3.2\venv
set PATH=C:\Espressif\tools\ccache\4.10.2\ccache-4.10.2-windows-x86_64;C:\Espressif\tools\cmake\3.30.2\bin;C:\Espressif\tools\idf-exe\1.0.3;C:\Espressif\tools\ninja\1.12.1;C:\Espressif\tools\xtensa-esp-elf\esp-13.2.0_20240530\xtensa-esp-elf\bin;C:\Espressif\tools\python\v5.3.2\venv\Scripts;%PATH%

cd /d "%~dp0"
set IDF_ARGS=-B build_s3_zero -DSDKCONFIG=sdkconfig.s3zero -DSDKCONFIG_DEFAULTS=sdkconfig.defaults.s3zero -DBOARD_S3_ZERO=1
if "%~1"=="" (
    "C:\Espressif\tools\python\v5.3.2\venv\Scripts\python.exe" "%IDF_PATH%\tools\idf.py" %IDF_ARGS% build
) else (
    "C:\Espressif\tools\python\v5.3.2\venv\Scripts\python.exe" "%IDF_PATH%\tools\idf.py" %IDF_ARGS% %*
)
