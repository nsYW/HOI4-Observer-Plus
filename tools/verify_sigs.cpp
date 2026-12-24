#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "sig_engine.h"
#include "body_contract.h"
#include "raw_aob_cache.h"
#include "x64_len_dec.h"

static uint8_t* ScanPatternRange(uint8_t* start, size_t size, const char* idaPattern) {
    if (!start || size == 0 || !idaPattern) return nullptr;
    uint8_t pat[128], msk[128];
    size_t patLen = 0;
    const char* p = idaPattern;
    while (*p && patLen < sizeof(pat)) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (*p == '?') { pat[patLen] = 0; msk[patLen] = 0; ++patLen; while (*p == '?') ++p; }
        else { char* end = nullptr; unsigned long v = std::strtoul(p, &end, 16); if (end == p) break; pat[patLen] = (uint8_t)(v & 0xFF); msk[patLen] = 1; ++patLen; p = end; }
    }
    if (patLen == 0 || patLen > size) return nullptr;
    size_t limit = size - patLen;
    for (size_t i = 0; i <= limit; ++i) {
        bool ok = true;
        for (size_t j = 0; j < patLen; ++j) if (msk[j] && start[i+j] != pat[j]) { ok = false; break; }
        if (ok) return start + i;
    }
    return nullptr;
}

static uint32_t ExtractAudioOff(const uint8_t* fn) {
    if (!fn) return 0u;
    size_t pos = 0;
    while (pos < 0x38) {
        auto ins = sig_x64::DecodeInsn(fn + pos, 0x38 - pos);
        if (ins.len == 0) break;
        if (!ins.has_rip_rel && ins.opcode_off < ins.len && fn[pos + ins.opcode_off] == 0x8Du &&
            ins.base_reg == 1u && ins.disp_size > 0 && ins.disp32 >= 0x20 && ins.disp32 <= 0x180) {
            return static_cast<uint32_t>(ins.disp32);
        }
        pos += ins.len;
    }
    return 0u;
}

