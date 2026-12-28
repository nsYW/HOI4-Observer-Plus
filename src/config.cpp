#include "config.h"
#include "async_log.h"
#include "crash_dump.h"
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <ctime>
#include <algorithm>

namespace ObsPlus {
Config g_Config;
std::wstring g_PluginDir;
static std::wstring g_IniPath;
static std::string  g_LogPathUtf8;
static std::atomic<uint32_t> g_LogChannel{ eng::log::kInvalidChannel };

static std::mutex g_ConfigIoMutex;
static SRWLOCK    g_RuleLock = SRWLOCK_INIT;
static std::vector<std::string> g_SguiAllowRules;
static std::vector<std::string> g_SguiBlockRules;
static std::atomic<bool> g_HasCustomRules{ false };
static std::atomic<uint32_t> g_RuleGeneration{ 0 };
static std::mutex g_SaveMutex;
static bool g_SaveScheduled = false;
static bool g_SaveDirty = false;

static std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::string ToLowerStr(std::string s) {
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

static int SanitizeUnitCounterScalePct(int pct) {
    static const int kSteps[] = { 60, 75, 100, 135, 165 };
    for (int s : kSteps) {
        if (pct == s) return s;
    }
    return 60;
}

void InitPaths(HMODULE hMod) {
    std::vector<wchar_t> buf(4096, L'\0');
    DWORD len = GetModuleFileNameW(hMod, buf.data(), static_cast<DWORD>(buf.size()));
    std::wstring full(buf.data(), (len > 0 && len < buf.size()) ? len : wcslen(buf.data()));
    size_t slash = full.find_last_of(L"\\/");
    g_PluginDir = (slash != std::wstring::npos) ? full.substr(0, slash) : L".";

    std::wstring logPathW = g_PluginDir + L"\\hoi4_observe+.log";
    g_IniPath = g_PluginDir + L"\\hoi4_observe+.ini";
    g_LogPathUtf8 = WideToUtf8(logPathW);

    eng::log::InitAsyncLogger();
    uint32_t ch = eng::log::RegisterChannel(g_LogPathUtf8.c_str());
    g_LogChannel.store(ch, std::memory_order_release);
    eng::log::StartBackgroundDrainThread();

    if (ch != eng::log::kInvalidChannel) {
        eng::log::AppendLine(ch, "=== HOI4 Observer+ v1.0 Native Plugin Log (sig_engine + engine_core) ===");
    }
}

void InitCrashDump() {
    std::wstring dumpDir = g_PluginDir + L"\\dumps";
    eng::diag::CrashDumpConfig cfg{};
    cfg.dump_dir       = dumpDir.c_str();
    cfg.file_prefix    = L"hoi4_observe_plus";
    cfg.log_path       = g_LogPathUtf8.empty() ? nullptr : g_LogPathUtf8.c_str();
    cfg.minidump_type  = 0u;
    cfg.chain_previous = true;
    eng::diag::InstallCrashDumpHandler(cfg);
}

void ShutdownCrashDump(bool processTerminating) {
    eng::diag::UninstallCrashDumpHandler(processTerminating);
}

void Log(const char* fmt, ...) {
    uint32_t ch = g_LogChannel.load(std::memory_order_acquire);
    if (ch == eng::log::kInvalidChannel || !fmt) return;

    time_t now = time(nullptr);
    tm localTm = {};
    localtime_s(&localTm, &now);

    char line[1536];
    int prefixLen = _snprintf_s(line, sizeof(line), _TRUNCATE,
        "[%02d:%02d:%02d] ", localTm.tm_hour, localTm.tm_min, localTm.tm_sec);
    if (prefixLen < 0) prefixLen = 0;

    va_list args;
    va_start(args, fmt);
    if (static_cast<size_t>(prefixLen) < sizeof(line) - 1) {
        _vsnprintf_s(line + prefixLen, sizeof(line) - static_cast<size_t>(prefixLen), _TRUNCATE, fmt, args);
    }
    va_end(args);

    eng::log::AppendLine(ch, line);
}

void FlushLogs() {
    eng::log::FlushAll();
}

void ShutdownLogger(bool processTerminating) {
    if (processTerminating) {
        eng::log::NotifyProcessTerminating();
    }
    eng::log::ShutdownAsyncLogger(processTerminating);
}

int CheckCustomSguiRule(const char* keyLow, const char* winNameLow) {
    if (!g_HasCustomRules.load(std::memory_order_acquire)) return 0;
    AcquireSRWLockShared(&g_RuleLock);
    int res = 0;
    for (const auto& r : g_SguiAllowRules) {
        if ((keyLow && keyLow[0] && std::strstr(keyLow, r.c_str()) != nullptr) ||
            (winNameLow && winNameLow[0] && std::strstr(winNameLow, r.c_str()) != nullptr)) {
            res = 1;
            break;
        }
    }
    if (res == 0) {
        for (const auto& r : g_SguiBlockRules) {
            if ((keyLow && keyLow[0] && std::strstr(keyLow, r.c_str()) != nullptr) ||
                (winNameLow && winNameLow[0] && std::strstr(winNameLow, r.c_str()) != nullptr)) {
                res = -1;
                break;
            }
        }
    }
    ReleaseSRWLockShared(&g_RuleLock);
    return res;
}

bool HasCustomSguiRules() {
    return g_HasCustomRules.load(std::memory_order_acquire);
}

uint32_t CustomRuleGeneration() {
    return g_RuleGeneration.load(std::memory_order_acquire);
}

void AddCustomSguiRule(const std::string& pattern, bool allow) {
    std::string p = ToLowerStr(Trim(pattern));
    if (p.empty()) return;
    AcquireSRWLockExclusive(&g_RuleLock);
    auto& target = allow ? g_SguiAllowRules : g_SguiBlockRules;
    auto& other  = allow ? g_SguiBlockRules : g_SguiAllowRules;
    other.erase(std::remove(other.begin(), other.end(), p), other.end());
    if (std::find(target.begin(), target.end(), p) == target.end()) {
        target.push_back(p);
    }
    g_HasCustomRules.store(!g_SguiAllowRules.empty() || !g_SguiBlockRules.empty(), std::memory_order_release);
    g_RuleGeneration.fetch_add(1, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_RuleLock);
    RequestSaveConfigAsync();
}

void LoadConfig() {
    std::lock_guard<std::mutex> lk(g_ConfigIoMutex);
    std::ifstream ifs(g_IniPath);
    if (!ifs.is_open()) {
        Log("No existing INI found, using v1.0 defaults.");
        return;
    }

    std::vector<std::string> allowRules;
    std::vector<std::string> blockRules;
    std::string section;
    std::string line;
    bool firstLine = true;
    while (std::getline(ifs, line)) {
        if (firstLine && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
        firstLine = false;
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }
        if (section == "Settings") {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = Trim(line.substr(0, eq));
            std::string v = Trim(line.substr(eq + 1));
            const auto lower = ToLowerStr(v);
            bool bv = (lower == "1" || lower == "true" || lower == "yes");
            if (k == "UnlockObserverCommands") g_Config.unlockObserverCommands.store(bv);
            else if (k == "SpoofObservedAsHumanInUi") g_Config.spoofObservedAsHumanInUi.store(bv);
            else if (k == "AutoFixPlayAsObservedEvents") g_Config.autoFixPlayAsObservedEvents.store(bv);
            else if (k == "AutoDisableFowInObserver") g_Config.autoDisableFowInObserver.store(bv);
            else if (k == "AllowEventsInObserver") g_Config.allowEventsInObserver.store(bv);
            else if (k == "SmartFilterOnlyInObserver") g_Config.smartFilterOnlyInObserver.store(bv);
            else if (k == "PreserveEmbeddedHud") g_Config.preserveEmbeddedHud.store(bv);
            else if (k == "BlockMiscPopups") g_Config.blockMiscPopups.store(bv);
            else if (k == "BlockSuperEvents") g_Config.blockSuperEvents.store(bv);
            else if (k == "MuteBlockedSuperEvents") g_Config.muteBlockedSuperEvents.store(bv);
            else if (k == "BlockIndependentPanels") g_Config.blockIndependentPanels.store(bv);
            else if (k == "AllowManualClickOpen") g_Config.allowManualClickOpen.store(bv);
            else if (k == "AutoUnpausePureWatch") g_Config.autoUnpausePureWatch.store(bv);
            else if (k == "CumulativeCasualties") g_Config.cumulativeCasualties.store(bv);
            else if (k == "WatchBarAutoHide") g_Config.watchBarAutoHide.store(bv);
            else if (k == "ShowFloatingButton") g_Config.showFloatingButton.store(bv);
            else if (k == "FloatBtnX") g_Config.floatBtnX.store(std::atoi(v.c_str()));
            else if (k == "FloatBtnY") g_Config.floatBtnY.store(std::atoi(v.c_str()));
            else if (k == "FloatBtnNormX") g_Config.floatBtnNormX.store(static_cast<float>(std::atof(v.c_str())));
            else if (k == "FloatBtnNormY") g_Config.floatBtnNormY.store(static_cast<float>(std::atof(v.c_str())));
            else if (k == "Language") {
                std::string lv = ToLowerStr(v);
                if (lv == "en" || lv == "english" || lv == "1") g_Config.language.store(1);
                else if (lv == "zh" || lv == "cn" || lv == "chinese" || lv == "0") g_Config.language.store(0);
                else g_Config.language.store(-1);
            }
            else if (k == "UnitCounterScalePct") {
                g_Config.unitCounterScalePct.store(SanitizeUnitCounterScalePct(std::atoi(v.c_str())));
            }
            else if (k == "WatchCounterView") {
                g_Config.watchCounterView.store(lower == "battles" ? WatchCounterView::Battles :
                    lower == "detailed" ? WatchCounterView::Detailed : WatchCounterView::Grouped);
            }
        } else if (section == "SguiAllow") {
            std::string p = ToLowerStr(line);
            size_t eq = p.find('=');
            if (eq != std::string::npos) p = Trim(p.substr(0, eq));
            if (!p.empty()) allowRules.push_back(p);
        } else if (section == "SguiBlock") {
            std::string p = ToLowerStr(line);
            size_t eq = p.find('=');
            if (eq != std::string::npos) p = Trim(p.substr(0, eq));
            if (!p.empty()) blockRules.push_back(p);
        }
    }

    AcquireSRWLockExclusive(&g_RuleLock);
    const auto allowCount = allowRules.size(), blockCount = blockRules.size();
    g_SguiAllowRules = std::move(allowRules);
    g_SguiBlockRules = std::move(blockRules);
    g_HasCustomRules.store(!g_SguiAllowRules.empty() || !g_SguiBlockRules.empty(), std::memory_order_release);
    g_RuleGeneration.fetch_add(1, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_RuleLock);

    Log("Loaded INI: unlock=%d spoofAi=%d miscPop=%d superEvt=%d muteSE=%d indep=%d manualGrace=%d counterScale=%d%% customRules=%zu/%zu",
        (int)g_Config.unlockObserverCommands.load(),
        (int)g_Config.spoofObservedAsHumanInUi.load(),
        (int)g_Config.blockMiscPopups.load(),
        (int)g_Config.blockSuperEvents.load(),
        (int)g_Config.muteBlockedSuperEvents.load(),
        (int)g_Config.blockIndependentPanels.load(),
        (int)g_Config.allowManualClickOpen.load(),
        g_Config.unitCounterScalePct.load(),
        allowCount, blockCount);
}

void SaveConfig() {
    std::lock_guard<std::mutex> lk(g_ConfigIoMutex);
    if (g_IniPath.empty()) return;

    std::vector<std::string> allowCopy, blockCopy;
    AcquireSRWLockShared(&g_RuleLock);
    allowCopy = g_SguiAllowRules;
    blockCopy = g_SguiBlockRules;
    ReleaseSRWLockShared(&g_RuleLock);

    std::wstring tmpPath = g_IniPath + L".tmp";
    {
        std::ofstream ofs(tmpPath, std::ios::trunc | std::ios::binary);
        if (!ofs.is_open()) return;

        ofs << "[Settings]\n";
        ofs << "UnlockObserverCommands=" << (g_Config.unlockObserverCommands.load() ? 1 : 0) << "\n";
        ofs << "SpoofObservedAsHumanInUi=" << (g_Config.spoofObservedAsHumanInUi.load() ? 1 : 0) << "\n";
        ofs << "AutoFixPlayAsObservedEvents=" << (g_Config.autoFixPlayAsObservedEvents.load() ? 1 : 0) << "\n";
        ofs << "AutoDisableFowInObserver=" << (g_Config.autoDisableFowInObserver.load() ? 1 : 0) << "\n";
        ofs << "AllowEventsInObserver=" << (g_Config.allowEventsInObserver.load() ? 1 : 0) << "\n";
        ofs << "SmartFilterOnlyInObserver=" << (g_Config.smartFilterOnlyInObserver.load() ? 1 : 0) << "\n";
        ofs << "PreserveEmbeddedHud=" << (g_Config.preserveEmbeddedHud.load() ? 1 : 0) << "\n";
        ofs << "BlockMiscPopups=" << (g_Config.blockMiscPopups.load() ? 1 : 0) << "\n";
        ofs << "BlockSuperEvents=" << (g_Config.blockSuperEvents.load() ? 1 : 0) << "\n";
        ofs << "MuteBlockedSuperEvents=" << (g_Config.muteBlockedSuperEvents.load() ? 1 : 0) << "\n";
        ofs << "BlockIndependentPanels=" << (g_Config.blockIndependentPanels.load() ? 1 : 0) << "\n";
        ofs << "AllowManualClickOpen=" << (g_Config.allowManualClickOpen.load() ? 1 : 0) << "\n";
        ofs << "AutoUnpausePureWatch=" << (g_Config.autoUnpausePureWatch.load() ? 1 : 0) << "\n";
        ofs << "CumulativeCasualties=" << (g_Config.cumulativeCasualties.load() ? 1 : 0) << "\n";
        ofs << "WatchBarAutoHide=" << (g_Config.watchBarAutoHide.load() ? 1 : 0) << "\n";
        ofs << "ShowFloatingButton=" << (g_Config.showFloatingButton.load() ? 1 : 0) << "\n";
        ofs << "FloatBtnX=" << g_Config.floatBtnX.load() << "\n";
        ofs << "FloatBtnY=" << g_Config.floatBtnY.load() << "\n";
        ofs << "FloatBtnNormX=" << g_Config.floatBtnNormX.load() << "\n";
        ofs << "FloatBtnNormY=" << g_Config.floatBtnNormY.load() << "\n";
        int lang = g_Config.language.load();
        ofs << "Language=" << (lang == 1 ? "en" : (lang == 0 ? "zh" : "auto")) << "\n";
        ofs << "UnitCounterScalePct=" << g_Config.unitCounterScalePct.load() << "\n";
        const auto view = g_Config.watchCounterView.load();
        ofs << "WatchCounterView=" << (view == WatchCounterView::Battles ? "battles" :
            view == WatchCounterView::Detailed ? "detailed" : "grouped") << "\n";

        if (!allowCopy.empty()) {
            ofs << "\n[SguiAllow]\n";
            for (const auto& r : allowCopy) ofs << r << "\n";
        }
        if (!blockCopy.empty()) {
            ofs << "\n[SguiBlock]\n";
            for (const auto& r : blockCopy) ofs << r << "\n";
        }
        ofs.flush();
        if (!ofs.good()) return;
    }

    if (!MoveFileExW(tmpPath.c_str(), g_IniPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        MoveFileExW(tmpPath.c_str(), g_IniPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

static DWORD WINAPI DrainConfigWrites(LPVOID) {
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g_SaveMutex);
            g_SaveDirty = false;
        }
        SaveConfig();
        {
            std::lock_guard<std::mutex> lock(g_SaveMutex);
            if (!g_SaveDirty) {
                g_SaveScheduled = false;
                return 0;
            }
        }
        Sleep(40);
    }
}

void RequestSaveConfigAsync() {
    {
        std::lock_guard<std::mutex> lock(g_SaveMutex);
        g_SaveDirty = true;
        if (g_SaveScheduled) return;
        g_SaveScheduled = true;
    }
    if (!QueueUserWorkItem(DrainConfigWrites, nullptr, WT_EXECUTEDEFAULT)) {
        DrainConfigWrites(nullptr);
    }
}

}
