@echo off
chcp 65001 >nul
call "%~dp0录制你好小智.cmd" --complete-set
exit /b %errorlevel%