int main(int argc, char** argv) {
    const char* exePath = "E:\\SteamLibrary\\steamapps\\common\\Hearts of Iron IV\\hoi4.exe";
    const char* dumpPath = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dump-contracts") == 0 && i + 1 < argc) {
            dumpPath = argv[++i];
        } else {
            exePath = argv[i];
        }
    }

    HANDLE hFile = CreateFileA(exePath, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) { printf("[FAIL] Cannot open %s\n", exePath); return 1; }
    HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
    void* view = hMap ? MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (!view) { printf("[FAIL] MapViewOfFile failed\n"); return 1; }

    uint8_t* base = reinterpret_cast<uint8_t*>(view);
    sig_engine::PeView pe{};
    if (!pe.InitFromMappedImage(reinterpret_cast<uintptr_t>(view), false)) { printf("[FAIL] PeView init\n"); return 1; }
    pe.allow_parallel = true;

    sig_engine::RttiIndex rtti{};
    rtti.Build(pe);
    sig_engine::BuildUnifiedCodeIndex(pe, true);

    auto findVtbl = [&](const char* cls, uint32_t expOff) -> uint32_t {
        std::string m = std::string(".?AV") + cls + "@@";
        auto* list = rtti.FindByMangledName(m);
        if (!list) return 0;
        for (uint32_t rva : *list) {
            uint32_t colRva = 0, colOff = 0;
            if (pe.ReadPtrRva(rva - 8u, colRva) && pe.ReadU32(colRva + 4u, colOff) && colOff == expOff) return rva;
        }
        return 0;
    };
    auto readVtSlot = [&](uint32_t vtRva, size_t idx) -> uint32_t {
        uint32_t fnRva = 0;
        if (!vtRva || !pe.ReadPtrRva(vtRva + static_cast<uint32_t>(idx * 8u), fnRva)) return 0;
        return fnRva;
    };
    auto findStrLea = [&](const char* s) -> uint32_t {
        auto rvas = pe.FindAllStringsRdata(s, std::strlen(s), true, false, 32u);
        for (uint32_t sr : rvas) {
            auto [lo, hi] = pe.code_index->FindRipXrefs(sr);
            for (auto* it = lo; it != hi; ++it) {
                if (it->kind == sig_engine::kRipXrefData && ((it->flags & sig_engine::kRipXrefFlagMap0Lea) != 0 || it->opcode == 0x8Du))
                    return it->insn_rva;
            }
        }
        return 0;
    };
    auto rel32Target = [&](uint8_t* instr, int dispOff, int insnLen) -> uint32_t {
        int32_t d = 0; std::memcpy(&d, instr + dispOff, 4);
        return static_cast<uint32_t>((instr - base) + insnLen + d);
    };

    // 1. Verify all 39 RTTI classes (core + views + commands + audio + map icons)
    struct RttiSpec { const char* cls; uint32_t off; };
    static const RttiSpec kAllRtti[] = {
        { "CScriptedWindowManager", 0 }, { "CScriptedWindow", 0x28 }, { "CInGameIdler", 0 },
        { "CCasualtiesTrigger", 0 }, { "CWarOverView", 0 }, { "CIsAITrigger", 0 },
        { "CNationalFocusView", 0 }, { "CNationalFocusInfoWindow", 0x18 }, { "CCountryDecisionView", 0 },
        { "CCountryDiplomacyView", 0 }, { "CCountryTechnologyView", 0 }, { "CCountryPoliticsView", 0 },
        { "CEventWindow", 0 }, { "CScriptedDiplomaticActionSendPopup", 0 },
        { "CExecuteScriptedWindowEffect", 0 }, { "CSetNationalFocusCommand", 0 },
        { "CBypassNationalFocusCommand", 0 }, { "CSetContinuousFocusCommand", 0 },
        { "CSelectDecisionCommand", 0 }, { "CSelectTargetedDecisionCommand", 0 },
        { "CSelectEventOptionCommand", 0 }, { "CDiplomaticActionCommand", 0 },
        { "CSetResearchCommand", 0 }, { "CUnlockResearchCommand", 0 }, { "CSetXORResearchCommand", 0 },
        { "CAddIdeaCommand", 0 }, { "CAddAdvisorCommand", 0 },
        { "CReplaceIdeaCommand", 0 }, { "CReplaceAdvisorCommand", 0 },
        { "CRemoveIdeaCommand", 0 }, { "CRemoveAdvisorCommand", 0 },
        { "CPlaySongEffect", 0 }, { "CSoundEffect", 0 },
        { "CScopedPlaySongEffect", 0 }, { "CScopedSoundEffect", 0 },
        { "CUnitsStackMapIcon", 0 }, { "CUnitsStackMapIconGroup", 0 },
        { "CLandCombatMapIcon", 0 }, { "CNavalCombatMapIcon", 0 },
        { "CMapIconManagerImpl", 0 }, { "CPauseGame", 0 }, { "CSetGameSpeedCommand", 0 }
    };
    int rttiOk = 0, rttiTotal = (int)(sizeof(kAllRtti) / sizeof(kAllRtti[0]));
    for (const auto& s : kAllRtti) {
        if (findVtbl(s.cls, s.off)) ++rttiOk;
        else printf("[MISS RTTI] %s (off 0x%X)\n", s.cls, s.off);
    }

    // 2. Resolve 7 core contract functions
    uint32_t vtMgr = findVtbl("CScriptedWindowManager", 0);
    uint32_t rvaMgrUpdate = readVtSlot(vtMgr, 7);
    uint32_t rvaWinUpdate = 0;
    if (rvaMgrUpdate) {
        uint32_t span = sig_engine::detail::ResolveFullFunctionSpan(pe, rvaMgrUpdate, 0x200);
        if (uint8_t* p = ScanPatternRange(base + rvaMgrUpdate, span, "48 8B 0C D8 E8 ?? ?? ?? ??")) {
            rvaWinUpdate = rel32Target(p + 4, 1, 5);
        }
    }

    uint32_t rvaPostCmd = 0;
    if (uint32_t dropXref = findStrLea("Dropped command: ")) {
        uint32_t b = 0, e = 0;
        if (pe.LookupFunction(dropXref, b, e)) rvaPostCmd = b;
    }

    uint32_t rvaIsAiEval = readVtSlot(findVtbl("CIsAITrigger", 0), 22);

    uint32_t rvaChangePlayerExec = 0;
    if (uint32_t obsXref = findStrLea("Already observing.")) {
        uint32_t b = 0, e = 0;
        if (pe.LookupFunction(obsXref, b, e) && e > obsXref) {
            if (uint8_t* p = ScanPatternRange(base + obsXref, e - obsXref,
                    "48 8B D0 4C 8D 45 ?? 48 8D 4D ?? E8 ?? ?? ?? ?? ?? 33 D2 48 8D 4D ?? E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 48 8D 4D ?? E8 ?? ?? ?? ??")) {
                rvaChangePlayerExec = rel32Target(p + 40, 1, 5);
            }
        }
    }

    uint32_t rvaDipGetCas = 0;
    if (uint32_t casGetVal = readVtSlot(findVtbl("CCasualtiesTrigger", 0), 23)) {
        if (uint8_t* p = ScanPatternRange(base + casGetVal, 0x30, "E8 ?? ?? ?? ?? 48 8B 88 ?? ?? ?? ?? 48 83 C4 28 E9 ?? ?? ?? ??")) {
            rvaDipGetCas = rel32Target(p + 16, 1, 5);
        }
    }

    uint32_t rvaGuiRec = 0;
    if (uint32_t noGuiStr = findStrLea("Toggles GUI on/off")) {
        if (uint8_t* lea = ScanPatternRange(base + noGuiStr, 0x30, "48 8D 05 ?? ?? ?? ??")) {
            uint32_t hRva = rel32Target(lea, 3, 7);
            if (uint8_t* sete = ScanPatternRange(base + hRva, 0x50, "0F 94 05 ?? ?? ?? ??")) {
                uint32_t noGuiRva = rel32Target(sete, 3, 7);
                sig_engine::ForEachDataXrefTo(pe, noGuiRva, [&](uint32_t insnRva, uint8_t) -> bool {
                    uint8_t* hit = base + insnRva;
                    if (ScanPatternRange(hit, 24, "80 3D ?? ?? ?? ?? 00 75 ?? 33 D2 48 8B 8E ?? ?? ?? ?? E8 ?? ?? ?? ??") == hit) {
                        uint32_t grRva = rel32Target(hit + 18, 1, 5);
                        if (uint8_t* rl = ScanPatternRange(base + grRva, 0xB0, "4C 8D 86 ?? ?? ?? ??")) {
                            if (uint8_t* cr = ScanPatternRange(rl, 0x60, "48 8B CE 48 89 5C 24 20 E8 ?? ?? ?? ??")) {
                                rvaGuiRec = rel32Target(cr + 8, 1, 5);
                            }
                        }
                        return false;
                    }
                    return true;
                });
            }
        }
    }

    uint32_t songOff = ExtractAudioOff(base + readVtSlot(findVtbl("CPlaySongEffect", 0), 13));
    uint32_t sndOff  = ExtractAudioOff(base + readVtSlot(findVtbl("CSoundEffect", 0), 13));

    printf("[VERIFY] RTTI=%d/%d | AudioOff song=0x%X sound=0x%X\n", rttiOk, rttiTotal, songOff, sndOff);
    printf("[VERIFY] Core RVAs: MgrUpd=0x%X WinUpd=0x%X PostCmd=0x%X IsAI=0x%X GuiRec=0x%X ChgExec=0x%X DipCas=0x%X\n",
        rvaMgrUpdate, rvaWinUpdate, rvaPostCmd, rvaIsAiEval, rvaGuiRec, rvaChangePlayerExec, rvaDipGetCas);

    // 3. Verify prologue patch safety on inline-hooked functions
    const uint32_t inlineRvas[] = { rvaWinUpdate, rvaPostCmd, rvaGuiRec };
    const char* inlineNames[]   = { "CScriptedWindow::Update", "CSession::PostCommand", "CGui::RenderRecursive" };
    for (int i = 0; i < 3; ++i) {
        size_t po = 0, pl = 0;
        auto st = sig_engine::VerifySafeProloguePatchEx(pe, inlineRvas[i], 5u, true, true, po, pl);
        printf("[PROLOGUE] %s (0x%X): status=%d patchOff=%zu patchLen=%zu\n",
            inlineNames[i], inlineRvas[i], (int)st, po, pl);
    }

    // 4. Optional BodyContract header generation
    if (dumpPath) {
        sig_engine::BodyContractDumpRow rows[] = {
            { "CScriptedWindow::Update",   "1", rvaWinUpdate,        0, 0, 0, 0, 0 },
            { "CSession::PostCommand",     "2", rvaPostCmd,          0, 0, 0, 0, 0 },
            { "CIsAITrigger::Eval",        "3", rvaIsAiEval,         0, 0, 0, 0, 0 },
            { "CGui::RenderRecursive",     "4", rvaGuiRec,           0, 0, 0, 0, 0 },
            { "CChangePlayerCommand::Exec","5", rvaChangePlayerExec, 0, 0, 0, 0, 0 },
            { "CDiplomacy::GetCasualties", "6", rvaDipGetCas,        0, 0, 0, 0, 0 },
        };
        sig_engine::BodyContractDumpOptions opts{};
        opts.game_label  = "HOI4 Observer+";
        opts.macro_name  = "OBSPLUS_BODY_CONTRACT_SLOTS";
        opts.refresh_cmd = "verify_sigs.exe --dump-contracts src\\body_contracts.h";
        bool dumped = sig_engine::DumpBodyContractsHeader(pe, rows, sizeof(rows) / sizeof(rows[0]), dumpPath, opts);
        printf("[CONTRACTS] Dump %s -> %s\n", dumpPath, dumped ? "OK" : "FAILED");
    }

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    CloseHandle(hFile);
    return (rttiOk == rttiTotal && rvaWinUpdate && rvaPostCmd && rvaIsAiEval && rvaGuiRec && rvaChangePlayerExec && rvaDipGetCas && songOff && sndOff) ? 0 : 2;
}
