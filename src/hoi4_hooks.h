#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace ObsPlus {
enum class WinCategory {
    EmbeddedHud = 0,
    MiscPopup,
    SuperEvent,
    IndependentPanel
};

struct NationCasualtyEntry {
    int32_t tag = 0;
    std::string name;
    int64_t casualties = 0;
    bool present = true;
};

struct WatchDate {
    uint16_t year = 0;
    uint8_t month = 0;
    uint8_t day = 0;

    bool operator==(const WatchDate&) const = default;
};

struct WarWatchSnapshot {
    bool valid = false;
    bool isCumulative = false;
    uint32_t generation = 0;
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

enum class WatchNotice {
    None, EntryFailed, RestoreFailed, FocusFailed, LostObserver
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
void NoteNativePauseKey();
bool IsGamePaused();
int  GetGameSpeed();
bool HasTimeControls();
void RequestSetGameSpeed(int speed1to5);
void RequestObserveCountry(int32_t countryTag);
bool HasWatchCounterViews();
bool CanScaleUnitCounters();
int  GetEffectiveUnitCounterScalePct();
void CycleUnitCounterScale();
void StepUnitCounterScale(int delta);
RuntimeStatus GetRuntimeStatus();
WatchDate GetWatchDate();
WarWatchSnapshot GetWarWatchSnapshot();
uint32_t GetWarWatchGeneration();
WatchNotice TakeWatchNotice();
bool HasPendingTnoEvent();
void RequestShowTnoEvent();

void RequestEngineFlagAction(EngineFlagAction action);
void RequestForceRefreshAllWindows();

}
