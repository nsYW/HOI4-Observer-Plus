#include "hook_engine.h"
#include "hook_util.h"
#include "x64_len_dec.h"
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

namespace HookEngine {

namespace {

sig_engine::PeView    g_HostPe{};
sig_engine::RttiIndex g_HostRtti{};
bool                  g_HostRttiBuilt = false;

} // namespace

bool InitHostPe(HMODULE hExe) {
    if (!hExe) return false;
    g_HostRttiBuilt = false;
    g_HostPe = {};
    // Called from PluginMainThread (outside Loader Lock), so parallel scanning is safe
    bool ok = g_HostPe.InitFromMappedImage(reinterpret_cast<uintptr_t>(hExe), true);
    if (ok) {
        g_HostPe.allow_parallel = true;
    }
    return ok;
}

const sig_engine::PeView& GetHostPe() {
    return g_HostPe;
}

bool BuildColdScanIndices() {
    if (!g_HostPe.valid) return false;
    if (!g_HostRttiBuilt) {
        g_HostRttiBuilt = g_HostRtti.Build(g_HostPe);
    }
    if (!g_HostPe.code_index) {
        sig_engine::BuildUnifiedCodeIndex(g_HostPe, true);
    }
    return g_HostRttiBuilt && (g_HostPe.code_index != nullptr);
}

void ReleaseColdScanIndices() {
    g_HostPe.code_index.reset();
    g_HostRtti = sig_engine::RttiIndex{};
    g_HostRttiBuilt = false;
}

ModuleRegion GetTextSection(HMODULE hMod) {
    ModuleRegion r;
    if (g_HostPe.valid && reinterpret_cast<uintptr_t>(hMod) == g_HostPe.base && g_HostPe.text.ptr) {
        r.base = const_cast<uint8_t*>(g_HostPe.text.ptr);
        r.size = g_HostPe.text.SpanSize();
        return r;
    }
    sig_engine::PeView tmp{};
    if (tmp.InitFromMappedImage(reinterpret_cast<uintptr_t>(hMod), true) && tmp.text.ptr) {
        r.base = const_cast<uint8_t*>(tmp.text.ptr);
        r.size = tmp.text.SpanSize();
    }
    return r;
}

uint8_t* ScanPatternRange(uint8_t* start, size_t size, const char* idaPattern) {
    if (!start || size == 0 || !idaPattern) return nullptr;

    std::vector<int> bytes;
    const char* p = idaPattern;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (*p == '?') {
            bytes.push_back(-1);
            while (*p == '?') ++p;
        } else {
            char* end = nullptr;
            unsigned long val = std::strtoul(p, &end, 16);
            if (end == p) break;
            bytes.push_back(static_cast<int>(val & 0xFF));
            p = end;
        }
    }
    if (bytes.empty() || bytes.size() > size) return nullptr;

    const size_t patLen = bytes.size();
    const size_t limit = size - patLen;
    const int first = bytes[0];

