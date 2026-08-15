#pragma once

#include "utils/pattern_scan.hpp"

#include <Windows.h>
#include <cstdint>

namespace Offsets {
    namespace ClientHardcoded {
        inline constexpr std::uintptr_t g_pClientMode = 0x6F4618;
        inline constexpr std::uintptr_t C_BaseEntity_EstimateAbsVelocity = 0xA6130;
        // CParticleProperty helpers (client.dll, IDA 2026-07-13). Every
        // C_BaseEntity owns a CParticleProperty at +0x2B8; these functions
        // create a named effect on it and stop/destroy it immediately.
        inline constexpr std::uintptr_t CParticleProperty_Create = 0x17F090;
        inline constexpr std::uintptr_t CParticleProperty_StopImmediate = 0x17FAA0;
        inline constexpr std::uintptr_t CParticleSystemMgr_ReadConfigFile = 0x319FF0;
        // Global holding CParticleSystemMgr* (load it once; don't pass the
        // address of the global as `this`).
        inline constexpr std::uintptr_t g_pParticleSystemMgr = 0x630188;
    }

    // Entity member offsets (RecvProp offsets from the entity base, confirmed
    // 2026-07-02 via IDA datatable registration functions):
    //   m_iTeamNum        @ 216  (DT_BaseEntity, sub_1800A11F0)
    //   m_angEyeAngles[0] @ 6896 (pitch), [1] @ 6900 (yaw) — same offset in
    //   both DT_SDKLocalPlayerExclusive and DT_SDKNonLocalPlayerExclusive.
    namespace EntOff {
        inline constexpr std::size_t m_iTeamNum       = 216;
        inline constexpr std::size_t m_angEyeAnglesPitch = 6896;
        inline constexpr std::size_t m_angEyeAnglesYaw = 6900;
        // Ball (DT_Ball) client offsets, confirmed 2026-07-02 via IDA
        // (sub_18001A230 registers these RecvProps): m_pHoldingPlayer (EHANDLE)
        // and m_eBallState (int, ball_state_t enum).
        inline constexpr std::size_t m_pHoldingPlayer = 3064;
        inline constexpr std::size_t m_eBallState     = 3068;

        // C_SDKPlayer shot-charging netvars, confirmed 2026-07-12 via IDA
        // (DT_SDKPlayer registra m_Shared @6736; DT_SDKSharedLocalPlayerExclusive
        
        
        inline constexpr std::size_t m_Shared               = 6736;
        inline constexpr std::size_t m_bIsShotCharging      = 6736 + 12; // 6748 (bool)
        inline constexpr std::size_t m_flChargedShotStrength = 6736 + 24; // 6760 (float)
        
        inline constexpr std::size_t m_flStamina            = 6736 + 88; // 6824 (float)
        inline constexpr std::size_t m_pHoldingBall          = 7144; // EHANDLE

        
        
        
        inline constexpr std::size_t m_iFOV       = 5488; // int
        inline constexpr std::size_t m_iFOVStart  = 5492; // int

        // Embedded CParticleProperty from the C_BaseEntity object base. Most
        // native callers use entity+696. C_ParticleSystem::ClientThink appears
        // to use +672 only because its `this` is the IClientThinkable subobject
        // at entity+24: 24+672 = 696. Confirmed from all Create call sites.
        inline constexpr std::size_t m_ParticleProperty = 696; // 0x2B8
    }

