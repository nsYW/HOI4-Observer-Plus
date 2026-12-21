#include "config.h"
#include "async_log.h"
#include "crash_dump.h"
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <fstream>
#include <ctime>

namespace ObsPlus {

Config g_Config;
std::wstring g_PluginDir;
static std::wstring g_IniPath;
static std::string  g_LogPathUtf8;
static std::atomic<uint32_t> g_LogChannel{ eng::log::kInvalidChannel };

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
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(hMod, buf, MAX_PATH);
    std::wstring full(buf);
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

void LoadConfig() {
    std::ifstream ifs(g_IniPath);
    if (!ifs.is_open()) {
        Log("No existing INI found, using v1.0 defaults.");
        return;
    }

    std::string section;
    std::string line;
    while (std::getline(ifs, line)) {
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
            bool bv = (v == "1" || v == "true" || v == "yes");
            if (k == "UnlockObserverCommands") g_Config.unlockObserverCommands.store(bv);
            else if (k == "SpoofObservedAsHumanInUi") g_Config.spoofObservedAsHumanInUi.store(bv);
            else if (k == "AutoFixPlayAsObservedEvents") g_Config.autoFixPlayAsObservedEvents.store(bv);
            else if (k == "AutoDisableFowInObserver") g_Config.autoDisableFowInObserver.store(bv);
            else if (k == "AllowEventsInObserver") g_Config.allowEventsInObserver.store(bv);
            else if (k == "SmartFilterOnlyInObserver") g_Config.smartFilterOnlyInObserver.store(bv);
            else if (k == "PreserveEmbeddedHud") g_Config.preserveEmbeddedHud.store(bv);
            else if (k == "BlockMiscPopups") g_Config.blockMiscPopups.store(bv);
            else if (k == "BlockSuperEvents") g_Config.blockSuperEvents.store(bv);
            else if (k == "BlockIndependentPanels") g_Config.blockIndependentPanels.store(bv);
            else if (k == "AllowManualClickOpen") g_Config.allowManualClickOpen.store(bv);
            else if (k == "ShowFloatingButton") g_Config.showFloatingButton.store(bv);
            else if (k == "FloatBtnX") g_Config.floatBtnX.store(std::atoi(v.c_str()));
            else if (k == "FloatBtnY") g_Config.floatBtnY.store(std::atoi(v.c_str()));
            else if (k == "Language") {
                std::string lv = ToLowerStr(v);
                if (lv == "en" || lv == "english" || lv == "1") g_Config.language.store(1);
                else if (lv == "zh" || lv == "cn" || lv == "chinese" || lv == "0") g_Config.language.store(0);
                else g_Config.language.store(-1);
            }
            else if (k == "UnitCounterScalePct") {
                g_Config.unitCounterScalePct.store(SanitizeUnitCounterScalePct(std::atoi(v.c_str())));
            }
        }
    }

    Log("Loaded INI: unlock=%d spoofAi=%d miscPop=%d superEvt=%d indep=%d manualGrace=%d counterScale=%d%%",
        (int)g_Config.unlockObserverCommands.load(),
        (int)g_Config.spoofObservedAsHumanInUi.load(),
        (int)g_Config.blockMiscPopups.load(),
        (int)g_Config.blockSuperEvents.load(),
        (int)g_Config.blockIndependentPanels.load(),
        (int)g_Config.allowManualClickOpen.load(),
        g_Config.unitCounterScalePct.load());
}

void SaveConfig() {
    std::ofstream ofs(g_IniPath, std::ios::trunc);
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
    ofs << "BlockIndependentPanels=" << (g_Config.blockIndependentPanels.load() ? 1 : 0) << "\n";
    ofs << "AllowManualClickOpen=" << (g_Config.allowManualClickOpen.load() ? 1 : 0) << "\n";
    ofs << "ShowFloatingButton=" << (g_Config.showFloatingButton.load() ? 1 : 0) << "\n";
    ofs << "FloatBtnX=" << g_Config.floatBtnX.load() << "\n";
    ofs << "FloatBtnY=" << g_Config.floatBtnY.load() << "\n";
    int lang = g_Config.language.load();
    ofs << "Language=" << (lang == 1 ? "en" : (lang == 0 ? "zh" : "auto")) << "\n";
    ofs << "UnitCounterScalePct=" << g_Config.unitCounterScalePct.load() << "\n";
    ofs.flush();
}

} // namespace ObsPlus
