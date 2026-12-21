#include <windows.h>
#include <string>
#include <algorithm>
#include "config.h"
#include "hoi4_hooks.h"
#include "overlay_ui.h"

// ============================================================================
// Pure Standalone Plugin DLL: hoi4_observe+.dll (v1.0)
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
    ObsPlus::InitPaths(hMod);
    ObsPlus::Log("hoi4_observe+.dll v1.0 loaded inside hoi4.exe.");
    ObsPlus::LoadConfig();

    Sleep(500);
    ObsPlus::InitHoi4Hooks();
    ObsPlus::RunOverlayUiThread(hMod);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpvReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        if (IsTargetHoi4Process()) {
            g_WorkerThread = CreateThread(nullptr, 0, PluginMainThread, hModule, 0, nullptr);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        if (lpvReserved != nullptr) {
            return TRUE; // Process termination: skip locks, COM Release & logging safely
        }
        ObsPlus::StopOverlayUiThread();
        ObsPlus::ShutdownHoi4Hooks();
        if (g_WorkerThread) {
            CloseHandle(g_WorkerThread);
            g_WorkerThread = nullptr;
        }
    }
    return TRUE;
}
