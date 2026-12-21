#pragma once
#include <windows.h>
#include <string>
#include <atomic>

namespace ObsPlus {

struct Config {
    // Core observer behavior
    std::atomic<bool> unlockObserverCommands{ true };
    std::atomic<bool> spoofObservedAsHumanInUi{ true };
    std::atomic<bool> autoFixPlayAsObservedEvents{ true };
    std::atomic<bool> autoDisableFowInObserver{ false };
    std::atomic<bool> allowEventsInObserver{ false };

    // Smart 4-category Scripted GUI filtering
    std::atomic<bool> smartFilterOnlyInObserver{ true };
    std::atomic<bool> preserveEmbeddedHud{ true };      // Cat 1: m_pParentWindow != null
    std::atomic<bool> blockMiscPopups{ true };          // Cat 2: welcome/intro/peace/closing/nuke/tips
    std::atomic<bool> blockSuperEvents{ false };        // Cat 3: super_event / superevent / spevnt
    std::atomic<bool> blockIndependentPanels{ false };  // Cat 4: Antarctica / Elections / Espionage / EU / etc.
    std::atomic<bool> allowManualClickOpen{ true };     // Grace window after user clicks any SGUI button

    // UI settings
    std::atomic<bool> showFloatingButton{ true };
    std::atomic<int>  floatBtnX{ -1 }; // -1 = auto-anchor to HOI4 game window bottom-right
    std::atomic<int>  floatBtnY{ -1 };
    std::atomic<int>  language{ -1 };  // -1 = auto (OS locale), 0 = Chinese, 1 = English
    std::atomic<int>  unitCounterScalePct{ 60 }; // Valid steps: 60, 75, 100, 135, 165
};

extern Config g_Config;
extern std::wstring g_PluginDir;

void InitPaths(HMODULE hMod);
void InitCrashDump();
void ShutdownCrashDump(bool processTerminating);
void Log(const char* fmt, ...);
void FlushLogs();
void ShutdownLogger(bool processTerminating);
void LoadConfig();
void SaveConfig();

} // namespace ObsPlus
