#pragma once
#include <windows.h>
#include <cstdint>
#include "sig_engine.h"

namespace HookEngine {

struct ModuleRegion {
    uint8_t* base = nullptr;
    size_t size = 0;
};

struct FuncBounds {
    uint8_t* start = nullptr;
    uint8_t* end = nullptr;
};

// Host PE & cold-scan index lifecycle (backed by sig_engine::PeView, RttiIndex & PeCodeIndex)
bool InitHostPe(HMODULE hExe);
const sig_engine::PeView& GetHostPe();
bool BuildColdScanIndices();
void ReleaseColdScanIndices();

ModuleRegion GetTextSection(HMODULE hMod);
uint8_t* ScanPatternRange(uint8_t* start, size_t size, const char* idaPattern);
uint8_t* ResolveRipRelative(uint8_t* instrAddr, int dispOffset, int instrLen);

// PE .pdata lookup via sig_engine::PeView
FuncBounds FindFunctionBounds(HMODULE hMod, uint8_t* codeAddr);

// O(1) MSVC x64 RTTI vftable lookup via sig_engine::RttiIndex (supports subobject offsets)
void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset = 0);

// O(log N) RIP-relative LEA string XREF lookup via sig_engine::PeView + PeCodeIndex
uint8_t* FindStringLeaXref(HMODULE hMod, const char* asciiStr);

struct Detour {
    uint8_t* target      = nullptr;
    uint8_t* trampoline  = nullptr;
    bool     isE9Chain   = false;
    bool     usedNear5   = false;
    bool     installed   = false;
};

// Installs CET-safe, thread-suspended, W^X near5/abs14 detour via engine_core::perf_hook
bool InstallDetourAuto(Detour& d, void* targetFn, void* detourFn, const char* name = "detour");
void RemoveDetour(Detour& d);

struct VTableHook {
    void** vtbl      = nullptr;
    size_t index     = 0;
    void*  origFn    = nullptr;
    bool   installed = false;
};

// Atomic CAS vtable slot hook via engine_core::perf_hook
bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn, const char* name = "vtable");
void RemoveVTableHook(VTableHook& h);

} // namespace HookEngine
