#pragma once

#include <Windows.h>
#include <cstdint>
#include <vector>
#include <cstring>
#include <cstdlib>

namespace PatternScan {
    struct ModuleInfo {
        std::uintptr_t base = 0;
        std::size_t size = 0;
    };

    inline bool GetModuleInfo(HMODULE module, ModuleInfo& out) {
        if (!module) return false;

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

        out.base = reinterpret_cast<std::uintptr_t>(module);
        out.size = nt->OptionalHeader.SizeOfImage;
        return out.size != 0;
    }

    inline std::vector<int> Parse(const char* pattern) {
        std::vector<int> bytes;
        if (!pattern) return bytes;

        const char* p = pattern;
        while (*p) {
            if (*p == ' ') {
                ++p;
                continue;
            }

            if (*p == '?') {
                ++p;
                if (*p == '?') ++p;
                bytes.push_back(-1);
                continue;
            }

            char* end = nullptr;
            long v = strtol(p, &end, 16);
            if (end == p) {
                ++p;
                continue;
            }

            bytes.push_back(static_cast<int>(v & 0xFF));
            p = end;
        }
        return bytes;
    }

    inline std::uintptr_t Find(HMODULE module, const char* pattern) {
        ModuleInfo mod;
        if (!GetModuleInfo(module, mod)) return 0;

        const auto sig = Parse(pattern);
        if (sig.empty() || sig.size() > mod.size) return 0;

        const auto* data = reinterpret_cast<const unsigned char*>(mod.base);
        const std::size_t limit = mod.size - sig.size();

        for (std::size_t i = 0; i <= limit; ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < sig.size(); ++j) {
                if (sig[j] != -1 && data[i + j] != static_cast<unsigned char>(sig[j])) {
                    ok = false;
                    break;
                }
            }
            if (ok) return mod.base + i;
        }
        return 0;
    }

    inline std::uintptr_t FindAny(HMODULE module, const char* const* patterns, std::size_t count) {
        if (!patterns || count == 0) return 0;
        for (std::size_t i = 0; i < count; ++i) {
            const char* sig = patterns[i];
            if (!sig || !*sig) continue;
            const std::uintptr_t at = Find(module, sig);
            if (at) return at;
        }
        return 0;
    }

    inline std::uintptr_t ResolveRel32(std::uintptr_t instruction, std::size_t dispOffset, std::size_t instrSize) {
        if (!instruction) return 0;
        const auto disp = *reinterpret_cast<const std::int32_t*>(instruction + dispOffset);
        return instruction + instrSize + static_cast<std::intptr_t>(disp);
    }
}
