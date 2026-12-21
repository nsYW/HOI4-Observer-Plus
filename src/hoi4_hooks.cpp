#include "hoi4_hooks.h"
#include "hook_engine.h"
#include "config.h"
#include "hook_util.h"
#include "msvc_layout.h"
#include "raw_aob_cache.h"
#include <unordered_map>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <cmath>

namespace ObsPlus {

using ScriptedWinMgrUpdateFn   = void(__fastcall*)(void* pMgr);
using ScriptedWinUpdateFn      = void(__fastcall*)(void* pWin, bool forceUpdate);
using ScriptedWinClickFn       = void(__fastcall*)(void* pWin, void* pBtnNameStr);
using SessionPostCommandFn     = bool(__fastcall*)(void* pSession, void* pCmd, bool bForce);
using IsAiTriggerEvalFn        = bool(__fastcall*)(void* pTrigger, void* pScope);
using GenericVFuncFn           = uint64_t(__fastcall*)(void* pThis, uint64_t a2, uint64_t a3, uint64_t a4);
using ChangePlayerCtorFn       = void*(__fastcall*)(void* pCmd, const int32_t* pNewTag, const int32_t* pObsTag);
using ChangePlayerIsValidFn    = bool(__fastcall*)(void* pCmd, uint64_t arg2);
using ChangePlayerExecFn       = void(__fastcall*)(void* pCmd);
using DipGetTotalCasualtiesFn  = int64_t(__fastcall*)(void* pDiplomacy);
using SetGameSpeedFn           = void(__fastcall*)(void* pGameState, int32_t speed0to4);
using GuiRenderRecursiveFn     = void(__fastcall*)(void* pGui, void* pPos, void* pRoot, void* pClip,
                                                   void* pBatch, void* pHit1, void* pHit2, float scale);

static HookEngine::VTableHook g_VtMgrUpdate;
static HookEngine::Detour g_DetourWinUpdate;
static HookEngine::Detour g_DetourWinClick;
static HookEngine::Detour g_DetourPostCmd;
static HookEngine::Detour g_DetourGuiRenderRec;

static HookEngine::VTableHook g_VtIsAiEval;
static HookEngine::VTableHook g_VtFocusViewUpd2;
static HookEngine::VTableHook g_VtFocusViewUpd4;
static HookEngine::VTableHook g_VtFocusInfoUpd;
static HookEngine::VTableHook g_VtDecViewUpd2;
static HookEngine::VTableHook g_VtDecViewUpd4;

static HookEngine::VTableHook g_VtCmdSguiValid, g_VtCmdSguiExec;
static HookEngine::VTableHook g_VtCmdFocusValid, g_VtCmdFocusExec;
static HookEngine::VTableHook g_VtCmdDecValid, g_VtCmdDecExec;
static HookEngine::VTableHook g_VtCmdTDecValid, g_VtCmdTDecExec;

// Dynamically resolved globals
static volatile uint8_t*  g_pbHumanAI           = nullptr;
static volatile uint8_t*  g_pbShowEvents        = nullptr;
static volatile uint8_t*  g_pbFow               = nullptr;
static volatile uint8_t*  g_pbNoGui             = nullptr;
static void* volatile*    g_ppGameState         = nullptr;
static void* volatile*    g_ppInGameIdler       = nullptr;
static void**             g_InGameIdlerVtbl     = nullptr;
static void* volatile*    g_ppMapIconManager    = nullptr;
static void**             g_VtUnitsStack        = nullptr;
static void**             g_VtUnitsStackGroup   = nullptr;
static void**             g_VtLandCombat        = nullptr;
static void**             g_VtNavalCombat       = nullptr;
static std::atomic<uint64_t> g_LastInGameTickMs{ 0 };
static std::atomic<DWORD>    g_MainThreadId{ 0 };

// Switch Player <-> Observer & War Casualties dynamically resolved functions
static ChangePlayerCtorFn      g_FnChangePlayerCtor    = nullptr;
static ChangePlayerIsValidFn   g_FnChangePlayerIsValid = nullptr;
static ChangePlayerExecFn      g_FnChangePlayerExec    = nullptr;
static DipGetTotalCasualtiesFn g_FnDipGetCasualties    = nullptr;
static SetGameSpeedFn          g_FnSetGameSpeed        = nullptr;

// NDefines::NGraphics unit & combat visibility/zoom-distance boost floats (for Pure Watch Mode)
static constexpr int kNumUnitFloatDefines = 9;
static float* g_pUnitFloats[kNumUnitFloatDefines] = {};
static float  g_OrigUnitFloats[kNumUnitFloatDefines] = {};
static bool   g_SavedOrigUnitFloats = false;
static bool   g_SavedFowBeforePureWatch = true;
static bool   g_HasSavedFowBeforePureWatch = false;
static int32_t g_PureWatchAutoObservedTag = 0; // non-zero if Pure Watch auto-switched Player -> Observer
static std::atomic<bool>    g_PureWatchMode{ false };
static std::atomic<int>     g_PendingSetSpeed{ 0 }; // 1..5 (0 = none)
static bool                 g_UnitScaleWasActive = false;
static std::atomic<int32_t> g_LastPlayerTagBeforeObs{ 0 };

static std::mutex g_WarWatchMutex;
static WarWatchSnapshot g_WarWatchSnap;
static uint64_t g_LastWarScanMs = 0;

// 0-RVA Dynamically resolved struct offsets (ZERO hardcoded fallbacks; each subsystem auto-sleeps if contract fails)
struct DynamicOffsets {
    uint32_t gsPlayerTag          = 0;
    uint32_t gsObservedTag        = 0;
    uint32_t sessCanPostCmd       = 0;
    uint32_t winTemplatePtr       = 0;
    uint32_t winGuiPtr            = 0;
    uint32_t winParentPtr         = 0;
    uint32_t winIsVisible         = 0;
    uint32_t guiSubObj            = 0;
    uint32_t guiFlags             = 0;
    uint32_t guiHideVfuncOff      = 0;
    uint32_t isAiExpected         = 0;
    uint32_t idlerRefreshFowVf    = 0;
    uint32_t countryDiplomacy     = 0;
    uint32_t gsCountriesArr       = 0;
    uint32_t gsCurrentDate        = 0;

    // MapIcon & CGuiNode scaling + map-only Pure Watch Mode offsets (0-RVA)
    uint32_t offMapIconsContainer = 0;
    uint32_t offMapIconBuckets    = 0;
    uint32_t mapIconBucketCount   = 0;
    uint32_t offGuiMainRoot       = 0;
    uint32_t offNodeScale         = 0;

    // Pause & 1-5 Speed controls (0-RVA via CPauseGame & CSetGameSpeedCommand)
    uint32_t offIdlerIsPausedVf   = 0;
    uint32_t offIdlerSetPausedVf  = 0;
    uint32_t offGsSpeed           = 0;

