#pragma once
#include <windows.h>
#include <string>
#include <vector>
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
    std::atomic<bool> preserveEmbeddedHud{ true };       // Cat 1: embedded HUD / topbar / openers
    std::atomic<bool> blockMiscPopups{ true };           // Cat 2: welcome/intro/peace/closing/nuke/tips
    std::atomic<bool> blockSuperEvents{ false };         // Cat 3: super_event / superevent / spevnt / sp_event
    std::atomic<bool> muteBlockedSuperEvents{ true };    // Mute super-event play_song / sound_effect when blocked
    std::atomic<bool> blockIndependentPanels{ false };   // Cat 4: Antarctica / Elections / Espionage / EU / etc.
    std::atomic<bool> allowManualClickOpen{ true };      // Grace window after user clicks SGUI / opener / decision

    // Pure Watch & Timelapse settings
    std::atomic<bool> autoUnpausePureWatch{ false };     // Keep timelapse running if popup/script pauses
    std::atomic<bool> cumulativeCasualties{ false };     // False = Active Wars, True = Campaign Cumulative
    std::atomic<bool> watchBarAutoHide{ false };         // Cinema peek mode: auto-hide Watch bar until top-edge hover

    // UI settings
    std::atomic<bool>  showFloatingButton{ true };
    std::atomic<int>   floatBtnX{ -1 };                  // Legacy pixel anchor (migrated automatically to norm)
    std::atomic<int>   floatBtnY{ -1 };
    std::atomic<float> floatBtnNormX{ -1.0f };           // Normalized [0..1] X anchor (-1 = default bottom-right)
    std::atomic<float> floatBtnNormY{ -1.0f };           // Normalized [0..1] Y anchor (-1 = default bottom-right)
    std::atomic<int>   language{ -1 };                   // -1 = auto (OS locale), 0 = Chinese, 1 = English
    std::atomic<int>   unitCounterScalePct{ 60 };        // Valid steps: 60, 75, 100, 135, 165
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

// User-customizable INI [SguiAllow] / [SguiBlock] substring rules (case-insensitive)
// Returns: +1 = explicitly allowed, -1 = explicitly blocked, 0 = no custom rule matched
int CheckCustomSguiRule(const char* keyLow, const char* winNameLow);
bool HasCustomSguiRules();
void AddCustomSguiRule(const std::string& pattern, bool allow);

} // namespace ObsPlus