    // C_Team (DT_Team) client offsets, confirmed 2026-07-04 via IDA (recv table
    // sub_1800ECFA0). Team entities carry the field/goal geometry as networked
    // vectors — m_vGoalCenter is the centre of THAT team's own goal line (on the
    // ground); goals face each other along Y, the mouth spans X, height is Z.
    namespace TeamOff {
        // C_Team::m_pKitInfo sits immediately before the verified m_iTeamNum.
        // The pointed CTeamKitInfo is client-owned (not a networked object).
        inline constexpr std::size_t m_pKitInfo     = 1960;  // CTeamKitInfo*
        inline constexpr std::size_t m_iTeamNum    = 1968;  // int (2=home,3=away)
        inline constexpr std::size_t m_vCornerLeft  = 2048; 
        inline constexpr std::size_t m_vCornerRight = 2060; 
        inline constexpr std::size_t m_vGoalCenter = 2108;  // Vector
        inline constexpr std::size_t m_vPenBoxMin  = 2120;  // Vector
        inline constexpr std::size_t m_vPenBoxMax  = 2132;  // Vector
        inline constexpr std::size_t m_nForward    = 2168;  // int (+/-1 along Y)
        inline constexpr std::size_t m_nRight      = 2172;  // int
    }

    // CTeamKitInfo offsets verified against the current 64-bit client.dll.
    // CHudScoreBar uses Primary/Secondary; HudPrimary/HudSecondary are for
    // names/chat. Color is packed here, so the offsets are unaligned.
    namespace TeamKitOff {
        inline constexpr std::size_t m_PrimaryColor           = 399;
        inline constexpr std::size_t m_HudPrimaryColor        = 403;
        inline constexpr std::size_t m_HudPrimaryColorClass   = 408;
        inline constexpr std::size_t m_SecondaryColor         = 412;
        inline constexpr std::size_t m_HudSecondaryColor      = 416;
        inline constexpr std::size_t m_HudSecondaryColorClass = 420;
    }

    namespace ClientPatterns {
        // Optional signatures for auto-resolution.
        // If they don't match, fallback RVAs are used.
        inline constexpr const char* g_pClientMode[] = {
            // Unique xref signature in current IDB (e.g. @0x1801D56E2).
            "48 8B 0D ? ? ? ? 85 F6",
            // Fallback broader form seen in multiple call-sites.
            "48 8B 0D ? ? ? ? 48 8B 01 FF 90 ? ? ? ? 84 C0"
        };

        inline constexpr const char* C_BaseEntity_EstimateAbsVelocity[] = {
            // Unique function-entry signature in current IDB (@0x1800A6130).
            "48 89 5C 24 ? 57 48 83 EC 30 48 8B FA 48 8B D9 E8 ? ? ? ? 48 3B D8"
        };

        inline constexpr const char* CParticleProperty_Create[] = {
            // CParticleProperty::Create(name, attachType, attachmentPoint, offset)
            "44 89 4C 24 ? 44 89 44 24 ? 53 55"
        };

        inline constexpr const char* CParticleProperty_StopImmediate[] = {
            // CParticleProperty::StopEmissionAndDestroyImmediately(effect)
            "48 89 5C 24 ? 57 48 83 EC 20 8B 79 ? 48 8B DA 48 85 D2"
        };

        inline constexpr const char* CParticleSystemMgr_ReadConfigFile[] = {
            "48 89 5C 24 ? 48 89 6C 24 ? 48 89 74 24 ? 57 41 56 41 57 48 81 EC A0 02 00 00"
        };

        inline constexpr const char* g_pParticleSystemMgr[] = {
            
            // ReadParticleConfigFile(manager, file, precache, decommit).
            "48 8B 0D ? ? ? ? 45 33 C9 44 0F B6 C5 48 8B D0 E8 ? ? ? ?"
        };
    }

    namespace ClientResolved {
        inline std::uintptr_t g_pClientModeRva = ClientHardcoded::g_pClientMode;
        inline std::uintptr_t C_BaseEntity_EstimateAbsVelocityRva = ClientHardcoded::C_BaseEntity_EstimateAbsVelocity;
        inline std::uintptr_t CParticleProperty_CreateRva = ClientHardcoded::CParticleProperty_Create;
        inline std::uintptr_t CParticleProperty_StopImmediateRva = ClientHardcoded::CParticleProperty_StopImmediate;
        inline std::uintptr_t CParticleSystemMgr_ReadConfigFileRva = ClientHardcoded::CParticleSystemMgr_ReadConfigFile;
        inline std::uintptr_t g_pParticleSystemMgrRva = ClientHardcoded::g_pParticleSystemMgr;

