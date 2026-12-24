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

// Cross-plugin process-local mutex guard preventing mutual SuspendThread deadlocks
// when hoi4_observe+.dll and hoi4_perf_accel.dll initialize concurrently.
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

// Host PE & cold-scan index lifecycle (backed by sig_engine::PeView, RttiIndex & PeCodeIndex)
bool InitHostPe(HMODULE hExe);
const sig_engine::PeView& GetHostPe();
bool BuildColdScanIndices();
void ReleaseColdScanIndices();

ModuleRegion GetTextSection(HMODULE hMod);
uint8_t* ScanPatternRange(uint8_t* start, size_t size, const char* idaPattern);
uint8_t* ResolveRipRelative(uint8_t* instrAddr, int dispOffset, int instrLen);

// Multi-chunk PGO/LTCG-safe .pdata lookup via sig_engine
FuncBounds FindFunctionBounds(HMODULE hMod, uint8_t* codeAddr);

// O(1) MSVC x64 RTTI vftable lookup via sig_engine::RttiIndex (supports subobject offsets)
void** FindVTableByRtti(HMODULE hMod, const char* className, uint32_t expectedOffset = 0);
std::vector<std::pair<uint32_t, void**>> FindAllVTablesByRtti(HMODULE hMod, const char* className);

// O(log N) RIP-relative LEA string XREF lookup via sig_engine::PeView + PeCodeIndex
uint8_t* FindStringLeaXref(HMODULE hMod, const char* asciiStr);

struct Detour {
    uint8_t*        target          = nullptr;
    void* volatile  trampoline      = nullptr; // Published directly by perf_hook BEFORE target bytes patch!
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

// Installs CET-safe, thread-suspended, W^X near5/abs14 detour via engine_core::perf_hook
bool InstallDetourAuto(Detour& d, void* targetFn, void* detourFn, const char* name = "detour");
void RemoveDetour(Detour& d);

struct VTableHook {
    void**         vtbl      = nullptr;
    size_t         index     = 0;
    void* volatile origFn    = nullptr; // Published directly by perf_hook BEFORE atomic CAS!
    bool           installed = false;
};

// Atomic CAS vtable slot hook via engine_core::perf_hook
bool InstallVTableHook(VTableHook& h, void** vtbl, size_t index, void* hookFn, const char* name = "vtable");
void RemoveVTableHook(VTableHook& h);

} // namespace HookEngine
