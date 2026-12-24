@echo off
setlocal
chcp 65001 >nul
if not exist "%~dp0files\collect_logs.ps1" (
    echo Сначала распакуйте архив целиком в папку, затем запустите collect_logs.cmd из неё.
    echo Extract the whole archive to a folder first, then run collect_logs.cmd from there.
    pause
    exit /b 1
)
set "VWSELF=%~f0"
fltmc >nul 2>&1
if errorlevel 1 (
    echo Нужны права администратора: разрешите запуск в появившемся окне.
    echo Administrator rights are needed: allow it in the window that appears.
    powershell -NoProfile -Command "Start-Process -FilePath $env:VWSELF -Verb RunAs"
    exit /b
)
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0files\collect_logs.ps1"
echo.
pause