    for (size_t i = 0; i <= limit; ++i) {
        if (first != -1 && start[i] != static_cast<uint8_t>(first)) {
            continue;
        }
        bool match = true;
        for (size_t j = 1; j < patLen; ++j) {
            if (bytes[j] != -1 && start[i + j] != static_cast<uint8_t>(bytes[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return start + i;
        }
    }
    return nullptr;
}

uint8_t* ResolveRipRelative(uint8_t* instrAddr, int dispOffset, int instrLen) {
    if (!instrAddr) return nullptr;
    int32_t disp = 0;
    std::memcpy(&disp, instrAddr + dispOffset, sizeof(disp));
    return instrAddr + instrLen + disp;
}

FuncBounds FindFunctionBounds(HMODULE hMod, uint8_t* codeAddr) {
    FuncBounds fb;
    if (!hMod || !codeAddr) return fb;
    if (g_HostPe.valid && reinterpret_cast<uintptr_t>(hMod) == g_HostPe.base) {
        const uint64_t diff = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(codeAddr) - g_HostPe.base);
        if (diff < g_HostPe.size_of_image) {
            uint32_t beg = 0u, end = 0u;
            if (g_HostPe.LookupFunction(static_cast<uint32_t>(diff), beg, end)) {
                fb.start = reinterpret_cast<uint8_t*>(g_HostPe.base + beg);
                fb.end   = reinterpret_cast<uint8_t*>(g_HostPe.base + end);
                return fb;
            }
        }
    }
    return fb;
}

void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset) {
    if (!hMod || !className || !g_HostPe.valid ||
        reinterpret_cast<uintptr_t>(hMod) != g_HostPe.base) {
        return nullptr;
    }
    if (!g_HostRttiBuilt) {
        g_HostRttiBuilt = g_HostRtti.Build(g_HostPe);
        if (!g_HostRttiBuilt) return nullptr;
    }

    const std::string mangled = std::string(".?AV") + className + "@@";
    const auto* vtblRvas = g_HostRtti.FindByMangledName(mangled);
    if (!vtblRvas || vtblRvas->empty()) return nullptr;

    for (uint32_t vtblRva : *vtblRvas) {
        if (vtblRva < 8u) continue;
        uint32_t colRva = 0u;
        if (!g_HostPe.ReadPtrRva(vtblRva - 8u, colRva)) continue;
        uint32_t colOffset = 0u;
        if (!g_HostPe.ReadU32(colRva + 0x04u, colOffset)) continue;
        if (colOffset == expectedOffset) {
            return reinterpret_cast<void**>(g_HostPe.base + vtblRva);
        }
    }
    return nullptr;
}

uint8_t* FindStringLeaXref(HMODULE hMod, const char* asciiStr) {
    if (!hMod || !asciiStr || !g_HostPe.valid ||
        reinterpret_cast<uintptr_t>(hMod) != g_HostPe.base) {
        return nullptr;
    }
    const size_t slen = std::strlen(asciiStr);
    if (slen == 0) return nullptr;

    const auto strRvas = g_HostPe.FindAllStringsRdata(asciiStr, slen, true, false, 16u);
    if (strRvas.empty()) return nullptr;

    if (g_HostPe.code_index) {
        for (uint32_t strRva : strRvas) {
            const auto [lo, hi] = g_HostPe.code_index->FindRipXrefs(strRva);
            for (const auto* it = lo; it != hi; ++it) {
                if (it->kind == sig_engine::kRipXrefData &&
                    ((it->flags & sig_engine::kRipXrefFlagMap0Lea) != 0 || it->opcode == 0x8Du)) {
                    return reinterpret_cast<uint8_t*>(g_HostPe.base + it->insn_rva);
                }
            }
        }
        return nullptr;
    }

    std::vector<std::vector<sig_engine::RipXrefHit>> hits;
    sig_engine::BatchFindRipXrefs(g_HostPe, strRvas.data(), strRvas.size(), hits);
    for (const auto& list : hits) {
        for (const auto& h : list) {
            if (h.opcode == 0x8Du) {
                return reinterpret_cast<uint8_t*>(g_HostPe.base + h.insn_rva);
            }
        }
    }
    return nullptr;
}

bool InstallDetourAuto(Detour& d, void* targetFn, void* detourFn, const char* name) {
    if (!targetFn || !detourFn) return false;

    const uintptr_t targetAddr = reinterpret_cast<uintptr_t>(targetFn);
    uint8_t hdr[16]{};
    bool preExistingE9 = false;
    size_t cetOff = 0u;
    if (perf_hook::SafeReadBytes(targetAddr, hdr, sizeof(hdr))) {
        cetOff = sig_x64::ResolveCetSafePatchOffset(hdr, sizeof(hdr));
        if (cetOff < sizeof(hdr) && hdr[cetOff] == 0xE9u) {
            preExistingE9 = true;
        }
    }

    void* origTramp = nullptr;
    bool usedNear5 = false;
    bool ok = perf_hook::InstallInlineVerified(
        name ? name : "detour",
        targetAddr,
        0u,
        true,
        detourFn,
        &origTramp,
        &usedNear5,
        false);

    // Fallback for foreign 5-byte E9 stubs (e.g. Steam Overlay / DXGI proxy) whose tail bytes aren't standard MSVC .pdata
    if (!ok && preExistingE9) {
        ok = perf_hook::InstallInlineAuto(
            name ? name : "detour_e9",
            targetAddr,
            cetOff + 5u,
            0u,
            detourFn,
            &origTramp,
            &usedNear5,
            false);
    }

    if (!ok || !origTramp) return false;

    d.target     = reinterpret_cast<uint8_t*>(targetFn);
    d.trampoline = reinterpret_cast<uint8_t*>(origTramp);
    d.isE9Chain  = preExistingE9;
    d.usedNear5  = usedNear5;
    d.installed  = true;
    return true;
}

void RemoveDetour(Detour& d) {
    if (!d.installed || !d.target) return;
    perf_hook::UninstallPatchByTarget(reinterpret_cast<uintptr_t>(d.target));
    d.target     = nullptr;
    d.trampoline = nullptr;
    d.isE9Chain  = false;
    d.usedNear5  = false;
    d.installed  = false;
}

bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn, const char* name) {
    if (!vtbl || !hookFn) return false;
    const uintptr_t slotAddr = reinterpret_cast<uintptr_t>(&vtbl[index]);
    void* origVal = nullptr;
    if (!perf_hook::SafeReadBytes(slotAddr, &origVal, sizeof(origVal)) || !origVal) {
        return false;
    }

    void* outOrig = nullptr;
    if (!perf_hook::InstallVTableHook(
            name ? name : "vtable",
            slotAddr,
            reinterpret_cast<uintptr_t>(origVal),
            hookFn,
            &outOrig)) {
        return false;
    }

    h.vtbl      = vtbl;
    h.index     = index;
    h.origFn    = outOrig;
    h.installed = true;
    return true;
}

void RemoveVTableHook(VTableHook& h) {
    if (!h.installed || !h.vtbl) return;
    perf_hook::UninstallPatchByTarget(reinterpret_cast<uintptr_t>(&h.vtbl[h.index]));
    h.installed = false;
}

} // namespace HookEngine
