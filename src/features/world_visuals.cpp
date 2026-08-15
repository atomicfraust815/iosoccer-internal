#include "features/world_visuals.hpp"
#include "features/visual_master.hpp"
#include "interfaces/interfaces.hpp"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

namespace WorldVisuals {
    namespace {
        using MaterialHandle = unsigned short;

        constexpr size_t IDX_MS_FIRST_MATERIAL = 73;
        constexpr size_t IDX_MS_NEXT_MATERIAL = 74;
        constexpr size_t IDX_MS_INVALID_MATERIAL = 75;
        constexpr size_t IDX_MS_GET_MATERIAL = 76;
        constexpr size_t IDX_MS_GET_NUM_MATERIALS = 77;

        constexpr size_t IDX_MAT_GET_NAME = 0;
        constexpr size_t IDX_MAT_GET_TEXTURE_GROUP = 1;
        constexpr size_t IDX_MAT_ADD_REF = 12;
        constexpr size_t IDX_MAT_RELEASE = 13;
        constexpr size_t IDX_MAT_COLOR_MODULATE = 28;
        constexpr size_t IDX_MAT_GET_COLOR_MODULATION = 45;

        struct MaterialEntry {
            void* material = nullptr;
            float original[3] = { 1.0f, 1.0f, 1.0f };
            bool grass = false;
            bool line = false;
            bool world = false;
        };

        struct MaterialSettings {
            bool grass = false;
            bool lines = false;
            float grassColor[3] = {};
            float grassStrength = 0.0f;
            float grassBrightness = 0.0f;
            float lineColor[3] = {};
            float lineBrightness = 0.0f;
        };

        struct FogState {
            ConVar* overrideVar = nullptr;
            ConVar* enable = nullptr;
            ConVar* start = nullptr;
            ConVar* end = nullptr;
            ConVar* density = nullptr;
            ConVar* color = nullptr;
            ConVar* enableSky = nullptr;
            ConVar* startSky = nullptr;
            ConVar* endSky = nullptr;
            ConVar* densitySky = nullptr;
            ConVar* colorSky = nullptr;
            bool resolved = false;
            bool captured = false;
            int originalOverride = 0;
            int originalEnable = 1;
            int originalEnableSky = 1;
            float originalStart = -1.0f;
            float originalEnd = -1.0f;
            float originalDensity = -1.0f;
            float originalStartSky = -1.0f;
            float originalEndSky = -1.0f;
            float originalDensitySky = -1.0f;
            char originalColor[64] = "-1 -1 -1";
            char originalColorSky[64] = "-1 -1 -1";
        };

        struct StringCvarOverride {
            ConVar* var = nullptr;
            bool resolved = false;
            bool captured = false;
            char original[64] = {};
            char applied[64] = {};
        };

        struct NativeRainState {
            void* entity = nullptr;
            bool entityCaptured = false;
            bool thinkInitialized = false;
            int originalType = 0;
            ConVar* density = nullptr;
            ConVar* alpha = nullptr;
            ConVar* speed = nullptr;
            ConVar* length = nullptr;
            ConVar* width = nullptr;
            ConVar* radius = nullptr;
            ConVar* height = nullptr;
            ConVar* windSpeed = nullptr;
            ConVar* windDirection = nullptr;
            ConVar* disableWeather = nullptr;
            ConVar* weatherHack = nullptr;
            bool cvarsResolved = false;
            bool cvarsCaptured = false;
            bool weatherHackCaptured = false;
            int originalWeatherHack = 0;
            float originalDensity = 0.5f;
            float originalAlpha = 1.0f;
            float originalSpeed = 600.0f;
            float originalLength = 0.1f;
            float originalWidth = 1.5f;
            float originalRadius = 700.0f;
            float originalHeight = 500.0f;
            float originalWindSpeed = 0.0f;
            float originalWindDirection = 0.0f;
            int originalDisableWeather = 0;
        };

        struct ClientClassPrefix {
            void* createFn = nullptr;
            void* createEventFn = nullptr;
            const char* networkName = nullptr;
        };

        std::vector<MaterialEntry> g_materials;
        std::atomic<int> g_grassCount{ 0 };
        std::atomic<int> g_lineCount{ 0 };
        std::atomic<int> g_worldCount{ 0 };
        std::atomic<bool> g_rescanRequested{ true };
        DWORD g_nextProbeMs = 0;
        bool g_materialModeActive = false;
        int g_lastMaterialCount = -1;
        MaterialSettings g_lastSettings = {};
        bool g_haveLastSettings = false;
        FogState g_fog = {};
        bool g_lastFogOverride = false;
        float g_lastFogSettings[6] = { -1, -1, -1, -1, -1, -1 };
        bool g_lastFogEnabled = false;
        bool g_lastFogSkybox = false;
        StringCvarOverride g_skybox = {};
        std::vector<std::string> g_skyboxes;
        bool g_skyboxesScanned = false;
        NativeRainState g_nativeRain = {};
        std::atomic<int> g_nativeRainStatus{ 0 };
        std::atomic<int> g_nativeRainParticles{ 0 };

        template <typename Fn>
        Fn VFunc(void* object, size_t index) {
            if (!object) return nullptr;
            auto** vtable = *reinterpret_cast<void***>(object);
            return vtable ? reinterpret_cast<Fn>(vtable[index]) : nullptr;
        }

