@echo off
rem Сборка портативным MinGW-w64 (tools\w64devkit), без установки Visual Studio.
rem   build-mingw.cmd        — релиз
rem   build-mingw.cmd diag   — с режимом разработчика
setlocal DisableDelayedExpansion
chcp 65001 >nul

set "ROOT=%~dp0"
set "GPP=C:\Tools\w64devkit\bin\g++.exe"
set "STRIP=C:\Tools\w64devkit\bin\strip.exe"
if not exist "%GPP%" (
    echo [ОШИБКА] не найден %GPP%
    exit /b 1
)

set "CONFIG=release"
set "DEFS="
if /i "%~1"=="diag" (
    set "CONFIG=diag"
    set "DEFS=-DDIAG"
)

rem каталог для временных файлов компилятора — внутри проекта,
rem внешний %TEMP% может быть недоступен
set "TMP=%ROOT%..\.tmp"
set "TEMP=%TMP%"
if not exist "%TMP%" mkdir "%TMP%"

set "OUT=%ROOT%..\dist-cpp"
if /i "%CONFIG%"=="diag" set "OUT=%ROOT%..\dist-cpp-diag"
if not exist "%OUT%" mkdir "%OUT%"

echo Сборка %CONFIG% ...

"%GPP%" -municode -mwindows -O2 -s -std=c++20 -DUNICODE -D_UNICODE %DEFS% ^
    "%ROOT%main.cpp" "%ROOT%bridge.cpp" "%ROOT%mixer.cpp" "%ROOT%midi.cpp" ^
    "%ROOT%osc.cpp" "%ROOT%log.cpp" "%ROOT%config.cpp" ^
    -o "%OUT%\XTouch2XAir.exe" ^
    -lwinmm -lws2_32 -lcomctl32 -lgdi32 -luser32 -lshell32 || (echo [ОШИБКА] сборка & exit /b 1)

if exist "%STRIP%" "%STRIP%" "%OUT%\XTouch2XAir.exe" 2>nul

for %%f in ("%OUT%\XTouch2XAir.exe") do echo Готово: %%f  ^(%%~zf байт^)
