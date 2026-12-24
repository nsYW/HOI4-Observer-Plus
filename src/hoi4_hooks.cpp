#include "hoi4_hooks.h"
#include "hook_engine.h"
#include "config.h"
#include "body_contracts.h"
#include "hook_util.h"
#include "compat_shield.h"
#include "msvc_layout.h"
#include "raw_aob_cache.h"
#include "body_contract.h"
#include "x64_len_dec.h"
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
using AudioEffectExecFn        = void(__fastcall*)(void* pEffect, void* pScope, void* pArg3);
using ChangePlayerCtorFn       = void*(__fastcall*)(void* pCmd, const int32_t* pNewTag, const int32_t* pObsTag);
using ChangePlayerIsValidFn    = bool(__fastcall*)(void* pCmd, uint64_t arg2);
using ChangePlayerExecFn       = void(__fastcall*)(void* pCmd);
using DipGetTotalCasualtiesFn  = int64_t(__fastcall*)(void* pDiplomacy);
using SetGameSpeedFn           = void(__fastcall*)(void* pGameState, int32_t speed0to4);
using GuiRenderRecursiveFn     = void(__fastcall*)(void* pGui, void* pPos, void* pRoot, void* pClip,
                                                   void* pBatch, void* pHit1, void* pHit2, float scale);

static HookEngine::VTableHook g_VtMgrUpdate;
static HookEngine::Detour     g_DetourWinUpdate;
static HookEngine::Detour     g_DetourWinClick;
static HookEngine::Detour     g_DetourPostCmd;
static HookEngine::Detour     g_DetourGuiRenderRec;

static HookEngine::VTableHook g_VtIsAiEval;

// Expanded View & Command spoof hook slots (all optional / auto-sleeping)
static constexpr size_t kMaxViewSpoofHooks = 16;
static constexpr size_t kMaxCmdSpoofHooks  = 34; // 17 command classes x 2 (IsValid + Execute)
static HookEngine::VTableHook g_ViewSpoofHooks[kMaxViewSpoofHooks];
static HookEngine::VTableHook g_CmdSpoofHooks[kMaxCmdSpoofHooks];
static bool                   g_CmdHookIsExec[kMaxCmdSpoofHooks] = {};

// Super Event Audio Mute hooks (CPlaySongEffect, CSoundEffect, CScopedPlaySongEffect, CScopedSoundEffect)
static constexpr size_t kNumAudioHooks = 4;
static HookEngine::VTableHook g_AudioHooks[kNumAudioHooks];
static uint32_t               g_AudioStrOff[kNumAudioHooks] = {};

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
static uint8_t g_SavedShowEventsBeforePureWatch = 1;
static bool   g_HasSavedShowEventsBeforePureWatch = false;
static int32_t g_PureWatchAutoObservedTag = 0;
static std::atomic<bool>    g_PureWatchMode{ false };
static std::atomic<int>     g_PendingSetSpeed{ 0 }; // 1..5 (0 = none)
static std::atomic<int32_t> g_PendingObserveTag{ 0 };
static std::atomic<bool>    g_UnitScaleWasActive{ false };
static std::atomic<int32_t> g_LastPlayerTagBeforeObs{ 0 };
static bool                 g_UserManualPausedInWatch = false;
static uint64_t             g_LastAutoUnpauseMs = 0;

// Lock-free main-thread state snapshot (zero cross-thread virtual calls!)
static std::atomic<bool>    g_SnapInMatch{ false };
static std::atomic<bool>    g_SnapIsObserver{ false };
static std::atomic<bool>    g_SnapCanSwitchToPlayer{ false };
static std::atomic<bool>    g_SnapIsPaused{ false };
static std::atomic<int>     g_SnapGameSpeed{ 3 };
static std::atomic<bool>    g_SnapFowEnabled{ true };
static std::atomic<bool>    g_SnapHumanAiEnabled{ false };

// Campaign cumulative casualties ledger (survives peace conferences!)
struct CampaignCasRecord {
    int64_t lastActive = 0;
    int64_t archived   = 0;
    std::string lastName;
};
static std::unordered_map<int32_t, CampaignCasRecord> g_CampaignCasLedger;
static std::mutex       g_WarWatchMutex;
static WarWatchSnapshot g_WarWatchSnap;
static uint32_t         g_WarWatchGen = 0;
static uint64_t         g_LastWarScanMs = 0;

// 0-RVA Dynamically resolved struct offsets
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

    uint32_t offMapIconsContainer = 0;
    uint32_t offMapIconBuckets    = 0;
    uint32_t mapIconBucketCount   = 0;
    uint32_t offGuiMainRoot       = 0;
    uint32_t offNodeScale         = 0;

    uint32_t offIdlerIsPausedVf   = 0;
    uint32_t offIdlerSetPausedVf  = 0;
    uint32_t offGsSpeed           = 0;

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
    bool contractAudioMute     = false;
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

// ============================================================================
// Per-Command-Class Pause-Safe Forced Command Tracker
// Solves ALL 3 edge cases simultaneously:
//   1. Survives CSession::PostCommand serialization/deserialization (matches exact vtbl!)
//   2. Survives arbitrary pause durations (decay timer ONLY runs while unpaused!)
//   3. Zero cross-class AI hijack & immediate consumption on Execute!
// ============================================================================
struct ForcedCmdSlot {
    void**   vtbl            = nullptr;
    void*    lastDirectPtr   = nullptr;
    int      pendingExec     = 0;
    uint64_t unpausedAccumMs = 0;
};
static constexpr size_t kMaxForcedCmdSlots = 20;
static ForcedCmdSlot g_ForcedCmdSlots[kMaxForcedCmdSlots] = {};
static SRWLOCK       g_ForcedCmdLock = SRWLOCK_INIT;

static void NoteForcedObserverCmd(void* pCmd) {
    if (!pCmd) return;
    void** vtbl = nullptr;
    __try {
        vtbl = *reinterpret_cast<void***>(pCmd);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!vtbl) return;

    AcquireSRWLockExclusive(&g_ForcedCmdLock);
    ForcedCmdSlot* freeSlot = nullptr;
    for (auto& s : g_ForcedCmdSlots) {
        if (s.vtbl == vtbl) {
            s.lastDirectPtr = pCmd;
            if (s.pendingExec < 4) ++s.pendingExec;
            s.unpausedAccumMs = 0;
            ReleaseSRWLockExclusive(&g_ForcedCmdLock);
            return;
        }
        if (!freeSlot && s.vtbl == nullptr) freeSlot = &s;
    }
    if (freeSlot) {
        freeSlot->vtbl            = vtbl;
        freeSlot->lastDirectPtr   = pCmd;
        freeSlot->pendingExec     = 1;
        freeSlot->unpausedAccumMs = 0;
    }
    ReleaseSRWLockExclusive(&g_ForcedCmdLock);
}

static void DecayForcedObserverCmds(uint64_t unpausedDeltaMs) {
    if (unpausedDeltaMs == 0) return;
    AcquireSRWLockExclusive(&g_ForcedCmdLock);
    for (auto& s : g_ForcedCmdSlots) {
        if (!s.vtbl) continue;
        s.unpausedAccumMs += unpausedDeltaMs;
        if (s.unpausedAccumMs > 2500ULL || s.pendingExec <= 0) {
            s = {};
        }
    }
    ReleaseSRWLockExclusive(&g_ForcedCmdLock);
}

