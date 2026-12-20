@echo off
rem Сборка моста XTouch2XAir (C++ / Win32)
rem   build.cmd          — релиз, без режима разработчика
rem   build.cmd diag     — с режимом разработчика (журналы midi/osc)
setlocal DisableDelayedExpansion
chcp 65001 >nul

set "ROOT=%~dp0"
set "CONFIG=Release"
set "DEFS="
if /i "%~1"=="diag" (
    set "CONFIG=Diag"
    set "DEFS=/DDIAG"
)

rem --- ищем Visual Studio через vswhere ---
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [ОШИБКА] не найден vswhere.exe. Установите Visual Studio с рабочей нагрузкой C++.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
    echo [ОШИБКА] не найдены средства сборки C++ ^(MSVC^).
    echo Установите в Visual Studio Installer компонент "Разработка классических приложений на C++".
    exit /b 1
)

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul || (echo [ОШИБКА] vcvars64 не запустился & exit /b 1)

set "OUT=%ROOT%bin\%CONFIG%"
if not exist "%OUT%" mkdir "%OUT%"

echo Сборка %CONFIG% ...

rc /nologo /c 65001 /fo "%OUT%\app.res" "%ROOT%app.rc" || (echo [ОШИБКА] ресурсы & exit /b 1)

cl /nologo /std:c++20 /O2 /EHsc /MT /W3 /utf-8 /DUNICODE /D_UNICODE %DEFS% ^
   /Fo"%OUT%\\" /Fe"%OUT%\XTouch2XAir.exe" ^
   "%ROOT%main.cpp" "%ROOT%bridge.cpp" "%ROOT%mixer.cpp" "%ROOT%midi.cpp" ^
   "%ROOT%osc.cpp" "%ROOT%log.cpp" "%ROOT%config.cpp" ^
   /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup ^
   "%OUT%\app.res" user32.lib gdi32.lib shell32.lib comctl32.lib winmm.lib ws2_32.lib || (echo [ОШИБКА] сборка & exit /b 1)

echo.
echo Готово: %OUT%\XTouch2XAir.exe
for %%f in ("%OUT%\XTouch2XAir.exe") do echo Размер: %%~zf байт
