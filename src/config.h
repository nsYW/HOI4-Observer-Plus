#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <atomic>
#include <cstdint>

namespace ObsPlus {
enum class WatchCounterView { Grouped, Battles, Detailed };

struct Config {
    std::atomic<bool> unlockObserverCommands{ true };
    std::atomic<bool> spoofObservedAsHumanInUi{ true };
    std::atomic<bool> autoFixPlayAsObservedEvents{ true };
    std::atomic<bool> autoDisableFowInObserver{ false };
    std::atomic<bool> allowEventsInObserver{ false };

    std::atomic<bool> smartFilterOnlyInObserver{ true };
    std::atomic<bool> preserveEmbeddedHud{ true };
    std::atomic<bool> blockMiscPopups{ true };
    std::atomic<bool> blockSuperEvents{ false };
    std::atomic<bool> muteBlockedSuperEvents{ true };
    std::atomic<bool> blockIndependentPanels{ false };
    std::atomic<bool> allowManualClickOpen{ true };

    std::atomic<bool> autoUnpausePureWatch{ false };
    std::atomic<bool> cumulativeCasualties{ false };
    std::atomic<bool> watchBarAutoHide{ false };

    std::atomic<bool>  showFloatingButton{ true };
    std::atomic<int>   floatBtnX{ -1 };
    std::atomic<int>   floatBtnY{ -1 };
    std::atomic<float> floatBtnNormX{ -1.0f };
    std::atomic<float> floatBtnNormY{ -1.0f };
    std::atomic<int>   language{ -1 };
    std::atomic<int>   unitCounterScalePct{ 60 };
    std::atomic<WatchCounterView> watchCounterView{ WatchCounterView::Grouped };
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
void RequestSaveConfigAsync();

int CheckCustomSguiRule(const char* keyLow, const char* winNameLow);
bool HasCustomSguiRules();
uint32_t CustomRuleGeneration();
void AddCustomSguiRule(const std::string& pattern, bool allow);

}