        MaterialHandle FirstMaterial() {
            __try {
                using Fn = MaterialHandle(__fastcall*)(void*);
                Fn fn = VFunc<Fn>(Interfaces::materialSystem, IDX_MS_FIRST_MATERIAL);
                return fn ? fn(Interfaces::materialSystem) : static_cast<MaterialHandle>(~0u);
            } __except (EXCEPTION_EXECUTE_HANDLER) { return static_cast<MaterialHandle>(~0u); }
        }

        MaterialHandle NextMaterial(MaterialHandle handle) {
            __try {
                using Fn = MaterialHandle(__fastcall*)(void*, MaterialHandle);
                Fn fn = VFunc<Fn>(Interfaces::materialSystem, IDX_MS_NEXT_MATERIAL);
                return fn ? fn(Interfaces::materialSystem, handle) : static_cast<MaterialHandle>(~0u);
            } __except (EXCEPTION_EXECUTE_HANDLER) { return static_cast<MaterialHandle>(~0u); }
        }

        MaterialHandle InvalidMaterial() {
            __try {
                using Fn = MaterialHandle(__fastcall*)(void*);
                Fn fn = VFunc<Fn>(Interfaces::materialSystem, IDX_MS_INVALID_MATERIAL);
                return fn ? fn(Interfaces::materialSystem) : static_cast<MaterialHandle>(~0u);
            } __except (EXCEPTION_EXECUTE_HANDLER) { return static_cast<MaterialHandle>(~0u); }
        }