        inline bool g_pClientModeFromPattern = false;
        inline bool C_BaseEntity_EstimateAbsVelocityFromPattern = false;
        inline bool CParticleProperty_CreateFromPattern = false;
        inline bool CParticleProperty_StopImmediateFromPattern = false;
        inline bool CParticleSystemMgr_ReadConfigFileFromPattern = false;
        inline bool g_pParticleSystemMgrFromPattern = false;

        inline bool initialized = false;
    }

    inline bool IsAddressInModule(std::uintptr_t addr, HMODULE module) {
        PatternScan::ModuleInfo info;
        if (!PatternScan::GetModuleInfo(module, info)) return false;
        return addr >= info.base && addr < info.base + info.size;
    }

    inline bool InitializeClient(HMODULE client) {
        if (!client) return false;

        const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(client);

        ClientResolved::g_pClientModeRva = ClientHardcoded::g_pClientMode;
        ClientResolved::g_pClientModeFromPattern = false;

        ClientResolved::C_BaseEntity_EstimateAbsVelocityRva = ClientHardcoded::C_BaseEntity_EstimateAbsVelocity;
        ClientResolved::C_BaseEntity_EstimateAbsVelocityFromPattern = false;

        ClientResolved::CParticleProperty_CreateRva = ClientHardcoded::CParticleProperty_Create;
        ClientResolved::CParticleProperty_CreateFromPattern = false;
        ClientResolved::CParticleProperty_StopImmediateRva = ClientHardcoded::CParticleProperty_StopImmediate;
        ClientResolved::CParticleProperty_StopImmediateFromPattern = false;
        ClientResolved::CParticleSystemMgr_ReadConfigFileRva = ClientHardcoded::CParticleSystemMgr_ReadConfigFile;
        ClientResolved::CParticleSystemMgr_ReadConfigFileFromPattern = false;
        ClientResolved::g_pParticleSystemMgrRva = ClientHardcoded::g_pParticleSystemMgr;
        ClientResolved::g_pParticleSystemMgrFromPattern = false;

        const std::uintptr_t cmAt = PatternScan::FindAny(
            client,
            ClientPatterns::g_pClientMode,
            sizeof(ClientPatterns::g_pClientMode) / sizeof(ClientPatterns::g_pClientMode[0]));
        if (cmAt) {
            const std::uintptr_t abs = PatternScan::ResolveRel32(cmAt, 3, 7);
            if (IsAddressInModule(abs, client)) {
                ClientResolved::g_pClientModeRva = abs - base;
                ClientResolved::g_pClientModeFromPattern = true;
            }
        }

        const std::uintptr_t velAt = PatternScan::FindAny(
            client,
            ClientPatterns::C_BaseEntity_EstimateAbsVelocity,
            sizeof(ClientPatterns::C_BaseEntity_EstimateAbsVelocity) / sizeof(ClientPatterns::C_BaseEntity_EstimateAbsVelocity[0]));
        if (velAt && IsAddressInModule(velAt, client)) {
            ClientResolved::C_BaseEntity_EstimateAbsVelocityRva = velAt - base;
            ClientResolved::C_BaseEntity_EstimateAbsVelocityFromPattern = true;
        }

        const std::uintptr_t particleCreateAt = PatternScan::FindAny(
            client,
            ClientPatterns::CParticleProperty_Create,
            sizeof(ClientPatterns::CParticleProperty_Create) / sizeof(ClientPatterns::CParticleProperty_Create[0]));
        if (particleCreateAt && IsAddressInModule(particleCreateAt, client)) {
            ClientResolved::CParticleProperty_CreateRva = particleCreateAt - base;
            ClientResolved::CParticleProperty_CreateFromPattern = true;
        }

        const std::uintptr_t particleStopAt = PatternScan::FindAny(
            client,
            ClientPatterns::CParticleProperty_StopImmediate,
            sizeof(ClientPatterns::CParticleProperty_StopImmediate) / sizeof(ClientPatterns::CParticleProperty_StopImmediate[0]));
        if (particleStopAt && IsAddressInModule(particleStopAt, client)) {
            ClientResolved::CParticleProperty_StopImmediateRva = particleStopAt - base;
            ClientResolved::CParticleProperty_StopImmediateFromPattern = true;
        }

        const std::uintptr_t particleReadAt = PatternScan::FindAny(
            client,
            ClientPatterns::CParticleSystemMgr_ReadConfigFile,
            sizeof(ClientPatterns::CParticleSystemMgr_ReadConfigFile) / sizeof(ClientPatterns::CParticleSystemMgr_ReadConfigFile[0]));
        if (particleReadAt && IsAddressInModule(particleReadAt, client)) {
            ClientResolved::CParticleSystemMgr_ReadConfigFileRva = particleReadAt - base;
            ClientResolved::CParticleSystemMgr_ReadConfigFileFromPattern = true;
        }

        const std::uintptr_t particleMgrAt = PatternScan::FindAny(
            client,
            ClientPatterns::g_pParticleSystemMgr,
            sizeof(ClientPatterns::g_pParticleSystemMgr) / sizeof(ClientPatterns::g_pParticleSystemMgr[0]));
        if (particleMgrAt) {
            const std::uintptr_t abs = PatternScan::ResolveRel32(particleMgrAt, 3, 7);
            if (IsAddressInModule(abs, client)) {
                ClientResolved::g_pParticleSystemMgrRva = abs - base;
                ClientResolved::g_pParticleSystemMgrFromPattern = true;
            }
        }

        ClientResolved::initialized = true;
        return true;
    }

