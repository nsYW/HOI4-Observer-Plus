@echo off
setlocal
cd /d "%~dp0"

set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS (
    if exist "D:\Code IDE\Visual Studio 2026\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=D:\Code IDE\Visual Studio 2026\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if not defined VCVARS (
    echo [ERROR] Cannot locate MSVC vcvars64.bat via vswhere or default paths.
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

echo [BUILD] Compiling standalone plugin (sig_engine + engine_core + PDB): dist\hoi4_observe+.dll ...
cl /nologo /LD /O2 /Gy /Zi /MT /std:c++20 /utf-8 /EHsc /fp:precise /W3 /wd4324 ^
    /DNOMINMAX /DUNICODE /D_UNICODE /DPSAPI_VERSION=2 ^
    /I"sdk\sig_engine\src" ^
    /I"sdk\engine_core\src" ^
    /Fo"build\\" ^
    /Fd"build\hoi4_observe+_vc.pdb" ^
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
    /link /OPT:REF /OPT:ICF /DEBUG:FULL /PDB:"build\hoi4_observe+.pdb" ^
    /IMPLIB:"build\hoi4_observe+.lib" /OUT:"dist\hoi4_observe+.dll" ^
    user32.lib gdi32.lib advapi32.lib

if errorlevel 1 exit /b 1

echo [OK] Build succeeded:
dir "dist\hoi4_observe+.dll" "build\hoi4_observe+.pdb"
endlocal
