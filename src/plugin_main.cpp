#include <windows.h>
#include <string>
#include <algorithm>
#include "config.h"
#include "hoi4_hooks.h"
#include "overlay_ui.h"
#include "compat_shield.h"
#include "hook_util.h"

// ============================================================================
// Pure Standalone Plugin DLL: hoi4_observe+.dll (v1.0)
// Powered by sig_engine + engine_core (hook_util / compat_shield / async_log / crash_dump)
// Drop into <HOI4>\plugins\ alongside hoi4_perf_accel.dll (loaded by version.dll)
// ============================================================================
static HANDLE g_WorkerThread = nullptr;

static bool IsTargetHoi4Process() {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring s(exePath);
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    const std::wstring target = L"hoi4.exe";
    return s.size() >= target.size() &&
           s.compare(s.size() - target.size(), target.size(), target) == 0;
}

static DWORD WINAPI PluginMainThread(LPVOID lpParam) {
    HMODULE hMod = reinterpret_cast<HMODULE>(lpParam);
    HMODULE hExe = GetModuleHandleW(nullptr);

    ObsPlus::InitPaths(hMod);
    ObsPlus::InitCrashDump();

    auto compatId = eng::compat::InitCompatShield(
        reinterpret_cast<uintptr_t>(hExe),
        reinterpret_cast<uintptr_t>(hMod),
        "hoi4_observe+.dll");
    ObsPlus::Log("hoi4_observe+.dll v1.0 loaded inside hoi4.exe | %s", compatId.summary);

    ObsPlus::LoadConfig();
    ObsPlus::FlushLogs();

    // Wait briefly for sibling version.dll plugins (e.g. hoi4_perf_accel.dll) to finish early init,
    // and serialize hook batches via ScopedCrossPluginHookLock inside InitHoi4Hooks/InstallDxgiHooks.
    Sleep(250);
    perf_hook::InitNearPool(reinterpret_cast<uintptr_t>(hExe));
    ObsPlus::InitHoi4Hooks();
    ObsPlus::FlushLogs();

    // Installs DXGI hooks and returns cleanly (no idle Sleep loop thread lingering at runtime!)
    ObsPlus::RunOverlayUiThread(hMod);
    ObsPlus::FlushLogs();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpvReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        if (IsTargetHoi4Process()) {
            g_WorkerThread = CreateThread(nullptr, 0, PluginMainThread, hModule, 0, nullptr);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        // Never acquire locks, WaitForSingleObject, FreeLibrary, or SuspendThread under OS Loader Lock!
        const bool terminating = (lpvReserved != nullptr);
        ObsPlus::ShutdownCrashDump(true);
        eng::compat::ShutdownCompatShield(true);
        perf_hook::ShutdownNearPool(true);
        if (!terminating) {
            ObsPlus::StopOverlayUiThread();
        }
        ObsPlus::ShutdownLogger(true);
        if (g_WorkerThread) {
            CloseHandle(g_WorkerThread);
            g_WorkerThread = nullptr;
        }
    }
    return TRUE;
}
