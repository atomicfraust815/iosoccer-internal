#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"
#include <Windows.h>

namespace Interfaces {
    IClientMode* clientMode = nullptr;
    void* engineClient = nullptr;
    ICvar* cvar = nullptr;
    IClientEntityList* entityList = nullptr;
    IVDebugOverlay* debugOverlay = nullptr;
    ISurface* surface = nullptr;
    IMaterialSystem* materialSystem = nullptr;

    bool Initialize() {
        HMODULE hClientDll = GetModuleHandleA("client.dll");
        if (!hClientDll) {
            LOG_WARN("client.dll not loaded yet\n");
            return false;
        }

        uintptr_t clientBase = (uintptr_t)hClientDll;
        CreateInterfaceFn f = (CreateInterfaceFn)GetProcAddress(hClientDll, "CreateInterface");
        if (!f) return false;

        LOG_INFO("client.dll base: 0x%llX\n", (unsigned long long)clientBase);

        LOG_INFO("interfaces: scanning client patterns\n");
        const bool offsetsReady = Offsets::InitializeClient(hClientDll);
        LOG_INFO("interfaces: client pattern scan=%s\n",
            offsetsReady ? "ok" : "failed");

        std::uintptr_t cmAddr = Offsets::GetClientModePtrAddress(hClientDll);
        LOG_INFO("interfaces: clientMode address=%p\n", (void*)cmAddr);
        if (cmAddr) {
            clientMode = *reinterpret_cast<IClientMode**>(cmAddr);
        }
        LOG_INFO("interfaces: requesting VClientEntityList003\n");
        entityList = (IClientEntityList*)f("VClientEntityList003", nullptr);

        HMODULE hVstdlib = GetModuleHandleA("vstdlib.dll");
        if (hVstdlib) {
            CreateInterfaceFn vf = (CreateInterfaceFn)GetProcAddress(hVstdlib, "CreateInterface");
            if (vf) cvar = (ICvar*)vf("VEngineCvar004", nullptr);
        }

        HMODULE hEngine = GetModuleHandleA("engine.dll");
        if (hEngine) {
            CreateInterfaceFn ef = (CreateInterfaceFn)GetProcAddress(hEngine, "CreateInterface");
            if (ef) {
                engineClient = ef("VEngineClient014", nullptr);
                debugOverlay = (IVDebugOverlay*)ef("VDebugOverlay003", nullptr);
            }
        }

        // ISurface lives in vguimatsurface.dll, not engine.dll
        HMODULE hMatSurface = GetModuleHandleA("vguimatsurface.dll");
        if (hMatSurface) {
            CreateInterfaceFn sf = (CreateInterfaceFn)GetProcAddress(hMatSurface, "CreateInterface");
            if (sf) {
                surface = (ISurface*)sf("VGUI_Surface030", nullptr);
            }
        }

        // IMaterialSystem — high-level render API (renderer-agnostic; still the
        // right layer even though the backend is DXVK/Vulkan).
        HMODULE hMatSys = GetModuleHandleA("materialsystem.dll");
        if (hMatSys) {
            CreateInterfaceFn mf = (CreateInterfaceFn)GetProcAddress(hMatSys, "CreateInterface");
            if (mf) {
                materialSystem = (IMaterialSystem*)mf("VMaterialSystem082", nullptr);
            }
        }

        LOG_INFO("clientMode=%p engineClient=%p entityList=%p cvar=%p overlay=%p surface=%p matsys=%p\n",
            (void*)clientMode, engineClient, (void*)entityList, (void*)cvar, (void*)debugOverlay,
            (void*)surface, (void*)materialSystem);

        return (clientMode != nullptr) && (entityList != nullptr);
    }

    void Shutdown() {
        clientMode = nullptr;
        engineClient = nullptr;
        cvar = nullptr;
        entityList = nullptr;
        debugOverlay = nullptr;
        surface = nullptr;
        materialSystem = nullptr;
    }

    int GetLocalPlayerIndex() {
        if (!engineClient) return 0;
        __try {
            void** vtable = *reinterpret_cast<void***>(engineClient);
            if (!vtable || !vtable[12]) return 0;
            using Fn = int(__fastcall*)(void*);
            const int index = reinterpret_cast<Fn>(vtable[12])(engineClient);
            return index > 0 ? index : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    IClientEntity* GetLocalPlayerEntity() {
        if (!entityList) return nullptr;
        const int index = GetLocalPlayerIndex();
        if (index <= 0) return nullptr;
        __try {
            return entityList->GetClientEntity(index);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }
}
