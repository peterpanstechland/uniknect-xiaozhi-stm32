@echo off
setlocal
chcp 65001 >nul
set "recorder_python=%USERPROFILE%\anaconda3\python.exe"
if exist "%recorder_python%" (
    "%recorder_python%" -c "from elftools.elf.elffile import ELFFile; from pyocd.probe.stlink_probe import StlinkProbe" >nul 2>&1
    if not errorlevel 1 goto record
)
set "recorder_python=python"
"%recorder_python%" -c "from elftools.elf.elffile import ELFFile; from pyocd.probe.stlink_probe import StlinkProbe" >nul 2>&1
if not errorlevel 1 goto record
echo 录音环境缺少依赖。可在所用的 Python 环境中运行 python -m pip install pyelftools pyocd
set "result=1"
goto finish

:record
"%recorder_python%" -X utf8 -u "%~dp0record.py" %*
set "result=%errorlevel%"

:finish
pause
exit /b %result%