        void* GetMaterial(MaterialHandle handle) {
            __try {
                using Fn = void*(__fastcall*)(void*, MaterialHandle);
                Fn fn = VFunc<Fn>(Interfaces::materialSystem, IDX_MS_GET_MATERIAL);
                return fn ? fn(Interfaces::materialSystem, handle) : nullptr;
            } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        int GetNumMaterials() {
            __try {
                using Fn = int(__fastcall*)(void*);
                Fn fn = VFunc<Fn>(Interfaces::materialSystem, IDX_MS_GET_NUM_MATERIALS);
                return fn ? fn(Interfaces::materialSystem) : -1;
            } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
        }

        const char* MaterialString(void* material, size_t index) {
            __try {
                using Fn = const char*(__fastcall*)(void*);
                Fn fn = VFunc<Fn>(material, index);
                return fn ? fn(material) : nullptr;
            } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        bool GetColor(void* material, float out[3]) {
            __try {
                using Fn = void(__fastcall*)(void*, float*, float*, float*);
                Fn fn = VFunc<Fn>(material, IDX_MAT_GET_COLOR_MODULATION);
                if (!fn) return false;
                fn(material, &out[0], &out[1], &out[2]);
                return _finite(out[0]) && _finite(out[1]) && _finite(out[2]);
            } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void SetColor(void* material, float r, float g, float b) {
            __try {
                using Fn = void(__fastcall*)(void*, float, float, float);
                Fn fn = VFunc<Fn>(material, IDX_MAT_COLOR_MODULATE);
                if (fn) fn(material, r, g, b);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        void AddRef(void* material) {
            __try {
                using Fn = void(__fastcall*)(void*);
                Fn fn = VFunc<Fn>(material, IDX_MAT_ADD_REF);
                if (fn) fn(material);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        void Release(void* material) {
            __try {
                using Fn = void(__fastcall*)(void*);
                Fn fn = VFunc<Fn>(material, IDX_MAT_RELEASE);
                if (fn) fn(material);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        void LowerAndNormalize(const char* input, char* output, size_t outputSize) {
            if (!output || outputSize == 0) return;
            size_t i = 0;
            if (input) {
                for (; input[i] && i + 1 < outputSize; ++i) {
                    char c = input[i];
                    if (c == '\\') c = '/';
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    output[i] = c;
                }
            }
            output[i] = '\0';
        }

        bool ContainsAny(const char* text, const char* const* words, size_t count) {
            for (size_t i = 0; i < count; ++i)
                if (strstr(text, words[i])) return true;
            return false;
        }

        bool IsFieldLineName(const char* name) {
            if (!name || !name[0]) return false;
            const bool pitch = strncmp(name, "pitch/", 6) == 0 || strstr(name, "/pitch/");
            if (!pitch) return false;
            const char* tokens[] = { "line", "mark", "circle", "spot", "corner", "penalty", "halfway" };
            return ContainsAny(name, tokens, _countof(tokens));
        }

        bool IsGrassName(const char* name, const char* group) {
            if (strcmp(name, "pitch/pitch") == 0 ||
                strncmp(name, "pitch/grass_stripe", 18) == 0 ||
                strncmp(name, "pitch/pitch2_", 13) == 0)
                return true;
            if (!strstr(group, "world")) return false;
            const char* allowed[] = { "/grass", "grass_", "/turf", "turf_", "/lawn", "lawn_" };
            if (!ContainsAny(name, allowed, _countof(allowed))) return false;
            const char* blocked[] = { "line", "corner", "circle", "spot", "spray", "decal", "goal", "net", "wall", "track", "vgui", "model" };
            return !ContainsAny(name, blocked, _countof(blocked));
        }

        bool IsWorldName(const char* name, const char* group) {
            if (strstr(group, "world")) return !strstr(name, "skybox/");
            return strncmp(name, "pitch/", 6) == 0;
        }

        void RestoreAndReleaseAll() {
            for (const MaterialEntry& entry : g_materials) {
                SetColor(entry.material, entry.original[0], entry.original[1], entry.original[2]);
                Release(entry.material);
            }
            g_materials.clear();
            g_grassCount.store(0, std::memory_order_release);
            g_lineCount.store(0, std::memory_order_release);
            g_worldCount.store(0, std::memory_order_release);
            g_haveLastSettings = false;
        }

        void ScanMaterials() {
            if (!Interfaces::materialSystem) return;
            int grassCount = 0, lineCount = 0, worldCount = 0;
            const MaterialHandle invalid = InvalidMaterial();
            MaterialHandle handle = FirstMaterial();
            unsigned int guard = 0;
            while (handle != invalid && guard++ < 65536u) {
                void* material = GetMaterial(handle);
                if (material) {
                    char name[256] = {}, group[96] = {};
                    LowerAndNormalize(MaterialString(material, IDX_MAT_GET_NAME), name, sizeof(name));
                    LowerAndNormalize(MaterialString(material, IDX_MAT_GET_TEXTURE_GROUP), group, sizeof(group));
                    const bool line = IsFieldLineName(name);
                    const bool grass = !line && IsGrassName(name, group);
                    const bool world = IsWorldName(name, group);
                    if (grass || line || world) {
                        MaterialEntry entry = {};
                        entry.material = material;
                        entry.grass = grass;
                        entry.line = line;
                        entry.world = world;
                        if (GetColor(material, entry.original)) {
                            AddRef(material);
                            g_materials.push_back(entry);
                            if (grass) ++grassCount;
                            if (line) ++lineCount;
                            if (world) ++worldCount;
                        }
                    }
                }
                const MaterialHandle next = NextMaterial(handle);
                if (next == handle) break;
                handle = next;
            }
            g_grassCount.store(grassCount, std::memory_order_release);
            g_lineCount.store(lineCount, std::memory_order_release);
            g_worldCount.store(worldCount, std::memory_order_release);
        }

        float Clamp(float value, float low, float high, float fallback) {
            if (!_finite(value)) return fallback;
            return std::max(low, std::min(high, value));
        }

        MaterialSettings CurrentMaterialSettings() {
            MaterialSettings settings = {};
            settings.grass = bGrassColor;
            settings.lines = bFieldLineColor;
            memcpy(settings.grassColor, flGrassColor, sizeof(settings.grassColor));
            settings.grassStrength = flGrassStrength;
            settings.grassBrightness = flGrassBrightness;
            memcpy(settings.lineColor, flFieldLineColor, sizeof(settings.lineColor));
            settings.lineBrightness = flFieldLineBrightness;
            return settings;
        }

        void ApplyMaterials() {
            float grassColor[3] = {
                Clamp(flGrassColor[0], 0.0f, 1.0f, 0.24f),
                Clamp(flGrassColor[1], 0.0f, 1.0f, 0.82f),
                Clamp(flGrassColor[2], 0.0f, 1.0f, 0.30f)
            };
            const float grassStrength = Clamp(flGrassStrength, 0.0f, 1.0f, 0.80f);
            const float grassBrightness = Clamp(flGrassBrightness, 0.35f, 1.75f, 1.0f);
            const float maxGrass = std::max(0.01f, std::max(grassColor[0], std::max(grassColor[1], grassColor[2])));
            float grassMultiplier[3] = {};
            for (int i = 0; i < 3; ++i) {
                const float hue = 0.18f + 1.32f * (grassColor[i] / maxGrass);
                grassMultiplier[i] = 1.0f + (hue * grassBrightness - 1.0f) * grassStrength;
            }

            const float lineBrightness = Clamp(flFieldLineBrightness, 0.20f, 2.0f, 1.0f);
            float lineColor[3] = {
                Clamp(flFieldLineColor[0], 0.0f, 1.0f, 1.0f) * lineBrightness,
                Clamp(flFieldLineColor[1], 0.0f, 1.0f, 1.0f) * lineBrightness,
                Clamp(flFieldLineColor[2], 0.0f, 1.0f, 1.0f) * lineBrightness
            };

            for (const MaterialEntry& entry : g_materials) {
                float color[3] = { entry.original[0], entry.original[1], entry.original[2] };
                if (entry.grass && bGrassColor) {
                    for (int i = 0; i < 3; ++i)
                        color[i] = Clamp(entry.original[i] * grassMultiplier[i], 0.0f, 3.0f, entry.original[i]);
                }
                if (entry.line && bFieldLineColor) {
                    for (int i = 0; i < 3; ++i) color[i] = lineColor[i];
                }
                SetColor(entry.material, color[0], color[1], color[2]);
            }
            g_lastSettings = CurrentMaterialSettings();
            g_haveLastSettings = true;
        }

        bool MaterialSettingsChanged() {
            const MaterialSettings now = CurrentMaterialSettings();
            return !g_haveLastSettings || memcmp(&now, &g_lastSettings, sizeof(now)) != 0;
        }

        ConVar* FindVar(const char* name) {
            if (!Interfaces::cvar) return nullptr;
            __try { return Interfaces::cvar->FindVar(name); }
            __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
        }

        ConVar* Parent(ConVar* var) { return var && var->m_pParent ? var->m_pParent : var; }
        int ReadInt(ConVar* var, int fallback) {
            __try { ConVar* p = Parent(var); return p ? p->m_nValue : fallback; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return fallback; }
        }
        float ReadFloat(ConVar* var, float fallback) {
            __try { ConVar* p = Parent(var); return p ? p->m_fValue : fallback; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return fallback; }
        }
        void ReadString(ConVar* var, char* out, size_t size, const char* fallback) {
            if (!out || size == 0) return;
            __try {
                ConVar* p = Parent(var);
                snprintf(out, size, "%s", p && p->m_pszString ? p->m_pszString : fallback);
            } __except (EXCEPTION_EXECUTE_HANDLER) { snprintf(out, size, "%s", fallback); }
        }
        void SetInt(ConVar* var, int value) { __try { if (var) var->SetValue(value); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        void SetFloat(ConVar* var, float value) { __try { if (var) var->SetValue(value); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
        void SetString(ConVar* var, const char* value) { __try { if (var) var->SetValue(value); } __except (EXCEPTION_EXECUTE_HANDLER) {} }

        void SetFloatIfChanged(ConVar* var, float value) {
            if (var && fabsf(ReadFloat(var, value) - value) > 0.0005f) SetFloat(var, value);
        }

        void ResolveNativeRainCvars() {
            if (g_nativeRain.cvarsResolved || !Interfaces::cvar) return;
            g_nativeRain.density = FindVar("r_rain_density");
            g_nativeRain.alpha = FindVar("r_rain_alpha");
            g_nativeRain.speed = FindVar("r_rain_speed");
            g_nativeRain.length = FindVar("r_rain_length");
            g_nativeRain.width = FindVar("r_rain_width");
            g_nativeRain.radius = FindVar("r_rain_radius");
            g_nativeRain.height = FindVar("r_rain_height");
            g_nativeRain.windSpeed = FindVar("r_windspeed");
            g_nativeRain.windDirection = FindVar("r_winddir");
            g_nativeRain.disableWeather = FindVar("cl_disable_weather");
            g_nativeRain.weatherHack = FindVar("r_weather_hack");
            g_nativeRain.cvarsResolved = true;
        }

        void CaptureNativeRainCvars() {
            ResolveNativeRainCvars();
            if (g_nativeRain.cvarsCaptured) return;
            g_nativeRain.originalDensity = ReadFloat(g_nativeRain.density, 0.5f);
            g_nativeRain.originalAlpha = ReadFloat(g_nativeRain.alpha, 1.0f);
            g_nativeRain.originalSpeed = ReadFloat(g_nativeRain.speed, 600.0f);
            g_nativeRain.originalLength = ReadFloat(g_nativeRain.length, 0.1f);
            g_nativeRain.originalWidth = ReadFloat(g_nativeRain.width, 1.5f);
            g_nativeRain.originalRadius = ReadFloat(g_nativeRain.radius, 700.0f);
            g_nativeRain.originalHeight = ReadFloat(g_nativeRain.height, 500.0f);
            g_nativeRain.originalWindSpeed = ReadFloat(g_nativeRain.windSpeed, 0.0f);
            g_nativeRain.originalWindDirection = ReadFloat(g_nativeRain.windDirection, 0.0f);
            g_nativeRain.originalDisableWeather = ReadInt(g_nativeRain.disableWeather, 0);
            g_nativeRain.cvarsCaptured = true;
        }

        void ApplyNativeRainCvars() {
            CaptureNativeRainCvars();
            SetFloatIfChanged(g_nativeRain.density, Clamp(flRainDensity, 0.05f, 1.5f, 0.5f));
            SetFloatIfChanged(g_nativeRain.alpha, Clamp(flRainOpacity, 0.05f, 1.0f, 1.0f));
            SetFloatIfChanged(g_nativeRain.speed, Clamp(flRainSpeed, 200.0f, 1600.0f, 600.0f));
            SetFloatIfChanged(g_nativeRain.length, Clamp(flRainLength, 0.02f, 0.35f, 0.1f));
            SetFloatIfChanged(g_nativeRain.width, Clamp(flRainWidth, 0.5f, 4.0f, 1.5f));
            SetFloatIfChanged(g_nativeRain.radius, Clamp(flRainRadius, 300.0f, 1600.0f, 700.0f));
            SetFloatIfChanged(g_nativeRain.height, Clamp(flRainHeight, 200.0f, 1200.0f, 500.0f));
            SetFloatIfChanged(g_nativeRain.windSpeed, Clamp(flRainWind, 0.0f, 500.0f, 0.0f));
            SetFloatIfChanged(g_nativeRain.windDirection, Clamp(flRainWindDirection, 0.0f, 360.0f, 0.0f));
            // Current client.dll's DrawPrecipitation returns before iterating
            // g_Precipitations whenever this client cvar is non-zero.
            if (ReadInt(g_nativeRain.disableWeather, 0) != 0)
                SetInt(g_nativeRain.disableWeather, 0);
        }

        void RestoreNativeRainCvars() {
            if (!g_nativeRain.cvarsCaptured) return;
            SetFloat(g_nativeRain.density, g_nativeRain.originalDensity);
            SetFloat(g_nativeRain.alpha, g_nativeRain.originalAlpha);
            SetFloat(g_nativeRain.speed, g_nativeRain.originalSpeed);
            SetFloat(g_nativeRain.length, g_nativeRain.originalLength);
            SetFloat(g_nativeRain.width, g_nativeRain.originalWidth);
            SetFloat(g_nativeRain.radius, g_nativeRain.originalRadius);
            SetFloat(g_nativeRain.height, g_nativeRain.originalHeight);
            SetFloat(g_nativeRain.windSpeed, g_nativeRain.originalWindSpeed);
            SetFloat(g_nativeRain.windDirection, g_nativeRain.originalWindDirection);
            SetInt(g_nativeRain.disableWeather, g_nativeRain.originalDisableWeather);
            g_nativeRain.cvarsCaptured = false;
        }

        void EnableNativeWeatherHackIfNeeded() {
            ResolveNativeRainCvars();
            if (!g_nativeRain.weatherHack) return;
            if (!g_nativeRain.weatherHackCaptured) {
                g_nativeRain.originalWeatherHack = ReadInt(g_nativeRain.weatherHack, 0);
                g_nativeRain.weatherHackCaptured = true;
            }
            if (ReadInt(g_nativeRain.weatherHack, 0) == 0)
                SetInt(g_nativeRain.weatherHack, 1);
        }

        void RestoreNativeWeatherHack() {
            if (!g_nativeRain.weatherHackCaptured) return;
            SetInt(g_nativeRain.weatherHack, g_nativeRain.originalWeatherHack);
            g_nativeRain.weatherHackCaptured = false;
        }

        void* FindNativePrecipitationGlobal() {
            // Current client.dll, verified in IDA 2026-07-20:
            // CUtlVector<CClient_Precipitation*> g_Precipitations
            // data @ RVA 0x708CB0, count @ RVA 0x708CC0.
            HMODULE client = GetModuleHandleA("client.dll");
            if (!client) return nullptr;
            const uintptr_t base = reinterpret_cast<uintptr_t>(client);
            __try {
                void** entries = *reinterpret_cast<void***>(base + 0x708CB0);
                const int count = *reinterpret_cast<int*>(base + 0x708CC0);
                if (!entries || count <= 0 || count > 32) return nullptr;
                const uintptr_t expectedVtable = base + 0x50D0B0;
                for (int i = 0; i < count; ++i) {
                    void* entity = entries[i];
                    if (entity && *reinterpret_cast<uintptr_t*>(entity) == expectedVtable)
                        return entity;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            return nullptr;
        }

        void* FindNativePrecipitationEntity() {
            if (void* global = FindNativePrecipitationGlobal()) return global;
            if (!Interfaces::entityList) return nullptr;
            const int highest = Interfaces::entityList->GetHighestEntityIndex();
            for (int i = 0; i <= highest; ++i) {
                IClientEntity* entity = Interfaces::entityList->GetClientEntity(i);
                if (!entity) continue;
                __try {
                    auto* networkable = reinterpret_cast<IClientNetworkable*>(
                        reinterpret_cast<unsigned char*>(entity) + 16);
                    auto* clientClass = reinterpret_cast<ClientClassPrefix*>(networkable->GetClientClass());
                    if (clientClass && clientClass->networkName &&
                        strcmp(clientClass->networkName, "CPrecipitation") == 0)
                        return entity;
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
            }
            return nullptr;
        }

        bool ReadNativePrecipitationType(void* entity, int& type) {
            if (!entity) return false;
            __try {
                type = *reinterpret_cast<int*>(reinterpret_cast<unsigned char*>(entity) + 1936);
                return type >= 0 && type <= 2;
            } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }

        void NotifyNativePrecipitationChanged(void* entity, unsigned int updateType) {
            if (!entity) return;
            __try {
                void* networkable = reinterpret_cast<unsigned char*>(entity) + 16;
                using Fn = void(__fastcall*)(void*, unsigned int);
                Fn fn = VFunc<Fn>(networkable, 5);
                // IDA: client.dll+0x23CFA0. Both paths clear m_MatHandle and
                // precache. DATA_UPDATE_CREATED (0) additionally enables the
                // entity's per-frame ClientThink; the r_weather_hack factory
                // only calls InitializeAsClientEntity and otherwise misses it.
                if (fn) fn(networkable, updateType);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }

        bool SetNativePrecipitationType(void* entity, int type, bool notify,
                                        unsigned int updateType = 1u,
                                        bool forceNotify = false) {
            int current = 0;
            if (!ReadNativePrecipitationType(entity, current)) return false;
            const bool changed = current != type;
            if (changed) {
                __try {
                    *reinterpret_cast<int*>(reinterpret_cast<unsigned char*>(entity) + 1936) = type;
                } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
            }
            if (notify && (changed || forceNotify))
                NotifyNativePrecipitationChanged(entity, updateType);
            return true;
        }

        int ReadNativePrecipitationParticleCount(void* entity) {
            if (!entity) return 0;
            __try {
                // CUtlLinkedList<CPrecipitationParticle>::m_ElementCount.
                // Verified in the current client.dll Render() at entity+0x7E6.
                return static_cast<int>(*reinterpret_cast<unsigned short*>(
                    reinterpret_cast<unsigned char*>(entity) + 2022));
            } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
        }

        bool IsValidSkyboxName(const char* name) {
            if (!name || !name[0] || strstr(name, "..")) return false;
            for (size_t i = 0; name[i]; ++i) {
                const unsigned char c = static_cast<unsigned char>(name[i]);
                if (!(isalnum(c) || c == '_' || c == '-' || c == '/')) return false;
            }
            return true;
        }

        void ResolveSkybox() {
            if (g_skybox.resolved || !Interfaces::cvar) return;
            g_skybox.var = FindVar("sv_skyname");
            g_skybox.resolved = true;
        }

        void UpdateSkybox() {
            ResolveSkybox();
            const bool skyboxActive = VisualMaster::bVisible && bSkyboxOverride;
            if (skyboxActive && IsValidSkyboxName(szSkyboxName)) {
                if (!g_skybox.captured) {
                    ReadString(g_skybox.var, g_skybox.original, sizeof(g_skybox.original), "sky_urb01");
                    g_skybox.captured = g_skybox.var != nullptr;
                    g_skybox.applied[0] = '\0';
                }
                if (g_skybox.var && strcmp(g_skybox.applied, szSkyboxName) != 0) {
                    SetString(g_skybox.var, szSkyboxName);
                    snprintf(g_skybox.applied, sizeof(g_skybox.applied), "%s", szSkyboxName);
                }
            } else if (g_skybox.captured) {
                SetString(g_skybox.var, g_skybox.original);
                g_skybox.captured = false;
                g_skybox.applied[0] = '\0';
            }
        }

        void AddSkyboxesFromDirectory(const char* directory) {
            if (!directory || !directory[0]) return;
            char pattern[MAX_PATH] = {};
            snprintf(pattern, sizeof(pattern), "%s\\*ft.vmt", directory);
            WIN32_FIND_DATAA data = {};
            HANDLE find = FindFirstFileA(pattern, &data);
            if (find == INVALID_HANDLE_VALUE) return;
            do {
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::string name = data.cFileName;
                if (name.size() <= 6 || _stricmp(name.c_str() + name.size() - 6, "ft.vmt") != 0)
                    continue;
                name.resize(name.size() - 6);
                bool duplicate = false;
                for (const std::string& existing : g_skyboxes) {
                    if (_stricmp(existing.c_str(), name.c_str()) == 0) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) g_skyboxes.push_back(name);
            } while (FindNextFileA(find, &data));
            FindClose(find);
        }

        void ScanCustomSkyboxDirectories(const char* customRoot) {
            char pattern[MAX_PATH] = {};
            snprintf(pattern, sizeof(pattern), "%s\\*", customRoot);
            WIN32_FIND_DATAA data = {};
            HANDLE find = FindFirstFileA(pattern, &data);
            if (find == INVALID_HANDLE_VALUE) return;
            do {
                if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                    strcmp(data.cFileName, ".") == 0 || strcmp(data.cFileName, "..") == 0)
                    continue;
                char directory[MAX_PATH] = {};
                snprintf(directory, sizeof(directory), "%s\\%s\\materials\\skybox",
                         customRoot, data.cFileName);
                AddSkyboxesFromDirectory(directory);
            } while (FindNextFileA(find, &data));
            FindClose(find);
        }

        void ResolveFog() {
            if (g_fog.resolved || !Interfaces::cvar) return;
            g_fog.overrideVar = FindVar("fog_override");
            g_fog.enable = FindVar("fog_enable");
            g_fog.start = FindVar("fog_start");
            g_fog.end = FindVar("fog_end");
            g_fog.density = FindVar("fog_maxdensity");
            g_fog.color = FindVar("fog_color");
            g_fog.enableSky = FindVar("fog_enableskybox");
            g_fog.startSky = FindVar("fog_startskybox");
            g_fog.endSky = FindVar("fog_endskybox");
            g_fog.densitySky = FindVar("fog_maxdensityskybox");
            g_fog.colorSky = FindVar("fog_colorskybox");
            g_fog.resolved = true;
        }

        void CaptureFog() {
            ResolveFog();
            if (g_fog.captured) return;
            g_fog.originalOverride = ReadInt(g_fog.overrideVar, 0);
            g_fog.originalEnable = ReadInt(g_fog.enable, 1);
            g_fog.originalEnableSky = ReadInt(g_fog.enableSky, 1);
            g_fog.originalStart = ReadFloat(g_fog.start, -1.0f);
            g_fog.originalEnd = ReadFloat(g_fog.end, -1.0f);
            g_fog.originalDensity = ReadFloat(g_fog.density, -1.0f);
            g_fog.originalStartSky = ReadFloat(g_fog.startSky, -1.0f);
            g_fog.originalEndSky = ReadFloat(g_fog.endSky, -1.0f);
            g_fog.originalDensitySky = ReadFloat(g_fog.densitySky, -1.0f);
            ReadString(g_fog.color, g_fog.originalColor, sizeof(g_fog.originalColor), "-1 -1 -1");
            ReadString(g_fog.colorSky, g_fog.originalColorSky, sizeof(g_fog.originalColorSky), "-1 -1 -1");
            g_fog.captured = true;
        }

        void RestoreFog() {
            if (!g_fog.captured) return;
            SetInt(g_fog.enable, g_fog.originalEnable);
            SetFloat(g_fog.start, g_fog.originalStart);
            SetFloat(g_fog.end, g_fog.originalEnd);
            SetFloat(g_fog.density, g_fog.originalDensity);
            SetString(g_fog.color, g_fog.originalColor);
            SetInt(g_fog.enableSky, g_fog.originalEnableSky);
            SetFloat(g_fog.startSky, g_fog.originalStartSky);
            SetFloat(g_fog.endSky, g_fog.originalEndSky);
            SetFloat(g_fog.densitySky, g_fog.originalDensitySky);
            SetString(g_fog.colorSky, g_fog.originalColorSky);
            SetInt(g_fog.overrideVar, g_fog.originalOverride);
            g_fog.captured = false;
            g_lastFogOverride = false;
        }

        bool FogSettingsChanged() {
            const float now[] = { flFogColor[0], flFogColor[1], flFogColor[2], flFogStart, flFogEnd, flFogDensity };
            return !g_lastFogOverride || bFogEnabled != g_lastFogEnabled || bFogSkybox != g_lastFogSkybox ||
                   memcmp(now, g_lastFogSettings, sizeof(now)) != 0;
        }

        void ApplyFog() {
            CaptureFog();
            if (!g_fog.overrideVar) return;
            const float start = Clamp(flFogStart, 0.0f, 20000.0f, 500.0f);
            const float end = std::max(start + 64.0f, Clamp(flFogEnd, 64.0f, 30000.0f, 4200.0f));
            const float density = Clamp(flFogDensity, 0.0f, 1.0f, 0.72f);
            const int r = static_cast<int>(Clamp(flFogColor[0], 0.0f, 1.0f, 0.62f) * 255.0f + 0.5f);
            const int g = static_cast<int>(Clamp(flFogColor[1], 0.0f, 1.0f, 0.66f) * 255.0f + 0.5f);
            const int b = static_cast<int>(Clamp(flFogColor[2], 0.0f, 1.0f, 0.70f) * 255.0f + 0.5f);
            char color[48] = {};
            snprintf(color, sizeof(color), "%d %d %d", r, g, b);

            SetInt(g_fog.enable, bFogEnabled ? 1 : 0);
            SetFloat(g_fog.start, start);
            SetFloat(g_fog.end, end);
            SetFloat(g_fog.density, density);
            SetString(g_fog.color, color);
            SetInt(g_fog.enableSky, bFogEnabled && bFogSkybox ? 1 : 0);
            SetFloat(g_fog.startSky, start);
            SetFloat(g_fog.endSky, end);
            SetFloat(g_fog.densitySky, density);
            SetString(g_fog.colorSky, color);
            SetInt(g_fog.overrideVar, 1);

            const float now[] = { flFogColor[0], flFogColor[1], flFogColor[2], flFogStart, flFogEnd, flFogDensity };
            memcpy(g_lastFogSettings, now, sizeof(now));
            g_lastFogEnabled = bFogEnabled;
            g_lastFogSkybox = bFogSkybox;
            g_lastFogOverride = true;
        }
    }

    void RequestRescan() { g_rescanRequested.store(true, std::memory_order_release); }
    int GetMatchedMaterialCount() { return g_grassCount.load(std::memory_order_acquire); }
    int GetMatchedLineCount() { return g_lineCount.load(std::memory_order_acquire); }
    int GetMatchedWorldCount() { return g_worldCount.load(std::memory_order_acquire); }

    int GetFogCvarCount() {
        ResolveFog();
        ConVar* vars[] = { g_fog.overrideVar, g_fog.enable, g_fog.start, g_fog.end, g_fog.density,
                          g_fog.color, g_fog.enableSky, g_fog.startSky, g_fog.endSky,
                          g_fog.densitySky, g_fog.colorSky };
        int count = 0;
        for (ConVar* var : vars) if (var) ++count;
        return count;
    }

    int GetNativeRainStatus() { return g_nativeRainStatus.load(std::memory_order_acquire); }
    int GetNativeRainParticleCount() { return g_nativeRainParticles.load(std::memory_order_acquire); }

    bool HasSkyboxCvar() { ResolveSkybox(); return g_skybox.var != nullptr; }

    void RefreshSkyboxes() {
        g_skyboxes.clear();
        char executable[MAX_PATH] = {};
        if (GetModuleFileNameA(nullptr, executable, MAX_PATH)) {
            char* slash = strrchr(executable, '\\');
            if (slash) *slash = '\0';
            char directory[MAX_PATH] = {};
            snprintf(directory, sizeof(directory), "%s\\iosoccer\\materials\\skybox", executable);
            AddSkyboxesFromDirectory(directory);
            snprintf(directory, sizeof(directory), "%s\\iosoccer\\download\\materials\\skybox", executable);
            AddSkyboxesFromDirectory(directory);
            snprintf(directory, sizeof(directory), "%s\\iosoccer\\custom", executable);
            ScanCustomSkyboxDirectories(directory);
        }
        std::sort(g_skyboxes.begin(), g_skyboxes.end(), [](const std::string& a, const std::string& b) {
            return _stricmp(a.c_str(), b.c_str()) < 0;
        });
        g_skyboxesScanned = true;
    }

    int GetSkyboxCount() {
        if (!g_skyboxesScanned) RefreshSkyboxes();
        return static_cast<int>(g_skyboxes.size());
    }

    const char* GetSkyboxName(int index) {
        if (!g_skyboxesScanned) RefreshSkyboxes();
        return index >= 0 && index < static_cast<int>(g_skyboxes.size())
            ? g_skyboxes[index].c_str() : "";
    }

    void UpdatePrecipitation() {
        const bool rainActive = VisualMaster::bVisible && bRain;
        void* entity = (rainActive || g_nativeRain.entityCaptured)
            ? FindNativePrecipitationEntity() : nullptr;
        if (entity != g_nativeRain.entity) {
            g_nativeRain.entity = entity;
            g_nativeRain.entityCaptured = false;
            g_nativeRain.thinkInitialized = false;
            g_nativeRainParticles.store(0, std::memory_order_release);
        }

        if (rainActive) {
            ApplyNativeRainCvars();
            if (!entity) {
                EnableNativeWeatherHackIfNeeded();
                g_nativeRainStatus.store(1, std::memory_order_release);
                return;
            }
            if (entity && !g_nativeRain.entityCaptured) {
                int original = 0;
                if (ReadNativePrecipitationType(entity, original)) {
                    g_nativeRain.originalType = original;
                    g_nativeRain.entityCaptured = true;
                }
            }
            bool applied = false;
            if (g_nativeRain.entityCaptured) {
                if (!g_nativeRain.thinkInitialized) {
                    // DATA_UPDATE_CREATED is required once even if the type is
                    // already rain: this is what schedules ClientThink(always).
                    applied = SetNativePrecipitationType(entity, 1, true, 0u, true);
                    g_nativeRain.thinkInitialized = applied;
                } else {
                    applied = SetNativePrecipitationType(entity, 1, true);
                }
            }
            g_nativeRainParticles.store(applied ? ReadNativePrecipitationParticleCount(entity) : 0,
                                        std::memory_order_release);
            g_nativeRainStatus.store(applied ? 2 : 3, std::memory_order_release);
        } else {
            if (entity && g_nativeRain.entityCaptured)
                SetNativePrecipitationType(entity, g_nativeRain.originalType, true);
            g_nativeRain.entityCaptured = false;
            g_nativeRain.thinkInitialized = false;
            g_nativeRain.entity = nullptr;
            g_nativeRainParticles.store(0, std::memory_order_release);
            RestoreNativeRainCvars();
            RestoreNativeWeatherHack();
            g_nativeRainStatus.store(0, std::memory_order_release);
        }
    }

    void Update() {
        const bool materialActive = VisualMaster::bVisible &&
            (bGrassColor || bFieldLineColor);
        if (!materialActive || !Interfaces::materialSystem) {
            if (!g_materials.empty()) RestoreAndReleaseAll();
            g_materialModeActive = false;
        } else {
            const DWORD now = GetTickCount();
            bool rescan = !g_materialModeActive ||
                g_rescanRequested.exchange(false, std::memory_order_acq_rel);
            g_materialModeActive = true;
            if (static_cast<LONG>(now - g_nextProbeMs) >= 0) {
                const int count = GetNumMaterials();
                if (count >= 0 && count != g_lastMaterialCount) rescan = true;
                g_lastMaterialCount = count;
                g_nextProbeMs = now + 1000;
            }
            if (rescan) {
                RestoreAndReleaseAll();
                ScanMaterials();
            }
            if (!g_materials.empty() && MaterialSettingsChanged()) ApplyMaterials();
        }

        if (VisualMaster::bVisible && bFogOverride) {
            if (FogSettingsChanged()) ApplyFog();
        } else if (g_fog.captured) {
            RestoreFog();
        }

        UpdateSkybox();
    }

    void Shutdown() {
        RestoreAndReleaseAll();
        RestoreFog();
        bSkyboxOverride = false;
        UpdateSkybox();
        bRain = false;
        void* precipitation = FindNativePrecipitationEntity();
        if (precipitation && precipitation == g_nativeRain.entity && g_nativeRain.entityCaptured)
            SetNativePrecipitationType(precipitation, g_nativeRain.originalType, false);
        g_nativeRain.entityCaptured = false;
        g_nativeRain.thinkInitialized = false;
        g_nativeRain.entity = nullptr;
        g_nativeRainParticles.store(0, std::memory_order_release);
        RestoreNativeRainCvars();
        RestoreNativeWeatherHack();
        g_nativeRainStatus.store(0, std::memory_order_release);
        g_lastMaterialCount = -1;
        g_materialModeActive = false;
        g_rescanRequested.store(true, std::memory_order_release);
        g_fog.resolved = false;
        g_skybox.resolved = false;
        g_nativeRain.cvarsResolved = false;
    }
}
