#include "hook_engine.h"
#include <cstring>
#include <cstdlib>
#include <string>

namespace HookEngine {

static IMAGE_NT_HEADERS64* GetNtHeaders(HMODULE hMod) {
    if (!hMod) return nullptr;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
    return nt;
}

ModuleRegion GetSection(HMODULE hMod, const char* secName) {
    ModuleRegion r;
    auto* nt = GetNtHeaders(hMod);
    if (!nt || !secName) return r;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto* sec = IMAGE_FIRST_SECTION(nt);
    size_t nlen = std::strlen(secName);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        char nameBuf[9] = {};
        std::memcpy(nameBuf, sec[i].Name, 8);
        if (std::strlen(nameBuf) == nlen && std::memcmp(nameBuf, secName, nlen) == 0) {
            r.base = base + sec[i].VirtualAddress;
            r.size = sec[i].Misc.VirtualSize;
            return r;
        }
    }
    return r;
}

ModuleRegion GetTextSection(HMODULE hMod) {
    return GetSection(hMod, ".text");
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
    auto* nt = GetNtHeaders(hMod);
    if (!nt || !codeAddr) return fb;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    uint64_t rva64 = static_cast<uint64_t>(codeAddr - base);
    if (rva64 > 0xFFFFFFFFULL) return fb;
    uint32_t rva = static_cast<uint32_t>(rva64);

    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!dir.VirtualAddress || !dir.Size) return fb;

    auto* entries = reinterpret_cast<const RUNTIME_FUNCTION*>(base + dir.VirtualAddress);
    size_t count = dir.Size / sizeof(RUNTIME_FUNCTION);
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (rva < entries[mid].BeginAddress) {
            hi = mid;
        } else if (rva >= entries[mid].EndAddress) {
            lo = mid + 1;
        } else {
            fb.start = base + entries[mid].BeginAddress;
            fb.end = base + entries[mid].EndAddress;
            return fb;
        }
    }
    return fb;
}

static uint8_t* FindBytes(uint8_t* base, size_t size, const void* needle, size_t needleLen) {
    if (!base || !needle || needleLen == 0 || needleLen > size) return nullptr;
    const auto* n = reinterpret_cast<const uint8_t*>(needle);
    size_t limit = size - needleLen;
    for (size_t i = 0; i <= limit; ++i) {
        if (base[i] == n[0] && std::memcmp(base + i, n, needleLen) == 0) {
            return base + i;
        }
    }
    return nullptr;
}

void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset) {
    if (!hMod || !className) return nullptr;
    auto* base = reinterpret_cast<uint8_t*>(hMod);
    auto rdata = GetSection(hMod, ".rdata");
    auto dataSec = GetSection(hMod, ".data");
    if (!rdata.base || !dataSec.base) return nullptr;

    std::string needle = std::string(".?AV") + className + "@@";
    // Search TypeDescriptor name in .data (MSVC puts TypeDescriptors in .data)
    uint8_t* namePtr = FindBytes(dataSec.base, dataSec.size, needle.c_str(), needle.size() + 1);
    if (!namePtr) {
        namePtr = FindBytes(rdata.base, rdata.size, needle.c_str(), needle.size() + 1);
    }
    if (!namePtr) return nullptr;

    uint8_t* tdAddr = namePtr - 16; // TypeDescriptor starts 16 bytes before name
    uint32_t tdRva = static_cast<uint32_t>(tdAddr - base);

    // Scan .rdata for CompleteObjectLocator (signature==1, offset==expectedOffset, pTypeDescriptor==tdRva, pSelf==colRva)
    for (size_t off = 0; off + 24 <= rdata.size; off += 4) {
        uint32_t pTd = *reinterpret_cast<uint32_t*>(rdata.base + off + 0x0C);
        if (pTd != tdRva) continue;
        uint32_t sig = *reinterpret_cast<uint32_t*>(rdata.base + off + 0x00);
        uint32_t vOff = *reinterpret_cast<uint32_t*>(rdata.base + off + 0x04);
        uint32_t pSelf = *reinterpret_cast<uint32_t*>(rdata.base + off + 0x14);
        uint32_t colRva = static_cast<uint32_t>((rdata.base + off) - base);
        if (sig == 1 && vOff == expectedOffset && pSelf == colRva) {
            uint64_t colVa = reinterpret_cast<uint64_t>(rdata.base + off);
            // Find vftable[-1] == colVa in .rdata
            for (size_t v = 0; v + 16 <= rdata.size; v += 8) {
                if (*reinterpret_cast<uint64_t*>(rdata.base + v) == colVa) {
                    return reinterpret_cast<void**>(rdata.base + v + 8);
                }
            }
        }
    }
    return nullptr;
}

