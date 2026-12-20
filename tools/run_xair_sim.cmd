@echo off
chcp 65001 >nul
set "PYTHONUTF8=1"
set "PYTHONIOENCODING=utf-8"
set "PY=%LOCALAPPDATA%\Programs\Python\Python312\python.exe"
if not exist "%PY%" set "PY=python"
cd /d "%~dp0"
title XR18 simulator
echo Запуск симулятора XR18 (UDP 10024). Ctrl+C — остановить.
echo.
"%PY%" xair_sim.py --verbose %*
echo.
pause
