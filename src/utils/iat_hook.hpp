#pragma once
#include <Windows.h>
#include <cstring>

// Import Address Table hook: swaps a module's IAT slot for a given imported
// function to point at our own function. Safe (a pointer write in a data
// table, no code disassembly/patching), unlike inline/trampoline hooking.
namespace IatHook {
    struct Patch {
        void** slot = nullptr;
        void*  orig = nullptr;
    };

    inline bool Find(HMODULE mod, const char* dllName, const char* funcName,
                     void**& outSlot, void*& outOrig) {
        if (!mod) return false;
        auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(mod);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>((BYTE*)mod + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

        auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return false;

        auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>((BYTE*)mod + dir.VirtualAddress);
        for (; imp->Name; ++imp) {
            const char* modName = reinterpret_cast<const char*>((BYTE*)mod + imp->Name);
            if (_stricmp(modName, dllName) != 0) continue;

            auto thunkRVA = imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk;
            auto thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>((BYTE*)mod + thunkRVA);
            auto iat   = reinterpret_cast<IMAGE_THUNK_DATA64*>((BYTE*)mod + imp->FirstThunk);
            for (; thunk->u1.AddressOfData; ++thunk, ++iat) {
                if (IMAGE_SNAP_BY_ORDINAL64(thunk->u1.Ordinal)) continue;
                auto byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>((BYTE*)mod + thunk->u1.AddressOfData);
                if (strcmp(reinterpret_cast<const char*>(byName->Name), funcName) == 0) {
                    outSlot = reinterpret_cast<void**>(&iat->u1.Function);
                    outOrig = *outSlot;
                    return true;
                }
            }
        }
        return false;
    }

    inline bool Hook(HMODULE mod, const char* dllName, const char* funcName, void* hookFn, Patch& out) {
        void** slot = nullptr; void* orig = nullptr;
        if (!Find(mod, dllName, funcName, slot, orig)) return false;
        DWORD oldProt;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
        *slot = hookFn;
        VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
        out = { slot, orig };
        return true;
    }

    inline void Unhook(const Patch& p) {
        if (!p.slot) return;
        DWORD oldProt;
        if (VirtualProtect(p.slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
            *p.slot = p.orig;
            VirtualProtect(p.slot, sizeof(void*), oldProt, &oldProt);
        }
    }
}
