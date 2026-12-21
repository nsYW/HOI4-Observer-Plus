@echo off
setlocal
cd /d "%~dp0"

set "VCVARS=D:\Code IDE\Visual Studio 2026\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [ERROR] Cannot find vcvars64.bat at "%VCVARS%"
    exit /b 1
)

if not exist "sdk\sig_engine\src\sig_engine.cpp" (
    echo [ERROR] Missing SDK submodules. Run: git submodule update --init --recursive
    exit /b 1
)
if not exist "sdk\engine_core\src\hook_util.cpp" (
    echo [ERROR] Missing SDK submodules. Run: git submodule update --init --recursive
    exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 exit /b 1

if not exist "build" mkdir "build"
if not exist "dist" mkdir "dist"

echo [BUILD] Compiling standalone plugin (sig_engine + engine_core): dist\hoi4_observe+.dll ...
cl /nologo /LD /O2 /Gy /MT /std:c++20 /utf-8 /EHsc /fp:precise /W3 /wd4324 ^
    /DNOMINMAX /DUNICODE /D_UNICODE /DPSAPI_VERSION=2 ^
    /I"sdk\sig_engine\src" ^
    /I"sdk\engine_core\src" ^
    /Fo"build\\" ^
    src\plugin_main.cpp ^
    src\hook_engine.cpp ^
    src\hoi4_hooks.cpp ^
    src\overlay_ui.cpp ^
    src\config.cpp ^
    sdk\sig_engine\src\sig_engine.cpp ^
    sdk\sig_engine\src\sig_resilience.cpp ^
    sdk\engine_core\src\hook_util.cpp ^
    sdk\engine_core\src\compat_shield.cpp ^
    sdk\engine_core\src\virtual_arena.cpp ^
    sdk\engine_core\src\async_log.cpp ^
    sdk\engine_core\src\crash_dump.cpp ^
    sdk\engine_core\src\os_tune.cpp ^
    sdk\engine_core\src\cpu_features.cpp ^
    /link /OPT:REF /OPT:ICF /IMPLIB:"build\hoi4_observe+.lib" /OUT:"dist\hoi4_observe+.dll" ^
    user32.lib gdi32.lib advapi32.lib

if errorlevel 1 exit /b 1

echo [OK] Build succeeded:
dir "dist\hoi4_observe+.dll"
endlocal
