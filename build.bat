@echo off
setlocal
cd /d "%~dp0"

set "VCVARS=D:\Code IDE\Visual Studio 2026\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [ERROR] Cannot find vcvars64.bat at "%VCVARS%"
    exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 exit /b 1

if not exist "build" mkdir "build"
if not exist "dist" mkdir "dist"

echo [BUILD] Compiling standalone plugin: dist\hoi4_observe+.dll ...
cl /nologo /LD /O2 /MT /std:c++17 /utf-8 /EHsc /W3 ^
    /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DUNICODE /D_UNICODE ^
    /Fo"build\\" ^
    src\plugin_main.cpp ^
    src\hook_engine.cpp ^
    src\hoi4_hooks.cpp ^
    src\overlay_ui.cpp ^
    src\config.cpp ^
    /link /IMPLIB:"build\hoi4_observe+.lib" /OUT:"dist\hoi4_observe+.dll" ^
    user32.lib gdi32.lib

if errorlevel 1 exit /b 1

echo [OK] Build succeeded:
dir "dist\hoi4_observe+.dll"
endlocal
