#include "hook_engine.h"
#include "hook_util.h"
#include "compat_shield.h"
#include "body_contract.h"
#include "x64_len_dec.h"
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

namespace HookEngine {

namespace {

sig_engine::PeView    g_HostPe{};
sig_engine::RttiIndex g_HostRtti{};
bool                  g_HostRttiBuilt = false;

} // namespace

ScopedCrossPluginHookLock::ScopedCrossPluginHookLock(DWORD timeoutMs) {
    wchar_t name[96];
    swprintf_s(name, L"Local\\HOI4_Plugin_HookBatch_%lu", static_cast<unsigned long>(GetCurrentProcessId()));
    hMutex_ = CreateMutexW(nullptr, FALSE, name);
    if (hMutex_) {
        DWORD res = WaitForSingleObject(hMutex_, timeoutMs);
        locked_ = (res == WAIT_OBJECT_0 || res == WAIT_ABANDONED);
    }
}

ScopedCrossPluginHookLock::~ScopedCrossPluginHookLock() {
    if (hMutex_) {
        if (locked_) ReleaseMutex(hMutex_);
        CloseHandle(hMutex_);
        hMutex_ = nullptr;
    }
}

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

    uint8_t pat[128];
    uint8_t msk[128];
    size_t patLen = 0;
    const char* p = idaPattern;
    while (*p && patLen < sizeof(pat)) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        if (*p == '?') {
            pat[patLen] = 0;
            msk[patLen] = 0;
            ++patLen;
            while (*p == '?') ++p;
        } else {
            char* end = nullptr;
            unsigned long val = std::strtoul(p, &end, 16);
            if (end == p) break;
            pat[patLen] = static_cast<uint8_t>(val & 0xFFu);
            msk[patLen] = 1;
            ++patLen;
            p = end;
        }
    }
    if (patLen == 0 || patLen > size) return nullptr;

    // Pick first fixed byte as anchor for fast memchr skipping
    size_t anchorIdx = patLen;
    for (size_t i = 0; i < patLen; ++i) {
        if (msk[i]) { anchorIdx = i; break; }
    }
    if (anchorIdx == patLen) return start;

    const uint8_t anchorByte = pat[anchorIdx];
    const size_t limit = size - patLen;
    const uint8_t* cur = start + anchorIdx;
    const uint8_t* endPtr = start + limit + anchorIdx + 1;

    while (cur < endPtr) {
        const auto* hit = static_cast<const uint8_t*>(
            std::memchr(cur, anchorByte, static_cast<size_t>(endPtr - cur)));
        if (!hit) return nullptr;
        const size_t baseOff = static_cast<size_t>(hit - start) - anchorIdx;
        bool match = true;
        for (size_t j = 0; j < patLen; ++j) {
            if (msk[j] && start[baseOff + j] != pat[j]) {
                match = false;
                break;
            }
        }
        if (match) return start + baseOff;
        cur = hit + 1;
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
            uint32_t primary = 0u, chunkBeg = 0u, chunkEnd = 0u;
            if (g_HostPe.LookupPrimaryFunction(static_cast<uint32_t>(diff), primary, chunkBeg, chunkEnd)) {
                const uint32_t fullSpan = sig_engine::detail::ResolveFullFunctionSpan(g_HostPe, primary, 0x2000u);
                fb.start = reinterpret_cast<uint8_t*>(g_HostPe.base + primary);
                fb.end   = reinterpret_cast<uint8_t*>(g_HostPe.base + primary +
                    (fullSpan > 0u ? fullSpan : (chunkEnd > primary ? (chunkEnd - primary) : 0u)));
                return fb;
            }
        }
    }
    return fb;
}