uint8_t* FindStringLeaXref(HMODULE hMod, const char* asciiStr) {
    if (!hMod || !asciiStr) return nullptr;
    auto rdata = GetSection(hMod, ".rdata");
    auto text = GetSection(hMod, ".text");
    if (!rdata.base || !text.base) return nullptr;

    size_t slen = std::strlen(asciiStr) + 1; // include NUL
    uint8_t* strPtr = FindBytes(rdata.base, rdata.size, asciiStr, slen);
    if (!strPtr) return nullptr;

    for (size_t i = 0; i + 7 <= text.size; ++i) {
        uint8_t b0 = text.base[i];
        if ((b0 == 0x48 || b0 == 0x4C) && text.base[i + 1] == 0x8D) {
            uint8_t modrm = text.base[i + 2];
            if ((modrm & 0xC7) == 0x05) {
                int32_t disp = 0;
                std::memcpy(&disp, text.base + i + 3, 4);
                if (text.base + i + 7 + disp == strPtr) {
                    return text.base + i;
                }
            }
        }
    }
    return nullptr;
}

// ============================================================================
// Lightweight x64 Instruction Length Decoder (covers MSVC function prologues)
// ============================================================================
size_t DecodeInsnLen64(const uint8_t* p, bool* outIsRipRel) {
    if (outIsRipRel) *outIsRipRel = false;
    const uint8_t* cur = p;
    bool has66 = false;
    uint8_t rex = 0;

    // Legacy prefixes
    for (int i = 0; i < 4; ++i) {
        uint8_t b = *cur;
        if (b == 0x66) { has66 = true; ++cur; }
        else if (b == 0x67 || b == 0xF0 || b == 0xF2 || b == 0xF3 ||
                 b == 0x2E || b == 0x3E || b == 0x26 || b == 0x36 || b == 0x64 || b == 0x65) {
            ++cur;
        } else {
            break;
        }
    }

    // REX prefix
    if ((*cur & 0xF0) == 0x40) {
        rex = *cur++;
    }
    bool rexW = (rex & 0x08) != 0;

    auto decodeModRM = [&](bool& isRipRel) -> bool {
        uint8_t modrm = *cur++;
        uint8_t mod = (modrm >> 6) & 3;
        uint8_t rm = modrm & 7;
        if (mod != 3 && rm == 4) {
            uint8_t sib = *cur++;
            uint8_t base = sib & 7;
            if (mod == 0 && base == 5) {
                cur += 4; // disp32, NOT rip-relative
            }
        }
        if (mod == 0 && rm == 5) {
            isRipRel = true;
            cur += 4;
        } else if (mod == 1) {
            cur += 1;
        } else if (mod == 2) {
            cur += 4;
        }
        return true;
    };

    uint8_t op = *cur++;
    bool ripRel = false;

    if (op == 0x0F) {
        uint8_t op2 = *cur++;
        // 0F 80..8F: Jcc rel32 (RIP-relative)
        if (op2 >= 0x80 && op2 <= 0x8F) {
            ripRel = true;
            cur += 4;
        }
        // 0F 1E (ENDBR64/32 CET), 0F 1F (NOP r/m), 0F 40..4F (CMOVcc), 0F B6/B7/BE/BF (MOVZX/MOVSX), 0F 28/29/10/11 (SSE mov)
        else if (op2 == 0x1E || op2 == 0x1F || (op2 >= 0x40 && op2 <= 0x4F) ||
                 op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF ||
                 op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 ||
                 op2 == 0x57 || op2 == 0xAF) {
            decodeModRM(ripRel);
        } else {
            return 0; // Unsupported 2-byte opcode -> refuse safely
        }
    }
    // Single-byte push/pop reg, nop, ret, int3
    else if ((op >= 0x50 && op <= 0x5F) || op == 0x90 || op == 0xC3 || op == 0xCC) {
        // 0 extra bytes
    }
    // MOV reg, imm (B0..BF)
    else if (op >= 0xB0 && op <= 0xB7) {
        cur += 1;
    } else if (op >= 0xB8 && op <= 0xBF) {
        cur += rexW ? 8 : (has66 ? 2 : 4);
    }
    // ALU / MOV / LEA / TEST / XCHG with ModRM (no imm)
    else if ((op <= 0x3B && (op & 7) <= 3) ||
             (op >= 0x84 && op <= 0x8E) || op == 0x63) {
        decodeModRM(ripRel);
    }
    // Group 1: 80/82/83 (ModRM + imm8), 81 (ModRM + imm32/16)
    else if (op == 0x80 || op == 0x82 || op == 0x83) {
        decodeModRM(ripRel);
        cur += 1;
    } else if (op == 0x81) {
        decodeModRM(ripRel);
        cur += has66 ? 2 : 4;
    }
    // MOV r/m, imm: C6 (imm8), C7 (imm32/16)
    else if (op == 0xC6) {
        decodeModRM(ripRel);
        cur += 1;
    } else if (op == 0xC7) {
        decodeModRM(ripRel);
        cur += has66 ? 2 : 4;
    }
    // F6/F7 (TEST has imm, NOT/NEG/MUL/DIV no imm)
    else if (op == 0xF6 || op == 0xF7) {
        uint8_t reg = (*cur >> 3) & 7;
        decodeModRM(ripRel);
        if (reg == 0 || reg == 1) {
            cur += (op == 0xF6) ? 1 : (has66 ? 2 : 4);
        }
    }
    // FF (INC/DEC/CALL/JMP/PUSH r/m)
    else if (op == 0xFF) {
        decodeModRM(ripRel);
    }
    // PUSH imm8 / imm32
    else if (op == 0x6A) {
        cur += 1;
    } else if (op == 0x68) {
        cur += has66 ? 2 : 4;
    }
    // Short Jcc / JMP rel8
    else if ((op >= 0x70 && op <= 0x7F) || op == 0xEB) {
        ripRel = true;
        cur += 1;
    }
    // CALL/JMP rel32
    else if (op == 0xE8 || op == 0xE9) {
        ripRel = true;
        cur += 4;
    } else {
        return 0;
    }

    if (outIsRipRel) *outIsRipRel = ripRel;
    return static_cast<size_t>(cur - p);
}

