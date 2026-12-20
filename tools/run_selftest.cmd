@echo off
chcp 65001 >nul
set "PYTHONUTF8=1"
set "PYTHONIOENCODING=utf-8"
set "PY=%LOCALAPPDATA%\Programs\Python\Python312\python.exe"
if not exist "%PY%" set "PY=python"
cd /d "%~dp0"
title XR18 simulator self-test
echo Проверка симулятора XR18. Перед запуском симулятор должен быть уже запущен
echo (run_xair_sim.cmd в другом окне).
echo.
"%PY%" selftest_xair_sim.py %*
echo.
pause