    inline std::uintptr_t GetClientModePtrAddress(HMODULE client) {
        if (!client) return 0;
        return reinterpret_cast<std::uintptr_t>(client) + ClientResolved::g_pClientModeRva;
    }

    inline std::uintptr_t GetEstimateAbsVelocityAddress(HMODULE client) {
        if (!client) return 0;
        return reinterpret_cast<std::uintptr_t>(client) + ClientResolved::C_BaseEntity_EstimateAbsVelocityRva;
    }

    inline std::uintptr_t GetParticleCreateAddress(HMODULE client) {
        if (!client) return 0;
        return reinterpret_cast<std::uintptr_t>(client) + ClientResolved::CParticleProperty_CreateRva;
    }

    inline std::uintptr_t GetParticleStopImmediateAddress(HMODULE client) {
        if (!client) return 0;
        return reinterpret_cast<std::uintptr_t>(client) + ClientResolved::CParticleProperty_StopImmediateRva;
    }

    inline std::uintptr_t GetParticleReadConfigAddress(HMODULE client) {
        if (!client) return 0;
        return reinterpret_cast<std::uintptr_t>(client) + ClientResolved::CParticleSystemMgr_ReadConfigFileRva;
    }

    inline std::uintptr_t GetParticleSystemMgrPtrAddress(HMODULE client) {
        if (!client) return 0;
        return reinterpret_cast<std::uintptr_t>(client) + ClientResolved::g_pParticleSystemMgrRva;
    }

    inline bool ClientModeFromPattern() {
        return ClientResolved::g_pClientModeFromPattern;
    }

    inline bool EstimateAbsVelocityFromPattern() {
        return ClientResolved::C_BaseEntity_EstimateAbsVelocityFromPattern;
    }

    inline bool ParticleCreateFromPattern() {
        return ClientResolved::CParticleProperty_CreateFromPattern;
    }

    inline bool ParticleStopImmediateFromPattern() {
        return ClientResolved::CParticleProperty_StopImmediateFromPattern;
    }

    inline bool ParticleReadConfigFromPattern() {
        return ClientResolved::CParticleSystemMgr_ReadConfigFileFromPattern;
    }

    inline bool ParticleSystemMgrFromPattern() {
        return ClientResolved::g_pParticleSystemMgrFromPattern;
    }

    inline bool Ready() {
        return ClientResolved::initialized;
    }
}