static void WriteAbsJump(uint8_t* dst, void* target) {
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 6, &addr, 8);
}

bool InstallDetour(Detour& d, void* targetFn, void* detourFn, size_t stolenBytes) {
    if (!targetFn || !detourFn || stolenBytes < 14 || stolenBytes > sizeof(d.origBytes)) {
        return false;
    }

    auto* target = reinterpret_cast<uint8_t*>(targetFn);
    auto* tramp = reinterpret_cast<uint8_t*>(
        VirtualAlloc(nullptr, stolenBytes + 14, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;

    std::memcpy(d.origBytes, target, stolenBytes);
    std::memcpy(tramp, target, stolenBytes);
    WriteAbsJump(tramp + stolenBytes, target + stolenBytes);
    FlushInstructionCache(GetCurrentProcess(), tramp, stolenBytes + 14);

    DWORD oldProt = 0;
    if (!VirtualProtect(target, stolenBytes, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    WriteAbsJump(target, detourFn);
    for (size_t i = 14; i < stolenBytes; ++i) {
        target[i] = 0x90;
    }

    DWORD dummy = 0;
    VirtualProtect(target, stolenBytes, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, stolenBytes);

    d.target = target;
    d.trampoline = tramp;
    d.stolenBytes = stolenBytes;
    d.installed = true;
    return true;
}

static uint8_t* AllocNearRelayPage(uint8_t* nearAddr) {
    SYSTEM_INFO si = {};
    GetSystemInfo(&si);
    uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    uintptr_t base = (reinterpret_cast<uintptr_t>(nearAddr) / gran) * gran;

    auto tryAddr = [&](uintptr_t cand) -> uint8_t* {
        if (cand <= 0x10000) return nullptr;
        int64_t diff = static_cast<int64_t>(cand) - static_cast<int64_t>(reinterpret_cast<uintptr_t>(nearAddr) + 5);
        if (diff < -0x7FFF0000LL || diff > 0x7FFF0000LL) return nullptr;
        void* p = VirtualAlloc(reinterpret_cast<void*>(cand), 0x1000,
                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        return reinterpret_cast<uint8_t*>(p);
    };

    // Phase 1: fine-grained 64KB probing (+/- 64KB .. +/- 16MB)
    constexpr uintptr_t kFineLimit = 0x1000000ULL;
    for (uintptr_t delta = gran; delta <= kFineLimit; delta += gran) {
        if (base > delta) {
            if (auto* p = tryAddr(base - delta)) return p;
        }
        if (auto* p = tryAddr(base + delta)) return p;
    }

    // Phase 2: coarse 4MB probing up to +/- 1.9GB
    constexpr uintptr_t kCoarseStep  = 0x400000ULL;
    constexpr uintptr_t kCoarseLimit = 0x79000000ULL;
    for (uintptr_t delta = kFineLimit + kCoarseStep; delta <= kCoarseLimit; delta += kCoarseStep) {
        if (base > delta) {
            if (auto* p = tryAddr(base - delta)) return p;
        }
        if (auto* p = tryAddr(base + delta)) return p;
    }
    return nullptr;
}

static bool InstallE9ChainDetour(Detour& d, uint8_t* target, void* detourFn) {
    if (!target || !detourFn || target[0] != 0xE9) return false;
    int32_t origDisp = 0;
    std::memcpy(&origDisp, target + 1, 4);
    uint8_t* origTarget = target + 5 + origDisp;

    uint8_t* relay = AllocNearRelayPage(target);
    if (!relay) return false;

    WriteAbsJump(relay, detourFn);
    FlushInstructionCache(GetCurrentProcess(), relay, 16);

    int64_t newDisp64 = reinterpret_cast<int64_t>(relay) - reinterpret_cast<int64_t>(target + 5);
    if (newDisp64 < -0x7FFFFFFFLL || newDisp64 > 0x7FFFFFFFLL) {
        VirtualFree(relay, 0, MEM_RELEASE);
        return false;
    }
    int32_t newDisp = static_cast<int32_t>(newDisp64);

    DWORD oldProt = 0;
    if (!VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(relay, 0, MEM_RELEASE);
        return false;
    }
    std::memcpy(target + 1, &newDisp, 4);
    DWORD dummy = 0;
    VirtualProtect(target, 5, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, 5);

    d.target = target;
    d.trampoline = origTarget;
    d.relayPage = relay;
    d.origE9Disp = origDisp;
    d.isE9Chain = true;
    d.installed = true;
    return true;
}

bool InstallDetourAuto(Detour& d, void* targetFn, void* detourFn) {
    if (!targetFn || !detourFn) return false;
    auto* p = reinterpret_cast<uint8_t*>(targetFn);
    // Coexist cleanly with pre-existing 5-byte near E9 hooks (e.g., hoi4_perf_accel.dll)
    if (p[0] == 0xE9) {
        return InstallE9ChainDetour(d, p, detourFn);
    }
    size_t total = 0;
    while (total < 14) {
        bool isRipRel = false;
        size_t len = DecodeInsnLen64(p + total, &isRipRel);
        if (len == 0 || isRipRel) {
            return false; // Refuse safely if unknown or RIP-relative instruction in first 14 bytes
        }
        total += len;
        if (total > sizeof(d.origBytes)) return false;
    }
    return InstallDetour(d, targetFn, detourFn, total);
}

void RemoveDetour(Detour& d) {
    if (!d.installed || !d.target) return;
    if (d.isE9Chain) {
        DWORD oldProt = 0;
        if (VirtualProtect(d.target, 5, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(d.target + 1, &d.origE9Disp, 4);
            DWORD dummy = 0;
            VirtualProtect(d.target, 5, oldProt, &dummy);
            FlushInstructionCache(GetCurrentProcess(), d.target, 5);
        }
        if (d.relayPage) {
            VirtualFree(d.relayPage, 0, MEM_RELEASE);
            d.relayPage = nullptr;
        }
        d.isE9Chain = false;
        d.installed = false;
        return;
    }
    DWORD oldProt = 0;
    if (VirtualProtect(d.target, d.stolenBytes, PAGE_EXECUTE_READWRITE, &oldProt)) {
        std::memcpy(d.target, d.origBytes, d.stolenBytes);
        DWORD dummy = 0;
        VirtualProtect(d.target, d.stolenBytes, oldProt, &dummy);
        FlushInstructionCache(GetCurrentProcess(), d.target, d.stolenBytes);
    }
    if (d.trampoline) {
        VirtualFree(d.trampoline, 0, MEM_RELEASE);
        d.trampoline = nullptr;
    }
    d.installed = false;
}

bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn) {
    if (!vtbl || !hookFn) return false;
    void** slot = &vtbl[index];
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        return false;
    }
    h.vtbl = vtbl;
    h.index = index;
    h.origFn = *slot;
    *slot = hookFn;
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    h.installed = true;
    return true;
}

void RemoveVTableHook(VTableHook& h) {
    if (!h.installed || !h.vtbl) return;
    void** slot = &h.vtbl[h.index];
    DWORD oldProt = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
        *slot = h.origFn;
        DWORD dummy = 0;
        VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    }
    h.installed = false;
}

} // namespace HookEngine
