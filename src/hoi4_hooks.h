#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ObsPlus {

enum class WinCategory {
    EmbeddedHud = 0,      // embedded HUD / topbar / openers / mapicons
    MiscPopup,            // root window: welcome / intro / startup / peace / closing / tips / nuke / alerts
    SuperEvent,           // super_event / superevent / spevnt / sp_event / mod super events
    IndependentPanel      // root window: Antarctica / US Election / Espionage / MD EU / TFR FBI / etc.
};

struct NationCasualtyEntry {
    int32_t tag = 0;
    std::string name;
    int64_t casualties = 0;
};

struct WarWatchSnapshot {
    bool valid = false;
    bool isCumulative = false;
    uint32_t generation = 0;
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
    bool isPaused          = false;
    int  gameSpeed         = 3;

    bool operator==(const RuntimeStatus& o) const noexcept {
        return inGame == o.inGame &&
               isObserver == o.isObserver &&
               canSwitchToPlayer == o.canSwitchToPlayer &&
               hasObserveSwitch == o.hasObserveSwitch &&
               hasFowFlag == o.hasFowFlag &&
               fowEnabled == o.fowEnabled &&
               hasHumanAiFlag == o.hasHumanAiFlag &&
               humanAiEnabled == o.humanAiEnabled &&
               pureWatchMode == o.pureWatchMode &&
               isPaused == o.isPaused &&
               gameSpeed == o.gameSpeed;
    }
    bool operator!=(const RuntimeStatus& o) const noexcept { return !(*this == o); }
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

// Lock-free atomic getters (100% safe to call from DX11 Present / WH_GETMESSAGE threads!)
bool IsInActualMatch();
bool IsPureWatchModeActive();
bool IsGamePaused();
int  GetGameSpeed();       // 1..5
bool HasTimeControls();
void RequestSetGameSpeed(int speed1to5);
void RequestObserveCountry(int32_t countryTag);
int  GetEffectiveUnitCounterScalePct();
void CycleUnitCounterScale();
void StepUnitCounterScale(int delta); // +1 forward, -1 backward
RuntimeStatus GetRuntimeStatus();
WarWatchSnapshot GetWarWatchSnapshot();

void RequestEngineFlagAction(EngineFlagAction action);
void RequestForceRefreshAllWindows();

} // namespace ObsPlus
