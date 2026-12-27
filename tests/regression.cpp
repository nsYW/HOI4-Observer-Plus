// Offline white-box tests. No game process, installed DLL or real save is needed.
#include "../src/config.cpp"
#include "../src/hoi4_hooks.cpp"
#include "../src/overlay_ui.cpp"
#include <cstddef>

#pragma comment(lib, "d3d11.lib")

namespace {
using namespace ObsPlus;
int failures = 0;
int checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { \
    std::printf("FAIL at line %d: %s\n", __LINE__, #expr); ++failures; } } while (false)

struct Nation {
    uint64_t reserved = 0;
    int32_t tag = 7;
    int32_t pad = 0;
    std::string name = "AAA";
    int64_t* losses = nullptr;
};
struct Game {
    int32_t reserved = 0;
    int32_t hours = (5000 + 1940) * 365 * 24;
    int32_t player = 7;
    int32_t obs = 0;
    int32_t speed = 2;
    Nation** nations = nullptr;
    int32_t cap = 1, count = 1;
};
static_assert(offsetof(Nation, name) == 16);
static_assert(offsetof(Game, count) - offsetof(Game, nations) == 12);

Game game;
void* world = &game;
bool acceptChange = true, ignoreChange = false, paused = false;
uint8_t noGui = 0, events = 1, humanAi = 0, fog = 1;
int plays = 0;
int64_t losses = 100;
Nation nation;
Nation* nationPtr = &nation;
bool Paused(void*) { return paused; }
void Pause(void*, bool val, const void*) { paused = val; }
void* methods[] = { nullptr, (void*)&Paused, (void*)&Pause };
void** table = methods;
void* idler = &table;

void* Construct(void* p, const int32_t* a, const int32_t* b) {
    int32_t vals[] = { *a, *b };
    std::memcpy(p, vals, sizeof vals);
    return p;
}
void Execute(void* p) {
    if (ignoreChange) return;
    int32_t vals[2];
    std::memcpy(vals, p, sizeof vals);
    auto& g = *static_cast<Game*>(world);
    g.player = vals[0];
    g.obs = vals[1];
}
void Render() {
    unsigned char gui[100]{};
    Hook_CGui_RenderRecursive(gui, nullptr, gui + 16, nullptr, nullptr, nullptr, nullptr, 1.0f);
}
void Tick() { Hook_CScriptedWindowManager_Update(nullptr); }
void Sample() { g_LastWarScanMs = 0; Tick(); }
void Action(EngineFlagAction a) { RequestEngineFlagAction(a); Tick(); }
void Enter() { Action(EngineFlagAction::EnterPureWatchMode); }
void Escape() {
    CHECK(HandleOverlayMessage(nullptr, nullptr, WM_KEYDOWN, VK_ESCAPE, 0));
    Tick();
    CHECK(HandleOverlayMessage(nullptr, nullptr, WM_KEYUP, VK_ESCAPE, 0));
}
void Lobby() {
    world = nullptr;
    idler = nullptr;
    Tick();
    SyncNotices(false, false);
}
void Start() {
    Lobby();
    game = Game{};
    game.nations = &nationPtr;
    losses = 100;
    idler = &table;
    world = &game;
    acceptChange = true;
    ignoreChange = paused = false;
    noGui = humanAi = 0;
    events = fog = 1;
    g_Config.autoFixPlayAsObservedEvents = true;
    g_Config.allowEventsInObserver = false;
    g_Config.autoUnpausePureWatch = false;
    g_Config.cumulativeCasualties = true;
    Tick();
}
void Init() {
    nation.losses = &losses;
    g_ppGameState = &world;
    g_ppInGameIdler = &idler;
    g_InGameIdlerVtbl = table;
    g_Off.gsPlayerTag = offsetof(Game, player);
    g_Off.gsObservedTag = offsetof(Game, obs);
    g_Off.gsCurrentDate = offsetof(Game, hours);
    g_Off.gsCountriesArr = offsetof(Game, nations);
    g_Off.offGsSpeed = offsetof(Game, speed);
    g_Off.countryDiplomacy = offsetof(Nation, losses);
    g_Off.offGuiMainRoot = 16;
    g_Off.offIdlerIsPausedVf = 8;
    g_Off.offIdlerSetPausedVf = 16;
    g_Off.contractGameState = g_Off.contractObserveSwitch = true;
    g_Off.contractTimeControl = g_Off.contractWarStats = true;
    g_Off.contractMapIconScale = g_DetourGuiRenderRec.installed = true;
    g_FnDipGetCasualties = [](void* p) { return *static_cast<int64_t*>(p); };
    g_FnSetGameSpeed = [](void* p, int32_t v) { static_cast<Game*>(p)->speed = v; };
    g_VtMgrUpdate.origFn = (void*)+[](void*) {};
    g_DetourGuiRenderRec.trampoline = (void*)+[](void*,void*,void*,void*,void*,void*,void*,float) {};
    g_FnChangePlayerCtor = &Construct;
    g_FnChangePlayerIsValid = [](void*, uint64_t) { return acceptChange; };
    g_FnChangePlayerExec = &Execute;
    g_pbHumanAI = &humanAi;
    g_pbShowEvents = &events;
    g_pbFow = &fog;
    g_pbNoGui = &noGui;
}

void TestWatch() {
    Start();
    Enter();
    CHECK(IsPureWatchModeActive() && game.player == 0 && game.obs == 7 && !events && !fog);
    RequestSetGameSpeed(5);
    Action(EngineFlagAction::TogglePause);
    CHECK(paused && game.speed == 4);
    Escape();
    CHECK(!IsPureWatchModeActive() && game.player == 7 && events && fog);
    CHECK(!paused && game.speed == 2);
    for (int failure = 0; failure < 3; ++failure) {
        Start();
        g_Off.contractObserveSwitch = failure != 0;
        acceptChange = failure != 1;
        ignoreChange = failure == 2;
        paused = true;
        g_Config.autoUnpausePureWatch = true;
        g_LastAutoUnpauseMs = 0;
        Enter();
        CHECK(!IsPureWatchModeActive() && game.player == 7 && paused && events && fog && !noGui);
        SyncNotices(true, IsPureWatchModeActive());
        CHECK(g_PanelOpen && g_PanelNotice == WatchNotice::EntryFailed);
        g_PanelOpen = false;
        if (IsPureWatchModeActive()) Escape();
        g_Off.contractObserveSwitch = true;
    }

    Start();
    noGui = humanAi = 1;
    events = 0;
    g_Config.autoFixPlayAsObservedEvents = false;
    Enter();
    RequestObserveCountry(11);
    Tick();
    CHECK(game.obs == 11);
    acceptChange = false;
    Escape();
    CHECK(!IsPureWatchModeActive() && game.player == 0 && noGui && fog);
    CHECK(TakeWatchNotice() == WatchNotice::RestoreFailed);
    acceptChange = true;
    Action(EngineFlagAction::ToggleObserverMode);
    CHECK(game.player == 7 && humanAi && !events && noGui);

    Start();
    noGui = humanAi = 1;
    events = 0;
    g_Config.autoFixPlayAsObservedEvents = false;
    Enter();
    Escape();
    Tick();
    CHECK(game.player == 7 && noGui && humanAi && !events && fog);
    Action(EngineFlagAction::ToggleObserverMode);
    g_Config.allowEventsInObserver = true;
    Tick();
    CHECK(events == 1);
    g_Config.allowEventsInObserver = false;
    Tick();
    CHECK(events == 0);
    Enter();
    RequestObserveCountry(12);
    Tick();
    Escape();
    CHECK(game.player == 0 && game.obs == 7);
}

void TestAutoContinue() {
    Start();
    paused = true;
    g_Config.autoUnpausePureWatch = true;
    Enter();
    CHECK(!paused && !IsGamePaused());
    Action(EngineFlagAction::TogglePause);
    g_LastAutoUnpauseMs = 0;
    Tick();
    CHECK(paused && IsGamePaused());
    Action(EngineFlagAction::TogglePause);
    CHECK(!paused);
    CHECK(!HandleOverlayMessage(nullptr, nullptr, WM_KEYDOWN, VK_SPACE, 0));
    paused = true;
    g_LastAutoUnpauseMs = 0;
    Tick();
    CHECK(paused);
    paused = false;
    Tick();
    paused = true;
    g_LastAutoUnpauseMs = 0;
    Tick();
    CHECK(!paused);
    Escape();
    CHECK(paused);
    Enter();
    game.player = 12;
    game.obs = 0;
    Tick();
    CHECK(!IsPureWatchModeActive() && paused && game.player == 12 && fog && events);
    CHECK(TakeWatchNotice() == WatchNotice::LostObserver);
}

void TestWatchCalendar() {
    Start();
    Enter();
    const auto generation = GetWarWatchGeneration();
    const auto firstHour = game.hours;
    const WatchDate jan1{1940, 1, 1};
    CHECK(GetWatchDate() == jan1);
    game.hours += 23;
    Tick();
    CHECK(GetWatchDate() == jan1);
    int synced = 0;
    for (int day = 1; day <= 23; ++day) {
        game.hours = firstHour + 24 * day;
        Tick();
        const auto date = GetWatchDate();
        if (date.year == 1940 && date.month == 1 && date.day == 1 + day) ++synced;
    }
    std::printf("[TEST] Calendar changes before next casualty scan: %d/23\n", synced);
    CHECK(synced == 23);
    CHECK(GetWarWatchGeneration() == generation);
    const auto pausedDate = GetWatchDate();
    Action(EngineFlagAction::TogglePause);
    Sample();
    CHECK(IsGamePaused() && GetWatchDate() == pausedDate);
    Action(EngineFlagAction::TogglePause);
    game.hours = firstHour + 31 * 24;
    Tick();
    CHECK((GetWatchDate() == WatchDate{1940, 2, 1}));
    game.hours = firstHour + 59 * 24;
    Tick();
    CHECK((GetWatchDate() == WatchDate{1940, 3, 1}));
    game.hours = firstHour + 365 * 24;
    Tick();
    CHECK((GetWatchDate() == WatchDate{1941, 1, 1}));
    game.hours = firstHour;
    Tick();
    CHECK(!IsPureWatchModeActive() && GetWatchDate() == jan1);
    Lobby();
    CHECK(GetWatchDate() == WatchDate{});
    g_Off.contractWarStats = false;
    Start();
    Enter();
    game.hours += 24;
    Tick();
    CHECK((GetWatchDate() == WatchDate{1940, 1, 2}));
    CHECK(!GetWarWatchSnapshot().valid);
    Escape();
    g_Off.contractWarStats = true;
}

void TestCampaign() {
    Start();
    Enter();
    Render();
    CHECK(GetWarWatchSnapshot().totalCasualties == 100);
    Escape();
    Render();
    Lobby();
    CHECK(g_CampaignCasLedger.empty() && !GetWarWatchSnapshot().valid);
    CHECK(!GetRuntimeStatus().canSwitchToPlayer && !g_LastPlayerTagBeforeObs.load());
    idler = &table;
    world = &game;
    game.hours -= 4 * 365 * 24;
    losses = 5;
    Tick();
    Enter();
    CHECK(GetWarWatchSnapshot().totalCasualties == 5);
    game.nations = nullptr;
    Sample();
    CHECK(!GetWarWatchSnapshot().valid);
    game.nations = &nationPtr;
    Escape();

    Start();
    losses = 200;
    Sample();
    losses = 0;
    Sample();
    losses = 7;
    Enter();
    CHECK(GetWarWatchSnapshot().totalCasualties == 207);
    g_Config.cumulativeCasualties = false;
    Sample();
    CHECK(GetWarWatchSnapshot().totalCasualties == 7);
    g_Config.cumulativeCasualties = true;
    Escape();
    game.hours -= 24;
    losses = 2;
    Sample();
    Enter();
    CHECK(GetWarWatchSnapshot().totalCasualties == 2);
    Lobby();
    CHECK(!IsPureWatchModeActive() && fog && events);

    Start();
    Enter();
    const auto generation = GetWarWatchGeneration();
    CHECK(generation == GetWarWatchSnapshot().generation);
    RequestSetGameSpeed(5);
    RequestObserveCountry(55);
    RequestEngineFlagAction(EngineFlagAction::TogglePause);
    Game next;
    next.nations = &nationPtr;
    next.player = 42;
    next.speed = 1;
    world = &next;
    Tick();
    CHECK(!IsPureWatchModeActive() && next.player == 42 && next.obs == 0 && !paused && next.speed == 1);
    CHECK(GetWarWatchGeneration() != generation && !GetWarWatchSnapshot().valid);
    Lobby();

    Start();
    Enter();
    Escape();
    idler = nullptr;
    CHECK(!IsInActualMatch());
    idler = &table;
    losses = 6;
    Tick();
    Enter();
    CHECK(GetWarWatchSnapshot().totalCasualties == 6);
    idler = nullptr;
    Render();
    CHECK(!IsPureWatchModeActive() && !GetWarWatchSnapshot().valid);

    Start();
    int64_t secondLoss = 12;
    Nation other{0, 8, 0, "BBB", &secondLoss};
    nationPtr = &other;
    Enter();
    auto total = GetWarWatchSnapshot();
    CHECK(total.totalCasualties == 112 && total.topNations.size() == 2);
    CHECK(!total.topNations.empty() && !total.topNations[0].present);
    g_Config.cumulativeCasualties = false;
    Sample();
    CHECK(GetWarWatchSnapshot().totalCasualties == 12);
    nationPtr = &nation;
    Escape();
}

bool Played(const char* id) {
    struct Audio { uint64_t dummy; std::string key; } audio{0, id};
    g_Off.contractAudioMute = true;
    g_AudioStrOff[0] = offsetof(Audio, key);
    g_AudioHooks[0].origFn = (void*)+[](void*,void*,void*) { ++plays; };
    int before = plays;
    Hook_AudioEffectSlot<0>(&audio, nullptr, nullptr);
    return plays != before;
}
struct EventTemplate {
    uint64_t pad = 0;
    std::string key = "TNO_super_events";
    uint64_t pad2 = 0;
    std::string name = "TNO_SG_Super_Event";
    std::string parent;
};
static_assert(offsetof(EventTemplate, name) == 0x30 && offsetof(EventTemplate, parent) == 0x50);
struct Gui { uint64_t pad = 0; void** methods = nullptr; uint8_t flags = 0; };
struct Window { uint64_t pad = 0; EventTemplate* tmpl; Gui* gui; uint8_t visible = 0; };
int originalClicks = 0;
bool optionPending = true;
bool forced = false;
void TestTno() {
    EventTemplate tmpl;
    void* hide[] = {nullptr, (void*)+[](void* sub) {
        auto* root = reinterpret_cast<Gui*>(static_cast<uint8_t*>(sub) - offsetof(Gui, methods));
        root->flags = 0;
    }};
    Gui gui{0, hide};
    Window win{0, &tmpl, &gui};
    g_Off.winTemplatePtr = offsetof(Window, tmpl);
    g_Off.winGuiPtr = offsetof(Window, gui);
    g_Off.winIsVisible = offsetof(Window, visible);
    g_Off.guiSubObj = offsetof(Gui, methods);
    g_Off.guiFlags = offsetof(Gui, flags);
    g_Off.guiHideVfuncOff = sizeof(void*);
    g_DetourWinUpdate.trampoline = (void*)+[](void* w, bool refresh) {
        auto& win = *static_cast<Window*>(w);
        win.gui->flags = optionPending ? 8 : 0;
        win.visible = optionPending;
        forced = refresh;
    };
    g_DetourWinClick.trampoline = (void*)+[](void*, void*) {
        ++originalClicks;
        optionPending = false;
    };
    Hook_CScriptedWindow_Update(&win, false);
    CHECK(!win.visible && HasPendingTnoEvent() && originalClicks == 0);
    SyncNotices(true, false);
    CHECK(g_HasTnoAction);
    g_PanelOpen = true;
    const auto xy = MAKELPARAM(g_PanelX + g_RcFooter.x + 3, g_PanelY + g_RcFooter.y + 3);
    CHECK(HandleOverlayMessage(nullptr, nullptr, WM_LBUTTONDOWN, MK_LBUTTON, xy));
    CHECK(HandleOverlayMessage(nullptr, nullptr, WM_LBUTTONUP, 0, xy));
    Hook_CScriptedWindow_Update(&win, false);
    CHECK(win.visible && forced && !HasPendingTnoEvent() && originalClicks == 0);
    std::string button = "SE_option_click";
    Hook_CScriptedWindow_OnButtonClick(&win, &button);
    Hook_CScriptedWindow_Update(&win, false);
    CHECK(!win.visible && !HasPendingTnoEvent() && originalClicks == 1);
    optionPending = true;
    Hook_CScriptedWindow_Update(&win, false);
    CHECK(!win.visible && HasPendingTnoEvent());
    std::ofstream(g_IniPath) << "[SguiAllow]\nTNO_super_events\n";
    LoadConfig();
    Hook_CScriptedWindow_Update(&win, false);
    CHECK(win.visible && !HasPendingTnoEvent() && Played("TNO_SE_EXAMPLE"));
    g_WinPtrCache.clear();
}

void TestFilters() {
    Start();
    Action(EngineFlagAction::ToggleObserverMode);
    CHECK(ClassifyWindow("kr_intro_screen_button", "", "", true) == WinCategory::EmbeddedHud);
    CHECK(ClassifyWindow("kr_intro_screen", "", "", false) == WinCategory::MiscPopup);
    CHECK(ClassifyWindow("md_topbar_economy_buttons_container", "", "", false) == WinCategory::EmbeddedHud);
    CHECK(ClassifyWindow("eu_council_voting_screen_container", "", "", false) == WinCategory::IndependentPanel);
    CHECK(ClassifyWindow("tno_super_events", "", "", false) == WinCategory::SuperEvent);
    CHECK(ClassifyWindow("tfr_peace_popup_window", "", "", false) == WinCategory::MiscPopup);
    CHECK(!EvaluateShouldSuppress(WinCategory::MiscPopup, 0, true, true));
    CHECK(!EvaluateShouldSuppress(WinCategory::MiscPopup, 0, false, false));
    CHECK(EvaluateShouldSuppress(WinCategory::MiscPopup, 0, true, false));

    wchar_t dir[MAX_PATH]{}, path[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"obp", 0, path)) {
        CHECK(false);
        return;
    }
    g_IniPath = path;
    std::ofstream(path) << "\xEF\xBB\xBF[Settings]\nBlockSuperEvents=1\n"
        "[SguiAllow]\ndemo_super_event\nTNO_SG_Super_Event\nUSA_american_iranian_war_super_event\n";
    LoadConfig();
    CHECK(g_Config.blockSuperEvents.load());
    g_Config.blockSuperEvents = true;
    for (const auto& link : kTfrAudioLinks) {
        CHECK(FindTfrAudio(link.effect) == &link);
        CHECK(IsSuperEventAudioName(link.effect.data()));
    }
    CHECK(Played("DEMO_SUPER_EVENT"));
    CHECK(Played("TNO_SE_NUCLEAR_WAR"));
    CHECK(Played("TFR_american_iranian_war"));
    CHECK(!Played("north_korean_civil_war") && !Played("paradise_incident"));
    std::ofstream(path) << "[Settings]\nBlockSuperEvents=1\n";
    LoadConfig();
    CHECK(!Played("TFR_american_iranian_war"));
    CHECK(!Played("TFR_se_example") && !Played("TNO_SE_OTHER"));
    CHECK(Played("ordinary_sound") && Played("paradise_incident_extra"));
    std::ofstream(path) << "[SguiAllow]\nUSA_civil_war_trump_victory_super_event\nGRO_kiryu\n"
        "SOV_30_days_war_super_event\n[SguiBlock]\ntfr_se_champion\n";
    LoadConfig();
    CHECK(Played("TFR_se_champion") && Played("kiryu_super"));
    CHECK(Played("TFR_se_eurasian_chinese_war") && !Played("TFR_se_united_victory"));
    TestTno();
    std::ofstream(path) << "[Settings]\nBlockSuperEvents=FALSE\n[SguiBlock]\nnorth_korea_civil_war_super_event\n";
    LoadConfig();
    CHECK(!Played("north_korean_civil_war") && Played("TFR_se_example"));
    g_Config.blockSuperEvents = true;
    g_Config.muteBlockedSuperEvents = false;
    CHECK(Played("TFR_se_example"));
    g_Config.muteBlockedSuperEvents = true;
    Action(EngineFlagAction::ToggleObserverMode);
    CHECK(Played("TFR_se_example"));
    SaveConfig();
    g_Config.blockSuperEvents = false;
    LoadConfig();
    CHECK(g_Config.blockSuperEvents.load());
    for (int i = 0; i < 100; ++i) {
        g_Config.floatBtnX = i;
        RequestSaveConfigAsync();
    }
    const auto deadline = GetTickCount64() + 5000;
    bool idle = false;
    while (!idle && GetTickCount64() < deadline) {
        Sleep(10);
        std::lock_guard<std::mutex> lock(g_SaveMutex);
        idle = !g_SaveScheduled;
    }
    CHECK(idle);
    if (!idle) return;
    g_Config.floatBtnX = -1;
    LoadConfig();
    CHECK(g_Config.floatBtnX == 99);
    CHECK(DeleteFileW(path));
    g_IniPath.clear();
}
bool HasUploadedPixels(ID3D11Texture2D* texture, std::vector<uint32_t>* pixels = nullptr) {
    if (!texture) return false;
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(g_pDevice->CreateTexture2D(&desc, nullptr, &staging))) return false;
    g_pContext->CopyResource(staging, texture);
    D3D11_MAPPED_SUBRESOURCE data{};
    bool found = false;
    if (SUCCEEDED(g_pContext->Map(staging, 0, D3D11_MAP_READ, 0, &data))) {
        const auto* row = static_cast<const uint8_t*>(data.pData) + 16 * data.RowPitch;
        found = row[4 * (desc.Width / 2) + 3] != 0;
        if (pixels) {
            pixels->resize(desc.Width * desc.Height);
            for (UINT y = 0; y < desc.Height; ++y) {
                const auto* src = static_cast<const uint8_t*>(data.pData) + y * data.RowPitch;
                std::memcpy(pixels->data() + y * desc.Width, src, desc.Width * sizeof(uint32_t));
            }
        }
        g_pContext->Unmap(staging, 0);
    }
    staging->Release();
    return found;
}

void TestDayRepaint() {
    std::vector<uint32_t> before, partial, full;
    CHECK(HasUploadedPixels(g_pWatchTex, &before));
    const auto generation = GetWarWatchGeneration();
    const auto tags = g_LastBoardTags;
    game.hours += 24;
    g_LastWarScanMs = GetTickCount64(); // Keep this tick between scans even on a slow WARP device.
    Tick();
    UpdateWatchBarTexture();
    CHECK(g_LastWatchDate == GetWatchDate());
    CHECK(GetWarWatchGeneration() == generation && g_LastBoardTags == tags);
    CHECK(HasUploadedPixels(g_pWatchTex, &partial));
    CHECK(before != partial);
    g_WatchBarDirty = true;
    UpdateWatchBarTexture();
    CHECK(HasUploadedPixels(g_pWatchTex, &full));
    CHECK(partial == full);
}

void TestOverlay() {
    Start();
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &g_pDevice, nullptr, &g_pContext);
    if (FAILED(hr)) {
        std::printf("[SKIP] DX11 WARP unavailable (0x%08X)\n", (unsigned)hr);
        return;
    }
    Enter();
    for (int scale : { 1, 2 }) {
        const bool ready = CreateOverlayTextures(scale);
        CHECK(ready);
        if (!ready) break;
        g_Config.language = scale - 1;
        g_PanelNotice = scale == 1 ? WatchNotice::None : WatchNotice::RestoreFailed;
        g_CachedStatus = GetRuntimeStatus();
        g_HasTnoAction = true;
        UploadEyeballTexture();
        PaintAndUploadPanelTexture();
        CHECK(HasUploadedPixels(g_pBtnTex) && HasUploadedPixels(g_pPanelTex));
        PublishStats({});
        UpdateWatchBarTexture();
        CHECK(!g_WatchHasWars && HasUploadedPixels(g_pWatchTex));
        TestDayRepaint();
        WarWatchSnapshot ws;
        ws.valid = ws.isCumulative = true;
        ws.totalCasualties = 1000;
        ws.warringNations = 20;
        for (int n = 0; n < 16; ++n)
            ws.topNations.push_back({ n + 1, "AAA", 100 - n * 5, n != 0 });
        PublishStats(std::move(ws));
        g_WatchListExpanded = true;
        UpdateWatchBarTexture();
        CHECK(g_WatchActiveH <= kWatchMaxH && g_WatchActiveH > kWatchBarH && g_WatchHasWars);
        CHECK(g_LastBoardTags.size() == 16 && !g_LastBoardTags[0] && g_LastBoardTags[15] == 16);
        TestDayRepaint();
        CHECK(g_pDevice->GetDeviceRemovedReason() == S_OK);
    }
    Escape();
    ReleaseAllDxResources();
    FreeGdiDibs();
    std::puts("[TEST] DX11 WARP overlay at 1x and 2x");
}
}

int main() {
    Init();
    TestWatch();
    TestAutoContinue();
    TestWatchCalendar();
    TestCampaign();
    TestFilters();
    TestOverlay();
    std::printf("[TEST] %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
