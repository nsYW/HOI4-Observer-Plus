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

if not defined OBS_BUILD_DIR set "OBS_BUILD_DIR=build"
if not defined OBS_DIST_DIR set "OBS_DIST_DIR=dist"
if not exist "%OBS_BUILD_DIR%" mkdir "%OBS_BUILD_DIR%"
if not exist "%OBS_DIST_DIR%" mkdir "%OBS_DIST_DIR%"
set "CXX=/nologo /O2 /Gy /MT /std:c++20 /utf-8 /EHsc /fp:precise /W3 /wd4324 /DNOMINMAX /DUNICODE /D_UNICODE /DPSAPI_VERSION=2 /Isdk\sig_engine\src /Isdk\engine_core\src"

echo [BUILD] Compiling Observer+ 1.0 ...
cl %CXX% /LD /Zi ^
    /Fo"%OBS_BUILD_DIR%\\" ^
    /Fd"%OBS_BUILD_DIR%\hoi4_observe+_vc.pdb" ^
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
    /link /OPT:REF /OPT:ICF /DEBUG:FULL /PDBALTPATH:%%_PDB%% /PDB:"%OBS_BUILD_DIR%\hoi4_observe+.pdb" ^
    /IMPLIB:"%OBS_BUILD_DIR%\hoi4_observe+.lib" /OUT:"%OBS_DIST_DIR%\hoi4_observe+.dll" ^
    user32.lib gdi32.lib advapi32.lib

if errorlevel 1 exit /b 1

echo [OK] Build succeeded:
dir "%OBS_DIST_DIR%\hoi4_observe+.dll" "%OBS_BUILD_DIR%\hoi4_observe+.pdb"

if /i not "%~1"=="test" exit /b 0
echo [TEST] Building offline regression tests ...
cl %CXX% /Fo"%OBS_BUILD_DIR%\regression.obj" tests\regression.cpp ^
    "%OBS_BUILD_DIR%\hook_engine.obj" "%OBS_BUILD_DIR%\sig_engine.obj" "%OBS_BUILD_DIR%\sig_resilience.obj" ^
    "%OBS_BUILD_DIR%\hook_util.obj" "%OBS_BUILD_DIR%\compat_shield.obj" "%OBS_BUILD_DIR%\virtual_arena.obj" ^
    "%OBS_BUILD_DIR%\async_log.obj" "%OBS_BUILD_DIR%\crash_dump.obj" "%OBS_BUILD_DIR%\os_tune.obj" "%OBS_BUILD_DIR%\cpu_features.obj" ^
    /link /OPT:REF /OPT:ICF /OUT:"%OBS_BUILD_DIR%\regression.exe" user32.lib gdi32.lib advapi32.lib
if errorlevel 1 exit /b 1
"%OBS_BUILD_DIR%\regression.exe"
if errorlevel 1 exit /b 1

if "%~2"=="" exit /b 0
cl %CXX% /Fo"%OBS_BUILD_DIR%\verify_sigs.obj" tools\verify_sigs.cpp ^
    "%OBS_BUILD_DIR%\sig_engine.obj" "%OBS_BUILD_DIR%\sig_resilience.obj" ^
    /link /OPT:REF /OPT:ICF /OUT:"%OBS_BUILD_DIR%\verify_sigs.exe" user32.lib advapi32.lib
if errorlevel 1 exit /b 1
"%OBS_BUILD_DIR%\verify_sigs.exe" "%~2"
exit /b %ERRORLEVEL%
