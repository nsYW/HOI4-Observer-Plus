#pragma once
#include <windows.h>
#include <cstdint>
#include <vector>

namespace HookEngine {

struct ModuleRegion {
    uint8_t* base = nullptr;
    size_t size = 0;
};

struct FuncBounds {
    uint8_t* start = nullptr;
    uint8_t* end = nullptr;
};

ModuleRegion GetSection(HMODULE hMod, const char* secName);
ModuleRegion GetTextSection(HMODULE hMod);

uint8_t* ScanPatternRange(uint8_t* start, size_t size, const char* idaPattern);
uint8_t* ResolveRipRelative(uint8_t* instrAddr, int dispOffset, int instrLen);

// PE .pdata lookup (works on any mapped PE image)
FuncBounds FindFunctionBounds(HMODULE hMod, uint8_t* codeAddr);

// MSVC x64 RTTI vftable lookup by class name (e.g. "CScriptedWindowManager") and subobject offset
void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset = 0);

// Finds first RIP-relative LEA in .text referencing exact NUL-terminated ASCII string in .rdata
uint8_t* FindStringLeaXref(HMODULE hMod, const char* asciiStr);

// Lightweight x64 instruction length decoder (returns 0 if unknown/unsupported)
size_t DecodeInsnLen64(const uint8_t* p, bool* outIsRipRel = nullptr);

struct Detour {
    uint8_t* target = nullptr;
    uint8_t* trampoline = nullptr;
    uint8_t* relayPage = nullptr;
    size_t stolenBytes = 0;
    uint8_t origBytes[32] = {};
    int32_t origE9Disp = 0;
    bool isE9Chain = false;
    bool installed = false;
};

// Installs a 14-byte x64 absolute jump detour with explicit stolenBytes.
bool InstallDetour(Detour& d, void* targetFn, void* detourFn, size_t stolenBytes);

// Automatically measures exact instruction boundary >= 14 bytes (rejects RIP-relative stolen insns).
bool InstallDetourAuto(Detour& d, void* targetFn, void* detourFn);

void RemoveDetour(Detour& d);

struct VTableHook {
    void** vtbl = nullptr;
    size_t index = 0;
    void* origFn = nullptr;
    bool installed = false;
};

bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn);
void RemoveVTableHook(VTableHook& h);

} // namespace HookEngine