    // Explicit per-subsystem contract flags (auto-sleep protection on future game patches)
    bool contractGameState     = false;
    bool contractWinStruct     = false;
    bool contractWinParent     = false;
    bool contractPostCmd       = false;
    bool contractIsAi          = false;
    bool contractFowRefresh    = false;
    bool contractObserveSwitch = false;
    bool contractWarStats      = false;
    bool contractUnitBoost     = false;
    bool contractMapIconScale  = false;
    bool contractTimeControl   = false;
};
static DynamicOffsets g_Off;

static thread_local int g_SpoofObservedHumanDepth = 0;

struct ScopedSpoofHuman {
    bool active = false;
    explicit ScopedSpoofHuman(bool enable = true) : active(enable) {
        if (active) ++g_SpoofObservedHumanDepth;
    }
    ~ScopedSpoofHuman() {
        if (active) --g_SpoofObservedHumanDepth;
    }
};

static std::atomic<uint64_t> g_LastForcedObserverCmdMs{ 0 };

static void NoteForcedObserverCmd() {
    g_LastForcedObserverCmdMs.store(GetTickCount64(), std::memory_order_relaxed);
}

static bool IsWithinForcedObserverCmdWindow() {
    uint64_t t = g_LastForcedObserverCmdMs.load(std::memory_order_relaxed);
    if (t == 0) return false;
    if (GetTickCount64() - t <= 600ULL) return true;
    g_LastForcedObserverCmdMs.compare_exchange_strong(t, 0, std::memory_order_relaxed);
    return false;
}

// Per-frame hoisted main-thread scalars & O(1) window pointer cache (zero per-frame allocs/locks!)
static std::atomic<bool>     g_FrameIsObserver{ false };
static std::atomic<int32_t>  g_FrameObsTag{ 0 };
static bool                  g_FrameWithinGrace = false;
static std::atomic<uint32_t> g_UserOpenEpoch{ 1 };

struct CachedWinMeta {
    void*       tmplPtr       = nullptr;
    WinCategory category      = WinCategory::IndependentPanel;
    bool        hasName       = false;
    bool        isVisible     = false;
    bool        suppressed    = false;
    bool        userOpened    = false;
    uint32_t    userOpenEpoch = 0;
};
static std::unordered_map<void*, CachedWinMeta> g_WinPtrCache;

// Pending main-thread flag toggles (bitmask)
static std::atomic<uint32_t> g_PendingFlagMask{ 0 };
static std::atomic<bool>     g_PendingForceRefresh{ false };
static std::atomic<uint64_t> g_LastUserSguiClickMs{ 0 };
static int32_t               g_LastObservedTagForManual = 0;
static bool                  g_WasInObserverLastFrame = false;

static void ClearUserOpenedWindows() {
    g_UserOpenEpoch.fetch_add(1, std::memory_order_relaxed);
}

static WinCategory ClassifyWindow(const char* name, size_t len, bool hasParent) {
    char low[260];
    size_t n = (len < sizeof(low) - 1) ? len : (sizeof(low) - 1);
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        low[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    low[n] = '\0';

    // Embedded toolbar / opener buttons (e.g. TNO_Country_Info_Screen_Topbar_Opener) are always HUD!
    if (hasParent && (std::strstr(low, "opener")  != nullptr ||
                      std::strstr(low, "topbar")  != nullptr ||
                      std::strstr(low, "top_bar") != nullptr ||
                      std::strstr(low, "_button") != nullptr ||
                      std::strstr(low, "_btn")    != nullptr)) {
        return WinCategory::EmbeddedHud;
    }

    // Category 3: Super Events (check before generic hasParent so mod popups attached to root still filter)
    if (std::strstr(low, "super_event") != nullptr ||
        std::strstr(low, "superevent")  != nullptr ||
        std::strstr(low, "spevnt")      != nullptr) {
        return WinCategory::SuperEvent;
    }

    // Category 2: Misc blocking popups (welcome/intro/peace/closing/nuke/tips)
    static const char* kMiscKeys[] = {
        "welcome", "intro", "startup", "start_menu", "splash",
        "closing_screen", "peace_popup", "nuke_popup", "info_screen",
        "tutorial", "tips_and_tricks", "popup_window", "_popup"
    };
    for (const char* kw : kMiscKeys) {
        if (std::strstr(low, kw) != nullptr) {
            return WinCategory::MiscPopup;
        }
    }

    if (hasParent) return WinCategory::EmbeddedHud;

    // Category 4: Independent country minigames / big mechanic windows
    return WinCategory::IndependentPanel;
}

static bool SafeIsInGameIdlerActive() {
    if (!g_ppInGameIdler || !g_InGameIdlerVtbl) return false;
    __try {
        void* pIdler = *g_ppInGameIdler;
        if (!pIdler) return false;
        void** vt = *reinterpret_cast<void***>(pIdler);
        return vt == g_InGameIdlerVtbl;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsInActualMatch() {
    if (g_ppInGameIdler && g_InGameIdlerVtbl) {
        return SafeIsInGameIdlerActive();
    }
    uint64_t last = g_LastInGameTickMs.load(std::memory_order_relaxed);
    return last != 0 && (GetTickCount64() - last) < 1500;
}

static bool SafeReadGameStateTags(int32_t& outPlayerTag, int32_t& outObservedTag) {
    outPlayerTag = 0;
    outObservedTag = 0;
    if (!g_ppGameState || !g_Off.contractGameState) return false;
    __try {
        auto* gs = reinterpret_cast<uint8_t*>(*g_ppGameState);
        if (!gs) return false;
        outPlayerTag = *reinterpret_cast<int32_t*>(gs + g_Off.gsPlayerTag);
        outObservedTag = *reinterpret_cast<int32_t*>(gs + g_Off.gsObservedTag);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void SafeRefreshFowMap() {
    if (!g_ppInGameIdler || !g_Off.contractFowRefresh) return;
    __try {
        void* idler = *g_ppInGameIdler;
        if (!idler) return;
        void** vtbl = *reinterpret_cast<void***>(idler);
        if (!vtbl || (g_InGameIdlerVtbl && vtbl != g_InGameIdlerVtbl)) return;
        using VoidFn = void(__fastcall*)(void*);
        reinterpret_cast<VoidFn>(vtbl[g_Off.idlerRefreshFowVf / 8])(idler);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static bool SafeCopyTemplateNameBytes(void* pScriptedWin, char* outBuf, size_t bufCap, size_t* outLen) {
    *outLen = 0;
    __try {
        auto* win = reinterpret_cast<uint8_t*>(pScriptedWin);
        if (!win) return false;
        auto* tmpl = *reinterpret_cast<uint8_t**>(win + g_Off.winTemplatePtr);
        if (!tmpl) return false;
        const auto* s = reinterpret_cast<const eng::abi::MsvcString*>(tmpl + 0x08);
        if (s->size == 0 || s->size >= bufCap || s->cap < s->size || s->cap > 4096) return false;
        const char* ptr = s->c_str();
        if (!ptr) return false;
        std::memcpy(outBuf, ptr, s->size);
        outBuf[s->size] = '\0';
        *outLen = s->size;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void* SafeReadTemplatePtr(void* pScriptedWin) {
    __try {
        if (!pScriptedWin) return nullptr;
        return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(pScriptedWin) + g_Off.winTemplatePtr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static bool SafeHasParentWindow(void* pScriptedWin) {
    if (!g_Off.contractWinParent) return false;
    __try {
        auto* win = reinterpret_cast<uint8_t*>(pScriptedWin);
        if (!win) return false;
        void* parent = *reinterpret_cast<void**>(win + g_Off.winParentPtr);
        return parent != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeGetGuiWindowVisibility(void* pScriptedWin, bool& outDestroyed, bool& outVisible) {
    outDestroyed = true;
    outVisible = false;
    __try {
        auto* win = reinterpret_cast<uint8_t*>(pScriptedWin);
        auto* guiWin = *reinterpret_cast<uint8_t**>(win + g_Off.winGuiPtr);
        if (!guiWin) return false;
        uint8_t flags = guiWin[g_Off.guiFlags];
        outDestroyed = (flags & 0x04) != 0;
        outVisible = (flags & 0x08) != 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void SafeHideGuiWindow(void* pScriptedWin) {
    __try {
        auto* win = reinterpret_cast<uint8_t*>(pScriptedWin);
        auto* guiWin = *reinterpret_cast<uint8_t**>(win + g_Off.winGuiPtr);
        if (!guiWin) return;
        uint8_t flags = guiWin[g_Off.guiFlags];
        if ((flags & 0x04) != 0) return;
        if ((flags & 0x08) != 0) {
            uint8_t* guiObj = guiWin + g_Off.guiSubObj;
            void** vtbl = *reinterpret_cast<void***>(guiObj);
            using HideFn = void(__fastcall*)(void*);
            reinterpret_cast<HideFn>(vtbl[g_Off.guiHideVfuncOff / 8])(guiObj);
            guiWin[g_Off.guiFlags] |= 0x10;
        }
        win[g_Off.winIsVisible] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static bool SafeReadCStringBytes(const uint8_t* strObj, char* outBuf, size_t bufCap, size_t* outLen) {
    *outLen = 0;
    __try {
        if (!strObj) return false;
        const auto* s = reinterpret_cast<const eng::abi::MsvcString*>(strObj);
        if (s->size == 0 || s->size >= bufCap || s->cap < s->size || s->cap > 4096) return false;
        const char* ptr = s->c_str();
        if (!ptr) return false;
        std::memcpy(outBuf, ptr, s->size);
        outBuf[s->size] = '\0';
        *outLen = s->size;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeExecuteObserverToggle(int32_t newPlayerTag, int32_t newObsTag) {
    if (!g_Off.contractObserveSwitch) return false;
    __try {
        alignas(16) uint8_t cmdBuf[0x80] = {};
        g_FnChangePlayerCtor(cmdBuf, &newPlayerTag, &newObsTag);
        if (!g_FnChangePlayerIsValid(cmdBuf, 0)) return false;
        g_FnChangePlayerExec(cmdBuf);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeIsGamePaused() {
    if (!g_ppInGameIdler || !g_Off.contractTimeControl) return false;
    __try {
        void* idler = *g_ppInGameIdler;
        if (!idler) return false;
        void** vtbl = *reinterpret_cast<void***>(idler);
        if (!vtbl || (g_InGameIdlerVtbl && vtbl != g_InGameIdlerVtbl)) return false;
        using IsPausedFn = bool(__fastcall*)(void*);
        return reinterpret_cast<IsPausedFn>(vtbl[g_Off.offIdlerIsPausedVf / 8])(idler);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void SafeSetGamePaused(bool pause) {
    if (!g_ppInGameIdler || !g_Off.contractTimeControl) return;
    __try {
        void* idler = *g_ppInGameIdler;
        if (!idler) return;
        void** vtbl = *reinterpret_cast<void***>(idler);
        if (!vtbl || (g_InGameIdlerVtbl && vtbl != g_InGameIdlerVtbl)) return;
        // Empty MSVC std::string (SSO buf=0, size=0, cap=15) via engine_core::eng::abi::MsvcString
        eng::abi::MsvcString emptyStr{};
        emptyStr.cap = 15;
        using SetPausedFn = void(__fastcall*)(void*, bool, const void*);
        reinterpret_cast<SetPausedFn>(vtbl[g_Off.offIdlerSetPausedVf / 8])(idler, pause, &emptyStr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static int SafeReadGameSpeed() {
    if (!g_ppGameState || !g_Off.contractTimeControl) return 3;
    __try {
        auto* gs = reinterpret_cast<uint8_t*>(*g_ppGameState);
        if (!gs) return 3;
        int32_t raw = *reinterpret_cast<int32_t*>(gs + g_Off.offGsSpeed);
        if (raw < 0) raw = 0;
        if (raw > 4) raw = 4;
        return raw + 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 3;
    }
}

static void SafeSetGameSpeed(int speed1to5) {
    if (!g_ppGameState || !g_FnSetGameSpeed || !g_Off.contractTimeControl) return;
    int clamped = (speed1to5 < 1) ? 1 : ((speed1to5 > 5) ? 5 : speed1to5);
    __try {
        void* gs = *g_ppGameState;
        if (!gs) return;
        g_FnSetGameSpeed(gs, clamped - 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void ApplyPureWatchMode(bool enable) {
    g_PureWatchMode.store(enable, std::memory_order_relaxed);
    // When our map-only CGui::RenderRecursive hook is active, keep g_pbNoGui = 0 so
    // mapicons_container (scaled unit counters & battle bubbles) stays 100% visible
    // while ALL vanilla HUD & Mod Scripted GUIs are hidden! Only fall back to g_pbNoGui if unavailable.
    bool useMapOnlyRender = g_DetourGuiRenderRec.installed && g_Off.contractMapIconScale;
    if (g_pbNoGui) {
        *g_pbNoGui = (enable && !useMapOnlyRender) ? 1 : 0;
    }
    // Auto-enter Observer Mode when starting Pure Watch Mode from Player Mode (so AI runs the country
    // and no events pause/interrupt watching), and restore Player control cleanly on exit!
    if (enable) {
        int32_t pTag = 0, oTag = 0;
        if (g_Off.contractObserveSwitch && SafeReadGameStateTags(pTag, oTag) && pTag > 0) {
            g_LastPlayerTagBeforeObs.store(pTag, std::memory_order_relaxed);
            if (SafeExecuteObserverToggle(0, pTag)) {
                g_PureWatchAutoObservedTag = pTag;
                if (g_pbShowEvents && !g_Config.allowEventsInObserver.load(std::memory_order_relaxed)) {
                    *g_pbShowEvents = 0;
                }
                Log("Pure Watch Mode auto-switched Player (#%d) -> Observer.", pTag);
            }
        } else {
            g_PureWatchAutoObservedTag = 0;
        }
    } else if (g_PureWatchAutoObservedTag > 0) {
        int32_t restoreTag = g_PureWatchAutoObservedTag;
        g_PureWatchAutoObservedTag = 0;
        if (IsInActualMatch() && g_Off.contractObserveSwitch) {
            int32_t pTag = 0, oTag = 0;
            if (SafeReadGameStateTags(pTag, oTag) && pTag <= 0) {
                if (SafeExecuteObserverToggle(restoreTag, 0)) {
                    if (g_pbShowEvents) *g_pbShowEvents = 1;
                    Log("Pure Watch Mode exited -> restored Player (#%d) & g_bShowEvents=1.", restoreTag);
                }
            }
        }
    }
    // Auto-disable Fog of War in Pure Watch Mode so all armies, 兵牌 & battles across the globe
    // are immediately visible (instead of '?' fog bubbles), restoring previous FOW state on exit!
    if (g_pbFow) {
        if (enable) {
            if (!g_HasSavedFowBeforePureWatch) {
                g_SavedFowBeforePureWatch = (*g_pbFow != 0);
                g_HasSavedFowBeforePureWatch = true;
            }
            if (*g_pbFow != 0) {
                *g_pbFow = 0;
                SafeRefreshFowMap();
            }
        } else if (g_HasSavedFowBeforePureWatch) {
            uint8_t restoreVal = g_SavedFowBeforePureWatch ? 1 : 0;
            g_HasSavedFowBeforePureWatch = false;
            if (*g_pbFow != restoreVal) {
                *g_pbFow = restoreVal;
                SafeRefreshFowMap();
            }
        }
    }
    if (g_Off.contractUnitBoost) {
        if (!g_SavedOrigUnitFloats) {
            for (int i = 0; i < kNumUnitFloatDefines; ++i) {
                if (g_pUnitFloats[i]) g_OrigUnitFloats[i] = *g_pUnitFloats[i];
            }
            g_SavedOrigUnitFloats = true;
        }
        // Indices: 0=UNITS_ICONS_DISTANCE_CUTOFF, 1=UNITS_DISTANCE_CUTOFF, 2=UNIT_ARROW_DISTANCE_CUTOFF,
        // 3..6 = MAP_ICONS_*_GROUP_CAM_DISTANCE, 7=LAND_COMBAT_DISTANCE_CUTOFF, 8=NAVAL_COMBAT_DISTANCE_CUTOFF
        static const float kMult[kNumUnitFloatDefines] = { 3.5f, 3.5f, 3.5f, 2.8f, 2.8f, 2.8f, 2.8f, 3.5f, 3.5f };
        for (int i = 0; i < kNumUnitFloatDefines; ++i) {
            if (!g_pUnitFloats[i]) continue;
            *g_pUnitFloats[i] = enable ? (g_OrigUnitFloats[i] * kMult[i]) : g_OrigUnitFloats[i];
        }
    }
    Log("Pure Watch Mode -> %d (mapOnly=%d fow=%d unitBoost=%d counterScale=%d%%)",
        (int)enable, (int)useMapOnlyRender, g_pbFow ? (int)(*g_pbFow) : -1,
        (int)g_Off.contractUnitBoost, GetEffectiveUnitCounterScalePct());
}

// ============================================================================
// True Unit Counter (兵牌) Scaling & Map-Only Pure Watch Renderer
// NOTE: Do NOT touch CGuiNode::+0x144! Clausewitz natively sets +0x144=1 on
// CContainerWindow/CGridBox/CInstantTextObject and +0x144=0 on CSprite so that
// CGuiNode::PrepareRender automatically cancels CSprite's (-W/2,+H/2) origin
// and keeps sprites + division count numbers pixel-locked on the province!
// ============================================================================
static uint8_t* SafeGetMapIconsContainerNode() {
    if (!g_ppMapIconManager || !g_Off.contractMapIconScale) return nullptr;
    __try {
        auto* pMgr = reinterpret_cast<uint8_t*>(*g_ppMapIconManager);
        if (!pMgr) return nullptr;
        void* pCont = *reinterpret_cast<void**>(pMgr + g_Off.offMapIconsContainer);
        if (!pCont) return nullptr;
        void** vtbl = *reinterpret_cast<void***>(pCont);
        if (!vtbl) return nullptr;
        using GetNodeFn = uint8_t*(__fastcall*)(void*);
        return reinterpret_cast<GetNodeFn>(vtbl[26])(pCont);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static void SafeApplyUnitCounterScales(float targetScale, bool forceRestore) {
    if (!g_ppMapIconManager || !g_Off.contractMapIconScale) return;
    bool customScale = (std::fabs(targetScale - 1.0f) > 0.01f);
    if (!customScale && !forceRestore) return;

    __try {
        auto* pMgr = reinterpret_cast<uint8_t*>(*g_ppMapIconManager);
        if (!pMgr) return;
        uint8_t* pBuckets = pMgr + g_Off.offMapIconBuckets;
        using GetNodeFn = uint8_t*(__fastcall*)(void*);
        for (uint32_t b = 0; b < g_Off.mapIconBucketCount; ++b) {
            uint8_t* bucket = pBuckets + static_cast<size_t>(b) * 0x18;
            int32_t count = *reinterpret_cast<int32_t*>(bucket + 0x0C);
            if (count <= 0 || count > 8192) continue;
            auto** items = *reinterpret_cast<uint8_t***>(bucket);
            if (!items) continue;

            // Check first non-null icon's vtable to identify Unit Counter / Combat buckets in O(1)
            void** firstVt = nullptr;
            for (int32_t i = 0; i < count; ++i) {
                if (items[i]) { firstVt = *reinterpret_cast<void***>(items[i]); break; }
            }
            if (!firstVt) continue;
            bool isUnitBucket = (firstVt == g_VtUnitsStack || firstVt == g_VtUnitsStackGroup);
            bool isCombatBucket = (g_VtLandCombat && firstVt == g_VtLandCombat) ||
                                  (g_VtNavalCombat && firstVt == g_VtNavalCombat);
            if (!isUnitBucket && !isCombatBucket) continue;

            // Shrink/enlarge unit counters as selected, while keeping combat bubbles crisp (>=1.0x)
            // so land & naval battles ALWAYS pop out clearly even when 兵牌 are shrunk to 0.6x!
            float bucketScale = 1.0f;
            if (customScale) {
                if (isUnitBucket) {
                    bucketScale = targetScale;
                } else {
                    bucketScale = (targetScale > 1.0f) ? (1.0f + (targetScale - 1.0f) * 0.6f) : 1.0f;
                }
            }

            for (int32_t i = 0; i < count; ++i) {
                uint8_t* pIcon = items[i];
                if (!pIcon) continue;
                void* pWin = *reinterpret_cast<void**>(pIcon + 0x10);
                if (!pWin) continue;
                void** winVtbl = *reinterpret_cast<void***>(pWin);
                if (!winVtbl) continue;
                uint8_t* pNode = reinterpret_cast<GetNodeFn>(winVtbl[26])(pWin);
                if (!pNode) continue;

                float* pScale = reinterpret_cast<float*>(pNode + g_Off.offNodeScale);
                if (std::fabs(*pScale - bucketScale) > 0.001f) {
                    *pScale = bucketScale;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static void __fastcall Hook_CGui_RenderRecursive(
    void* pGui, void* pPos, void* pRoot, void* pClip,
    void* pBatch, void* pHit1, void* pHit2, float scale)
{
    static thread_local int t_RenderDepth = 0;
    auto orig = reinterpret_cast<GuiRenderRecursiveFn>(g_DetourGuiRenderRec.trampoline);

    bool pureWatch = g_PureWatchMode.load(std::memory_order_relaxed);
    if (t_RenderDepth > 0 || (!pureWatch && !g_UnitScaleWasActive)) {
        orig(pGui, pPos, pRoot, pClip, pBatch, pHit1, pHit2, scale);
        return;
    }

    struct DepthGuard {
        DepthGuard() { ++t_RenderDepth; }
        ~DepthGuard() { --t_RenderDepth; }
    } depthGuard;

    if (!IsInActualMatch()) {
        // Exited to Main Menu / Lobby while Pure Watch or custom unit scale was active -> auto-cleanup!
        if (pureWatch) {
            ApplyPureWatchMode(false);
        }
        g_UnitScaleWasActive = false;
        g_FrameIsObserver.store(false, std::memory_order_relaxed);
        g_FrameObsTag.store(0, std::memory_order_relaxed);
        g_LastPlayerTagBeforeObs.store(0, std::memory_order_relaxed);
        if (GetCurrentThreadId() == g_MainThreadId.load(std::memory_order_relaxed)) {
            g_WinPtrCache.clear();
        }
        orig(pGui, pPos, pRoot, pClip, pBatch, pHit1, pHit2, scale);
        return;
    }

    void* effectiveRoot = pRoot;
    if (pGui && g_Off.contractMapIconScale) {
        if (pRoot == (reinterpret_cast<uint8_t*>(pGui) + g_Off.offGuiMainRoot)) {
            int effPct = GetEffectiveUnitCounterScalePct();
            float targetScale = static_cast<float>(effPct) / 100.0f;
            if (std::fabs(targetScale - 1.0f) > 0.01f) {
                SafeApplyUnitCounterScales(targetScale, false);
                g_UnitScaleWasActive = true;
            } else if (g_UnitScaleWasActive) {
                SafeApplyUnitCounterScales(1.0f, true);
                g_UnitScaleWasActive = false;
            }

            if (pureWatch) {
                if (uint8_t* pMapIconsNode = SafeGetMapIconsContainerNode()) {
                    effectiveRoot = pMapIconsNode;
                }
            }
        } else if (pureWatch) {
            // Suppress CGui::RenderTop (floating sea-zone / hover tooltips) during Pure Watch cinema view
            return;
        }
    }

    orig(pGui, pPos, effectiveRoot, pClip, pBatch, pHit1, pHit2, scale);
}

static void DecodeParadoxDate(int32_t rawHours, int& y, int& m, int& d) {
    if (rawHours <= 0) { y = 1936; m = 1; d = 1; return; }
    int totalDays = rawHours / 24;
    y = (totalDays / 365) - 5000;
    int dayOfYear = totalDays % 365;
    static const int kMonthDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    m = 1;
    for (int i = 0; i < 12; ++i) {
        if (dayOfYear < kMonthDays[i]) {
            m = i + 1;
            d = dayOfYear + 1;
            return;
        }
        dayOfYear -= kMonthDays[i];
    }
    m = 12; d = 31;
}

static int SafeCollectWarStatsPod(int32_t& outDateRaw, int64_t& outTotalCas, int& outWarring,
                                  void** outTopCountries, int64_t* outTopCas, int maxTop) {
    outDateRaw = 0;
    outTotalCas = 0;
    outWarring = 0;
    int topCnt = 0;
    if (!g_ppGameState || !g_Off.contractWarStats) return 0;
    __try {
        auto* gs = reinterpret_cast<uint8_t*>(*g_ppGameState);
        if (!gs) return 0;
        if (g_Off.gsCurrentDate > 0) {
            outDateRaw = *reinterpret_cast<int32_t*>(gs + g_Off.gsCurrentDate);
        }
        auto** countries = *reinterpret_cast<uint8_t***>(gs + g_Off.gsCountriesArr);
        int32_t count = *reinterpret_cast<int32_t*>(gs + g_Off.gsCountriesArr + 0x0C);
        if (!countries || count <= 0 || count > 2048) return 0;

        for (int32_t i = 0; i < count; ++i) {
            uint8_t* pCountry = countries[i];
            if (!pCountry) continue;
            void* pDip = *reinterpret_cast<void**>(pCountry + g_Off.countryDiplomacy);
            if (!pDip) continue;
            int64_t cas = g_FnDipGetCasualties(pDip);
            if (cas <= 0 || cas > 500000000LL) continue; // sanity guard
            outTotalCas += cas;
            ++outWarring;

            if (topCnt < maxTop) {
                outTopCountries[topCnt] = pCountry;
                outTopCas[topCnt] = cas;
                ++topCnt;
            } else {
                int minIdx = 0;
                for (int k = 1; k < topCnt; ++k) {
                    if (outTopCas[k] < outTopCas[minIdx]) minIdx = k;
                }
                if (cas > outTopCas[minIdx]) {
                    outTopCountries[minIdx] = pCountry;
                    outTopCas[minIdx] = cas;
                }
            }
        }
        return topCnt;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void RefreshWarWatchStatsOnMainThread() {
    if (!g_PureWatchMode.load(std::memory_order_relaxed) || !g_Off.contractWarStats) return;
    uint64_t now = GetTickCount64();
    if (now - g_LastWarScanMs < 1000) return;
    g_LastWarScanMs = now;

    int32_t rawDate = 0;
    int64_t totalCas = 0;
    int warring = 0;
    void* topPtrs[16] = {};
    int64_t topCas[16] = {};
    int topCnt = SafeCollectWarStatsPod(rawDate, totalCas, warring, topPtrs, topCas, 16);

    WarWatchSnapshot snap;
    snap.valid = true;
    DecodeParadoxDate(rawDate, snap.year, snap.month, snap.day);
    snap.totalCasualties = totalCas;
    snap.warringNations = warring;

    for (int i = 0; i < topCnt; ++i) {
        char nameBuf[128] = {};
        size_t len = 0;
        if (SafeReadCStringBytes(reinterpret_cast<uint8_t*>(topPtrs[i]) + 0x10, nameBuf, sizeof(nameBuf), &len)) {
            snap.topNations.push_back({ std::string(nameBuf, len), topCas[i] });
        }
    }
    std::sort(snap.topNations.begin(), snap.topNations.end(),
        [](const NationCasualtyEntry& a, const NationCasualtyEntry& b) { return a.casualties > b.casualties; });

    std::lock_guard<std::mutex> lk(g_WarWatchMutex);
    g_WarWatchSnap = std::move(snap);
}

static void ProcessPendingMainThreadFlags() {
    uint32_t mask = g_PendingFlagMask.exchange(0, std::memory_order_relaxed);
    int reqSpeed = g_PendingSetSpeed.exchange(0, std::memory_order_relaxed);
    if (mask == 0 && reqSpeed == 0) return;

    auto flip = [](volatile uint8_t* p, const char* name) {
        if (!p) return;
        *p = (*p) ? 0 : 1;
        Log("Toggled %s -> %u", name, (unsigned)*p);
    };

    if (mask & (1u << (int)EngineFlagAction::ToggleHumanAi)) flip(g_pbHumanAI, "human_ai");
    if (mask & (1u << (int)EngineFlagAction::ToggleFow)) {
        flip(g_pbFow, "fow");
        SafeRefreshFowMap();
    }
    if (mask & (1u << (int)EngineFlagAction::TogglePause)) {
        bool nowPaused = SafeIsGamePaused();
        SafeSetGamePaused(!nowPaused);
    }
    if (reqSpeed >= 1 && reqSpeed <= 5) {
        SafeSetGameSpeed(reqSpeed);
    }
    if (mask & (1u << (int)EngineFlagAction::ExitPureWatchMode)) {
        if (g_PureWatchMode.load(std::memory_order_relaxed)) {
            ApplyPureWatchMode(false);
        }
    } else if (mask & (1u << (int)EngineFlagAction::EnterPureWatchMode)) {
        if (!g_PureWatchMode.load(std::memory_order_relaxed)) {
            ApplyPureWatchMode(true);
            g_LastWarScanMs = 0; // force immediate war stats refresh
        }
    }
    if (mask & (1u << (int)EngineFlagAction::ToggleObserverMode)) {
        int32_t pTag = 0, oTag = 0;
        if (SafeReadGameStateTags(pTag, oTag)) {
            if (pTag > 0) {
                g_LastPlayerTagBeforeObs.store(pTag, std::memory_order_relaxed);
                if (SafeExecuteObserverToggle(0, pTag)) {
                    if (g_pbShowEvents && !g_Config.allowEventsInObserver.load()) {
                        *g_pbShowEvents = 0;
                    }
                    Log("Switched Player (#%d) -> Observer mode cleanly.", pTag);
                }
            } else {
                int32_t target = (oTag > 0) ? oTag : g_LastPlayerTagBeforeObs.load(std::memory_order_relaxed);
                if (target > 0 && SafeExecuteObserverToggle(target, 0)) {
                    if (g_pbShowEvents) *g_pbShowEvents = 1;
                    Log("Switched Observer -> Player (#%d) and restored g_bShowEvents=1.", target);
                }
            }
        }
    }
}

static void __fastcall Hook_CScriptedWindowManager_Update(void* pMgr) {
    g_MainThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
    uint64_t nowMs = GetTickCount64();
    g_LastInGameTickMs.store(nowMs, std::memory_order_relaxed);
    ProcessPendingMainThreadFlags();
    RefreshWarWatchStatsOnMainThread();

    int32_t playerTag = 0, obsTag = 0;
    bool hasGs = SafeReadGameStateTags(playerTag, obsTag);
    bool isObserver = hasGs && (playerTag <= 0);
    if (hasGs && playerTag > 0) {
        g_LastPlayerTagBeforeObs.store(playerTag, std::memory_order_relaxed);
    }

    // Hoist per-frame scalars once so CScriptedWindow::Update & CIsAITrigger::Eval skip redundant reads!
    g_FrameIsObserver.store(isObserver, std::memory_order_relaxed);
    g_FrameObsTag.store(obsTag, std::memory_order_relaxed);
    g_FrameWithinGrace = g_Config.allowManualClickOpen.load(std::memory_order_relaxed) &&
        (nowMs - g_LastUserSguiClickMs.load(std::memory_order_relaxed) <= 2500ULL);

    // Clear temporary manual-open flags when observed country changes
    if (obsTag != g_LastObservedTagForManual) {
        g_LastObservedTagForManual = obsTag;
        ClearUserOpenedWindows();
    }

    // Auto-disable FOW when entering observer mode (if user opted in via INI)
    if (isObserver && !g_WasInObserverLastFrame && g_Config.autoDisableFowInObserver.load()) {
        if (g_pbFow && *g_pbFow != 0) {
            *g_pbFow = 0;
            SafeRefreshFowMap();
            Log("Auto-disabled FOW on entering observer mode.");
        }
    }
    g_WasInObserverLastFrame = isObserver;

    // Auto-fix vanilla Play-as-Observed bug & optional AllowEventsInObserver
    if (g_pbShowEvents && hasGs) {
        if (playerTag > 0 && g_Config.autoFixPlayAsObservedEvents.load() && *g_pbShowEvents == 0) {
            *g_pbShowEvents = 1;
            Log("Auto-fixed g_bShowEvents 0 -> 1 after taking control of Tag #%d.", playerTag);
        } else if (isObserver && g_Config.allowEventsInObserver.load() && *g_pbShowEvents == 0) {
            *g_pbShowEvents = 1;
        }
    }

    auto orig = reinterpret_cast<ScriptedWinMgrUpdateFn>(g_VtMgrUpdate.origFn);
    orig(pMgr);

    g_PendingForceRefresh.store(false, std::memory_order_relaxed);
}

static bool SafeReadIsAiTriggerParams(void* pTrigger, void* pScope, int32_t& outScopeTag, uint8_t& outExpected) {
    __try {
        if (!pTrigger || !pScope) return false;
        outScopeTag = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(pScope) + 8);
        outExpected = *(reinterpret_cast<uint8_t*>(pTrigger) + g_Off.isAiExpected);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool __fastcall Hook_CIsAITrigger_Eval(void* pTrigger, void* pScope) {
    if (g_SpoofObservedHumanDepth > 0 && g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed)) {
        int32_t obsTag = g_FrameObsTag.load(std::memory_order_relaxed);
        if (g_FrameIsObserver.load(std::memory_order_relaxed) && obsTag > 0) {
            int32_t scopeTag = 0;
            uint8_t expected = 0;
            if (SafeReadIsAiTriggerParams(pTrigger, pScope, scopeTag, expected) && scopeTag == obsTag) {
                return (expected == 0);
            }
        }
    }
    auto orig = reinterpret_cast<IsAiTriggerEvalFn>(g_VtIsAiEval.origFn);
    return orig(pTrigger, pScope);
}

static void __fastcall Hook_CScriptedWindow_OnButtonClick(void* pWin, void* pBtnNameStr) {
    // Mark manual user click timestamp so newly opened mechanic windows get a 2.5s grace pass!
    g_LastUserSguiClickMs.store(GetTickCount64(), std::memory_order_relaxed);
    ScopedSpoofHuman guard(g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
    auto orig = reinterpret_cast<ScriptedWinClickFn>(g_DetourWinClick.trampoline);
    orig(pWin, pBtnNameStr);
}

template <HookEngine::VTableHook* H>
static uint64_t __fastcall Hook_UiViewSpoofWrapper(void* pThis, uint64_t a2, uint64_t a3, uint64_t a4) {
    ScopedSpoofHuman guard(g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
    auto orig = reinterpret_cast<GenericVFuncFn>(H->origFn);
    return orig(pThis, a2, a3, a4);
}

template <HookEngine::VTableHook* H>
static uint64_t __fastcall Hook_ForcedCmdSpoofWrapper(void* pCmd, uint64_t a2, uint64_t a3, uint64_t a4) {
    bool isForced = IsWithinForcedObserverCmdWindow();
    ScopedSpoofHuman guard(isForced && g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
    auto orig = reinterpret_cast<GenericVFuncFn>(H->origFn);
    return orig(pCmd, a2, a3, a4);
}

static bool EvaluateShouldSuppress(WinCategory cat, bool isObserver, bool userOpened) {
    bool smartActive = !g_Config.smartFilterOnlyInObserver.load(std::memory_order_relaxed) || isObserver;
    if (!smartActive) return false;

    if (cat == WinCategory::EmbeddedHud) {
        return !g_Config.preserveEmbeddedHud.load(std::memory_order_relaxed);
    }
    if (cat == WinCategory::MiscPopup) {
        return g_Config.blockMiscPopups.load(std::memory_order_relaxed);
    }
    if (cat == WinCategory::SuperEvent) {
        return g_Config.blockSuperEvents.load(std::memory_order_relaxed);
    }
    if (userOpened && g_Config.allowManualClickOpen.load(std::memory_order_relaxed)) {
        return false;
    }
    return g_Config.blockIndependentPanels.load(std::memory_order_relaxed);
}

static void __fastcall Hook_CScriptedWindow_Update(void* pWin, bool forceUpdate) {
    bool isObserver = g_FrameIsObserver.load(std::memory_order_relaxed);
    bool withinManualGrace = g_FrameWithinGrace;
    uint32_t curEpoch = g_UserOpenEpoch.load(std::memory_order_relaxed);

    // O(1) Main-Thread pointer cache: zero string copies, zero heap allocs, zero locks on steady frames!
    void* tmplPtr = SafeReadTemplatePtr(pWin);
    if (g_WinPtrCache.size() > 2048) g_WinPtrCache.clear();
    auto& meta = g_WinPtrCache[pWin];
    if (meta.tmplPtr != tmplPtr || !meta.hasName) {
        meta.tmplPtr = tmplPtr;
        char nameBuf[260];
        size_t nameLen = 0;
        if (SafeCopyTemplateNameBytes(pWin, nameBuf, sizeof(nameBuf), &nameLen)) {
            meta.category = ClassifyWindow(nameBuf, nameLen, SafeHasParentWindow(pWin));
            meta.hasName = true;
        } else {
            meta.category = WinCategory::IndependentPanel;
            meta.hasName = false;
        }
        meta.isVisible = false;
        meta.suppressed = false;
        meta.userOpened = false;
        meta.userOpenEpoch = curEpoch;
    }

    if (meta.userOpenEpoch != curEpoch) {
        meta.userOpened = false;
        meta.userOpenEpoch = curEpoch;
    }

    bool prevSuppressed = meta.suppressed;
    bool prevVisible = meta.isVisible;

    bool effectiveUserOpened = meta.userOpened;
    if (withinManualGrace && !prevVisible && meta.category == WinCategory::IndependentPanel) {
        effectiveUserOpened = true;
    }

    bool shouldSuppress = meta.hasName && EvaluateShouldSuppress(meta.category, isObserver, effectiveUserOpened);
    bool needForce = forceUpdate || g_PendingForceRefresh.load(std::memory_order_relaxed) || (prevSuppressed && !shouldSuppress);

    if (shouldSuppress) {
        SafeHideGuiWindow(pWin);
        meta.suppressed = true;
        meta.isVisible = false;
        meta.userOpened = false;
        return;
    }

    {
        ScopedSpoofHuman guard(g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
        auto orig = reinterpret_cast<ScriptedWinUpdateFn>(g_DetourWinUpdate.trampoline);
        orig(pWin, needForce);
    }
    meta.suppressed = false;

    // Only pay SEH visibility read when tracking manual-open grace for blocked IndependentPanels
    if (meta.hasName && meta.category == WinCategory::IndependentPanel &&
        g_Config.blockIndependentPanels.load(std::memory_order_relaxed)) {
        bool destroyed = false, vis = false;
        SafeGetGuiWindowVisibility(pWin, destroyed, vis);
        bool liveVis = (!destroyed && vis);
        if (liveVis && !prevVisible && withinManualGrace) {
            meta.userOpened = true;
        } else if (!liveVis) {
            meta.userOpened = false;
        }
        meta.isVisible = liveVis;
    }
}

static bool __fastcall Hook_CSession_PostCommand(void* pSession, void* pCmd, bool bForce) {
    bool effectiveForce = bForce;
    if (!effectiveForce && g_Off.contractPostCmd && g_Config.unlockObserverCommands.load(std::memory_order_relaxed) && pSession) {
        __try {
            auto* sess = reinterpret_cast<uint8_t*>(pSession);
            uint8_t canPost = sess[g_Off.sessCanPostCmd];
            if (canPost == 0) {
                int32_t playerTag = 0, obsTag = 0;
                if (SafeReadGameStateTags(playerTag, obsTag) && playerTag <= 0) {
                    effectiveForce = true;
                    NoteForcedObserverCmd();
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }

    auto orig = reinterpret_cast<SessionPostCommandFn>(g_DetourPostCmd.trampoline);
    return orig(pSession, pCmd, effectiveForce);
}

// Helper: resolve global byte flag via console string XREF
static volatile uint8_t* ResolveFlagNearString(HMODULE hExe, const char* str, const char* pat,
                                               int dispOff, int insnLen, bool searchBefore, size_t maxDist = 0x60) {
    uint8_t* xref = HookEngine::FindStringLeaXref(hExe, str);
    if (!xref) return nullptr;
    uint8_t* start = searchBefore ? (xref - maxDist) : xref;
    if (uint8_t* hit = HookEngine::ScanPatternRange(start, maxDist, pat)) {
        return HookEngine::ResolveRipRelative(hit, dispOff, insnLen);
    }
    return nullptr;
}

// ============================================================================
// 0-RVA Anchor-Verified Disk Signature Cache (powered by sig_engine::RvaDiskCache V4)
// SHA-256 PE header fingerprint + CRC32 + live prologue byte anchors (<0.2ms warm boot)
// ============================================================================
enum CacheRvaSlot : uint32_t {
    kRvaMgrVtbl = 0,
    kRvaWinUpdate,
    kRvaWinClick,
    kRvaPostCmd,
    kRvaGuiRenderRec,
    kRvaIsAiVtbl,
    kRvaInGameIdlerVtbl,
    kRvaVtFocusView,
    kRvaVtFocusInfo,
    kRvaVtDecView,
    kRvaVtCmdSgui,
    kRvaVtCmdFocus,
    kRvaVtCmdDec,
    kRvaVtCmdTDec,
    kRvaVtUnitsStack,
    kRvaVtUnitsStackGroup,
    kRvaVtLandCombat,
    kRvaVtNavalCombat,
    kRvaHumanAi,
    kRvaShowEvents,
    kRvaFow,
    kRvaNoGui,
    kRvaGameState,
    kRvaInGameIdler,
    kRvaMapIconManager,
    kRvaChangePlayerCtor,
    kRvaChangePlayerIsValid,
    kRvaChangePlayerExec,
    kRvaDipGetCasualties,
    kRvaSetGameSpeed,
    kRvaUnitFloat0,
    kRvaCount = kRvaUnitFloat0 + kNumUnitFloatDefines
};

enum CacheOffSlot : uint32_t {
    kOffGsPlayerTag = 0,
    kOffGsObservedTag,
    kOffSessCanPostCmd,
    kOffWinTemplatePtr,
    kOffWinGuiPtr,
    kOffWinParentPtr,
    kOffWinIsVisible,
    kOffGuiSubObj,
    kOffGuiFlags,
    kOffGuiHideVfuncOff,
    kOffIsAiExpected,
    kOffIdlerRefreshFowVf,
    kOffCountryDiplomacy,
    kOffGsCountriesArr,
    kOffGsCurrentDate,
    kOffMapIconsContainer,
    kOffMapIconBuckets,
    kOffMapIconBucketCount,
    kOffGuiMainRoot,
    kOffNodeScale,
    kOffIdlerIsPausedVf,
    kOffIdlerSetPausedVf,
    kOffGsSpeed,
    kOffCount
};

static uint64_t GetSigTableHash() {
    static constexpr char kSchemaTag[] = "HOI4-Observer-Plus-v1.0-sig_engine-rva39-off23";
    return sig_engine::Fnv1a64(kSchemaTag, sizeof(kSchemaTag) - 1u);
}

static void TryAppendByteAnchor(const sig_engine::PeView& pe,
                                uint32_t fnRva,
                                std::vector<sig_engine::CacheAnchorCheck>& anchors) {
    if (!fnRva || !pe.IsTextRva(fnRva, 16u)) return;
    const uint8_t* ptr = pe.RvaToPtr(fnRva, 16u);
    if (!ptr) return;
    // Skip functions already patched by another plugin (e.g. hoi4_perf_accel.dll E9/FF hook)
    if (ptr[0] == 0xE9u || ptr[0] == 0xFFu) return;
    sig_engine::CacheAnchorCheck a{};
    a.rva = fnRva;
    a.len = 16u;
    std::memcpy(a.bytes, ptr, 16u);
    anchors.push_back(a);
}

static float* ResolveGraphicsFloatDefine(HMODULE hExe, const char* defineName) {
    uint8_t* xref = HookEngine::FindStringLeaXref(hExe, defineName);
    if (!xref) return nullptr;
    // Standard Paradox NDefines float loader: 4C 8D 05 [float_global] 48 8D 15 [defineName]
    uint8_t* prev = xref - 7;
    if (prev[0] == 0x4C && prev[1] == 0x8D && prev[2] == 0x05) {
        return reinterpret_cast<float*>(HookEngine::ResolveRipRelative(prev, 3, 7));
    }
    return nullptr;
}

static void EvaluateContracts() {
    g_Off.contractGameState  = (g_ppGameState != nullptr) &&
                               (g_Off.gsPlayerTag > 0 && g_Off.gsPlayerTag < 0x4000) &&
                               (g_Off.gsObservedTag == g_Off.gsPlayerTag + 4);
    g_Off.contractWinStruct  = (g_Off.winTemplatePtr > 0 && g_Off.winTemplatePtr < 0x1000) &&
                               (g_Off.winGuiPtr > 0 && g_Off.winGuiPtr < 0x1000) &&
                               (g_Off.winIsVisible > 0 && g_Off.winIsVisible < 0x4000) &&
                               (g_Off.guiSubObj > 0 && g_Off.guiSubObj < 0x400) &&
                               (g_Off.guiFlags > 0 && g_Off.guiFlags < 0x400) &&
                               (g_Off.guiHideVfuncOff > 0 && g_Off.guiHideVfuncOff < 0x400 && (g_Off.guiHideVfuncOff & 7) == 0);
    g_Off.contractWinParent  = (g_Off.winParentPtr > 0 && g_Off.winParentPtr < 0x1000);
    g_Off.contractPostCmd    = (g_Off.sessCanPostCmd > 0 && g_Off.sessCanPostCmd < 0x4000) && g_Off.contractGameState;
    g_Off.contractIsAi       = (g_Off.isAiExpected > 0 && g_Off.isAiExpected < 0x200) && g_Off.contractGameState;
    g_Off.contractFowRefresh = (g_ppInGameIdler != nullptr) &&
                               (g_Off.idlerRefreshFowVf > 0 && g_Off.idlerRefreshFowVf < 0x1000 && (g_Off.idlerRefreshFowVf & 7) == 0);
    g_Off.contractObserveSwitch = (g_FnChangePlayerCtor != nullptr && g_FnChangePlayerIsValid != nullptr &&
                                   g_FnChangePlayerExec != nullptr && g_Off.contractGameState);
    g_Off.contractWarStats   = (g_FnDipGetCasualties != nullptr && g_Off.contractGameState &&
                                g_Off.countryDiplomacy > 0 && g_Off.countryDiplomacy < 0x4000 &&
                                g_Off.gsCountriesArr > 0 && g_Off.gsCountriesArr < 0x4000);
    int okFloats = 0;
    for (int i = 0; i < kNumUnitFloatDefines; ++i) {
        if (g_pUnitFloats[i]) ++okFloats;
    }
    g_Off.contractUnitBoost = (okFloats >= 3);
    g_Off.contractMapIconScale = (g_ppMapIconManager != nullptr) &&
                                 (g_VtUnitsStack != nullptr) &&
                                 (g_Off.offMapIconsContainer > 0 && g_Off.offMapIconsContainer < 0x2000) &&
                                 (g_Off.offMapIconBuckets > 0 && g_Off.offMapIconBuckets < 0x2000) &&
                                 (g_Off.mapIconBucketCount >= 8 && g_Off.mapIconBucketCount <= 128) &&
                                 (g_Off.offGuiMainRoot > 0 && g_Off.offGuiMainRoot < 0x1000) &&
                                 (g_Off.offNodeScale > 0 && g_Off.offNodeScale < 0x400);
    g_Off.contractTimeControl  = (g_ppInGameIdler != nullptr && g_ppGameState != nullptr && g_FnSetGameSpeed != nullptr) &&
                                 (g_Off.offIdlerIsPausedVf > 0 && g_Off.offIdlerIsPausedVf < 0x1000 && (g_Off.offIdlerIsPausedVf & 7) == 0) &&
                                 (g_Off.offIdlerSetPausedVf > 0 && g_Off.offIdlerSetPausedVf < 0x1000 && (g_Off.offIdlerSetPausedVf & 7) == 0) &&
                                 (g_Off.offGsSpeed > 0 && g_Off.offGsSpeed < 0x4000);
}

bool InitHoi4Hooks() {
    LARGE_INTEGER freq = {}, t0 = {}, t1 = {};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    HMODULE hExe = GetModuleHandleW(nullptr);
    if (!HookEngine::InitHostPe(hExe)) {
        Log("ERROR: sig_engine::PeView failed to parse hoi4.exe");
        return false;
    }
    const auto& pe = HookEngine::GetHostPe();
    uint8_t* exeBase = reinterpret_cast<uint8_t*>(pe.base);
    const uint32_t exeTs = pe.timestamp;
    const uint32_t exeImgSize = pe.size_of_image;

    sig_engine::PeFingerprint peFp{};
    const bool hasFp = sig_engine::ComputePeFingerprint(pe, peFp, false, nullptr);

    auto toRva = [&](const void* p) -> uint32_t {
        if (!p) return 0;
        uintptr_t diff = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(exeBase);
        return (diff > 0 && diff < exeImgSize) ? static_cast<uint32_t>(diff) : 0;
    };
    auto fromRva = [&](uint32_t rva) -> uint8_t* {
        return (rva > 0 && rva < exeImgSize) ? (exeBase + rva) : nullptr;
    };

    void** mgrVtbl = nullptr;
    void** isAiVtbl = nullptr;
    void** vtFocusView = nullptr;
    void** vtFocusInfo = nullptr;
    void** vtDecView = nullptr;
    void** vtCmdSgui = nullptr;
    void** vtCmdFocus = nullptr;
    void** vtCmdDec = nullptr;
    void** vtCmdTDec = nullptr;
    uint8_t* pMgrUpdate = nullptr;
    uint8_t* pWinUpdate = nullptr;
    uint8_t* pWinClick  = nullptr;
    uint8_t* pPostCmd   = nullptr;
    uint8_t* pGuiRenderRec = nullptr;

    sig_engine::DiskCacheConfig cacheCfg{};
    cacheCfg.cache_dir      = g_PluginDir.c_str();
    cacheCfg.file_prefix    = L"hoi4_observe_sigs";
    cacheCfg.magic          = 0x3850424Fu; // 'OBP8'
    cacheCfg.format_version = sig_engine::RvaDiskCache::kFormatVersionV4;
    const uint64_t tableHash = GetSigTableHash();

    // Try sig_engine V4 anchor-verified disk cache first (<0.2ms startup!)
    bool loadedFromCache = false;
    std::vector<uint32_t> cachedRvas;
    std::vector<uint32_t> cachedOffs;
    if (hasFp && sig_engine::RvaDiskCache::LoadWithAnchors(
            cacheCfg, peFp, pe, tableHash, kRvaCount, kOffCount, 0u, cachedRvas, cachedOffs, nullptr)) {
        mgrVtbl             = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaMgrVtbl]));
        pWinUpdate          = fromRva(cachedRvas[kRvaWinUpdate]);
        pWinClick           = fromRva(cachedRvas[kRvaWinClick]);
        pPostCmd            = fromRva(cachedRvas[kRvaPostCmd]);
        pGuiRenderRec       = fromRva(cachedRvas[kRvaGuiRenderRec]);
        isAiVtbl            = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaIsAiVtbl]));
        g_InGameIdlerVtbl   = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaInGameIdlerVtbl]));
        vtFocusView         = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtFocusView]));
        vtFocusInfo         = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtFocusInfo]));
        vtDecView           = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtDecView]));
        vtCmdSgui           = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtCmdSgui]));
        vtCmdFocus          = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtCmdFocus]));
        vtCmdDec            = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtCmdDec]));
        vtCmdTDec           = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtCmdTDec]));
        g_VtUnitsStack      = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtUnitsStack]));
        g_VtUnitsStackGroup = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtUnitsStackGroup]));
        g_VtLandCombat      = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtLandCombat]));
        g_VtNavalCombat     = reinterpret_cast<void**>(fromRva(cachedRvas[kRvaVtNavalCombat]));

        g_pbHumanAI        = fromRva(cachedRvas[kRvaHumanAi]);
        g_pbShowEvents     = fromRva(cachedRvas[kRvaShowEvents]);
        g_pbFow            = fromRva(cachedRvas[kRvaFow]);
        g_pbNoGui          = fromRva(cachedRvas[kRvaNoGui]);
        g_ppGameState      = reinterpret_cast<void* volatile*>(fromRva(cachedRvas[kRvaGameState]));
        g_ppInGameIdler    = reinterpret_cast<void* volatile*>(fromRva(cachedRvas[kRvaInGameIdler]));
        g_ppMapIconManager = reinterpret_cast<void* volatile*>(fromRva(cachedRvas[kRvaMapIconManager]));

        g_FnChangePlayerCtor    = reinterpret_cast<ChangePlayerCtorFn>(fromRva(cachedRvas[kRvaChangePlayerCtor]));
        g_FnChangePlayerIsValid = reinterpret_cast<ChangePlayerIsValidFn>(fromRva(cachedRvas[kRvaChangePlayerIsValid]));
        g_FnChangePlayerExec    = reinterpret_cast<ChangePlayerExecFn>(fromRva(cachedRvas[kRvaChangePlayerExec]));
        g_FnDipGetCasualties    = reinterpret_cast<DipGetTotalCasualtiesFn>(fromRva(cachedRvas[kRvaDipGetCasualties]));
        g_FnSetGameSpeed        = reinterpret_cast<SetGameSpeedFn>(fromRva(cachedRvas[kRvaSetGameSpeed]));
        for (int i = 0; i < kNumUnitFloatDefines; ++i) {
            g_pUnitFloats[i] = reinterpret_cast<float*>(fromRva(cachedRvas[kRvaUnitFloat0 + i]));
        }

        g_Off.gsPlayerTag          = cachedOffs[kOffGsPlayerTag];
        g_Off.gsObservedTag        = cachedOffs[kOffGsObservedTag];
        g_Off.sessCanPostCmd       = cachedOffs[kOffSessCanPostCmd];
        g_Off.winTemplatePtr       = cachedOffs[kOffWinTemplatePtr];
        g_Off.winGuiPtr            = cachedOffs[kOffWinGuiPtr];
        g_Off.winParentPtr         = cachedOffs[kOffWinParentPtr];
        g_Off.winIsVisible         = cachedOffs[kOffWinIsVisible];
        g_Off.guiSubObj            = cachedOffs[kOffGuiSubObj];
        g_Off.guiFlags             = cachedOffs[kOffGuiFlags];
        g_Off.guiHideVfuncOff      = cachedOffs[kOffGuiHideVfuncOff];
        g_Off.isAiExpected         = cachedOffs[kOffIsAiExpected];
        g_Off.idlerRefreshFowVf    = cachedOffs[kOffIdlerRefreshFowVf];
        g_Off.countryDiplomacy     = cachedOffs[kOffCountryDiplomacy];
        g_Off.gsCountriesArr       = cachedOffs[kOffGsCountriesArr];
        g_Off.gsCurrentDate        = cachedOffs[kOffGsCurrentDate];
        g_Off.offMapIconsContainer = cachedOffs[kOffMapIconsContainer];
        g_Off.offMapIconBuckets    = cachedOffs[kOffMapIconBuckets];
        g_Off.mapIconBucketCount   = cachedOffs[kOffMapIconBucketCount];
        g_Off.offGuiMainRoot       = cachedOffs[kOffGuiMainRoot];
        g_Off.offNodeScale         = cachedOffs[kOffNodeScale];
        g_Off.offIdlerIsPausedVf   = cachedOffs[kOffIdlerIsPausedVf];
        g_Off.offIdlerSetPausedVf  = cachedOffs[kOffIdlerSetPausedVf];
        g_Off.offGsSpeed           = cachedOffs[kOffGsSpeed];
        loadedFromCache = true;
    }

    if (!loadedFromCache) {
        // Build O(1) RTTI & O(log N) Unified Code XREF indices once for fast cold scan!
        HookEngine::BuildColdScanIndices();
        if ((mgrVtbl = HookEngine::FindVTableByRtti(hExe, "CScriptedWindowManager", 0)) != nullptr) {
            pMgrUpdate = reinterpret_cast<uint8_t*>(mgrVtbl[7]);
            auto fb = HookEngine::FindFunctionBounds(hExe, pMgrUpdate);
            size_t mgrLen = (fb.start && fb.end > fb.start) ? static_cast<size_t>(fb.end - fb.start) : 0x100;

            if (uint8_t* pHideSeq = HookEngine::ScanPatternRange(pMgrUpdate, mgrLen,
                    "48 8B 89 ?? ?? ?? ?? 48 85 C9 74 ?? 48 83 C1 ?? 48 8B 01 FF 90 ?? ?? ?? ??")) {
                std::memcpy(&g_Off.winGuiPtr, pHideSeq + 3, 4);
                g_Off.guiSubObj = pHideSeq[15];
                std::memcpy(&g_Off.guiHideVfuncOff, pHideSeq + 21, 4);
            }
            if (uint8_t* pLoopCall = HookEngine::ScanPatternRange(pMgrUpdate, mgrLen, "48 8B 0C D8 E8 ?? ?? ?? ??")) {
                pWinUpdate = HookEngine::ResolveRipRelative(pLoopCall + 4, 1, 5);
            }
        }

        if (void** winSubVtbl = HookEngine::FindVTableByRtti(hExe, "CScriptedWindow", 0x28)) {
            auto* pGetName = reinterpret_cast<uint8_t*>(winSubVtbl[1]);
            if (uint8_t* pMov = HookEngine::ScanPatternRange(pGetName, 0x20, "48 8B 81 ?? ?? ?? ??")) {
                uint32_t subOff = 0;
                std::memcpy(&subOff, pMov + 3, 4);
                g_Off.winTemplatePtr = subOff + 0x28;
            }
        }
        if (pWinUpdate) {
            auto fb = HookEngine::FindFunctionBounds(hExe, pWinUpdate);
            size_t winLen = (fb.start && fb.end > fb.start) ? static_cast<size_t>(fb.end - fb.start) : 0x480;
            if (uint8_t* pParentMov = HookEngine::ScanPatternRange(pWinUpdate, 0x100, "48 8B 83 ?? ?? ?? ?? 48 85 C0 74 ?? F6 80")) {
                std::memcpy(&g_Off.winParentPtr, pParentMov + 3, 4);
            }
            if (uint8_t* pFlagTest = HookEngine::ScanPatternRange(pWinUpdate, winLen, "F6 82 ?? ?? ?? ?? 04")) {
                std::memcpy(&g_Off.guiFlags, pFlagTest + 2, 4);
            }
            if (uint8_t* pVisCmp = HookEngine::ScanPatternRange(pWinUpdate, winLen, "80 BB ?? ?? ?? ?? 00 74 ?? F6 C1 08")) {
                std::memcpy(&g_Off.winIsVisible, pVisCmp + 2, 4);
            }
        }

        if (uint8_t* pDropXref = HookEngine::FindStringLeaXref(hExe, "Dropped command: ")) {
            auto fb = HookEngine::FindFunctionBounds(hExe, pDropXref);
            if (fb.start) {
                pPostCmd = fb.start;
                size_t headLen = static_cast<size_t>(pDropXref - pPostCmd);
                if (uint8_t* pCmpCanPost = HookEngine::ScanPatternRange(pPostCmd, headLen,
                        "45 84 C0 0F 85 ?? ?? ?? ?? ?? 38 ?? ?? ?? ?? ?? 0F 85")) {
                    std::memcpy(&g_Off.sessCanPostCmd, pCmpCanPost + 12, 4);
                } else if (uint8_t* pCmpAlt = HookEngine::ScanPatternRange(pPostCmd, headLen,
                        "45 84 C0 0F 85 ?? ?? ?? ?? 38 ?? ?? ?? ?? ?? 0F 85")) {
                    std::memcpy(&g_Off.sessCanPostCmd, pCmpAlt + 11, 4);
                }
            }
        }

        if (uint8_t* pObsXref = HookEngine::FindStringLeaXref(hExe, "Already observing.")) {
            auto fb = HookEngine::FindFunctionBounds(hExe, pObsXref);
            uint8_t* scanStart = (fb.start && fb.start < pObsXref) ? fb.start : (pObsXref - 0x40);
            if (uint8_t* pGsCmp = HookEngine::ScanPatternRange(scanStart, static_cast<size_t>(pObsXref - scanStart),
                    "48 8B 05 ?? ?? ?? ?? 83 B8 ?? ?? ?? ?? 00")) {
                g_ppGameState = reinterpret_cast<void* volatile*>(HookEngine::ResolveRipRelative(pGsCmp, 3, 7));
                std::memcpy(&g_Off.gsPlayerTag, pGsCmp + 9, 4);
            }
            if (fb.end > pObsXref) {
                size_t tailLen = static_cast<size_t>(fb.end - pObsXref);
                if (uint8_t* pObsPair = HookEngine::ScanPatternRange(pObsXref, tailLen,
                        "8B 81 ?? ?? ?? ?? 85 C0 7F ?? 8B 81 ?? ?? ?? ??")) {
                    std::memcpy(&g_Off.gsPlayerTag, pObsPair + 2, 4);
                    std::memcpy(&g_Off.gsObservedTag, pObsPair + 12, 4);
                }
                if (uint8_t* pMovEvt = HookEngine::ScanPatternRange(pObsXref, tailLen, "C6 05 ?? ?? ?? ?? 00")) {
                    g_pbShowEvents = HookEngine::ResolveRipRelative(pMovEvt, 2, 7);
                }
                if (uint8_t* pChgSeq = HookEngine::ScanPatternRange(pObsXref, tailLen,
                        "48 8B D0 4C 8D 45 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? ?? 33 D2 48 8D 4D ?? E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 48 8D 4D ?? E8 ?? ?? ?? ??")) {
                    g_FnChangePlayerCtor    = reinterpret_cast<ChangePlayerCtorFn>(HookEngine::ResolveRipRelative(pChgSeq + 11, 1, 5));
                    g_FnChangePlayerIsValid = reinterpret_cast<ChangePlayerIsValidFn>(HookEngine::ResolveRipRelative(pChgSeq + 23, 1, 5));
                    g_FnChangePlayerExec    = reinterpret_cast<ChangePlayerExecFn>(HookEngine::ResolveRipRelative(pChgSeq + 40, 1, 5));
                }
            }
        }
        g_InGameIdlerVtbl = HookEngine::FindVTableByRtti(hExe, "CInGameIdler", 0);
        if (!g_pbShowEvents && g_InGameIdlerVtbl) {
            auto* pShowEvt = reinterpret_cast<uint8_t*>(g_InGameIdlerVtbl[30]);
            if (uint8_t* pCmpEvt = HookEngine::ScanPatternRange(pShowEvt, 0x40, "80 3D ?? ?? ?? ?? 00")) {
                g_pbShowEvents = HookEngine::ResolveRipRelative(pCmpEvt, 2, 7);
            }
        }

        // debug_nogui global flag via "Toggles GUI on/off" -> handler -> sete [g_bNoGui]
        if (uint8_t* pNoGuiStrXref = HookEngine::FindStringLeaXref(hExe, "Toggles GUI on/off")) {
            if (uint8_t* pLeaHandler = HookEngine::ScanPatternRange(pNoGuiStrXref, 0x30, "48 8D 05 ?? ?? ?? ??")) {
                uint8_t* pHandler = HookEngine::ResolveRipRelative(pLeaHandler, 3, 7);
                if (uint8_t* pSete = HookEngine::ScanPatternRange(pHandler, 0x50, "0F 94 05 ?? ?? ?? ??")) {
                    g_pbNoGui = HookEngine::ResolveRipRelative(pSete, 3, 7);
                }
            }
        }

        // 9 NDefines::NGraphics unit & combat visibility / zoom-distance floats (for Pure Watch Mode)
        static const char* kUnitDefineNames[kNumUnitFloatDefines] = {
            "UNITS_ICONS_DISTANCE_CUTOFF",
            "UNITS_DISTANCE_CUTOFF",
            "UNIT_ARROW_DISTANCE_CUTOFF",
            "MAP_ICONS_GROUP_CAM_DISTANCE",
            "MAP_ICONS_STATE_GROUP_CAM_DISTANCE",
            "MAP_ICONS_STRATEGIC_GROUP_CAM_DISTANCE",
            "MAP_ICONS_COARSE_COUNTRY_GROUPING_DISTANCE",
            "LAND_COMBAT_DISTANCE_CUTOFF",
            "NAVAL_COMBAT_DISTANCE_CUTOFF"
        };
        for (int i = 0; i < kNumUnitFloatDefines; ++i) {
            g_pUnitFloats[i] = ResolveGraphicsFloatDefine(hExe, kUnitDefineNames[i]);
        }

        // Live War Casualties & Date (0-RVA via CCasualtiesTrigger::vtable[23] & CWarOverView)
        if (void** casVtbl = HookEngine::FindVTableByRtti(hExe, "CCasualtiesTrigger", 0)) {
            auto* pGetVal = reinterpret_cast<uint8_t*>(casVtbl[23]);
            if (uint8_t* pSeq = HookEngine::ScanPatternRange(pGetVal, 0x30, "E8 ?? ?? ?? ?? 48 8B 88 ?? ?? ?? ?? 48 83 C4 28 E9 ?? ?? ?? ??")) {
                uint8_t* pGetCountry = HookEngine::ResolveRipRelative(pSeq, 1, 5);
                std::memcpy(&g_Off.countryDiplomacy, pSeq + 8, 4);
                g_FnDipGetCasualties = reinterpret_cast<DipGetTotalCasualtiesFn>(HookEngine::ResolveRipRelative(pSeq + 16, 1, 5));
                if (pGetCountry) {
                    if (uint8_t* pArr = HookEngine::ScanPatternRange(pGetCountry + 0xD0, 0x70, "48 63 C8 48 8B 87 ?? ?? ?? ?? 48 8B 04 C8")) {
                        std::memcpy(&g_Off.gsCountriesArr, pArr + 6, 4);
                    }
                }
            }
        }
        if (void** warVtbl = HookEngine::FindVTableByRtti(hExe, "CWarOverView", 0)) {
            auto* pBase = reinterpret_cast<uint8_t*>(warVtbl[0]);
            if (uint8_t* pDate = HookEngine::ScanPatternRange(pBase, 0x1000, "48 8B 05 ?? ?? ?? ?? 8B 88 ?? ?? ?? ?? 89 4C 24")) {
                std::memcpy(&g_Off.gsCurrentDate, pDate + 9, 4);
            }
        }

        g_pbHumanAI = ResolveFlagNearString(hExe, "Human AI is now ON", "88 05 ?? ?? ?? ??", 2, 6, true, 0x30);

        if (uint8_t* pFowXref = HookEngine::FindStringLeaXref(hExe, "Fog of War is now ON.")) {
            if (uint8_t* pMovFow = HookEngine::ScanPatternRange(pFowXref - 0x30, 0x30, "88 05 ?? ?? ?? ??")) {
                g_pbFow = HookEngine::ResolveRipRelative(pMovFow, 2, 6);
            }
            if (uint8_t* pRefresh = HookEngine::ScanPatternRange(pFowXref, 0x40, "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 ?? ?? ?? ??")) {
                g_ppInGameIdler = reinterpret_cast<void* volatile*>(HookEngine::ResolveRipRelative(pRefresh, 3, 7));
                std::memcpy(&g_Off.idlerRefreshFowVf, pRefresh + 12, 4);
            }
        }

        if ((isAiVtbl = HookEngine::FindVTableByRtti(hExe, "CIsAITrigger", 0)) != nullptr) {
            auto* pEval = reinterpret_cast<uint8_t*>(isAiVtbl[22]);
            auto fbEval = HookEngine::FindFunctionBounds(hExe, pEval);
            size_t evalLen = (fbEval.start && fbEval.end > fbEval.start)
                ? std::max<size_t>(static_cast<size_t>(fbEval.end - fbEval.start), 0x1A0) : 0x1A0;
            if (uint8_t* pExp = HookEngine::ScanPatternRange(pEval, evalLen, "0F B6 47 ?? 33 C9 3B C8 0F 94 C0")) {
                g_Off.isAiExpected = pExp[3];
            }
        }

        if (uint8_t* pRClickXref = HookEngine::FindStringLeaXref(hExe, "_right_click")) {
            if (uint8_t* pCall = HookEngine::ScanPatternRange(pRClickXref, 0x60, "48 8B CF E8 ?? ?? ?? ??")) {
                pWinClick = HookEngine::ResolveRipRelative(pCall + 3, 1, 5);
            }
        }

        vtFocusView = HookEngine::FindVTableByRtti(hExe, "CNationalFocusView", 0);
        vtFocusInfo = HookEngine::FindVTableByRtti(hExe, "CNationalFocusInfoWindow", 0x18);
        vtDecView   = HookEngine::FindVTableByRtti(hExe, "CCountryDecisionView", 0);
        vtCmdSgui   = HookEngine::FindVTableByRtti(hExe, "CExecuteScriptedWindowEffect", 0);
        vtCmdFocus  = HookEngine::FindVTableByRtti(hExe, "CSetNationalFocusCommand", 0);
        vtCmdDec    = HookEngine::FindVTableByRtti(hExe, "CSelectDecisionCommand", 0);
        vtCmdTDec   = HookEngine::FindVTableByRtti(hExe, "CSelectTargetedDecisionCommand", 0);

        // 0-RVA MapIconManager & Unit Counter Box Scaling + Map-Only Pure Watch Mode
        g_VtUnitsStack      = HookEngine::FindVTableByRtti(hExe, "CUnitsStackMapIcon", 0);
        g_VtUnitsStackGroup = HookEngine::FindVTableByRtti(hExe, "CUnitsStackMapIconGroup", 0);
        g_VtLandCombat      = HookEngine::FindVTableByRtti(hExe, "CLandCombatMapIcon", 0);
        g_VtNavalCombat     = HookEngine::FindVTableByRtti(hExe, "CNavalCombatMapIcon", 0);

        if (void** vtMapMgr = HookEngine::FindVTableByRtti(hExe, "CMapIconManagerImpl", 0)) {
            auto* pFn4 = reinterpret_cast<uint8_t*>(vtMapMgr[4]);
            if (uint8_t* pCallInit = HookEngine::ScanPatternRange(pFn4, 0x40, "E8 ?? ?? ?? ??")) {
                uint8_t* pInit = HookEngine::ResolveRipRelative(pCallInit, 1, 5);
                if (uint8_t* pStoreCont = HookEngine::ScanPatternRange(pInit, 0x90, "FF D6 48 89 83 ?? ?? ?? ??")) {
                    std::memcpy(&g_Off.offMapIconsContainer, pStoreCont + 5, 4);
                }
            }
            auto* pFn5 = reinterpret_cast<uint8_t*>(vtMapMgr[5]);
            if (uint8_t* pBucketsSeq = HookEngine::ScanPatternRange(pFn5, 0x60, "41 BC ?? ?? ?? ?? 48 8D B5 ?? ?? ?? ??")) {
                std::memcpy(&g_Off.mapIconBucketCount, pBucketsSeq + 2, 4);
                std::memcpy(&g_Off.offMapIconBuckets, pBucketsSeq + 9, 4);
            }
        }
        if (uint8_t* pMapContStrXref = HookEngine::FindStringLeaXref(hExe, "mapicons_container")) {
            auto fbCtor = HookEngine::FindFunctionBounds(hExe, pMapContStrXref);
            if (fbCtor.start) {
                uint32_t ctorRva = toRva(fbCtor.start);
                sig_engine::ForEachCallTo(pe, ctorRva, [&](uint32_t callRva) -> bool {
                    uint8_t* callSite = fromRva(callRva);
                    if (callSite) {
                        if (uint8_t* pMov = HookEngine::ScanPatternRange(callSite + 5, 16, "48 89 05 ?? ?? ?? ??")) {
                            g_ppMapIconManager = reinterpret_cast<void* volatile*>(HookEngine::ResolveRipRelative(pMov, 3, 7));
                            return false;
                        }
                    }
                    return true;
                });
            }
        }

        // 0-RVA CGui::Render -> CGui::RenderRecursive -> CGuiNode::PrepareRender scale offset
        if (g_pbNoGui) {
            uint8_t* pGuiRender = nullptr;
            uint32_t noGuiRva = toRva((const void*)g_pbNoGui);
            sig_engine::ForEachDataXrefTo(pe, noGuiRva, [&](uint32_t insnRva, uint8_t) -> bool {
                uint8_t* hit = fromRva(insnRva);
                if (hit && HookEngine::ScanPatternRange(hit, 24,
                        "80 3D ?? ?? ?? ?? 00 75 ?? 33 D2 48 8B 8E ?? ?? ?? ?? E8 ?? ?? ?? ??") == hit) {
                    pGuiRender = HookEngine::ResolveRipRelative(hit + 18, 1, 5);
                    return false;
                }
                return true;
            });
            if (pGuiRender) {
                if (uint8_t* pRootLea = HookEngine::ScanPatternRange(pGuiRender, 0xB0, "4C 8D 86 ?? ?? ?? ??")) {
                    std::memcpy(&g_Off.offGuiMainRoot, pRootLea + 3, 4);
                    if (uint8_t* pCallRec = HookEngine::ScanPatternRange(pRootLea, 0x60, "48 8B CE 48 89 5C 24 20 E8 ?? ?? ?? ??")) {
                        pGuiRenderRec = HookEngine::ResolveRipRelative(pCallRec + 8, 1, 5);
                    }
                }
            }
            if (pGuiRenderRec) {
                if (uint8_t* pPrepCall = HookEngine::ScanPatternRange(pGuiRenderRec, 0x100,
                        "88 64 24 28 48 89 44 24 20 E8 ?? ?? ?? ??")) {
                    uint8_t* pPrep = HookEngine::ResolveRipRelative(pPrepCall + 9, 1, 5);
                    if (pPrep) {
                        if (uint8_t* pScl = HookEngine::ScanPatternRange(pPrep, 0xB0, "F3 0F 10 89 ?? ?? ?? ??")) {
                            std::memcpy(&g_Off.offNodeScale, pScl + 4, 4);
                        }
                    }
                }
            }
        }

        // 0-RVA Pause & 1-5 Speed Controls via CPauseGame & CSetGameSpeedCommand
        if (void** vtPause = HookEngine::FindVTableByRtti(hExe, "CPauseGame", 0)) {
            auto* pExec = reinterpret_cast<uint8_t*>(vtPause[10]);
            if (uint8_t* pIsP = HookEngine::ScanPatternRange(pExec, 0x50, "FF 90 ?? ?? ?? ??")) {
                std::memcpy(&g_Off.offIdlerIsPausedVf, pIsP + 2, 4);
            }
            if (uint8_t* pSetP = HookEngine::ScanPatternRange(pExec, 0x50, "FF A0 ?? ?? ?? ??")) {
                std::memcpy(&g_Off.offIdlerSetPausedVf, pSetP + 2, 4);
            }
        }
        if (void** vtSpd = HookEngine::FindVTableByRtti(hExe, "CSetGameSpeedCommand", 0)) {
            auto* pExec = reinterpret_cast<uint8_t*>(vtSpd[10]);
            if (uint8_t* pTail = HookEngine::ScanPatternRange(pExec, 0x160,
                    "8B 57 ?? 48 8B 0D ?? ?? ?? ?? 48 83 C4 30 5F E9 ?? ?? ?? ??")) {
                uint8_t* pSetSpd = HookEngine::ResolveRipRelative(pTail + 15, 1, 5);
                if (pSetSpd) {
                    g_FnSetGameSpeed = reinterpret_cast<SetGameSpeedFn>(pSetSpd);
                    if (uint8_t* pMovSpd = HookEngine::ScanPatternRange(pSetSpd, 0x30, "89 91 ?? ?? ?? ??")) {
                        std::memcpy(&g_Off.offGsSpeed, pMovSpd + 2, 4);
                    }
                }
            }
        }

        if (hasFp) {
            std::vector<uint32_t> rvas(kRvaCount, 0u);
            rvas[kRvaMgrVtbl]             = toRva(mgrVtbl);
            rvas[kRvaWinUpdate]           = toRva(pWinUpdate);
            rvas[kRvaWinClick]            = toRva(pWinClick);
            rvas[kRvaPostCmd]             = toRva(pPostCmd);
            rvas[kRvaGuiRenderRec]        = toRva(pGuiRenderRec);
            rvas[kRvaIsAiVtbl]            = toRva(isAiVtbl);
            rvas[kRvaInGameIdlerVtbl]     = toRva(g_InGameIdlerVtbl);
            rvas[kRvaVtFocusView]         = toRva(vtFocusView);
            rvas[kRvaVtFocusInfo]         = toRva(vtFocusInfo);
            rvas[kRvaVtDecView]           = toRva(vtDecView);
            rvas[kRvaVtCmdSgui]           = toRva(vtCmdSgui);
            rvas[kRvaVtCmdFocus]          = toRva(vtCmdFocus);
            rvas[kRvaVtCmdDec]            = toRva(vtCmdDec);
            rvas[kRvaVtCmdTDec]           = toRva(vtCmdTDec);
            rvas[kRvaVtUnitsStack]        = toRva(g_VtUnitsStack);
            rvas[kRvaVtUnitsStackGroup]   = toRva(g_VtUnitsStackGroup);
            rvas[kRvaVtLandCombat]        = toRva(g_VtLandCombat);
            rvas[kRvaVtNavalCombat]       = toRva(g_VtNavalCombat);
            rvas[kRvaHumanAi]             = toRva((const void*)g_pbHumanAI);
            rvas[kRvaShowEvents]          = toRva((const void*)g_pbShowEvents);
            rvas[kRvaFow]                 = toRva((const void*)g_pbFow);
            rvas[kRvaNoGui]               = toRva((const void*)g_pbNoGui);
            rvas[kRvaGameState]           = toRva((const void*)g_ppGameState);
            rvas[kRvaInGameIdler]         = toRva((const void*)g_ppInGameIdler);
            rvas[kRvaMapIconManager]      = toRva((const void*)g_ppMapIconManager);
            rvas[kRvaChangePlayerCtor]    = toRva((const void*)g_FnChangePlayerCtor);
            rvas[kRvaChangePlayerIsValid] = toRva((const void*)g_FnChangePlayerIsValid);
            rvas[kRvaChangePlayerExec]    = toRva((const void*)g_FnChangePlayerExec);
            rvas[kRvaDipGetCasualties]    = toRva((const void*)g_FnDipGetCasualties);
            rvas[kRvaSetGameSpeed]        = toRva((const void*)g_FnSetGameSpeed);
            for (int i = 0; i < kNumUnitFloatDefines; ++i) {
                rvas[kRvaUnitFloat0 + i] = toRva(g_pUnitFloats[i]);
            }

            std::vector<uint32_t> offs(kOffCount, 0u);
            offs[kOffGsPlayerTag]        = g_Off.gsPlayerTag;
            offs[kOffGsObservedTag]      = g_Off.gsObservedTag;
            offs[kOffSessCanPostCmd]     = g_Off.sessCanPostCmd;
            offs[kOffWinTemplatePtr]     = g_Off.winTemplatePtr;
            offs[kOffWinGuiPtr]          = g_Off.winGuiPtr;
            offs[kOffWinParentPtr]       = g_Off.winParentPtr;
            offs[kOffWinIsVisible]       = g_Off.winIsVisible;
            offs[kOffGuiSubObj]          = g_Off.guiSubObj;
            offs[kOffGuiFlags]           = g_Off.guiFlags;
            offs[kOffGuiHideVfuncOff]    = g_Off.guiHideVfuncOff;
            offs[kOffIsAiExpected]       = g_Off.isAiExpected;
            offs[kOffIdlerRefreshFowVf]  = g_Off.idlerRefreshFowVf;
            offs[kOffCountryDiplomacy]   = g_Off.countryDiplomacy;
            offs[kOffGsCountriesArr]     = g_Off.gsCountriesArr;
            offs[kOffGsCurrentDate]      = g_Off.gsCurrentDate;
            offs[kOffMapIconsContainer]  = g_Off.offMapIconsContainer;
            offs[kOffMapIconBuckets]     = g_Off.offMapIconBuckets;
            offs[kOffMapIconBucketCount] = g_Off.mapIconBucketCount;
            offs[kOffGuiMainRoot]        = g_Off.offGuiMainRoot;
            offs[kOffNodeScale]          = g_Off.offNodeScale;
            offs[kOffIdlerIsPausedVf]    = g_Off.offIdlerIsPausedVf;
            offs[kOffIdlerSetPausedVf]   = g_Off.offIdlerSetPausedVf;
            offs[kOffGsSpeed]            = g_Off.offGsSpeed;

            std::vector<sig_engine::CacheAnchorCheck> anchors;
            TryAppendByteAnchor(pe, rvas[kRvaWinUpdate], anchors);
            TryAppendByteAnchor(pe, rvas[kRvaWinClick], anchors);
            TryAppendByteAnchor(pe, rvas[kRvaPostCmd], anchors);
            TryAppendByteAnchor(pe, rvas[kRvaChangePlayerCtor], anchors);
            TryAppendByteAnchor(pe, rvas[kRvaDipGetCasualties], anchors);
            TryAppendByteAnchor(pe, rvas[kRvaSetGameSpeed], anchors);

            if (!anchors.empty()) {
                sig_engine::RvaDiskCache::SaveWithAnchors(
                    cacheCfg, peFp, tableHash, rvas, offs, nullptr, 0u, anchors);
            }
        }

        // Release cold-scan RTTI/XREF indices immediately so zero extra RAM lingers at runtime
        HookEngine::ReleaseColdScanIndices();
    }

    EvaluateContracts();

    QueryPerformanceCounter(&t1);
    double ms = (freq.QuadPart > 0) ? (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart : 0.0;
    Log("[sig_engine 0-RVA] hoi4.exe(ts=0x%08X img=0x%08X) resolved in %.2fms (%s)",
        exeTs, exeImgSize, ms, loadedFromCache ? "v4_anchor_cache" : "fresh_cold_index");
    Log("[CONTRACT] GameState=%d WinStruct=%d WinParent=%d PostCmd=%d IsAI=%d FowRef=%d ObsSw=%d WarStats=%d UnitBoost=%d BoxScale=%d TimeCtrl=%d NoGui=%d",
        (int)g_Off.contractGameState, (int)g_Off.contractWinStruct, (int)g_Off.contractWinParent,
        (int)g_Off.contractPostCmd, (int)g_Off.contractIsAi, (int)g_Off.contractFowRefresh,
        (int)g_Off.contractObserveSwitch, (int)g_Off.contractWarStats, (int)g_Off.contractUnitBoost,
        (int)g_Off.contractMapIconScale, (int)g_Off.contractTimeControl, (int)(g_pbNoGui != nullptr));

    perf_hook::BeginHookBatch();
    if (isAiVtbl && g_Off.contractIsAi) {
        HookEngine::InstallVTableHook(g_VtIsAiEval, isAiVtbl, 22, &Hook_CIsAITrigger_Eval, "CIsAITrigger::Eval");
        if (vtFocusView) {
            HookEngine::InstallVTableHook(g_VtFocusViewUpd2, vtFocusView, 2, &Hook_UiViewSpoofWrapper<&g_VtFocusViewUpd2>, "CNationalFocusView::Upd2");
            HookEngine::InstallVTableHook(g_VtFocusViewUpd4, vtFocusView, 4, &Hook_UiViewSpoofWrapper<&g_VtFocusViewUpd4>, "CNationalFocusView::Upd4");
        }
        if (vtFocusInfo) {
            HookEngine::InstallVTableHook(g_VtFocusInfoUpd, vtFocusInfo, 0, &Hook_UiViewSpoofWrapper<&g_VtFocusInfoUpd>, "CNationalFocusInfoWindow::Upd");
        }
        if (vtDecView) {
            HookEngine::InstallVTableHook(g_VtDecViewUpd2, vtDecView, 2, &Hook_UiViewSpoofWrapper<&g_VtDecViewUpd2>, "CCountryDecisionView::Upd2");
            HookEngine::InstallVTableHook(g_VtDecViewUpd4, vtDecView, 4, &Hook_UiViewSpoofWrapper<&g_VtDecViewUpd4>, "CCountryDecisionView::Upd4");
        }
        if (vtCmdSgui) {
            HookEngine::InstallVTableHook(g_VtCmdSguiValid, vtCmdSgui, 9,  &Hook_ForcedCmdSpoofWrapper<&g_VtCmdSguiValid>, "CExecuteScriptedWindowEffect::IsValid");
            HookEngine::InstallVTableHook(g_VtCmdSguiExec,  vtCmdSgui, 10, &Hook_ForcedCmdSpoofWrapper<&g_VtCmdSguiExec>,  "CExecuteScriptedWindowEffect::Exec");
        }
        if (vtCmdFocus) {
            HookEngine::InstallVTableHook(g_VtCmdFocusValid, vtCmdFocus, 9,  &Hook_ForcedCmdSpoofWrapper<&g_VtCmdFocusValid>, "CSetNationalFocusCommand::IsValid");
            HookEngine::InstallVTableHook(g_VtCmdFocusExec,  vtCmdFocus, 10, &Hook_ForcedCmdSpoofWrapper<&g_VtCmdFocusExec>,  "CSetNationalFocusCommand::Exec");
        }
        if (vtCmdDec) {
            HookEngine::InstallVTableHook(g_VtCmdDecValid, vtCmdDec, 9,  &Hook_ForcedCmdSpoofWrapper<&g_VtCmdDecValid>, "CSelectDecisionCommand::IsValid");
            HookEngine::InstallVTableHook(g_VtCmdDecExec,  vtCmdDec, 10, &Hook_ForcedCmdSpoofWrapper<&g_VtCmdDecExec>,  "CSelectDecisionCommand::Exec");
        }
        if (vtCmdTDec) {
            HookEngine::InstallVTableHook(g_VtCmdTDecValid, vtCmdTDec, 9,  &Hook_ForcedCmdSpoofWrapper<&g_VtCmdTDecValid>, "CSelectTargetedDecisionCommand::IsValid");
            HookEngine::InstallVTableHook(g_VtCmdTDecExec,  vtCmdTDec, 10, &Hook_ForcedCmdSpoofWrapper<&g_VtCmdTDecExec>,  "CSelectTargetedDecisionCommand::Exec");
        }
    }

    if (mgrVtbl)                               HookEngine::InstallVTableHook(g_VtMgrUpdate, mgrVtbl, 7, &Hook_CScriptedWindowManager_Update, "CScriptedWindowManager::Update");
    if (pWinUpdate && g_Off.contractWinStruct) HookEngine::InstallDetourAuto(g_DetourWinUpdate, pWinUpdate, &Hook_CScriptedWindow_Update, "CScriptedWindow::Update");
    if (pWinClick)                             HookEngine::InstallDetourAuto(g_DetourWinClick,  pWinClick,  &Hook_CScriptedWindow_OnButtonClick, "CScriptedWindow::OnButtonClick");
    if (pPostCmd && g_Off.contractPostCmd)     HookEngine::InstallDetourAuto(g_DetourPostCmd,   pPostCmd,   &Hook_CSession_PostCommand, "CSession::PostCommand");
    if (pGuiRenderRec && g_Off.contractMapIconScale) {
        if (!HookEngine::InstallDetourAuto(g_DetourGuiRenderRec, pGuiRenderRec, &Hook_CGui_RenderRecursive, "CGui::RenderRecursive")) {
            Log("WARNING: GuiRec hook failed at RVA 0x%X (bytes: %02X %02X %02X %02X %02X)",
                toRva(pGuiRenderRec), pGuiRenderRec[0], pGuiRenderRec[1], pGuiRenderRec[2], pGuiRenderRec[3], pGuiRenderRec[4]);
        }
    }
    perf_hook::EndHookBatch();

    const auto hStats = perf_hook::GetHookStats();
    Log("Hooks installed: Mgr=%d(vtbl) Win=%d Click=%d Cmd=%d IsAI=%d GuiRec=%d(%s) InGameIdler=%d | engine_core(vt=%zu near5=%zu abs14=%zu wx=%d conflicts=%zu)",
        (int)g_VtMgrUpdate.installed, (int)g_DetourWinUpdate.installed,
        (int)g_DetourWinClick.installed, (int)g_DetourPostCmd.installed,
        (int)g_VtIsAiEval.installed, (int)g_DetourGuiRenderRec.installed,
        g_DetourGuiRenderRec.isE9Chain ? "near5_e9_chain" : (g_DetourGuiRenderRec.usedNear5 ? "near5" : (g_DetourGuiRenderRec.installed ? "abs14" : "off")),
        (int)(g_InGameIdlerVtbl != nullptr),
        hStats.vtable_hooks, hStats.inline_near5_hooks, hStats.inline_abs14_hooks,
        (int)hStats.pool_is_wx_sealed, perf_hook::GetHookConflictCount());

    return g_VtMgrUpdate.installed || g_DetourWinUpdate.installed || g_DetourPostCmd.installed;
}

void ShutdownHoi4Hooks() {
    if (g_PureWatchMode.load(std::memory_order_relaxed)) {
        ApplyPureWatchMode(false);
    }
    if (g_UnitScaleWasActive) {
        SafeApplyUnitCounterScales(1.0f, true);
        g_UnitScaleWasActive = false;
    }
    HookEngine::RemoveVTableHook(g_VtMgrUpdate);
    HookEngine::RemoveVTableHook(g_VtCmdTDecExec);
    HookEngine::RemoveVTableHook(g_VtCmdTDecValid);
    HookEngine::RemoveVTableHook(g_VtCmdDecExec);
    HookEngine::RemoveVTableHook(g_VtCmdDecValid);
    HookEngine::RemoveVTableHook(g_VtCmdFocusExec);
    HookEngine::RemoveVTableHook(g_VtCmdFocusValid);
    HookEngine::RemoveVTableHook(g_VtCmdSguiExec);
    HookEngine::RemoveVTableHook(g_VtCmdSguiValid);
    HookEngine::RemoveVTableHook(g_VtDecViewUpd4);
    HookEngine::RemoveVTableHook(g_VtDecViewUpd2);
    HookEngine::RemoveVTableHook(g_VtFocusInfoUpd);
    HookEngine::RemoveVTableHook(g_VtFocusViewUpd4);
    HookEngine::RemoveVTableHook(g_VtFocusViewUpd2);
    HookEngine::RemoveVTableHook(g_VtIsAiEval);

    HookEngine::RemoveDetour(g_DetourGuiRenderRec);
    HookEngine::RemoveDetour(g_DetourPostCmd);
    HookEngine::RemoveDetour(g_DetourWinClick);
    HookEngine::RemoveDetour(g_DetourWinUpdate);
    Log("All hooks removed cleanly.");
}

bool IsPureWatchModeActive() {
    return g_PureWatchMode.load(std::memory_order_relaxed);
}

bool IsGamePaused() {
    return SafeIsGamePaused();
}

int GetGameSpeed() {
    return SafeReadGameSpeed();
}

bool HasTimeControls() {
    return g_Off.contractTimeControl;
}

void RequestSetGameSpeed(int speed1to5) {
    if (speed1to5 < 1) speed1to5 = 1;
    if (speed1to5 > 5) speed1to5 = 5;
    g_PendingSetSpeed.store(speed1to5, std::memory_order_relaxed);
}

int GetEffectiveUnitCounterScalePct() {
    if (g_PureWatchMode.load(std::memory_order_relaxed)) {
        return g_Config.unitCounterScalePct.load(std::memory_order_relaxed);
    }
    return 100;
}

void CycleUnitCounterScale() {
    static const int kSteps[] = { 60, 75, 100, 135, 165 };
    int cur = g_Config.unitCounterScalePct.load(std::memory_order_relaxed);
    int nxt = kSteps[0];
    for (int i = 0; i < 5; ++i) {
        if (cur < kSteps[i]) { nxt = kSteps[i]; break; }
    }
    g_Config.unitCounterScalePct.store(nxt, std::memory_order_relaxed);
    SaveConfig();
    Log("Pure Watch Unit Counter Scale -> %d%%", nxt);
}

WarWatchSnapshot GetWarWatchSnapshot() {
    std::lock_guard<std::mutex> lk(g_WarWatchMutex);
    return g_WarWatchSnap;
}

RuntimeStatus GetRuntimeStatus() {
    RuntimeStatus st;
    st.hasHumanAiFlag   = (g_pbHumanAI != nullptr);
    st.hasFowFlag       = (g_pbFow != nullptr);
    st.hasObserveSwitch = g_Off.contractObserveSwitch;
    st.pureWatchMode    = g_PureWatchMode.load(std::memory_order_relaxed);

    int32_t playerTag = 0, observedTag = 0;
    bool actualMatch = IsInActualMatch();
    if (SafeReadGameStateTags(playerTag, observedTag)) {
        st.inGame = actualMatch;
        st.isObserver = actualMatch && (playerTag <= 0);
        st.canSwitchToPlayer = (observedTag > 0) || (g_LastPlayerTagBeforeObs.load(std::memory_order_relaxed) > 0);
    }
    if (g_pbHumanAI) st.humanAiEnabled = (*g_pbHumanAI != 0);
    if (g_pbFow)     st.fowEnabled     = (*g_pbFow != 0);
    return st;
}

void RequestEngineFlagAction(EngineFlagAction action) {
    g_PendingFlagMask.fetch_or(1u << static_cast<int>(action), std::memory_order_relaxed);
}

void RequestForceRefreshAllWindows() {
    g_PendingForceRefresh.store(true, std::memory_order_relaxed);
}

} // namespace ObsPlus