static bool MatchForcedObserverCmd(void* pCmd, bool consumeOnExec) {
    if (!pCmd) return false;
    void** vtbl = nullptr;
    __try {
        vtbl = *reinterpret_cast<void***>(pCmd);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!vtbl) return false;

    bool matched = false;
    AcquireSRWLockExclusive(&g_ForcedCmdLock);
    for (auto& s : g_ForcedCmdSlots) {
        if (s.vtbl == vtbl && (s.pendingExec > 0 || s.lastDirectPtr == pCmd)) {
            matched = true;
            if (consumeOnExec) {
                if (s.pendingExec > 0) --s.pendingExec;
                if (s.lastDirectPtr == pCmd) s.lastDirectPtr = nullptr;
                if (s.pendingExec <= 0) s = {};
            }
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_ForcedCmdLock);
    return matched;
}

// Per-frame hoisted main-thread scalars & O(1) window pointer cache
static std::atomic<bool>     g_FrameIsObserver{ false };
static std::atomic<int32_t>  g_FrameObsTag{ 0 };
static bool                  g_FrameWithinPanelGrace = false;
static bool                  g_FrameWithinMiscOpenerGrace = false;
static std::atomic<uint32_t> g_UserOpenEpoch{ 1 };

struct CachedWinMeta {
    void*       tmplPtr       = nullptr;
    void*       guiWinPtr     = nullptr; // Secondary generation guard against mimalloc slab reuse!
    WinCategory category      = WinCategory::IndependentPanel;
    int         customRule    = 0;       // +1 allow, -1 block, 0 auto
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
static std::atomic<uint64_t> g_PanelGraceUnpausedRemMs{ 0 };
static std::atomic<uint64_t> g_MiscOpenerGraceUnpausedRemMs{ 0 };
static int32_t               g_LastObservedTagForManual = 0;
static bool                  g_WasInObserverLastFrame = false;
static uint64_t              g_PrevTickMs = 0;

static void ClearUserOpenedWindows() {
    g_UserOpenEpoch.fetch_add(1, std::memory_order_relaxed);
}

static void CopyToLower(const char* src, size_t len, char* dst, size_t dstCap) {
    if (!dst || dstCap == 0) return;
    if (!src || len == 0) { dst[0] = '\0'; return; }
    size_t n = (len < dstCap - 1) ? len : (dstCap - 1);
    for (size_t i = 0; i < n; ++i) {
        char c = src[i];
        dst[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    dst[n] = '\0';
}

static bool ContainsAny(const char* a, const char* b, const char* kw) {
    return (a && a[0] && std::strstr(a, kw) != nullptr) ||
           (b && b[0] && std::strstr(b, kw) != nullptr);
}

static bool IsWordSep(char c) {
    return c == '\0' || c == '_' || c == '-' || c == ' ' || c == '.';
}

// Token-aware substring check: avoids false positives like "intro" matching "introduce" (BICE)!
static bool ContainsToken(const char* s, const char* tok) {
    if (!s || !s[0] || !tok || !tok[0]) return false;
    const size_t tlen = std::strlen(tok);
    const char* p = s;
    while ((p = std::strstr(p, tok)) != nullptr) {
        bool leftOk  = (p == s) || IsWordSep(p[-1]);
        bool rightOk = IsWordSep(p[tlen]);
        if (leftOk && rightOk) return true;
        p += 1;
    }
    return false;
}

static bool ContainsTokenAny(const char* a, const char* b, const char* tok) {
    return ContainsToken(a, tok) || ContainsToken(b, tok);
}

static WinCategory ClassifyWindow(const char* keyLow, const char* winLow, const char* parentLow, bool hasParent) {
    // 1. Embedded HUD / Topbar / Openers / MapIcons (works even when hasParent == false for MD/EAWR/TFR root topbar HUDs!)
    static const char* kHudKeys[] = {
        "topbar", "top_bar", "opener", "open_the_", "open_startup",
        "_button", "_btn", "_mapicon", "mapicons"
    };
    for (const char* kw : kHudKeys) {
        if (ContainsAny(keyLow, winLow, kw)) {
            return WinCategory::EmbeddedHud;
        }
    }

    // 2. Category 3: Super Events (checked across BOTH key and window_name! Covers TNO, MD, KR, TFR, EAWR, RF)
    static const char* kSuperKeys[] = {
        "super_event", "superevent", "spevnt", "sp_event",
        "death_certificate_letter", "mission_passed", "rousseau_victory", "nine_angels_coup"
    };
    for (const char* kw : kSuperKeys) {
        if (ContainsAny(keyLow, winLow, kw)) {
            return WinCategory::SuperEvent;
        }
    }

    // 3. Embedded sub-widgets attached to a vanilla/mod parent window (e.g. TNO_custom_volunteers_cap_popup -> send_volunteers)
    //    Unless the parent itself is a startup/welcome/intro menu!
    if (hasParent) {
        bool parentIsStartup = parentLow && parentLow[0] &&
            (std::strstr(parentLow, "startup") != nullptr ||
             std::strstr(parentLow, "welcome") != nullptr ||
             ContainsToken(parentLow, "intro"));
        if (!parentIsStartup) {
            return WinCategory::EmbeddedHud;
        }
    }

    // 4. Category 2: Misc blocking popups (welcome/intro/peace/closing/nuke/tips/alerts)
    static const char* kMiscKeys[] = {
        "welcome", "startup_menu", "startup_screen", "start_menu", "splash",
        "closing_screen", "peace_popup", "nuke_popup", "info_screen",
        "tutorial", "tips_and_tricks", "popup_window", "_popup",
        "kaiserreich_alerts", "capitulation_window", "state_lore"
    };
    for (const char* kw : kMiscKeys) {
        if (ContainsAny(keyLow, winLow, kw) || (parentLow && parentLow[0] && std::strstr(parentLow, kw) != nullptr)) {
            return WinCategory::MiscPopup;
        }
    }
    // Token-aware "intro" / "startup" (matches "tno_intro", "intro_window", "kr_startup", NEVER "introduce"!)
    if (ContainsTokenAny(keyLow, winLow, "intro") || ContainsTokenAny(keyLow, winLow, "startup")) {
        return WinCategory::MiscPopup;
    }

    // 5. Category 4: Independent country minigames / big mechanic windows
    return WinCategory::IndependentPanel;
}

static bool IsSuperEventAudioName(const char* raw, size_t len) {
    if (!raw || len == 0) return false;
    char low[260];
    CopyToLower(raw, len, low, sizeof(low));
    static const char* kAudioKeys[] = {
        "super_event", "superevent", "spevnt", "sp_event",
        "tno_se_", "tfr_se_", "super_", "_se_"
    };
    for (const char* kw : kAudioKeys) {
        if (std::strstr(low, kw) != nullptr) return true;
    }
    return (len >= 3 && std::strncmp(low, "se_", 3) == 0);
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
    return g_SnapInMatch.load(std::memory_order_relaxed);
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

static bool SafeReadCStringBytes(const uint8_t* strObj, char* outBuf, size_t bufCap, size_t* outLen) {
    *outLen = 0;
    if (!outBuf || bufCap == 0) return false;
    outBuf[0] = '\0';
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

static bool SafeReadTemplateStrings(void* pScriptedWin,
                                    char* keyBuf, size_t keyCap, size_t* outKeyLen,
                                    char* winBuf, size_t winCap, size_t* outWinLen,
                                    char* parBuf, size_t parCap, size_t* outParLen) {
    *outKeyLen = 0;
    *outWinLen = 0;
    *outParLen = 0;
    if (keyCap) keyBuf[0] = '\0';
    if (winCap) winBuf[0] = '\0';
    if (parCap) parBuf[0] = '\0';

    uint8_t* tmpl = nullptr;
    __try {
        auto* win = reinterpret_cast<uint8_t*>(pScriptedWin);
        if (!win) return false;
        tmpl = *reinterpret_cast<uint8_t**>(win + g_Off.winTemplatePtr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (!tmpl) return false;

    // CScriptedWindowTemplate verified layout: +0x08 = m_Name (key), +0x30 = window_name, +0x50 = parent_window_name
    bool hasKey = SafeReadCStringBytes(tmpl + 0x08, keyBuf, keyCap, outKeyLen);
    SafeReadCStringBytes(tmpl + 0x30, winBuf, winCap, outWinLen);
    SafeReadCStringBytes(tmpl + 0x50, parBuf, parCap, outParLen);
    return hasKey || (*outWinLen > 0);
}

static void* SafeReadTemplatePtr(void* pScriptedWin) {
    __try {
        if (!pScriptedWin) return nullptr;
        return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(pScriptedWin) + g_Off.winTemplatePtr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static void* SafeReadGuiWinPtr(void* pScriptedWin) {
    __try {
        if (!pScriptedWin) return nullptr;
        return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(pScriptedWin) + g_Off.winGuiPtr);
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

static bool SafeExecuteObserverToggle(int32_t newPlayerTag, int32_t newObsTag) {
    if (!g_Off.contractObserveSwitch) return false;
    __try {
        alignas(16) uint8_t cmdBuf[0x100] = {}; // Generous 256-byte stack buffer for future CChangePlayerCommand growth
        g_FnChangePlayerCtor(cmdBuf, &newPlayerTag, &newObsTag);
        if (!g_FnChangePlayerIsValid(cmdBuf, 0)) return false;
        g_FnChangePlayerExec(cmdBuf);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeIsGamePausedMainThread() {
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

static void SafeSetGamePausedMainThread(bool pause) {
    if (!g_ppInGameIdler || !g_Off.contractTimeControl) return;
    __try {
        void* idler = *g_ppInGameIdler;
        if (!idler) return;
        void** vtbl = *reinterpret_cast<void***>(idler);
        if (!vtbl || (g_InGameIdlerVtbl && vtbl != g_InGameIdlerVtbl)) return;
        eng::abi::MsvcString emptyStr{};
        emptyStr.cap = 15;
        using SetPausedFn = void(__fastcall*)(void*, bool, const void*);
        reinterpret_cast<SetPausedFn>(vtbl[g_Off.offIdlerSetPausedVf / 8])(idler, pause, &emptyStr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static int SafeReadGameSpeedMainThread() {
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

static void SafeSetGameSpeedMainThread(int speed1to5) {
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
    g_UserManualPausedInWatch = false;
    bool useMapOnlyRender = g_DetourGuiRenderRec.installed && g_Off.contractMapIconScale;
    if (g_pbNoGui) {
        *g_pbNoGui = (enable && !useMapOnlyRender) ? 1 : 0;
    }

    // Unconditionally suppress vanilla event popups during Pure Watch (prevents invisible-modal softlock
    // if user has AllowEventsInObserver=1 in INI!), restoring previous value on exit.
    if (g_pbShowEvents) {
        if (enable) {
            if (!g_HasSavedShowEventsBeforePureWatch) {
                g_SavedShowEventsBeforePureWatch = *g_pbShowEvents;
                g_HasSavedShowEventsBeforePureWatch = true;
            }
            *g_pbShowEvents = 0;
        } else if (g_HasSavedShowEventsBeforePureWatch) {
            *g_pbShowEvents = g_SavedShowEventsBeforePureWatch;
            g_HasSavedShowEventsBeforePureWatch = false;
        }
    }

    if (enable) {
        int32_t pTag = 0, oTag = 0;
        if (g_Off.contractObserveSwitch && SafeReadGameStateTags(pTag, oTag) && pTag > 0) {
            g_LastPlayerTagBeforeObs.store(pTag, std::memory_order_relaxed);
            if (SafeExecuteObserverToggle(0, pTag)) {
                g_PureWatchAutoObservedTag = pTag;
                if (g_pbShowEvents) *g_pbShowEvents = 0;
                Log("Pure Watch Mode auto-switched Player (#%d) -> Observer.", pTag);
            }
        } else {
            g_PureWatchAutoObservedTag = 0;
        }
    } else if (g_PureWatchAutoObservedTag > 0) {
        int32_t restoreTag = g_PureWatchAutoObservedTag;
        g_PureWatchAutoObservedTag = 0;
        if (SafeIsInGameIdlerActive() && g_Off.contractObserveSwitch) {
            int32_t pTag = 0, oTag = 0;
            if (SafeReadGameStateTags(pTag, oTag) && pTag <= 0) {
                if (SafeExecuteObserverToggle(restoreTag, 0)) {
                    if (g_pbShowEvents) *g_pbShowEvents = 1;
                    if (g_pbHumanAI && *g_pbHumanAI != 0) *g_pbHumanAI = 0;
                    Log("Pure Watch Mode exited -> restored Player (#%d), g_bShowEvents=1, human_ai=0.", restoreTag);
                }
            }
        }
    }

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

            void** firstVt = nullptr;
            for (int32_t i = 0; i < count; ++i) {
                if (items[i]) { firstVt = *reinterpret_cast<void***>(items[i]); break; }
            }
            if (!firstVt) continue;
            bool isUnitBucket = (firstVt == g_VtUnitsStack || firstVt == g_VtUnitsStackGroup);
            bool isCombatBucket = (g_VtLandCombat && firstVt == g_VtLandCombat) ||
                                  (g_VtNavalCombat && firstVt == g_VtNavalCombat);
            if (!isUnitBucket && !isCombatBucket) continue;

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
    if (t_RenderDepth > 0 || (!pureWatch && !g_UnitScaleWasActive.load(std::memory_order_relaxed))) {
        orig(pGui, pPos, pRoot, pClip, pBatch, pHit1, pHit2, scale);
        return;
    }

    struct DepthGuard {
        DepthGuard() { ++t_RenderDepth; }
        ~DepthGuard() { --t_RenderDepth; }
    } depthGuard;

    if (!SafeIsInGameIdlerActive()) {
        // Exited to Main Menu / Lobby while Pure Watch or custom unit scale was active -> safe cleanup!
        g_SnapInMatch.store(false, std::memory_order_relaxed);
        g_FrameIsObserver.store(false, std::memory_order_relaxed);
        g_FrameObsTag.store(0, std::memory_order_relaxed);
        g_LastPlayerTagBeforeObs.store(0, std::memory_order_relaxed);
        g_UnitScaleWasActive.store(false, std::memory_order_relaxed);
        if (GetCurrentThreadId() == g_MainThreadId.load(std::memory_order_relaxed)) {
            if (pureWatch) ApplyPureWatchMode(false);
            g_WinPtrCache.clear();
            g_CampaignCasLedger.clear();
        } else if (pureWatch) {
            RequestEngineFlagAction(EngineFlagAction::ExitPureWatchMode);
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
                g_UnitScaleWasActive.store(true, std::memory_order_relaxed);
            } else if (g_UnitScaleWasActive.load(std::memory_order_relaxed)) {
                SafeApplyUnitCounterScales(1.0f, true);
                g_UnitScaleWasActive.store(false, std::memory_order_relaxed);
            }

            if (pureWatch) {
                if (uint8_t* pMapIconsNode = SafeGetMapIconsContainerNode()) {
                    effectiveRoot = pMapIconsNode;
                }
            }
        } else if (pureWatch) {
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

struct RawCountryCas {
    int32_t tag = 0;
    void*   countryPtr = nullptr;
    int64_t activeCas = 0;
};

static int SafeCollectAllCountryCasPod(int32_t& outDateRaw, RawCountryCas* outBuf, int maxCount) {
    outDateRaw = 0;
    int n = 0;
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

        for (int32_t i = 0; i < count && n < maxCount; ++i) {
            uint8_t* pCountry = countries[i];
            if (!pCountry) continue;
            void* pDip = *reinterpret_cast<void**>(pCountry + g_Off.countryDiplomacy);
            if (!pDip) continue;
            int64_t cas = g_FnDipGetCasualties(pDip);
            if (cas < 0 || cas > 5000000000LL) cas = 0;
            int32_t tag = *reinterpret_cast<int32_t*>(pCountry + 0x08);
            if (tag <= 0) tag = i + 1;
            outBuf[n++] = { tag, pCountry, cas };
        }
        return n;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static void RefreshWarWatchStatsOnMainThread() {
    if (!g_PureWatchMode.load(std::memory_order_relaxed) || !g_Off.contractWarStats) return;
    uint64_t now = GetTickCount64();
    if (now - g_LastWarScanMs < 1000) return;
    g_LastWarScanMs = now;

    static RawCountryCas s_RawBuf[2048];
    int32_t rawDate = 0;
    int cnt = SafeCollectAllCountryCasPod(rawDate, s_RawBuf, 2048);

    const bool useCumulative = g_Config.cumulativeCasualties.load(std::memory_order_relaxed);
    WarWatchSnapshot snap;
    snap.valid = true;
    snap.isCumulative = useCumulative;
    DecodeParadoxDate(rawDate, snap.year, snap.month, snap.day);

    std::vector<NationCasualtyEntry> entries;
    entries.reserve(64);

    for (int i = 0; i < cnt; ++i) {
        const auto& r = s_RawBuf[i];
        auto& rec = g_CampaignCasLedger[r.tag];
        // If active war casualties dropped sharply (war ended in peace conference!), archive peak into campaign ledger
        if (r.activeCas < rec.lastActive) {
            rec.archived += (rec.lastActive - r.activeCas);
        }
        rec.lastActive = r.activeCas;

        int64_t displayCas = useCumulative ? (rec.archived + r.activeCas) : r.activeCas;
        if (displayCas <= 0) continue;

        char nameBuf[256] = {};
        size_t nameLen = 0;
        if (SafeReadCStringBytes(reinterpret_cast<uint8_t*>(r.countryPtr) + 0x10, nameBuf, sizeof(nameBuf), &nameLen)) {
            rec.lastName.assign(nameBuf, nameLen);
        }
        if (rec.lastName.empty()) continue;

        snap.totalCasualties += displayCas;
        ++snap.warringNations;
        entries.push_back({ r.tag, rec.lastName, displayCas });
    }

    std::sort(entries.begin(), entries.end(),
        [](const NationCasualtyEntry& a, const NationCasualtyEntry& b) { return a.casualties > b.casualties; });
    if (entries.size() > 16) entries.resize(16);

    // Disambiguate civil war duplicate country names in Top-16 (e.g. D01/D02)
    std::unordered_map<std::string, int> nameCounts;
    for (const auto& e : entries) ++nameCounts[e.name];
    for (auto& e : entries) {
        if (nameCounts[e.name] > 1) {
            char suffix[24];
            _snprintf_s(suffix, sizeof(suffix), _TRUNCATE, " (#%d)", e.tag);
            e.name += suffix;
        }
    }

    snap.topNations = std::move(entries);
    snap.generation = ++g_WarWatchGen;

    std::lock_guard<std::mutex> lk(g_WarWatchMutex);
    g_WarWatchSnap = std::move(snap);
}

static void ProcessPendingMainThreadFlags() {
    uint32_t mask = g_PendingFlagMask.exchange(0, std::memory_order_relaxed);
    int reqSpeed = g_PendingSetSpeed.exchange(0, std::memory_order_relaxed);
    int32_t reqObsTag = g_PendingObserveTag.exchange(0, std::memory_order_relaxed);
    if (mask == 0 && reqSpeed == 0 && reqObsTag == 0) return;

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
        bool nowPaused = SafeIsGamePausedMainThread();
        SafeSetGamePausedMainThread(!nowPaused);
        if (g_PureWatchMode.load(std::memory_order_relaxed)) {
            g_UserManualPausedInWatch = !nowPaused;
        }
    }
    if (reqSpeed >= 1 && reqSpeed <= 5) {
        SafeSetGameSpeedMainThread(reqSpeed);
    }
    if (reqObsTag > 0 && g_Off.contractObserveSwitch) {
        if (SafeExecuteObserverToggle(0, reqObsTag)) {
            if (g_pbShowEvents && (!g_Config.allowEventsInObserver.load(std::memory_order_relaxed) ||
                                   g_PureWatchMode.load(std::memory_order_relaxed))) {
                *g_pbShowEvents = 0;
            }
            Log("Leaderboard click -> observing Country #%d.", reqObsTag);
        }
    }
    if (mask & (1u << (int)EngineFlagAction::ExitPureWatchMode)) {
        if (g_PureWatchMode.load(std::memory_order_relaxed)) {
            ApplyPureWatchMode(false);
        }
    } else if (mask & (1u << (int)EngineFlagAction::EnterPureWatchMode)) {
        if (!g_PureWatchMode.load(std::memory_order_relaxed)) {
            ApplyPureWatchMode(true);
            g_LastWarScanMs = 0;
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
                    // Auto-reset human_ai so AI doesn't silently keep driving the player's nation after takeover!
                    if (g_pbHumanAI && *g_pbHumanAI != 0) *g_pbHumanAI = 0;
                    Log("Switched Observer -> Player (#%d), restored g_bShowEvents=1 & human_ai=0.", target);
                }
            }
        }
    }
}

static void __fastcall Hook_CScriptedWindowManager_Update(void* pMgr) {
    g_MainThreadId.store(GetCurrentThreadId(), std::memory_order_relaxed);
    uint64_t nowMs = GetTickCount64();
    uint64_t deltaMs = (g_PrevTickMs > 0 && nowMs >= g_PrevTickMs && (nowMs - g_PrevTickMs) < 5000ULL)
        ? (nowMs - g_PrevTickMs) : 16ULL;
    g_PrevTickMs = nowMs;
    g_LastInGameTickMs.store(nowMs, std::memory_order_relaxed);

    ProcessPendingMainThreadFlags();

    const bool actualMatch = SafeIsInGameIdlerActive();
    const bool isPaused    = actualMatch ? SafeIsGamePausedMainThread() : false;
    const int  gameSpeed   = actualMatch ? SafeReadGameSpeedMainThread() : 3;

    // Pure Watch Auto-Unpause (timelapse keep-running, yields to user's manual Pause click!)
    if (actualMatch && g_PureWatchMode.load(std::memory_order_relaxed) &&
        g_Config.autoUnpausePureWatch.load(std::memory_order_relaxed) &&
        isPaused && !g_UserManualPausedInWatch && (nowMs - g_LastAutoUnpauseMs >= 200ULL)) {
        SafeSetGamePausedMainThread(false);
        g_LastAutoUnpauseMs = nowMs;
    }

    // Pause-safe decay of forced command tokens & manual-open grace windows (never expire while paused!)
    if (!isPaused) {
        DecayForcedObserverCmds(deltaMs);
        auto decayGrace = [&](std::atomic<uint64_t>& rem) {
            uint64_t cur = rem.load(std::memory_order_relaxed);
            if (cur > 0) {
                uint64_t next = (cur > deltaMs) ? (cur - deltaMs) : 0ULL;
                rem.compare_exchange_strong(cur, next, std::memory_order_relaxed);
            }
        };
        decayGrace(g_PanelGraceUnpausedRemMs);
        decayGrace(g_MiscOpenerGraceUnpausedRemMs);
    }

    RefreshWarWatchStatsOnMainThread();

    int32_t playerTag = 0, obsTag = 0;
    bool hasGs = SafeReadGameStateTags(playerTag, obsTag);
    bool isObserver = hasGs && (playerTag <= 0);
    if (hasGs && playerTag > 0) {
        g_LastPlayerTagBeforeObs.store(playerTag, std::memory_order_relaxed);
    }

    // Publish lock-free snapshot for DX11 overlay & WH_GETMESSAGE (zero cross-thread vfunc calls!)
    g_SnapInMatch.store(actualMatch, std::memory_order_relaxed);
    g_SnapIsObserver.store(actualMatch && isObserver, std::memory_order_relaxed);
    g_SnapCanSwitchToPlayer.store((obsTag > 0) || (g_LastPlayerTagBeforeObs.load(std::memory_order_relaxed) > 0), std::memory_order_relaxed);
    g_SnapIsPaused.store(isPaused, std::memory_order_relaxed);
    g_SnapGameSpeed.store(gameSpeed, std::memory_order_relaxed);
    if (g_pbFow)     g_SnapFowEnabled.store(*g_pbFow != 0, std::memory_order_relaxed);
    if (g_pbHumanAI) g_SnapHumanAiEnabled.store(*g_pbHumanAI != 0, std::memory_order_relaxed);

    // Hoist per-frame scalars for CScriptedWindow::Update & CIsAITrigger::Eval
    g_FrameIsObserver.store(isObserver, std::memory_order_relaxed);
    g_FrameObsTag.store(obsTag, std::memory_order_relaxed);
    const bool manualEnabled = g_Config.allowManualClickOpen.load(std::memory_order_relaxed);
    g_FrameWithinPanelGrace      = manualEnabled && (g_PanelGraceUnpausedRemMs.load(std::memory_order_relaxed) > 0);
    g_FrameWithinMiscOpenerGrace = manualEnabled && (g_MiscOpenerGraceUnpausedRemMs.load(std::memory_order_relaxed) > 0);

    if (obsTag != g_LastObservedTagForManual) {
        g_LastObservedTagForManual = obsTag;
        ClearUserOpenedWindows();
    }

    if (isObserver && !g_WasInObserverLastFrame && g_Config.autoDisableFowInObserver.load()) {
        if (g_pbFow && *g_pbFow != 0) {
            *g_pbFow = 0;
            SafeRefreshFowMap();
            Log("Auto-disabled FOW on entering observer mode.");
        }
    }
    g_WasInObserverLastFrame = isObserver;

    // Auto-fix vanilla Play-as-Observed bug & optional AllowEventsInObserver (never re-enable in Pure Watch!)
    if (g_pbShowEvents && hasGs) {
        if (g_PureWatchMode.load(std::memory_order_relaxed)) {
            if (*g_pbShowEvents != 0) *g_pbShowEvents = 0;
        } else if (playerTag > 0 && g_Config.autoFixPlayAsObservedEvents.load() && *g_pbShowEvents == 0) {
            *g_pbShowEvents = 1;
            Log("Auto-fixed g_bShowEvents 0 -> 1 after taking control of Tag #%d.", playerTag);
        } else if (isObserver) {
            bool wantEvts = g_Config.allowEventsInObserver.load(std::memory_order_relaxed);
            if (wantEvts && *g_pbShowEvents == 0) *g_pbShowEvents = 1;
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

static bool IsMiscOpenerClick(void* pWin, void* pBtnNameStr) {
    char keyBuf[260], winBuf[260], parBuf[260];
    size_t kLen = 0, wLen = 0, pLen = 0;
    char keyLow[260] = {}, winLow[260] = {};
    if (SafeReadTemplateStrings(pWin, keyBuf, sizeof(keyBuf), &kLen, winBuf, sizeof(winBuf), &wLen, parBuf, sizeof(parBuf), &pLen)) {
        CopyToLower(keyBuf, kLen, keyLow, sizeof(keyLow));
        CopyToLower(winBuf, wLen, winLow, sizeof(winLow));
    }
    char btnBuf[128] = {}, btnLow[128] = {};
    size_t bLen = 0;
    if (pBtnNameStr && SafeReadCStringBytes(reinterpret_cast<const uint8_t*>(pBtnNameStr), btnBuf, sizeof(btnBuf), &bLen)) {
        CopyToLower(btnBuf, bLen, btnLow, sizeof(btnLow));
    }
    static const char* kOpenerHints[] = {
        "opener", "open_startup", "welcome", "info_screen", "startup", "topbar", "top_bar", "help", "lore"
    };
    for (const char* kw : kOpenerHints) {
        if (ContainsAny(keyLow, winLow, kw) || (btnLow[0] && std::strstr(btnLow, kw) != nullptr)) {
            return true;
        }
    }
    return ContainsTokenAny(keyLow, winLow, "intro") || ContainsToken(btnLow, "intro");
}

static void __fastcall Hook_CScriptedWindow_OnButtonClick(void* pWin, void* pBtnNameStr) {
    // Pause-safe 2.5s manual-open grace: regular mechanic click -> IndependentPanel only;
    // topbar/opener button click (e.g. TNO '?' or TFR 'open_startup_gui') -> ALSO opens MiscPopup cleanly!
    g_PanelGraceUnpausedRemMs.store(2500ULL, std::memory_order_relaxed);
    if (IsMiscOpenerClick(pWin, pBtnNameStr)) {
        g_MiscOpenerGraceUnpausedRemMs.store(2500ULL, std::memory_order_relaxed);
    }
    ScopedSpoofHuman guard(g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
    auto orig = reinterpret_cast<ScriptedWinClickFn>(g_DetourWinClick.trampoline);
    orig(pWin, pBtnNameStr);
}

template <size_t Idx>
static uint64_t __fastcall Hook_ViewSpoofSlot(void* pThis, uint64_t a2, uint64_t a3, uint64_t a4) {
    ScopedSpoofHuman guard(g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
    auto orig = reinterpret_cast<GenericVFuncFn>(g_ViewSpoofHooks[Idx].origFn);
    return orig(pThis, a2, a3, a4);
}

template <size_t Idx>
static uint64_t __fastcall Hook_CmdSpoofSlot(void* pCmd, uint64_t a2, uint64_t a3, uint64_t a4) {
    const bool isForced = MatchForcedObserverCmd(pCmd, g_CmdHookIsExec[Idx]);
    ScopedSpoofHuman guard(isForced && g_Config.spoofObservedAsHumanInUi.load(std::memory_order_relaxed));
    auto orig = reinterpret_cast<GenericVFuncFn>(g_CmdSpoofHooks[Idx].origFn);
    return orig(pCmd, a2, a3, a4);
}

template <size_t Idx>
static void __fastcall Hook_AudioEffectSlot(void* pEffect, void* pScope, void* pArg3) {
    if (g_Off.contractAudioMute && g_AudioStrOff[Idx] > 0 &&
        g_Config.blockSuperEvents.load(std::memory_order_relaxed) &&
        g_Config.muteBlockedSuperEvents.load(std::memory_order_relaxed) &&
        (!g_Config.smartFilterOnlyInObserver.load(std::memory_order_relaxed) ||
         g_FrameIsObserver.load(std::memory_order_relaxed))) {
        char nameBuf[260] = {};
        size_t len = 0;
        if (SafeReadCStringBytes(reinterpret_cast<const uint8_t*>(pEffect) + g_AudioStrOff[Idx], nameBuf, sizeof(nameBuf), &len) &&
            IsSuperEventAudioName(nameBuf, len)) {
            return; // Muted blocked super-event music/sound blast!
        }
    }
    auto orig = reinterpret_cast<AudioEffectExecFn>(g_AudioHooks[Idx].origFn);
    orig(pEffect, pScope, pArg3);
}

static void* const kViewSpoofTramps[kMaxViewSpoofHooks] = {
    (void*)&Hook_ViewSpoofSlot<0>,  (void*)&Hook_ViewSpoofSlot<1>,  (void*)&Hook_ViewSpoofSlot<2>,  (void*)&Hook_ViewSpoofSlot<3>,
    (void*)&Hook_ViewSpoofSlot<4>,  (void*)&Hook_ViewSpoofSlot<5>,  (void*)&Hook_ViewSpoofSlot<6>,  (void*)&Hook_ViewSpoofSlot<7>,
    (void*)&Hook_ViewSpoofSlot<8>,  (void*)&Hook_ViewSpoofSlot<9>,  (void*)&Hook_ViewSpoofSlot<10>, (void*)&Hook_ViewSpoofSlot<11>,
    (void*)&Hook_ViewSpoofSlot<12>, (void*)&Hook_ViewSpoofSlot<13>, (void*)&Hook_ViewSpoofSlot<14>, (void*)&Hook_ViewSpoofSlot<15>
};

static void* const kCmdSpoofTramps[kMaxCmdSpoofHooks] = {
    (void*)&Hook_CmdSpoofSlot<0>,  (void*)&Hook_CmdSpoofSlot<1>,  (void*)&Hook_CmdSpoofSlot<2>,  (void*)&Hook_CmdSpoofSlot<3>,
    (void*)&Hook_CmdSpoofSlot<4>,  (void*)&Hook_CmdSpoofSlot<5>,  (void*)&Hook_CmdSpoofSlot<6>,  (void*)&Hook_CmdSpoofSlot<7>,
    (void*)&Hook_CmdSpoofSlot<8>,  (void*)&Hook_CmdSpoofSlot<9>,  (void*)&Hook_CmdSpoofSlot<10>, (void*)&Hook_CmdSpoofSlot<11>,
    (void*)&Hook_CmdSpoofSlot<12>, (void*)&Hook_CmdSpoofSlot<13>, (void*)&Hook_CmdSpoofSlot<14>, (void*)&Hook_CmdSpoofSlot<15>,
    (void*)&Hook_CmdSpoofSlot<16>, (void*)&Hook_CmdSpoofSlot<17>, (void*)&Hook_CmdSpoofSlot<18>, (void*)&Hook_CmdSpoofSlot<19>,
    (void*)&Hook_CmdSpoofSlot<20>, (void*)&Hook_CmdSpoofSlot<21>, (void*)&Hook_CmdSpoofSlot<22>, (void*)&Hook_CmdSpoofSlot<23>,
    (void*)&Hook_CmdSpoofSlot<24>, (void*)&Hook_CmdSpoofSlot<25>, (void*)&Hook_CmdSpoofSlot<26>, (void*)&Hook_CmdSpoofSlot<27>,
    (void*)&Hook_CmdSpoofSlot<28>, (void*)&Hook_CmdSpoofSlot<29>, (void*)&Hook_CmdSpoofSlot<30>, (void*)&Hook_CmdSpoofSlot<31>,
    (void*)&Hook_CmdSpoofSlot<32>, (void*)&Hook_CmdSpoofSlot<33>
};

static void* const kAudioEffectTramps[kNumAudioHooks] = {
    (void*)&Hook_AudioEffectSlot<0>, (void*)&Hook_AudioEffectSlot<1>,
    (void*)&Hook_AudioEffectSlot<2>, (void*)&Hook_AudioEffectSlot<3>
};

static bool EvaluateShouldSuppress(WinCategory cat, int customRule, bool isObserver, bool userOpened) {
    bool smartActive = !g_Config.smartFilterOnlyInObserver.load(std::memory_order_relaxed) || isObserver;
    if (!smartActive) return false;

    // User INI [SguiAllow] / [SguiBlock] overrides take top priority!
    if (customRule > 0) return false;
    if (customRule < 0) return true;

    if (cat == WinCategory::EmbeddedHud) {
        return !g_Config.preserveEmbeddedHud.load(std::memory_order_relaxed);
    }
    if (cat == WinCategory::SuperEvent) {
        return g_Config.blockSuperEvents.load(std::memory_order_relaxed);
    }
    if (userOpened && g_Config.allowManualClickOpen.load(std::memory_order_relaxed)) {
        return false;
    }
    if (cat == WinCategory::MiscPopup) {
        return g_Config.blockMiscPopups.load(std::memory_order_relaxed);
    }
    return g_Config.blockIndependentPanels.load(std::memory_order_relaxed);
}

static void __fastcall Hook_CScriptedWindow_Update(void* pWin, bool forceUpdate) {
    bool isObserver = g_FrameIsObserver.load(std::memory_order_relaxed);
    uint32_t curEpoch = g_UserOpenEpoch.load(std::memory_order_relaxed);

    // O(1) Main-Thread pointer cache with secondary guiWinPtr generation guard (prevents mimalloc slab reuse leaks!)
    void* tmplPtr = SafeReadTemplatePtr(pWin);
    void* guiPtr  = SafeReadGuiWinPtr(pWin);
    if (g_WinPtrCache.size() > 2048) g_WinPtrCache.clear();
    auto& meta = g_WinPtrCache[pWin];
    if (meta.tmplPtr != tmplPtr || meta.guiWinPtr != guiPtr || !meta.hasName) {
        meta.tmplPtr = tmplPtr;
        meta.guiWinPtr = guiPtr;
        char keyBuf[260], winBuf[260], parBuf[260];
        size_t kLen = 0, wLen = 0, pLen = 0;
        if (SafeReadTemplateStrings(pWin, keyBuf, sizeof(keyBuf), &kLen, winBuf, sizeof(winBuf), &wLen, parBuf, sizeof(parBuf), &pLen)) {
            char keyLow[260], winLow[260], parLow[260];
            CopyToLower(keyBuf, kLen, keyLow, sizeof(keyLow));
            CopyToLower(winBuf, wLen, winLow, sizeof(winLow));
            CopyToLower(parBuf, pLen, parLow, sizeof(parLow));
            meta.customRule = CheckCustomSguiRule(keyLow, winLow);
            meta.category = ClassifyWindow(keyLow, winLow, parLow, SafeHasParentWindow(pWin));
            meta.hasName = true;
        } else {
            meta.customRule = 0;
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

    bool withinGraceForThis = false;
    if (meta.category == WinCategory::IndependentPanel) {
        withinGraceForThis = g_FrameWithinPanelGrace;
    } else if (meta.category == WinCategory::MiscPopup) {
        withinGraceForThis = g_FrameWithinMiscOpenerGrace;
    }

    bool effectiveUserOpened = meta.userOpened;
    if (withinGraceForThis && !prevVisible) {
        effectiveUserOpened = true;
    }

    bool shouldSuppress = meta.hasName && EvaluateShouldSuppress(meta.category, meta.customRule, isObserver, effectiveUserOpened);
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

    const bool trackGrace = meta.hasName &&
        ((meta.category == WinCategory::IndependentPanel && g_Config.blockIndependentPanels.load(std::memory_order_relaxed)) ||
         (meta.category == WinCategory::MiscPopup && g_Config.blockMiscPopups.load(std::memory_order_relaxed)));
    if (trackGrace) {
        bool destroyed = false, vis = false;
        SafeGetGuiWindowVisibility(pWin, destroyed, vis);
        bool liveVis = (!destroyed && vis);
        if (liveVis && !prevVisible && withinGraceForThis) {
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
                    NoteForcedObserverCmd(pCmd);
                    // Clicking vanilla Decisions / Focuses / Diplomacy actions also grants IndependentPanel manual-open grace!
                    g_PanelGraceUnpausedRemMs.store(2500ULL, std::memory_order_relaxed);
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }

    auto orig = reinterpret_cast<SessionPostCommandFn>(g_DetourPostCmd.trampoline);
    return orig(pSession, pCmd, effectiveForce);
}

// Helper: resolve global byte flag via console string XREF (clamped safely to .text!)
static volatile uint8_t* ResolveFlagNearString(HMODULE hExe, const char* str, const char* pat,
                                               int dispOff, int insnLen, bool searchBefore, size_t maxDist = 0x60) {
    uint8_t* xref = HookEngine::FindStringLeaXref(hExe, str);
    if (!xref) return nullptr;
    auto text = HookEngine::GetTextSection(hExe);
    uint8_t* start = searchBefore ? (xref - maxDist) : xref;
    if (text.base && start < text.base) start = text.base;
    if (uint8_t* hit = HookEngine::ScanPatternRange(start, maxDist, pat)) {
        return HookEngine::ResolveRipRelative(hit, dispOff, insnLen);
    }
    return nullptr;
}

// Extract MsvcString member offset from audio effect Execute(this) prologue (register-agnostic via sig_x64::DecodeInsn)
static uint32_t ExtractAudioEffectStringOffset(uint8_t* fnPtr) {
    if (!fnPtr) return 0u;
    size_t pos = 0;
    while (pos < 0x38) {
        const auto ins = sig_x64::DecodeInsn(fnPtr + pos, 0x38 - pos);
        if (ins.len == 0) break;
        // Look for LEA reg, [rcx + disp] where disp is in [0x20..0x180]
        if (!ins.has_rip_rel && ins.opcode_off < ins.len && fnPtr[pos + ins.opcode_off] == 0x8Du &&
            ins.base_reg == 1u && ins.disp_size > 0 && ins.disp32 >= 0x20 && ins.disp32 <= 0x180) {
            return static_cast<uint32_t>(ins.disp32);
        }
        pos += ins.len;
    }
    return 0u;
}

// ============================================================================
// 0-RVA Anchor-Verified Disk Signature Cache (sig_engine::RvaDiskCache V4)
// + Optional JSON Hotfix Overrides (sig_engine::OverrideTable)
// + Normalized Function Body Contracts (sig_engine::BodyContract)
// ============================================================================
enum CacheRvaSlot : uint32_t {
    kRvaMgrVtbl = 0,
    kRvaWinUpdate,
    kRvaWinClick,
    kRvaPostCmd,
    kRvaGuiRenderRec,
    kRvaIsAiVtbl,
    kRvaInGameIdlerVtbl,
    // Views
    kRvaVtFocusView,
    kRvaVtFocusInfo,
    kRvaVtDecView,
    kRvaVtDipView,
    kRvaVtTechView,
    kRvaVtPolView,
    kRvaVtEventWin,
    kRvaVtScriptedDipPopup,
    // Commands (17)
    kRvaVtCmdSgui,
    kRvaVtCmdFocus,
    kRvaVtCmdBypassFocus,
    kRvaVtCmdContFocus,
    kRvaVtCmdDec,
    kRvaVtCmdTDec,
    kRvaVtCmdEventOpt,
    kRvaVtCmdDipAct,
    kRvaVtCmdResearch,
    kRvaVtCmdUnlockRes,
    kRvaVtCmdXorRes,
    kRvaVtCmdAddIdea,
    kRvaVtCmdAddAdv,
    kRvaVtCmdRepIdea,
    kRvaVtCmdRepAdv,
    kRvaVtCmdRemIdea,
    kRvaVtCmdRemAdv,
    // Audio Effects (4)
    kRvaVtPlaySong,
    kRvaVtSoundEff,
    kRvaVtScopedPlaySong,
    kRvaVtScopedSoundEff,
    // Map Icons (4)
    kRvaVtUnitsStack,
    kRvaVtUnitsStackGroup,
    kRvaVtLandCombat,
    kRvaVtNavalCombat,
    // Globals (7)
    kRvaHumanAi,
    kRvaShowEvents,
    kRvaFow,
    kRvaNoGui,
    kRvaGameState,
    kRvaInGameIdler,
    kRvaMapIconManager,
    // Functions (5)
    kRvaChangePlayerCtor,
    kRvaChangePlayerIsValid,
    kRvaChangePlayerExec,
    kRvaDipGetCasualties,
    kRvaSetGameSpeed,
    // NDefines::NGraphics floats (9)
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
    kOffAudioSongStr,
    kOffAudioSoundStr,
    kOffAudioScopedSongStr,
    kOffAudioScopedSoundStr,
    kOffCount
};

static uint64_t GetSigTableHash() {
    static constexpr char kSchemaTag[] = "HOI4-Observer-Plus-v1.1-sig_engine-rva61-off27";
    uint64_t h = sig_engine::Fnv1a64(kSchemaTag, sizeof(kSchemaTag) - 1u);
    static const sig_engine::BodyContract kContracts[] = {
#define X(name, bind, dh1, dh2, bh1, bh2) { name, 0, dh1, dh2, bh1, bh2 },
        OBSPLUS_BODY_CONTRACT_SLOTS(X)
#undef X
        { nullptr, 0, 0, 0, 0, 0 }
    };
    const size_t nContracts = (sizeof(kContracts) / sizeof(kContracts[0])) - 1u;
    if (nContracts > 0) {
        h ^= sig_engine::ComputeContractTableHash(kContracts, nContracts);
    }
    return h;
}

static void TryAppendByteAnchor(const sig_engine::PeView& pe,
                                uint32_t fnRva,
                                std::vector<sig_engine::CacheAnchorCheck>& anchors) {
    if (!fnRva || !pe.IsTextRva(fnRva, 20u)) return;
    const uint8_t* ptr = pe.RvaToPtr(fnRva, 20u);
    if (!ptr) return;
    // Skip functions already patched by another plugin (CET ENDBR64-aware!)
    const size_t cetOff = sig_x64::ResolveCetSafePatchOffset(ptr, 20u);
    if (ptr[cetOff] == 0xE9u || ptr[cetOff] == 0xFFu || ptr[cetOff] == 0xEBu) return;
    sig_engine::CacheAnchorCheck a{};
    a.rva = fnRva;
    a.len = 16u;
    std::memcpy(a.bytes, ptr, 16u);
    anchors.push_back(a);
}

static float* ResolveGraphicsFloatDefine(HMODULE hExe, const char* defineName) {
    uint8_t* xref = HookEngine::FindStringLeaXref(hExe, defineName);
    if (!xref) return nullptr;
    auto text = HookEngine::GetTextSection(hExe);
    // Scan backwards up to 24 bytes for RIP-relative LEA into .data/.rdata (resilient to minor scheduling shifts!)
    uint8_t* scanBeg = (xref > text.base + 24) ? (xref - 24) : text.base;
    for (uint8_t* p = xref - 7; p >= scanBeg; --p) {
        if ((p[0] == 0x4C || p[0] == 0x48) && p[1] == 0x8D && ((p[2] & 0xC7) == 0x05)) {
            uint8_t* target = HookEngine::ResolveRipRelative(p, 3, 7);
            if (target && target != xref) {
                return reinterpret_cast<float*>(target);
            }
        }
    }
    return nullptr;
}

static void EvaluateContracts() {
    g_Off.contractGameState  = (g_ppGameState != nullptr) &&
                               (g_Off.gsPlayerTag > 0 && g_Off.gsPlayerTag < 0x4000) &&
                               (g_Off.gsObservedTag > 0 && g_Off.gsObservedTag < 0x4000 && g_Off.gsObservedTag != g_Off.gsPlayerTag);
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
    g_Off.contractAudioMute = (g_AudioStrOff[0] > 0 || g_AudioStrOff[1] > 0);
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

    // Optional emergency hotfix override JSON (hoi4_observe_overrides.json)
    sig_engine::OverrideTable ovTable{};
    std::wstring ovPath;
    const bool hasOverrides = sig_engine::LoadOverrideTableFromSearchDirs(
        pe, L"hoi4_observe_overrides.json", g_PluginDir.c_str(),
        reinterpret_cast<const void*>(&InitHoi4Hooks), true, ovTable, nullptr, &ovPath);
    if (hasOverrides && !ovTable.Empty()) {
        Log("[sig_engine] Loaded override table (hash=0x%016llX)", static_cast<unsigned long long>(ovTable.override_hash));
    }

    auto toRva = [&](const void* p) -> uint32_t {
        if (!p) return 0;
        uintptr_t diff = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(exeBase);
        return (diff > 0 && diff < exeImgSize) ? static_cast<uint32_t>(diff) : 0;
    };
    auto fromRva = [&](uint32_t rva) -> uint8_t* {
        return (rva > 0 && rva < exeImgSize) ? (exeBase + rva) : nullptr;
    };

    std::vector<uint32_t> rvas(kRvaCount, 0u);
    std::vector<uint32_t> offs(kOffCount, 0u);

    sig_engine::DiskCacheConfig cacheCfg{};
    cacheCfg.cache_dir      = g_PluginDir.c_str();
    cacheCfg.file_prefix    = L"hoi4_observe_sigs";
    cacheCfg.magic          = 0x3950424Fu; // 'OBP9'
    cacheCfg.format_version = sig_engine::RvaDiskCache::kFormatVersionV4;
    const uint64_t tableHash = GetSigTableHash() ^ ovTable.override_hash;

    bool loadedFromCache = false;
    if (hasFp && sig_engine::RvaDiskCache::LoadWithAnchors(
            cacheCfg, peFp, pe, tableHash, kRvaCount, kOffCount, 0u, rvas, offs, nullptr)) {
        loadedFromCache = true;
    }

    if (!loadedFromCache) {
        rvas.assign(kRvaCount, 0u);
        offs.assign(kOffCount, 0u);
        HookEngine::BuildColdScanIndices();

        void** mgrVtbl = HookEngine::FindVTableByRtti(hExe, "CScriptedWindowManager", 0);
        rvas[kRvaMgrVtbl] = toRva(mgrVtbl);
        uint8_t* pWinUpdate = nullptr;
        if (mgrVtbl) {
            auto* pMgrUpdate = reinterpret_cast<uint8_t*>(mgrVtbl[7]);
            auto fb = HookEngine::FindFunctionBounds(hExe, pMgrUpdate);
            size_t mgrLen = (fb.start && fb.end > fb.start) ? static_cast<size_t>(fb.end - fb.start) : 0x100;
            if (uint8_t* pHideSeq = HookEngine::ScanPatternRange(pMgrUpdate, mgrLen,
                    "48 8B 89 ?? ?? ?? ?? 48 85 C9 74 ?? 48 83 C1 ?? 48 8B 01 FF 90 ?? ?? ?? ??")) {
                std::memcpy(&offs[kOffWinGuiPtr], pHideSeq + 3, 4);
                offs[kOffGuiSubObj] = pHideSeq[15];
                std::memcpy(&offs[kOffGuiHideVfuncOff], pHideSeq + 21, 4);
            }
            if (uint8_t* pLoopCall = HookEngine::ScanPatternRange(pMgrUpdate, mgrLen, "48 8B 0C D8 E8 ?? ?? ?? ??")) {
                pWinUpdate = HookEngine::ResolveRipRelative(pLoopCall + 4, 1, 5);
                rvas[kRvaWinUpdate] = toRva(pWinUpdate);
            }
        }

        if (void** winSubVtbl = HookEngine::FindVTableByRtti(hExe, "CScriptedWindow", 0x28)) {
            auto* pGetName = reinterpret_cast<uint8_t*>(winSubVtbl[1]);
            if (uint8_t* pMov = HookEngine::ScanPatternRange(pGetName, 0x20, "48 8B 81 ?? ?? ?? ??")) {
                uint32_t subOff = 0;
                std::memcpy(&subOff, pMov + 3, 4);
                offs[kOffWinTemplatePtr] = subOff + 0x28;
            }
        }
        if (pWinUpdate) {
            auto fb = HookEngine::FindFunctionBounds(hExe, pWinUpdate);
            size_t winLen = (fb.start && fb.end > fb.start) ? static_cast<size_t>(fb.end - fb.start) : 0x480;
            if (uint8_t* pParentMov = HookEngine::ScanPatternRange(pWinUpdate, 0x100, "48 8B 83 ?? ?? ?? ?? 48 85 C0 74 ?? F6 80")) {
                std::memcpy(&offs[kOffWinParentPtr], pParentMov + 3, 4);
            }
            if (uint8_t* pFlagTest = HookEngine::ScanPatternRange(pWinUpdate, winLen, "F6 82 ?? ?? ?? ?? 04")) {
                std::memcpy(&offs[kOffGuiFlags], pFlagTest + 2, 4);
            }
            if (uint8_t* pVisCmp = HookEngine::ScanPatternRange(pWinUpdate, winLen, "80 BB ?? ?? ?? ?? 00 74 ?? F6 C1 08")) {
                std::memcpy(&offs[kOffWinIsVisible], pVisCmp + 2, 4);
            }
        }

        if (uint8_t* pDropXref = HookEngine::FindStringLeaXref(hExe, "Dropped command: ")) {
            auto fb = HookEngine::FindFunctionBounds(hExe, pDropXref);
            if (fb.start) {
                rvas[kRvaPostCmd] = toRva(fb.start);
                size_t headLen = static_cast<size_t>(pDropXref - fb.start);
                if (uint8_t* pCmpCanPost = HookEngine::ScanPatternRange(fb.start, headLen,
                        "45 84 C0 0F 85 ?? ?? ?? ?? ?? 38 ?? ?? ?? ?? ?? 0F 85")) {
                    std::memcpy(&offs[kOffSessCanPostCmd], pCmpCanPost + 12, 4);
                } else if (uint8_t* pCmpAlt = HookEngine::ScanPatternRange(fb.start, headLen,
                        "45 84 C0 0F 85 ?? ?? ?? ?? 38 ?? ?? ?? ?? ?? 0F 85")) {
                    std::memcpy(&offs[kOffSessCanPostCmd], pCmpAlt + 11, 4);
                }
            }
        }

        if (uint8_t* pObsXref = HookEngine::FindStringLeaXref(hExe, "Already observing.")) {
            auto fb = HookEngine::FindFunctionBounds(hExe, pObsXref);
            uint8_t* scanStart = (fb.start && fb.start < pObsXref) ? fb.start : (pObsXref - 0x40);
            if (uint8_t* pGsCmp = HookEngine::ScanPatternRange(scanStart, static_cast<size_t>(pObsXref - scanStart),
                    "48 8B 05 ?? ?? ?? ?? 83 B8 ?? ?? ?? ?? 00")) {
                rvas[kRvaGameState] = toRva(HookEngine::ResolveRipRelative(pGsCmp, 3, 7));
                std::memcpy(&offs[kOffGsPlayerTag], pGsCmp + 9, 4);
            }
            if (fb.end > pObsXref) {
                size_t tailLen = static_cast<size_t>(fb.end - pObsXref);
                if (uint8_t* pObsPair = HookEngine::ScanPatternRange(pObsXref, tailLen,
                        "8B 81 ?? ?? ?? ?? 85 C0 7F ?? 8B 81 ?? ?? ?? ??")) {
                    std::memcpy(&offs[kOffGsPlayerTag], pObsPair + 2, 4);
                    std::memcpy(&offs[kOffGsObservedTag], pObsPair + 12, 4);
                }
                if (uint8_t* pMovEvt = HookEngine::ScanPatternRange(pObsXref, tailLen, "C6 05 ?? ?? ?? ?? 00")) {
                    rvas[kRvaShowEvents] = toRva(HookEngine::ResolveRipRelative(pMovEvt, 2, 7));
                }
                if (uint8_t* pChgSeq = HookEngine::ScanPatternRange(pObsXref, tailLen,
                        "48 8B D0 4C 8D 45 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? ?? 33 D2 48 8D 4D ?? E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 48 8D 4D ?? E8 ?? ?? ?? ??")) {
                    rvas[kRvaChangePlayerCtor]    = toRva(HookEngine::ResolveRipRelative(pChgSeq + 11, 1, 5));
                    rvas[kRvaChangePlayerIsValid] = toRva(HookEngine::ResolveRipRelative(pChgSeq + 23, 1, 5));
                    rvas[kRvaChangePlayerExec]    = toRva(HookEngine::ResolveRipRelative(pChgSeq + 40, 1, 5));
                }
            }
        }

        void** idlerVtbl = HookEngine::FindVTableByRtti(hExe, "CInGameIdler", 0);
        rvas[kRvaInGameIdlerVtbl] = toRva(idlerVtbl);
        if (!rvas[kRvaShowEvents] && idlerVtbl) {
            auto* pShowEvt = reinterpret_cast<uint8_t*>(idlerVtbl[30]);
            if (uint8_t* pCmpEvt = HookEngine::ScanPatternRange(pShowEvt, 0x40, "80 3D ?? ?? ?? ?? 00")) {
                rvas[kRvaShowEvents] = toRva(HookEngine::ResolveRipRelative(pCmpEvt, 2, 7));
            }
        }

        if (uint8_t* pNoGuiStrXref = HookEngine::FindStringLeaXref(hExe, "Toggles GUI on/off")) {
            if (uint8_t* pLeaHandler = HookEngine::ScanPatternRange(pNoGuiStrXref, 0x30, "48 8D 05 ?? ?? ?? ??")) {
                uint8_t* pHandler = HookEngine::ResolveRipRelative(pLeaHandler, 3, 7);
                if (uint8_t* pSete = HookEngine::ScanPatternRange(pHandler, 0x50, "0F 94 05 ?? ?? ?? ??")) {
                    rvas[kRvaNoGui] = toRva(HookEngine::ResolveRipRelative(pSete, 3, 7));
                }
            }
        }

        static const char* kUnitDefineNames[kNumUnitFloatDefines] = {
            "UNITS_ICONS_DISTANCE_CUTOFF", "UNITS_DISTANCE_CUTOFF", "UNIT_ARROW_DISTANCE_CUTOFF",
            "MAP_ICONS_GROUP_CAM_DISTANCE", "MAP_ICONS_STATE_GROUP_CAM_DISTANCE",
            "MAP_ICONS_STRATEGIC_GROUP_CAM_DISTANCE", "MAP_ICONS_COARSE_COUNTRY_GROUPING_DISTANCE",
            "LAND_COMBAT_DISTANCE_CUTOFF", "NAVAL_COMBAT_DISTANCE_CUTOFF"
        };
        for (int i = 0; i < kNumUnitFloatDefines; ++i) {
            rvas[kRvaUnitFloat0 + i] = toRva(ResolveGraphicsFloatDefine(hExe, kUnitDefineNames[i]));
        }

        if (void** casVtbl = HookEngine::FindVTableByRtti(hExe, "CCasualtiesTrigger", 0)) {
            auto* pGetVal = reinterpret_cast<uint8_t*>(casVtbl[23]);
            if (uint8_t* pSeq = HookEngine::ScanPatternRange(pGetVal, 0x30, "E8 ?? ?? ?? ?? 48 8B 88 ?? ?? ?? ?? 48 83 C4 28 E9 ?? ?? ?? ??")) {
                uint8_t* pGetCountry = HookEngine::ResolveRipRelative(pSeq, 1, 5);
                std::memcpy(&offs[kOffCountryDiplomacy], pSeq + 8, 4);
                rvas[kRvaDipGetCasualties] = toRva(HookEngine::ResolveRipRelative(pSeq + 16, 1, 5));
                if (pGetCountry) {
                    if (uint8_t* pArr = HookEngine::ScanPatternRange(pGetCountry + 0xD0, 0x70, "48 63 C8 48 8B 87 ?? ?? ?? ?? 48 8B 04 C8")) {
                        std::memcpy(&offs[kOffGsCountriesArr], pArr + 6, 4);
                    }
                }
            }
        }
        if (void** warVtbl = HookEngine::FindVTableByRtti(hExe, "CWarOverView", 0)) {
            auto* pBase = reinterpret_cast<uint8_t*>(warVtbl[0]);
            if (uint8_t* pDate = HookEngine::ScanPatternRange(pBase, 0x1000, "48 8B 05 ?? ?? ?? ?? 8B 88 ?? ?? ?? ?? 89 4C 24")) {
                std::memcpy(&offs[kOffGsCurrentDate], pDate + 9, 4);
            }
        }

        rvas[kRvaHumanAi] = toRva((const void*)ResolveFlagNearString(hExe, "Human AI is now ON", "88 05 ?? ?? ?? ??", 2, 6, true, 0x30));

        if (uint8_t* pFowXref = HookEngine::FindStringLeaXref(hExe, "Fog of War is now ON.")) {
            auto text = HookEngine::GetTextSection(hExe);
            uint8_t* scanBeg = (pFowXref > text.base + 0x30) ? (pFowXref - 0x30) : text.base;
            if (uint8_t* pMovFow = HookEngine::ScanPatternRange(scanBeg, 0x30, "88 05 ?? ?? ?? ??")) {
                rvas[kRvaFow] = toRva(HookEngine::ResolveRipRelative(pMovFow, 2, 6));
            }
            if (uint8_t* pRefresh = HookEngine::ScanPatternRange(pFowXref, 0x40, "48 8B 0D ?? ?? ?? ?? 48 8B 01 FF 90 ?? ?? ?? ??")) {
                rvas[kRvaInGameIdler] = toRva(HookEngine::ResolveRipRelative(pRefresh, 3, 7));
                std::memcpy(&offs[kOffIdlerRefreshFowVf], pRefresh + 12, 4);
            }
        }

        if (void** isAiVtbl = HookEngine::FindVTableByRtti(hExe, "CIsAITrigger", 0)) {
            rvas[kRvaIsAiVtbl] = toRva(isAiVtbl);
            auto* pEval = reinterpret_cast<uint8_t*>(isAiVtbl[22]);
            auto fbEval = HookEngine::FindFunctionBounds(hExe, pEval);
            size_t evalLen = (fbEval.start && fbEval.end > fbEval.start)
                ? std::max<size_t>(static_cast<size_t>(fbEval.end - fbEval.start), 0x1A0) : 0x1A0;
            if (uint8_t* pExp = HookEngine::ScanPatternRange(pEval, evalLen, "0F B6 47 ?? 33 C9 3B C8 0F 94 C0")) {
                offs[kOffIsAiExpected] = pExp[3];
            }
        }

        if (uint8_t* pRClickXref = HookEngine::FindStringLeaXref(hExe, "_right_click")) {
            if (uint8_t* pCall = HookEngine::ScanPatternRange(pRClickXref, 0x60, "48 8B CF E8 ?? ?? ?? ??")) {
                rvas[kRvaWinClick] = toRva(HookEngine::ResolveRipRelative(pCall + 3, 1, 5));
            }
        }

        // Views & Commands RTTI (O(1) hash lookups in RttiIndex!)
        rvas[kRvaVtFocusView]        = toRva(HookEngine::FindVTableByRtti(hExe, "CNationalFocusView", 0));
        rvas[kRvaVtFocusInfo]        = toRva(HookEngine::FindVTableByRtti(hExe, "CNationalFocusInfoWindow", 0x18));
        rvas[kRvaVtDecView]          = toRva(HookEngine::FindVTableByRtti(hExe, "CCountryDecisionView", 0));
        rvas[kRvaVtDipView]          = toRva(HookEngine::FindVTableByRtti(hExe, "CCountryDiplomacyView", 0));
        rvas[kRvaVtTechView]         = toRva(HookEngine::FindVTableByRtti(hExe, "CCountryTechnologyView", 0));
        rvas[kRvaVtPolView]          = toRva(HookEngine::FindVTableByRtti(hExe, "CCountryPoliticsView", 0));
        rvas[kRvaVtEventWin]         = toRva(HookEngine::FindVTableByRtti(hExe, "CEventWindow", 0));
        rvas[kRvaVtScriptedDipPopup] = toRva(HookEngine::FindVTableByRtti(hExe, "CScriptedDiplomaticActionSendPopup", 0));

        rvas[kRvaVtCmdSgui]        = toRva(HookEngine::FindVTableByRtti(hExe, "CExecuteScriptedWindowEffect", 0));
        rvas[kRvaVtCmdFocus]       = toRva(HookEngine::FindVTableByRtti(hExe, "CSetNationalFocusCommand", 0));
        rvas[kRvaVtCmdBypassFocus] = toRva(HookEngine::FindVTableByRtti(hExe, "CBypassNationalFocusCommand", 0));
        rvas[kRvaVtCmdContFocus]   = toRva(HookEngine::FindVTableByRtti(hExe, "CSetContinuousFocusCommand", 0));
        rvas[kRvaVtCmdDec]         = toRva(HookEngine::FindVTableByRtti(hExe, "CSelectDecisionCommand", 0));
        rvas[kRvaVtCmdTDec]        = toRva(HookEngine::FindVTableByRtti(hExe, "CSelectTargetedDecisionCommand", 0));
        rvas[kRvaVtCmdEventOpt]    = toRva(HookEngine::FindVTableByRtti(hExe, "CSelectEventOptionCommand", 0));
        rvas[kRvaVtCmdDipAct]      = toRva(HookEngine::FindVTableByRtti(hExe, "CDiplomaticActionCommand", 0));
        rvas[kRvaVtCmdResearch]    = toRva(HookEngine::FindVTableByRtti(hExe, "CSetResearchCommand", 0));
        rvas[kRvaVtCmdUnlockRes]   = toRva(HookEngine::FindVTableByRtti(hExe, "CUnlockResearchCommand", 0));
        rvas[kRvaVtCmdXorRes]      = toRva(HookEngine::FindVTableByRtti(hExe, "CSetXORResearchCommand", 0));
        rvas[kRvaVtCmdAddIdea]     = toRva(HookEngine::FindVTableByRtti(hExe, "CAddIdeaCommand", 0));
        rvas[kRvaVtCmdAddAdv]      = toRva(HookEngine::FindVTableByRtti(hExe, "CAddAdvisorCommand", 0));
        rvas[kRvaVtCmdRepIdea]     = toRva(HookEngine::FindVTableByRtti(hExe, "CReplaceIdeaCommand", 0));
        rvas[kRvaVtCmdRepAdv]      = toRva(HookEngine::FindVTableByRtti(hExe, "CReplaceAdvisorCommand", 0));
        rvas[kRvaVtCmdRemIdea]     = toRva(HookEngine::FindVTableByRtti(hExe, "CRemoveIdeaCommand", 0));
        rvas[kRvaVtCmdRemAdv]      = toRva(HookEngine::FindVTableByRtti(hExe, "CRemoveAdvisorCommand", 0));

        // Audio Effects (Super Event Mute)
        void** vtSong   = HookEngine::FindVTableByRtti(hExe, "CPlaySongEffect", 0);
        void** vtSnd    = HookEngine::FindVTableByRtti(hExe, "CSoundEffect", 0);
        void** vtScSong = HookEngine::FindVTableByRtti(hExe, "CScopedPlaySongEffect", 0);
        void** vtScSnd  = HookEngine::FindVTableByRtti(hExe, "CScopedSoundEffect", 0);
        rvas[kRvaVtPlaySong]       = toRva(vtSong);
        rvas[kRvaVtSoundEff]       = toRva(vtSnd);
        rvas[kRvaVtScopedPlaySong] = toRva(vtScSong);
        rvas[kRvaVtScopedSoundEff] = toRva(vtScSnd);
        if (vtSong)   offs[kOffAudioSongStr]        = ExtractAudioEffectStringOffset(reinterpret_cast<uint8_t*>(vtSong[13]));
        if (vtSnd)    offs[kOffAudioSoundStr]       = ExtractAudioEffectStringOffset(reinterpret_cast<uint8_t*>(vtSnd[13]));
        if (vtScSong) offs[kOffAudioScopedSongStr]  = offs[kOffAudioSongStr];
        if (vtScSnd)  offs[kOffAudioScopedSoundStr] = offs[kOffAudioSoundStr];

        // Map Icons & Unit Counter Scaling
        rvas[kRvaVtUnitsStack]      = toRva(HookEngine::FindVTableByRtti(hExe, "CUnitsStackMapIcon", 0));
        rvas[kRvaVtUnitsStackGroup] = toRva(HookEngine::FindVTableByRtti(hExe, "CUnitsStackMapIconGroup", 0));
        rvas[kRvaVtLandCombat]      = toRva(HookEngine::FindVTableByRtti(hExe, "CLandCombatMapIcon", 0));
        rvas[kRvaVtNavalCombat]     = toRva(HookEngine::FindVTableByRtti(hExe, "CNavalCombatMapIcon", 0));

        if (void** vtMapMgr = HookEngine::FindVTableByRtti(hExe, "CMapIconManagerImpl", 0)) {
            auto* pFn4 = reinterpret_cast<uint8_t*>(vtMapMgr[4]);
            if (uint8_t* pCallInit = HookEngine::ScanPatternRange(pFn4, 0x40, "E8 ?? ?? ?? ??")) {
                uint8_t* pInit = HookEngine::ResolveRipRelative(pCallInit, 1, 5);
                if (uint8_t* pStoreCont = HookEngine::ScanPatternRange(pInit, 0x90, "FF D6 48 89 83 ?? ?? ?? ??")) {
                    std::memcpy(&offs[kOffMapIconsContainer], pStoreCont + 5, 4);
                }
            }
            auto* pFn5 = reinterpret_cast<uint8_t*>(vtMapMgr[5]);
            if (uint8_t* pBucketsSeq = HookEngine::ScanPatternRange(pFn5, 0x60, "41 BC ?? ?? ?? ?? 48 8D B5 ?? ?? ?? ??")) {
                std::memcpy(&offs[kOffMapIconBucketCount], pBucketsSeq + 2, 4);
                std::memcpy(&offs[kOffMapIconBuckets], pBucketsSeq + 9, 4);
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
                            rvas[kRvaMapIconManager] = toRva(HookEngine::ResolveRipRelative(pMov, 3, 7));
                            return false;
                        }
                    }
                    return true;
                });
            }
        }

        if (rvas[kRvaNoGui]) {
            uint8_t* pGuiRender = nullptr;
            sig_engine::ForEachDataXrefTo(pe, rvas[kRvaNoGui], [&](uint32_t insnRva, uint8_t) -> bool {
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
                    std::memcpy(&offs[kOffGuiMainRoot], pRootLea + 3, 4);
                    if (uint8_t* pCallRec = HookEngine::ScanPatternRange(pRootLea, 0x60, "48 8B CE 48 89 5C 24 20 E8 ?? ?? ?? ??")) {
                        rvas[kRvaGuiRenderRec] = toRva(HookEngine::ResolveRipRelative(pCallRec + 8, 1, 5));
                    }
                }
            }
            if (uint8_t* pGuiRenderRec = fromRva(rvas[kRvaGuiRenderRec])) {
                if (uint8_t* pPrepCall = HookEngine::ScanPatternRange(pGuiRenderRec, 0x100,
                        "88 64 24 28 48 89 44 24 20 E8 ?? ?? ?? ??")) {
                    uint8_t* pPrep = HookEngine::ResolveRipRelative(pPrepCall + 9, 1, 5);
                    if (pPrep) {
                        if (uint8_t* pScl = HookEngine::ScanPatternRange(pPrep, 0xB0, "F3 0F 10 89 ?? ?? ?? ??")) {
                            std::memcpy(&offs[kOffNodeScale], pScl + 4, 4);
                        }
                    }
                }
            }
        }

        if (void** vtPause = HookEngine::FindVTableByRtti(hExe, "CPauseGame", 0)) {
            auto* pExec = reinterpret_cast<uint8_t*>(vtPause[10]);
            if (uint8_t* pIsP = HookEngine::ScanPatternRange(pExec, 0x50, "FF 90 ?? ?? ?? ??")) {
                std::memcpy(&offs[kOffIdlerIsPausedVf], pIsP + 2, 4);
            }
            if (uint8_t* pSetP = HookEngine::ScanPatternRange(pExec, 0x50, "FF A0 ?? ?? ?? ??")) {
                std::memcpy(&offs[kOffIdlerSetPausedVf], pSetP + 2, 4);
            }
        }
        if (void** vtSpd = HookEngine::FindVTableByRtti(hExe, "CSetGameSpeedCommand", 0)) {
            auto* pExec = reinterpret_cast<uint8_t*>(vtSpd[10]);
            if (uint8_t* pTail = HookEngine::ScanPatternRange(pExec, 0x160,
                    "8B 57 ?? 48 8B 0D ?? ?? ?? ?? 48 83 C4 30 5F E9 ?? ?? ?? ??")) {
                uint8_t* pSetSpd = HookEngine::ResolveRipRelative(pTail + 15, 1, 5);
                if (pSetSpd) {
                    rvas[kRvaSetGameSpeed] = toRva(pSetSpd);
                    if (uint8_t* pMovSpd = HookEngine::ScanPatternRange(pSetSpd, 0x30, "89 91 ?? ?? ?? ??")) {
                        std::memcpy(&offs[kOffGsSpeed], pMovSpd + 2, 4);
                    }
                }
            }
        }

        HookEngine::ReleaseColdScanIndices();
    }

    // Apply optional JSON hotfix overrides (zero-recompile patch resilience!)
    if (!ovTable.Empty()) {
        auto ovSym = [&](const char* name, CacheRvaSlot slot) {
            uint32_t v = 0; if (ovTable.LookupSym(name, v)) rvas[slot] = v;
        };
        auto ovOff = [&](const char* name, CacheOffSlot slot) {
            uint32_t v = 0; if (ovTable.LookupOff(name, v)) offs[slot] = v;
        };
        ovSym("CScriptedWindow::Update", kRvaWinUpdate);
        ovSym("CScriptedWindow::OnButtonClick", kRvaWinClick);
        ovSym("CSession::PostCommand", kRvaPostCmd);
        ovSym("CGui::RenderRecursive", kRvaGuiRenderRec);
        ovOff("gsPlayerTag", kOffGsPlayerTag);
        ovOff("gsObservedTag", kOffGsObservedTag);
        ovOff("sessCanPostCmd", kOffSessCanPostCmd);
        ovOff("winTemplatePtr", kOffWinTemplatePtr);
        ovOff("winGuiPtr", kOffWinGuiPtr);
        ovOff("winParentPtr", kOffWinParentPtr);
        ovOff("offNodeScale", kOffNodeScale);
    }

    // Unpack RVAs & offsets into runtime globals
    void** mgrVtbl     = reinterpret_cast<void**>(fromRva(rvas[kRvaMgrVtbl]));
    uint8_t* pWinUpdate    = fromRva(rvas[kRvaWinUpdate]);
    uint8_t* pWinClick     = fromRva(rvas[kRvaWinClick]);
    uint8_t* pPostCmd      = fromRva(rvas[kRvaPostCmd]);
    uint8_t* pGuiRenderRec = fromRva(rvas[kRvaGuiRenderRec]);
    void** isAiVtbl    = reinterpret_cast<void**>(fromRva(rvas[kRvaIsAiVtbl]));
    g_InGameIdlerVtbl   = reinterpret_cast<void**>(fromRva(rvas[kRvaInGameIdlerVtbl]));
    g_VtUnitsStack      = reinterpret_cast<void**>(fromRva(rvas[kRvaVtUnitsStack]));
    g_VtUnitsStackGroup = reinterpret_cast<void**>(fromRva(rvas[kRvaVtUnitsStackGroup]));
    g_VtLandCombat      = reinterpret_cast<void**>(fromRva(rvas[kRvaVtLandCombat]));
    g_VtNavalCombat     = reinterpret_cast<void**>(fromRva(rvas[kRvaVtNavalCombat]));

    g_pbHumanAI        = fromRva(rvas[kRvaHumanAi]);
    g_pbShowEvents     = fromRva(rvas[kRvaShowEvents]);
    g_pbFow            = fromRva(rvas[kRvaFow]);
    g_pbNoGui          = fromRva(rvas[kRvaNoGui]);
    g_ppGameState      = reinterpret_cast<void* volatile*>(fromRva(rvas[kRvaGameState]));
    g_ppInGameIdler    = reinterpret_cast<void* volatile*>(fromRva(rvas[kRvaInGameIdler]));
    g_ppMapIconManager = reinterpret_cast<void* volatile*>(fromRva(rvas[kRvaMapIconManager]));

    g_FnChangePlayerCtor    = reinterpret_cast<ChangePlayerCtorFn>(fromRva(rvas[kRvaChangePlayerCtor]));
    g_FnChangePlayerIsValid = reinterpret_cast<ChangePlayerIsValidFn>(fromRva(rvas[kRvaChangePlayerIsValid]));
    g_FnChangePlayerExec    = reinterpret_cast<ChangePlayerExecFn>(fromRva(rvas[kRvaChangePlayerExec]));
    g_FnDipGetCasualties    = reinterpret_cast<DipGetTotalCasualtiesFn>(fromRva(rvas[kRvaDipGetCasualties]));
    g_FnSetGameSpeed        = reinterpret_cast<SetGameSpeedFn>(fromRva(rvas[kRvaSetGameSpeed]));
    for (int i = 0; i < kNumUnitFloatDefines; ++i) {
        g_pUnitFloats[i] = reinterpret_cast<float*>(fromRva(rvas[kRvaUnitFloat0 + i]));
    }

    g_Off.gsPlayerTag          = offs[kOffGsPlayerTag];
    g_Off.gsObservedTag        = offs[kOffGsObservedTag];
    g_Off.sessCanPostCmd       = offs[kOffSessCanPostCmd];
    g_Off.winTemplatePtr       = offs[kOffWinTemplatePtr];
    g_Off.winGuiPtr            = offs[kOffWinGuiPtr];
    g_Off.winParentPtr         = offs[kOffWinParentPtr];
    g_Off.winIsVisible         = offs[kOffWinIsVisible];
    g_Off.guiSubObj            = offs[kOffGuiSubObj];
    g_Off.guiFlags             = offs[kOffGuiFlags];
    g_Off.guiHideVfuncOff      = offs[kOffGuiHideVfuncOff];
    g_Off.isAiExpected         = offs[kOffIsAiExpected];
    g_Off.idlerRefreshFowVf    = offs[kOffIdlerRefreshFowVf];
    g_Off.countryDiplomacy     = offs[kOffCountryDiplomacy];
    g_Off.gsCountriesArr       = offs[kOffGsCountriesArr];
    g_Off.gsCurrentDate        = offs[kOffGsCurrentDate];
    g_Off.offMapIconsContainer = offs[kOffMapIconsContainer];
    g_Off.offMapIconBuckets    = offs[kOffMapIconBuckets];
    g_Off.mapIconBucketCount   = offs[kOffMapIconBucketCount];
    g_Off.offGuiMainRoot       = offs[kOffGuiMainRoot];
    g_Off.offNodeScale         = offs[kOffNodeScale];
    g_Off.offIdlerIsPausedVf   = offs[kOffIdlerIsPausedVf];
    g_Off.offIdlerSetPausedVf  = offs[kOffIdlerSetPausedVf];
    g_Off.offGsSpeed           = offs[kOffGsSpeed];
    g_AudioStrOff[0]           = offs[kOffAudioSongStr];
    g_AudioStrOff[1]           = offs[kOffAudioSoundStr];
    g_AudioStrOff[2]           = offs[kOffAudioScopedSongStr];
    g_AudioStrOff[3]           = offs[kOffAudioScopedSoundStr];

    EvaluateContracts();

    // Verify normalized BodyContracts (struct-displacement hashes) and auto-sleep any drifted subsystem!
    {
        uint32_t rvaMgrUpdate = (mgrVtbl && mgrVtbl[7]) ? toRva(mgrVtbl[7]) : 0u;
        uint32_t rvaIsAiEval  = (isAiVtbl && isAiVtbl[22]) ? toRva(isAiVtbl[22]) : 0u;
        enum BodyBind : uint32_t {
            kBindWinUpdate = 1, kBindPostCmd = 2, kBindIsAi = 3, kBindGuiRec = 4, kBindObsSw = 5, kBindWarStats = 6
        };
        auto resolveBindRva = [&](uint32_t bind) -> uint32_t {
            switch (bind) {
                case kBindWinUpdate: return rvas[kRvaWinUpdate];
                case kBindPostCmd:   return rvas[kRvaPostCmd];
                case kBindIsAi:      return rvaIsAiEval;
                case kBindGuiRec:    return rvas[kRvaGuiRenderRec];
                case kBindObsSw:     return rvas[kRvaChangePlayerExec];
                case kBindWarStats:  return rvas[kRvaDipGetCasualties];
                default:             return rvaMgrUpdate;
            }
        };
        std::vector<sig_engine::BodyContractTarget> bcTargets;
        std::vector<uint32_t> bcBinds;
#define X(name, bind, dh1, dh2, bh1, bh2) \
        { sig_engine::BodyContractTarget t{}; t.entry = { name, 0, dh1, dh2, bh1, bh2 }; \
          t.rva = resolveBindRva(bind); \
          bool isPreHooked = false; \
          if (t.rva != 0u) { \
              auto oi = eng::compat::InspectTargetOwnership(pe.base + t.rva, pe.base); \
              isPreHooked = (oi.kind == eng::compat::OwnerKind::ForeignModule || oi.kind == eng::compat::OwnerKind::ForeignAnonymous); \
          } \
          t.enabled = (t.rva != 0u && !isPreHooked); \
          bcTargets.push_back(t); bcBinds.push_back(bind); }
        OBSPLUS_BODY_CONTRACT_SLOTS(X)
#undef X
        if (!bcTargets.empty()) {
            char sleptNames[256] = {};
            size_t sleptPos = 0;
            auto bcRes = sig_engine::VerifyAndAutoSleepContracts(
                pe, bcTargets.data(), bcTargets.size(),
                sig_engine::BodyContractMode::kStructDispSafe,
                [&](size_t idx, const sig_engine::BodyContract& spec, const sig_engine::BodyContractDigest&) {
                    sig_engine::AppendSleptContractName(sleptNames, sizeof(sleptNames), sleptPos, spec.name);
                    switch (bcBinds[idx]) {
                        case kBindWinUpdate: g_Off.contractWinStruct = false; break;
                        case kBindPostCmd:   g_Off.contractPostCmd = false; break;
                        case kBindIsAi:      g_Off.contractIsAi = false; break;
                        case kBindGuiRec:    g_Off.contractMapIconScale = false; break;
                        case kBindObsSw:     g_Off.contractObserveSwitch = false; break;
                        case kBindWarStats:  g_Off.contractWarStats = false; break;
                    }
                });
            Log("[BodyContract] %u/%u verified, %u slept (%s)",
                bcRes.verified, bcRes.checked, bcRes.slept, sleptPos ? sleptNames : "none");
        }
    }

    // Apply optional override-table force-disable subsystem switches
    if (ovTable.IsSubsystemForceDisabled("map_icon_scale")) g_Off.contractMapIconScale = false;
    if (ovTable.IsSubsystemForceDisabled("audio_mute"))     g_Off.contractAudioMute = false;
    if (ovTable.IsSubsystemForceDisabled("war_stats"))      g_Off.contractWarStats = false;
    if (ovTable.IsSubsystemForceDisabled("observe_switch")) g_Off.contractObserveSwitch = false;

    // Only persist V4 cache when core contracts succeeded (prevents partial-scan cache poisoning!)
    if (!loadedFromCache && hasFp && g_Off.contractGameState && g_Off.contractWinStruct && g_Off.contractPostCmd) {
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

    QueryPerformanceCounter(&t1);
    double ms = (freq.QuadPart > 0) ? (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart : 0.0;
    Log("[sig_engine 0-RVA] hoi4.exe(ts=0x%08X img=0x%08X) resolved in %.2fms (%s)",
        exeTs, exeImgSize, ms, loadedFromCache ? "v4_anchor_cache" : "fresh_cold_index");
    Log("[CONTRACT] GameState=%d WinStruct=%d WinParent=%d PostCmd=%d IsAI=%d FowRef=%d ObsSw=%d WarStats=%d UnitBoost=%d BoxScale=%d TimeCtrl=%d AudioMute=%d NoGui=%d",
        (int)g_Off.contractGameState, (int)g_Off.contractWinStruct, (int)g_Off.contractWinParent,
        (int)g_Off.contractPostCmd, (int)g_Off.contractIsAi, (int)g_Off.contractFowRefresh,
        (int)g_Off.contractObserveSwitch, (int)g_Off.contractWarStats, (int)g_Off.contractUnitBoost,
        (int)g_Off.contractMapIconScale, (int)g_Off.contractTimeControl, (int)g_Off.contractAudioMute,
        (int)(g_pbNoGui != nullptr));

    int viewHooksInstalled = 0;
    int cmdHooksInstalled  = 0;
    int audioHooksInstalled = 0;

    {
        HookEngine::ScopedCrossPluginHookLock crossLock(5000);
        perf_hook::PatchTransaction tx(true);

        if (isAiVtbl && g_Off.contractIsAi) {
            HookEngine::InstallVTableHook(g_VtIsAiEval, isAiVtbl, 22, &Hook_CIsAITrigger_Eval, "CIsAITrigger::Eval");

            struct ViewSlotSpec { CacheRvaSlot rvaSlot; size_t vtIdx; const char* name; };
            static const ViewSlotSpec kViews[] = {
                { kRvaVtFocusView,        2,  "CNationalFocusView::Upd2" },
                { kRvaVtFocusView,        4,  "CNationalFocusView::Upd4" },
                { kRvaVtFocusInfo,        0,  "CNationalFocusInfoWindow::Upd" },
                { kRvaVtDecView,          2,  "CCountryDecisionView::Upd2" },
                { kRvaVtDecView,          4,  "CCountryDecisionView::Upd4" },
                { kRvaVtDipView,          2,  "CCountryDiplomacyView::Upd2" },
                { kRvaVtDipView,          4,  "CCountryDiplomacyView::Upd4" },
                { kRvaVtTechView,         2,  "CCountryTechnologyView::Upd2" },
                { kRvaVtTechView,         4,  "CCountryTechnologyView::Upd4" },
                { kRvaVtPolView,          2,  "CCountryPoliticsView::Upd2" },
                { kRvaVtPolView,          4,  "CCountryPoliticsView::Upd4" },
                { kRvaVtEventWin,         2,  "CEventWindow::Upd" },
                { kRvaVtScriptedDipPopup, 1,  "CScriptedDipPopup::Upd1" },
                { kRvaVtScriptedDipPopup, 11, "CScriptedDipPopup::Upd11" },
            };
            size_t vi = 0;
            for (const auto& vs : kViews) {
                if (vi >= kMaxViewSpoofHooks) break;
                void** vt = reinterpret_cast<void**>(fromRva(rvas[vs.rvaSlot]));
                if (vt && HookEngine::InstallVTableHook(g_ViewSpoofHooks[vi], vt, vs.vtIdx, kViewSpoofTramps[vi], vs.name)) {
                    ++viewHooksInstalled;
                }
                ++vi;
            }

            struct CmdClassSpec { CacheRvaSlot rvaSlot; const char* name; };
            static const CmdClassSpec kCmds[] = {
                { kRvaVtCmdSgui,        "CExecuteScriptedWindowEffect" },
                { kRvaVtCmdFocus,       "CSetNationalFocusCommand" },
                { kRvaVtCmdBypassFocus, "CBypassNationalFocusCommand" },
                { kRvaVtCmdContFocus,   "CSetContinuousFocusCommand" },
                { kRvaVtCmdDec,         "CSelectDecisionCommand" },
                { kRvaVtCmdTDec,        "CSelectTargetedDecisionCommand" },
                { kRvaVtCmdEventOpt,    "CSelectEventOptionCommand" },
                { kRvaVtCmdDipAct,      "CDiplomaticActionCommand" },
                { kRvaVtCmdResearch,    "CSetResearchCommand" },
                { kRvaVtCmdUnlockRes,   "CUnlockResearchCommand" },
                { kRvaVtCmdXorRes,      "CSetXORResearchCommand" },
                { kRvaVtCmdAddIdea,     "CAddIdeaCommand" },
                { kRvaVtCmdAddAdv,      "CAddAdvisorCommand" },
                { kRvaVtCmdRepIdea,     "CReplaceIdeaCommand" },
                { kRvaVtCmdRepAdv,      "CReplaceAdvisorCommand" },
                { kRvaVtCmdRemIdea,     "CRemoveIdeaCommand" },
                { kRvaVtCmdRemAdv,      "CRemoveAdvisorCommand" },
            };
            size_t ci = 0;
            for (const auto& cs : kCmds) {
                if (ci + 1 >= kMaxCmdSpoofHooks) break;
                void** vt = reinterpret_cast<void**>(fromRva(rvas[cs.rvaSlot]));
                if (vt) {
                    g_CmdHookIsExec[ci] = false;
                    if (HookEngine::InstallVTableHook(g_CmdSpoofHooks[ci], vt, 9, kCmdSpoofTramps[ci], cs.name)) ++cmdHooksInstalled;
                    g_CmdHookIsExec[ci + 1] = true;
                    if (HookEngine::InstallVTableHook(g_CmdSpoofHooks[ci + 1], vt, 10, kCmdSpoofTramps[ci + 1], cs.name)) ++cmdHooksInstalled;
                }
                ci += 2;
            }
        }

        // Super Event Audio Mute vtable hooks
        if (g_Off.contractAudioMute) {
            const CacheRvaSlot audioRvas[kNumAudioHooks] = {
                kRvaVtPlaySong, kRvaVtSoundEff, kRvaVtScopedPlaySong, kRvaVtScopedSoundEff
            };
            const char* audioNames[kNumAudioHooks] = {
                "CPlaySongEffect::Exec", "CSoundEffect::Exec",
                "CScopedPlaySongEffect::Exec", "CScopedSoundEffect::Exec"
            };
            for (size_t ai = 0; ai < kNumAudioHooks; ++ai) {
                void** vt = reinterpret_cast<void**>(fromRva(rvas[audioRvas[ai]]));
                if (vt && g_AudioStrOff[ai] > 0 &&
                    HookEngine::InstallVTableHook(g_AudioHooks[ai], vt, 13, kAudioEffectTramps[ai], audioNames[ai])) {
                    ++audioHooksInstalled;
                }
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

        tx.Commit();
    }

    const auto hStats = perf_hook::GetHookStats();
    const size_t nConflicts = perf_hook::GetHookConflictCount();
    Log("Hooks installed: Mgr=%d Win=%d Click=%d Cmd=%d IsAI=%d(views=%d cmds=%d) Audio=%d GuiRec=%d(%s%s%s) | engine_core(vt=%zu near5=%zu abs14=%zu wx=%d conflicts=%zu)",
        (int)g_VtMgrUpdate.installed, (int)g_DetourWinUpdate.installed,
        (int)g_DetourWinClick.installed, (int)g_DetourPostCmd.installed,
        (int)g_VtIsAiEval.installed, viewHooksInstalled, cmdHooksInstalled, audioHooksInstalled,
        (int)g_DetourGuiRenderRec.installed, g_DetourGuiRenderRec.ModeTag(),
        g_DetourGuiRenderRec.foreignOwner[0] ? ":" : "",
        g_DetourGuiRenderRec.foreignOwner,
        hStats.vtable_hooks, hStats.inline_near5_hooks, hStats.inline_abs14_hooks,
        (int)hStats.pool_is_wx_sealed, nConflicts);

    for (size_t i = 0; i < nConflicts; ++i) {
        perf_hook::HookConflict cf{};
        if (perf_hook::GetHookConflict(i, &cf)) {
            Log("  [HookConflict #%zu] rejected=%s(0x%llX) overlapped existing=%s(0x%llX)",
                i, cf.rejected_name, static_cast<unsigned long long>(cf.rejected_addr),
                cf.existing_name, static_cast<unsigned long long>(cf.existing_addr));
        }
    }

    return g_VtMgrUpdate.installed || g_DetourWinUpdate.installed || g_DetourPostCmd.installed;
}

void ShutdownHoi4Hooks() {
    HookEngine::RemoveVTableHook(g_VtMgrUpdate);
    for (auto& h : g_AudioHooks)     HookEngine::RemoveVTableHook(h);
    for (auto& h : g_CmdSpoofHooks)  HookEngine::RemoveVTableHook(h);
    for (auto& h : g_ViewSpoofHooks) HookEngine::RemoveVTableHook(h);
    HookEngine::RemoveVTableHook(g_VtIsAiEval);

    HookEngine::RemoveDetour(g_DetourGuiRenderRec);
    HookEngine::RemoveDetour(g_DetourPostCmd);
    HookEngine::RemoveDetour(g_DetourWinClick);
    HookEngine::RemoveDetour(g_DetourWinUpdate);
}

bool IsPureWatchModeActive() {
    return g_PureWatchMode.load(std::memory_order_relaxed);
}

bool IsGamePaused() {
    return g_SnapIsPaused.load(std::memory_order_relaxed);
}

int GetGameSpeed() {
    return g_SnapGameSpeed.load(std::memory_order_relaxed);
}

bool HasTimeControls() {
    return g_Off.contractTimeControl;
}

void RequestSetGameSpeed(int speed1to5) {
    if (speed1to5 < 1) speed1to5 = 1;
    if (speed1to5 > 5) speed1to5 = 5;
    g_PendingSetSpeed.store(speed1to5, std::memory_order_relaxed);
}

void RequestObserveCountry(int32_t countryTag) {
    if (countryTag > 0) {
        g_PendingObserveTag.store(countryTag, std::memory_order_relaxed);
    }
}

int GetEffectiveUnitCounterScalePct() {
    if (g_PureWatchMode.load(std::memory_order_relaxed)) {
        return g_Config.unitCounterScalePct.load(std::memory_order_relaxed);
    }
    return 100;
}

void StepUnitCounterScale(int delta) {
    static const int kSteps[] = { 60, 75, 100, 135, 165 };
    int cur = g_Config.unitCounterScalePct.load(std::memory_order_relaxed);
    int idx = 0;
    for (int i = 0; i < 5; ++i) {
        if (kSteps[i] == cur) { idx = i; break; }
    }
    idx = (idx + delta + 5) % 5;
    int nxt = kSteps[idx];
    g_Config.unitCounterScalePct.store(nxt, std::memory_order_relaxed);
    RequestSaveConfigAsync();
    Log("Pure Watch Unit Counter Scale -> %d%%", nxt);
}

void CycleUnitCounterScale() {
    StepUnitCounterScale(+1);
}

WarWatchSnapshot GetWarWatchSnapshot() {
    std::lock_guard<std::mutex> lk(g_WarWatchMutex);
    return g_WarWatchSnap;
}

RuntimeStatus GetRuntimeStatus() {
    RuntimeStatus st;
    st.hasHumanAiFlag    = (g_pbHumanAI != nullptr);
    st.hasFowFlag        = (g_pbFow != nullptr);
    st.hasObserveSwitch  = g_Off.contractObserveSwitch;
    st.pureWatchMode     = g_PureWatchMode.load(std::memory_order_relaxed);
    st.inGame            = g_SnapInMatch.load(std::memory_order_relaxed);
    st.isObserver        = g_SnapIsObserver.load(std::memory_order_relaxed);
    st.canSwitchToPlayer = g_SnapCanSwitchToPlayer.load(std::memory_order_relaxed);
    st.isPaused          = g_SnapIsPaused.load(std::memory_order_relaxed);
    st.gameSpeed         = g_SnapGameSpeed.load(std::memory_order_relaxed);
    st.fowEnabled        = g_SnapFowEnabled.load(std::memory_order_relaxed);
    st.humanAiEnabled    = g_SnapHumanAiEnabled.load(std::memory_order_relaxed);
    return st;
}

void RequestEngineFlagAction(EngineFlagAction action) {
    g_PendingFlagMask.fetch_or(1u << static_cast<int>(action), std::memory_order_relaxed);
}

void RequestForceRefreshAllWindows() {
    g_PendingForceRefresh.store(true, std::memory_order_relaxed);
}

} // namespace ObsPlus