std::vector<std::pair<uint32_t, void**>> FindAllVTablesByRtti(HMODULE hMod, const char* className) {
    std::vector<std::pair<uint32_t, void**>> out;
    if (!hMod || !className || !g_HostPe.valid ||
        reinterpret_cast<uintptr_t>(hMod) != g_HostPe.base) {
        return out;
    }
    if (!g_HostRttiBuilt) {
        g_HostRttiBuilt = g_HostRtti.Build(g_HostPe);
        if (!g_HostRttiBuilt) return out;
    }

    const std::string mangled = std::string(".?AV") + className + "@@";
    const auto* vtblRvas = g_HostRtti.FindByMangledName(mangled);
    if (!vtblRvas || vtblRvas->empty()) return out;

    for (uint32_t vtblRva : *vtblRvas) {
        if (vtblRva < 8u) continue;
        uint32_t colRva = 0u;
        if (!g_HostPe.ReadPtrRva(vtblRva - 8u, colRva)) continue;
        uint32_t colOffset = 0u;
        if (!g_HostPe.ReadU32(colRva + 0x04u, colOffset)) continue;
        out.emplace_back(colOffset, reinterpret_cast<void**>(g_HostPe.base + vtblRva));
    }
    return out;
}

void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset) {
    const auto all = FindAllVTablesByRtti(hMod, className);
    for (const auto& kv : all) {
        if (kv.first == expectedOffset) return kv.second;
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

    const auto strRvas = g_HostPe.FindAllStringsRdata(asciiStr, slen, true, false, 32u);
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
    const auto insp = eng::compat::InspectTargetOwnership(targetAddr, g_HostPe.base);
    const bool isForeign = (insp.kind == eng::compat::OwnerKind::ForeignModule ||
                            insp.kind == eng::compat::OwnerKind::ForeignAnonymous);

    uint8_t hdr[16]{};
    bool preExistingE9 = false;
    size_t cetOff = 0u;
    if (perf_hook::SafeReadBytes(targetAddr, hdr, sizeof(hdr))) {
        cetOff = sig_x64::ResolveCetSafePatchOffset(hdr, sizeof(hdr));
        if (cetOff < sizeof(hdr) && hdr[cetOff] == 0xE9u) {
            preExistingE9 = true;
        }
    }

    // Pass &d.trampoline directly so perf_hook publishes it + MemoryBarrier() BEFORE patching target bytes!
    void** trampSlot = const_cast<void**>(&d.trampoline);
    bool usedNear5 = false;
    bool ok = perf_hook::InstallInlineVerified(
        name ? name : "detour",
        targetAddr,
        0u,
        true,
        detourFn,
        trampSlot,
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
            trampSlot,
            &usedNear5,
            false);
    }

    if (!ok || !d.trampoline) return false;

    d.target         = reinterpret_cast<uint8_t*>(targetFn);
    d.isForeignChain = isForeign || preExistingE9;
    d.usedNear5      = usedNear5;
    d.installed      = true;
    if (isForeign && insp.owner_mod[0]) {
        strncpy_s(d.foreignOwner, insp.owner_mod, _TRUNCATE);
    } else if (preExistingE9) {
        strncpy_s(d.foreignOwner, "e9_stub", _TRUNCATE);
    } else {
        d.foreignOwner[0] = '\0';
    }
    return true;
}

void RemoveDetour(Detour& d) {
    if (!d.installed || !d.target) return;
    perf_hook::UninstallPatchByTarget(reinterpret_cast<uintptr_t>(d.target));
    d.installed = false;
    // Intentionally keep d.trampoline readable until process exit/quiescence to prevent UAF race on in-flight callers
}

bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn, const char* name) {
    if (!vtbl || !hookFn) return false;
    const uintptr_t slotAddr = reinterpret_cast<uintptr_t>(&vtbl[index]);
    void* origVal = nullptr;
    if (!perf_hook::SafeReadBytes(slotAddr, &origVal, sizeof(origVal)) || !origVal) {
        return false;
    }

    // Pass &h.origFn directly so perf_hook writes it + MemoryBarrier() BEFORE atomic CAS on vtable!
    void** origSlot = const_cast<void**>(&h.origFn);
    if (!perf_hook::InstallVTableHook(
            name ? name : "vtable",
            slotAddr,
            reinterpret_cast<uintptr_t>(origVal),
            hookFn,
            origSlot)) {
        return false;
    }

    h.vtbl      = vtbl;
    h.index     = index;
    h.installed = true;
    return true;
}

void RemoveVTableHook(VTableHook& h) {
    if (!h.installed || !h.vtbl) return;
    perf_hook::UninstallPatchByTarget(reinterpret_cast<uintptr_t>(&h.vtbl[h.index]));
    h.installed = false;
}

} // namespace HookEngine
