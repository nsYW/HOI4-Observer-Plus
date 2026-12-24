#pragma once
#include <windows.h>
#include <cstdint>
#include <vector>
#include <utility>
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

class ScopedCrossPluginHookLock {
public:
    explicit ScopedCrossPluginHookLock(DWORD timeoutMs = 5000);
    ~ScopedCrossPluginHookLock();
    ScopedCrossPluginHookLock(const ScopedCrossPluginHookLock&) = delete;
    ScopedCrossPluginHookLock& operator=(const ScopedCrossPluginHookLock&) = delete;
private:
    HANDLE hMutex_ = nullptr;
    bool   locked_ = false;
};

bool InitHostPe(HMODULE hExe);
const sig_engine::PeView& GetHostPe();
bool BuildColdScanIndices();
void ReleaseColdScanIndices();

ModuleRegion GetTextSection(HMODULE hMod);
uint8_t* ScanPatternRange(uint8_t* start, size_t size, const char* idaPattern);
uint8_t* ResolveRipRelative(uint8_t* instrAddr, int dispOffset, int instrLen);

FuncBounds FindFunctionBounds(HMODULE hMod, uint8_t* codeAddr);

void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset = 0);
std::vector<std::pair<uint32_t, void**>> FindAllVTablesByRtti(HMODULE hMod, const char* className);

uint8_t* FindStringLeaXref(HMODULE hMod, const char* asciiStr);

struct Detour {
    uint8_t*        target          = nullptr;
    void* volatile  trampoline      = nullptr;
    bool            isForeignChain  = false;
    bool            usedNear5       = false;
    bool            installed       = false;
    char            foreignOwner[64] = {};

    const char* ModeTag() const noexcept {
        if (!installed) return "off";
        if (isForeignChain) return usedNear5 ? "near5_chain" : "abs14_chain";
        return usedNear5 ? "near5" : "abs14";
    }
};

bool InstallDetourAuto(Detour& d, void* targetFn, void* detourFn, const char* name = "detour");
void RemoveDetour(Detour& d);

struct VTableHook {
    void**         vtbl      = nullptr;
    size_t         index     = 0;
    void* volatile origFn    = nullptr;
    bool           installed = false;
};

bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn, const char* name = "vtable");
void RemoveVTableHook(VTableHook& h);

}
