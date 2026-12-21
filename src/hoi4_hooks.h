#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ObsPlus {

enum class WinCategory {
    EmbeddedHud = 0,      // m_pParentWindow != null (topbar / politics / diplomacy / decision sub-widget)
    MiscPopup,            // root window: welcome / intro / startup / peace / closing / tips / nuke
    SuperEvent,           // root window: super_event / superevent / spevnt
    IndependentPanel      // root window: Antarctica / US Election / Espionage / MD EU / TFR FBI / etc.
};

struct NationCasualtyEntry {
    std::string name;
    int64_t casualties = 0;
};

struct WarWatchSnapshot {
    bool valid = false;
    int year = 1936;
    int month = 1;
    int day = 1;
    int64_t totalCasualties = 0;
    int warringNations = 0;
    std::vector<NationCasualtyEntry> topNations;
};

struct RuntimeStatus {
    bool inGame            = false;
    bool isObserver        = false;
    bool canSwitchToPlayer = false;
    bool hasObserveSwitch  = false;
    bool hasFowFlag        = false;
    bool fowEnabled        = true;
    bool hasHumanAiFlag    = false;
    bool humanAiEnabled    = false;
    bool pureWatchMode     = false;
};

enum class EngineFlagAction {
    ToggleHumanAi,
    ToggleFow,
    ToggleObserverMode,
    EnterPureWatchMode,
    ExitPureWatchMode,
    TogglePause
};

bool InitHoi4Hooks();
void ShutdownHoi4Hooks();

bool IsInActualMatch();
bool IsPureWatchModeActive();
bool IsGamePaused();
int  GetGameSpeed();       // 1..5
bool HasTimeControls();
void RequestSetGameSpeed(int speed1to5);
int  GetEffectiveUnitCounterScalePct();
void CycleUnitCounterScale();
RuntimeStatus GetRuntimeStatus();
WarWatchSnapshot GetWarWatchSnapshot();

void RequestEngineFlagAction(EngineFlagAction action);
void RequestForceRefreshAllWindows();

} // namespace ObsPlus
