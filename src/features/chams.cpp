#include "features/chams.hpp"
#include "features/player_visuals.hpp"
#include "features/visual_master.hpp"

#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"
#include "utils/memory.hpp"

#include <Windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Chams {
namespace {

    // Verified against the installed IOSoccer build (2026-07-19).
    constexpr size_t IDX_MODEL_FORCED_OVERRIDE = 1;
    constexpr size_t IDX_MODEL_DRAW_EXECUTE    = 19;
    constexpr size_t IDX_MS_FIND_MATERIAL      = 71;
    constexpr size_t IDX_MAT_GET_NAME          = 0;
    constexpr size_t IDX_MAT_ADD_REF           = 12;
    constexpr size_t IDX_MAT_RELEASE           = 13;
    constexpr size_t IDX_MAT_ALPHA_MODULATE    = 27;

    constexpr int STUDIO_RENDER = 0x00000001;
    constexpr int STUDIO_SHADOW_DEPTH = 0x40000000;

    struct ModelRenderInfoPrefix {
        Vector origin;
        QAngle angles;
        void* renderable;
        const void* model;
        unsigned char pad[24];
        int flags;
        int entityIndex;
    };
    static_assert(offsetof(ModelRenderInfoPrefix, model) == 32, "ModelRenderInfo model");
    static_assert(offsetof(ModelRenderInfoPrefix, flags) == 64, "ModelRenderInfo flags");
    static_assert(offsetof(ModelRenderInfoPrefix, entityIndex) == 68, "ModelRenderInfo entity");

    struct ClientClassPrefix {
        void* createFn;
        void* createEventFn;
        const char* networkName;
    };

    struct MaterialSet {
        void* visibleHome = nullptr;
        void* visibleAway = nullptr;
        void* hiddenHome = nullptr;
        void* hiddenAway = nullptr;
        void* trailHome = nullptr;
        void* trailAway = nullptr;
        Style style = Style::Classic;

        bool Complete() const {
            return visibleHome && visibleAway && hiddenHome && hiddenAway &&
                   trailHome && trailAway;
        }
    };

    struct BoneMatrix {
        float m[3][4];
    };

    constexpr int MAX_TRAIL_PLAYERS = 65;
    constexpr int MAX_TRAIL_SNAPSHOTS = 6;
    constexpr int MAX_STUDIO_BONES = 128;
    constexpr int STUDIOHDR_NUM_BONES_OFFSET = 156;
    constexpr int STUDIOHDR_BONE_INDEX_OFFSET = 160;
    constexpr int STUDIOHDR_LENGTH_OFFSET = 76;
    constexpr int STUDIOHDR_VERSION_OFFSET = 4;
    constexpr int STUDIOHDR_ID = 0x54534449; // "IDST"
    constexpr int STUDIO_BONE_SIZE = 216;
    constexpr int STUDIO_BONE_PARENT_OFFSET = 4;
    constexpr int STUDIO_BONE_FLAGS_OFFSET = 160;
    constexpr int BONE_USED_BY_HITBOX = 0x00000100;

    struct PoseSnapshot {
        bool valid = false;
        unsigned long long capturedAt = 0;
        const void* model = nullptr;
        int boneCount = 0;
        BoneMatrix bones[MAX_STUDIO_BONES] = {};
    };

    struct PlayerTrailHistory {
        const void* model = nullptr;
        unsigned long long lastObservedAt = 0;
        unsigned long long lastSampleAt = 0;
        Vector lastOrigin = {};
        int next = 0;
        int count = 0;
        PoseSnapshot snapshots[MAX_TRAIL_SNAPSHOTS] = {};
    };

    using DrawModelExecuteFn = void(__fastcall*)(
        void*, const void*, const ModelRenderInfoPrefix*, void*);

    VMT_Hook g_modelRenderHook;
    DrawModelExecuteFn g_originalDraw = nullptr;
    void* g_modelRender = nullptr;
    MaterialSet g_materials = {};
    SRWLOCK g_materialLock = SRWLOCK_INIT;
    std::atomic<bool> g_unloading{ false };
    std::atomic<int> g_activeDraws{ 0 };
    DWORD g_nextBuildAttempt = 0;
    unsigned int g_materialSerial = 0;
    unsigned long long g_materialSession = 0;
    PlayerTrailHistory g_trailHistory[MAX_TRAIL_PLAYERS] = {};
    SkeletonPose g_skeletonPoses[MAX_TRAIL_PLAYERS] = {};
    SRWLOCK g_skeletonLock = SRWLOCK_INIT;
    bool g_afterimageWasEnabled = false;

    HMODULE g_clientModule = nullptr;
    HMODULE g_engineModule = nullptr;
    HMODULE g_materialModule = nullptr;

    template <typename Fn>
    Fn VFunc(void* object, size_t index) {
        if (!object) return nullptr;
        auto** table = *reinterpret_cast<void***>(object);
        return table ? reinterpret_cast<Fn>(table[index]) : nullptr;
    }

    bool ModuleContains(HMODULE module, const void* address) {
        if (!module || !address) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const uintptr_t base = reinterpret_cast<uintptr_t>(module);
        const uintptr_t ptr = reinterpret_cast<uintptr_t>(address);
        return ptr >= base && ptr < base + nt->OptionalHeader.SizeOfImage;
    }

    bool ValidObjectMethod(void* object, size_t index, HMODULE owner) {
        __try {
            return ModuleContains(owner, VFunc<void*>(object, index));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    float ClampColor(float value) {
        if (!_finite(value)) return 0.0f;
        if (value < 0.0f) return 0.0f;
        if (value > 1.0f) return 1.0f;
        return value;
    }

    const char* EntityClassName(IClientEntity* entity) {
        if (!entity || !g_clientModule) return nullptr;
        __try {
            auto* networkable = reinterpret_cast<IClientNetworkable*>(
                reinterpret_cast<unsigned char*>(entity) + 16);
            auto* clientClass = reinterpret_cast<ClientClassPrefix*>(networkable->GetClientClass());
            if (!clientClass || !clientClass->networkName ||
                !ModuleContains(g_clientModule, clientClass->networkName))
                return nullptr;
            return clientClass->networkName;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }

    bool IsDormant(IClientEntity* entity) {
        if (!entity) return true;
        __try {
            auto* networkable = reinterpret_cast<IClientNetworkable*>(
                reinterpret_cast<unsigned char*>(entity) + 16);
            return networkable->IsDormant();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return true;
        }
    }

    int PlayerTeam(const ModelRenderInfoPrefix* info) {
        if (!info || !Interfaces::entityList) return 0;
        const int index = info->entityIndex;
        if (index <= 0 || index > Interfaces::entityList->GetHighestEntityIndex()) return 0;

        IClientEntity* entity = Interfaces::entityList->GetClientEntity(index);
        if (!entity || IsDormant(entity)) return 0;
        const char* className = EntityClassName(entity);
        if (!className || !strstr(className, "SDKPlayer")) return 0;

        __try {
            const int team = *reinterpret_cast<int*>(
                reinterpret_cast<uintptr_t>(entity) + Offsets::EntOff::m_iTeamNum);
            return (team == 2 || team == 3) ? team : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    void ReleaseMaterial(void*& material) {
        if (!material) return;
        __try {
            using Fn = void(__fastcall*)(void*);
            Fn fn = VFunc<Fn>(material, IDX_MAT_RELEASE);
            if (ModuleContains(g_materialModule, reinterpret_cast<void*>(fn)))
                fn(material);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        material = nullptr;
    }

    void ReleaseSet(MaterialSet& set) {
        ReleaseMaterial(set.visibleHome);
        ReleaseMaterial(set.visibleAway);
        ReleaseMaterial(set.hiddenHome);
        ReleaseMaterial(set.hiddenAway);
        ReleaseMaterial(set.trailHome);
        ReleaseMaterial(set.trailAway);
        set = {};
    }

    void SetMaterialAlpha(void* material, float alpha) {
        if (!material) return;
        if (!_finite(alpha)) alpha = 1.0f;
        if (alpha < 0.05f) alpha = 0.05f;
        if (alpha > 1.0f) alpha = 1.0f;
        __try {
            using Fn = void(__fastcall*)(void*, float);
            Fn fn = VFunc<Fn>(material, IDX_MAT_ALPHA_MODULATE);
            if (ModuleContains(g_materialModule, reinterpret_cast<void*>(fn)))
                fn(material, alpha);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    void ForceMaterial(void* material) {
        if (!g_modelRender) return;
        __try {
            using Fn = void(__fastcall*)(void*, void*, int);
            Fn fn = VFunc<Fn>(g_modelRender, IDX_MODEL_FORCED_OVERRIDE);
            if (ModuleContains(g_engineModule, reinterpret_cast<void*>(fn)))
                fn(g_modelRender, material, 0);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    bool MaterialDirectory(char out[MAX_PATH]) {
        if (!out) return false;
        char executable[MAX_PATH] = {};
        if (!GetModuleFileNameA(nullptr, executable, MAX_PATH)) return false;
        char* slash = strrchr(executable, '\\');
        if (!slash) return false;
        *slash = '\0';
        const int written = std::snprintf(
            out, MAX_PATH, "%s\\iosoccer\\materials\\ios_chams", executable);
        if (written <= 0 || written >= MAX_PATH) return false;
        if (!CreateDirectoryA(out, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            return false;
        return true;
    }

    void CleanupRuntimeMaterialFiles() {
        char directory[MAX_PATH] = {};
        if (!MaterialDirectory(directory)) return;

        char pattern[MAX_PATH] = {};
        std::snprintf(pattern, sizeof(pattern), "%s\\runtime_*.vmt", directory);
        WIN32_FIND_DATAA data = {};
        HANDLE find = FindFirstFileA(pattern, &data);
        if (find == INVALID_HANDLE_VALUE) return;
        do {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            char filePath[MAX_PATH] = {};
            std::snprintf(filePath, sizeof(filePath), "%s\\%s",
                          directory, data.cFileName);
            DeleteFileA(filePath);
        } while (FindNextFileA(find, &data));
        FindClose(find);
    }

    bool WriteMaterialFile(const char* path, bool ignoreZ, bool hologram,
                           bool forceTranslucent, bool heavenly,
                           const float color[3], float colorScale) {
        if (!path || !color) return false;
        const float red = ClampColor(color[0] * colorScale);
        const float green = ClampColor(color[1] * colorScale);
        const float blue = ClampColor(color[2] * colorScale);
        FILE* file = nullptr;
        if (fopen_s(&file, path, "wb") != 0 || !file) return false;
        if (heavenly) {
            const float glowRed = ClampColor(red * 0.38f + 0.62f);
            const float glowGreen = ClampColor(green * 0.38f + 0.62f);
            const float glowBlue = ClampColor(blue * 0.38f + 0.62f);
            std::fprintf(file,
                "\"VertexLitGeneric\"\n"
                "{\n"
                "\t\"$basetexture\" \"vgui/white_additive\"\n"
                "\t\"$color2\" \"[%.4f %.4f %.4f]\"\n"
                "\t\"$selfillumtint\" \"[%.4f %.4f %.4f]\"\n"
                "\t\"$phongtint\" \"[%.4f %.4f %.4f]\"\n"
                "\t\"$alpha\" \"0.350\"\n"
                "\t\"$model\" \"1\"\n"
                "\t\"$ignorez\" \"%d\"\n"
                "\t\"$nocull\" \"1\"\n"
                "\t\"$nofog\" \"1\"\n"
                "\t\"$halflambert\" \"1\"\n"
                "\t\"$selfillum\" \"1\"\n"
                "\t\"$translucent\" \"1\"\n"
                "\t\"$additive\" \"1\"\n"
                "\t\"$phong\" \"1\"\n"
                "\t\"$phongexponent\" \"18\"\n"
                "\t\"$phongboost\" \"1.35\"\n"
                "\t\"$phongfresnelranges\" \"[0.05 0.45 1.0]\"\n"
                "\t\"$rimlight\" \"1\"\n"
                "\t\"$rimlightexponent\" \"2.2\"\n"
                "\t\"$rimlightboost\" \"1.65\"\n"
                "}\n",
                red, green, blue,
                glowRed, glowGreen, glowBlue,
                glowRed, glowGreen, glowBlue,
                ignoreZ ? 1 : 0);
        } else {
            std::fprintf(file,
                "\"VertexLitGeneric\"\n"
                "{\n"
                "\t\"$basetexture\" \"vgui/white_additive\"\n"
                "\t\"$color2\" \"[%.4f %.4f %.4f]\"\n"
                "\t\"$selfillumtint\" \"[%.4f %.4f %.4f]\"\n"
                "\t\"$alpha\" \"%.3f\"\n"
                "\t\"$model\" \"1\"\n"
                "\t\"$ignorez\" \"%d\"\n"
                "\t\"$nocull\" \"1\"\n"
                "\t\"$nofog\" \"1\"\n"
                "\t\"$halflambert\" \"1\"\n"
                "\t\"$selfillum\" \"%d\"\n"
                "\t\"$translucent\" \"%d\"\n"
                "\t\"$additive\" \"%d\"\n"
                "}\n",
                red, green, blue,
                red, green, blue,
                hologram ? 0.70f : 1.0f,
                ignoreZ ? 1 : 0,
                hologram ? 1 : 0,
                (hologram || ignoreZ || forceTranslucent) ? 1 : 0,
                hologram ? 1 : 0);
        }
        const bool ok = std::ferror(file) == 0;
        std::fclose(file);
        return ok;
    }

    void* CreateMaterial(const char* tag, bool ignoreZ, bool hologram,
                         bool forceTranslucent, bool heavenly,
                         const float color[3], float colorScale) {
        if (!tag || !color || !Interfaces::materialSystem) return nullptr;

        using FindFn = void*(__fastcall*)(
            void*, const char*, const char*, bool, const char*);
        FindFn find = VFunc<FindFn>(Interfaces::materialSystem, IDX_MS_FIND_MATERIAL);
        if (!ModuleContains(g_materialModule, reinterpret_cast<void*>(find))) {
            LOG_ERROR("Chams: invalid FindMaterial slot\n");
            return nullptr;
        }

        char directory[MAX_PATH] = {};
        if (!MaterialDirectory(directory)) {
            LOG_ERROR("Chams: could not resolve materials directory\n");
            return nullptr;
        }

        const unsigned int serial = ++g_materialSerial;
        char materialName[128] = {};
        char filePath[MAX_PATH] = {};
        std::snprintf(materialName, sizeof(materialName),
                      "ios_chams/runtime_%llu_%s_%u",
                      g_materialSession, tag, serial);
        std::snprintf(filePath, sizeof(filePath),
                      "%s\\runtime_%llu_%s_%u.vmt",
                      directory, g_materialSession, tag, serial);
        if (!WriteMaterialFile(filePath, ignoreZ, hologram, forceTranslucent,
                               heavenly, color, colorScale)) {
            LOG_ERROR("Chams: failed writing %s\n", filePath);
            return nullptr;
        }

        void* material = nullptr;
        __try {
            material = find(Interfaces::materialSystem, materialName,
                            "Model textures", false, nullptr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LOG_ERROR("Chams: exception loading %s\n", materialName);
            return nullptr;
        }

        if (!material || !ValidObjectMethod(material, IDX_MAT_GET_NAME, g_materialModule) ||
            !ValidObjectMethod(material, IDX_MAT_ADD_REF, g_materialModule) ||
            !ValidObjectMethod(material, IDX_MAT_ALPHA_MODULATE, g_materialModule)) {
            LOG_ERROR("Chams: invalid material returned for %s\n", materialName);
            return nullptr;
        }

        __try {
            using GetNameFn = const char*(__fastcall*)(void*);
            using AddRefFn = void(__fastcall*)(void*);
            GetNameFn getName = VFunc<GetNameFn>(material, IDX_MAT_GET_NAME);
            const char* resolvedName = getName(material);
            if (!resolvedName || _stricmp(resolvedName, materialName) != 0) {
                LOG_ERROR("Chams: FindMaterial resolved '%s' instead of '%s'\n",
                          resolvedName ? resolvedName : "<null>", materialName);
                return nullptr;
            }
            AddRefFn addRef = VFunc<AddRefFn>(material, IDX_MAT_ADD_REF);
            addRef(material);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LOG_ERROR("Chams: AddRef failed for %s\n", materialName);
            return nullptr;
        }
        return material;
    }

    bool BuildMaterialSet(MaterialSet& out) {
        out = {};
        out.style = style;
        const bool hologram = style == Style::Hologram;

        out.visibleHome = CreateMaterial(
            "visible_home", false, hologram, false, false, homeColor, 1.0f);
        out.visibleAway = CreateMaterial(
            "visible_away", false, hologram, false, false, awayColor, 1.0f);
        out.hiddenHome = CreateMaterial(
            "hidden_home", true, false, true, false, homeColor, 0.32f);
        out.hiddenAway = CreateMaterial(
            "hidden_away", true, false, true, false, awayColor, 0.32f);

        // The player trail always uses its own heavenly tint. Home/Away
        // only select which players receive the effect.
        out.trailHome = CreateMaterial(
            "trail_home", bAfterimageThroughWalls, false, true, true,
            afterimageColor, 0.82f);
        out.trailAway = CreateMaterial(
            "trail_away", bAfterimageThroughWalls, false, true, true,
            afterimageColor, 0.82f);
        if (!out.Complete()) {
            ReleaseSet(out);
            return false;
        }

        SetMaterialAlpha(out.visibleHome, hologram ? 0.70f : 1.0f);
        SetMaterialAlpha(out.visibleAway, hologram ? 0.70f : 1.0f);
        SetMaterialAlpha(out.hiddenHome, 1.0f);
        SetMaterialAlpha(out.hiddenAway, 1.0f);
        SetMaterialAlpha(out.trailHome, flAfterimageOpacity);
        SetMaterialAlpha(out.trailAway, flAfterimageOpacity);
        return true;
    }

    int TrailCopyCount() {
        if (!_finite(flAfterimageCopies)) return 3;
        int copies = static_cast<int>(flAfterimageCopies + 0.5f);
        if (copies < 1) copies = 1;
        if (copies > 3) copies = 3;
        return copies;
    }

    float TrailDurationSeconds() {
        if (!_finite(flAfterimageDuration)) return 0.32f;
        if (flAfterimageDuration < 0.12f) return 0.12f;
        if (flAfterimageDuration > 0.80f) return 0.80f;
        return flAfterimageDuration;
    }

    float TrailOpacity() {
        if (!_finite(flAfterimageOpacity)) return 0.30f;
        if (flAfterimageOpacity < 0.05f) return 0.05f;
        if (flAfterimageOpacity > 0.65f) return 0.65f;
        return flAfterimageOpacity;
    }

    void ClearTrailHistories() {
        ZeroMemory(g_trailHistory, sizeof(g_trailHistory));
    }

    int StudioBoneCount(const void* state) {
        if (!state) return 0;
        __try {
            const void* studioHeader = *reinterpret_cast<void* const*>(state);
            if (!studioHeader) return 0;
            const int count = *reinterpret_cast<const int*>(
                reinterpret_cast<const unsigned char*>(studioHeader) +
                STUDIOHDR_NUM_BONES_OFFSET);
            return count > 0 && count <= MAX_STUDIO_BONES ? count : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    bool FiniteBonePoint(const Vector& point) {
        return _finite(point.x) && _finite(point.y) && _finite(point.z) &&
               fabsf(point.x) < 1000000.0f && fabsf(point.y) < 1000000.0f &&
               fabsf(point.z) < 1000000.0f;
    }

    bool ReadableRange(const void* address, size_t size) {
        if (!address || size == 0) return false;
        MEMORY_BASIC_INFORMATION memory = {};
        if (!VirtualQuery(address, &memory, sizeof(memory)) ||
            memory.State != MEM_COMMIT ||
            (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
            return false;
        const uintptr_t begin = reinterpret_cast<uintptr_t>(address);
        const uintptr_t end = begin + size;
        const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(memory.BaseAddress) +
                                    memory.RegionSize;
        return end >= begin && end <= regionEnd;
    }

    bool BoneNameContainsHead(const unsigned char* studioHeader,
                              int studioLength, const unsigned char* bone,
                              int nameOffset) {
        if (!studioHeader || !bone || nameOffset <= 0) return false;
        const uintptr_t header = reinterpret_cast<uintptr_t>(studioHeader);
        const uintptr_t nameAddress = reinterpret_cast<uintptr_t>(bone) +
                                      static_cast<uintptr_t>(nameOffset);
        if (nameAddress < header || nameAddress >= header + studioLength)
            return false;
        const size_t remaining = static_cast<size_t>(header + studioLength -
                                                     nameAddress);
        const size_t inspect = (std::min)(remaining, static_cast<size_t>(48));
        if (!ReadableRange(reinterpret_cast<const void*>(nameAddress), inspect))
            return false;
        const char* name = reinterpret_cast<const char*>(nameAddress);
        for (size_t i = 0; i + 3 < inspect && name[i]; ++i) {
            const char h = name[i];
            const char e = name[i + 1];
            const char a = name[i + 2];
            const char d = name[i + 3];
            if ((h == 'h' || h == 'H') && (e == 'e' || e == 'E') &&
                (a == 'a' || a == 'A') && (d == 'd' || d == 'D'))
                return true;
        }
        return false;
    }

    Vector BoneOrigin(const BoneMatrix* matrices, int index) {
        return { matrices[index].m[0][3], matrices[index].m[1][3],
                 matrices[index].m[2][3] };
    }

    void ClearSkeletonPoses() {
        AcquireSRWLockExclusive(&g_skeletonLock);
        ZeroMemory(g_skeletonPoses, sizeof(g_skeletonPoses));
        ReleaseSRWLockExclusive(&g_skeletonLock);
    }

    void CaptureSkeletonPose(const void* state,
                             const ModelRenderInfoPrefix* info,
                             const void* bones, unsigned long long now) {
        if (!PlayerVisuals::bSkeleton || !state || !info || !bones)
            return;
        const int entityIndex = info->entityIndex;
        if (entityIndex <= 0 || entityIndex >= MAX_TRAIL_PLAYERS) return;

        SkeletonPose pose = {};
        pose.capturedAt = now;
        const BoneMatrix* matrices = reinterpret_cast<const BoneMatrix*>(bones);
        __try {
            if (!ReadableRange(state, sizeof(void*))) return;
            const unsigned char* studioHeader =
                *reinterpret_cast<const unsigned char* const*>(state);
            if (!ReadableRange(studioHeader, STUDIOHDR_BONE_INDEX_OFFSET +
                                             sizeof(int)))
                return;
            const int studioId = *reinterpret_cast<const int*>(studioHeader);
            const int studioVersion = *reinterpret_cast<const int*>(
                studioHeader + STUDIOHDR_VERSION_OFFSET);
            const int studioLength = *reinterpret_cast<const int*>(
                studioHeader + STUDIOHDR_LENGTH_OFFSET);
            const int boneCount = *reinterpret_cast<const int*>(
                studioHeader + STUDIOHDR_NUM_BONES_OFFSET);
            const int boneIndex = *reinterpret_cast<const int*>(
                studioHeader + STUDIOHDR_BONE_INDEX_OFFSET);
            const size_t boneBytes = static_cast<size_t>(boneCount > 0 ? boneCount : 0) *
                                     STUDIO_BONE_SIZE;
            if (studioId != STUDIOHDR_ID || studioVersion < 40 ||
                studioVersion > 60 || studioLength < 164 ||
                studioLength > 0x1000000 || boneCount <= 0 ||
                boneCount > MAX_STUDIO_BONES || boneIndex <= 0 ||
                static_cast<size_t>(boneIndex) + boneBytes >
                    static_cast<size_t>(studioLength) ||
                !ReadableRange(studioHeader + boneIndex, boneBytes) ||
                !ReadableRange(matrices, static_cast<size_t>(boneCount) *
                                            sizeof(BoneMatrix)))
                return;
            const unsigned char* studioBones = studioHeader + boneIndex;

            bool namedHead = false;
            float fallbackHeadZ = -1.0e30f;
            float centralHeadZ = -1.0e30f;
            Vector fallbackHead = {};
            Vector centralHead = {};
            for (int i = 0; i < boneCount; ++i) {
                const unsigned char* bone = studioBones + i * STUDIO_BONE_SIZE;
                const int flags = *reinterpret_cast<const int*>(
                    bone + STUDIO_BONE_FLAGS_OFFSET);
                if ((flags & BONE_USED_BY_HITBOX) == 0) continue;
                const Vector child = BoneOrigin(matrices, i);
                if (!FiniteBonePoint(child)) continue;

                const float horizontal = sqrtf(
                    (child.x - info->origin.x) * (child.x - info->origin.x) +
                    (child.y - info->origin.y) * (child.y - info->origin.y));
                if (child.z > fallbackHeadZ) {
                    fallbackHeadZ = child.z;
                    fallbackHead = child;
                }
                if (horizontal < 30.0f && child.z > centralHeadZ) {
                    centralHeadZ = child.z;
                    centralHead = child;
                }

                const int nameOffset = *reinterpret_cast<const int*>(bone);
                if (BoneNameContainsHead(studioHeader, studioLength, bone,
                                         nameOffset)) {
                    pose.head = child;
                    namedHead = true;
                }

                const int parentIndex = *reinterpret_cast<const int*>(
                    bone + STUDIO_BONE_PARENT_OFFSET);
                if (parentIndex < 0 || parentIndex >= boneCount ||
                    pose.segmentCount >= MAX_SKELETON_SEGMENTS)
                    continue;
                const Vector parent = BoneOrigin(matrices, parentIndex);
                if (!FiniteBonePoint(parent)) continue;
                const float dx = child.x - parent.x;
                const float dy = child.y - parent.y;
                const float dz = child.z - parent.z;
                const float length = sqrtf(dx * dx + dy * dy + dz * dz);
                if (length < 0.5f || length > 85.0f) continue;
                SkeletonSegment& segment = pose.segments[pose.segmentCount++];
                segment.parent = parent;
                segment.child = child;
            }
            if (!namedHead)
                pose.head = centralHeadZ > -1.0e20f ? centralHead : fallbackHead;
            pose.valid = pose.segmentCount >= 4 && FiniteBonePoint(pose.head);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            pose = {};
        }

        if (!pose.valid) return;
        AcquireSRWLockExclusive(&g_skeletonLock);
        g_skeletonPoses[entityIndex] = pose;
        ReleaseSRWLockExclusive(&g_skeletonLock);
    }

    float OriginDistance(const Vector& a, const Vector& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return sqrtf(dx * dx + dy * dy + dz * dz);
    }

    void CaptureTrailPose(const void* state, const ModelRenderInfoPrefix* info,
                          const void* bones, unsigned long long now) {
        if (!bAfterimage || !info || !bones) return;
        const int entityIndex = info->entityIndex;
        if (entityIndex <= 0 || entityIndex >= MAX_TRAIL_PLAYERS) return;
        if (!_finite(info->origin.x) || !_finite(info->origin.y) ||
            !_finite(info->origin.z))
            return;

        const int boneCount = StudioBoneCount(state);
        if (boneCount <= 0) return;

        PlayerTrailHistory& history = g_trailHistory[entityIndex];
        if (history.model != info->model) {
            ZeroMemory(&history, sizeof(history));
            history.model = info->model;
            history.lastObservedAt = now;
            history.lastOrigin = info->origin;
            return;
        }

        if (!history.lastObservedAt) {
            history.lastObservedAt = now;
            history.lastOrigin = info->origin;
            return;
        }

        const unsigned long long elapsedMs = now - history.lastObservedAt;
        if (elapsedMs == 0) return;
        const float distance = OriginDistance(info->origin, history.lastOrigin);
        const float speed = distance * 1000.0f / static_cast<float>(elapsedMs);
        history.lastObservedAt = now;
        history.lastOrigin = info->origin;

        // Respawn, teleport or map transitions must not leave a streak across
        // the entire pitch.
        if (distance > 550.0f || speed > 2400.0f) {
            const void* model = history.model;
            ZeroMemory(&history, sizeof(history));
            history.model = model;
            history.lastObservedAt = now;
            history.lastOrigin = info->origin;
            return;
        }

        float minSpeed = _finite(flAfterimageMinSpeed)
                       ? flAfterimageMinSpeed : 45.0f;
        if (minSpeed < 0.0f) minSpeed = 0.0f;
        if (minSpeed > 300.0f) minSpeed = 300.0f;
        if (speed < minSpeed) return;

        const unsigned long long lifeMs = static_cast<unsigned long long>(
            TrailDurationSeconds() * 1000.0f);
        unsigned long long sampleMs = lifeMs /
            static_cast<unsigned long long>(TrailCopyCount() + 1);
        if (sampleMs < 35) sampleMs = 35;
        if (sampleMs > 120) sampleMs = 120;
        if (history.lastSampleAt && now - history.lastSampleAt < sampleMs)
            return;

        PoseSnapshot& snapshot = history.snapshots[history.next];
        snapshot.valid = false;
        snapshot.capturedAt = now;
        snapshot.model = info->model;
        snapshot.boneCount = boneCount;
        __try {
            std::memcpy(snapshot.bones, bones,
                        static_cast<size_t>(boneCount) * sizeof(BoneMatrix));
            snapshot.valid = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            snapshot.valid = false;
            return;
        }

        history.next = (history.next + 1) % MAX_TRAIL_SNAPSHOTS;
        if (history.count < MAX_TRAIL_SNAPSHOTS) ++history.count;
        history.lastSampleAt = now;
    }

    void DrawTrailPoses(void* self, const void* state,
                        const ModelRenderInfoPrefix* info, void* material,
                        unsigned long long now) {
        if (!bAfterimage || !material || !info) return;
        const int entityIndex = info->entityIndex;
        if (entityIndex <= 0 || entityIndex >= MAX_TRAIL_PLAYERS) return;

        PlayerTrailHistory& history = g_trailHistory[entityIndex];
        if (history.model != info->model || history.count <= 0) return;
        const int currentBoneCount = StudioBoneCount(state);
        if (currentBoneCount <= 0) return;

        const unsigned long long lifeMs = static_cast<unsigned long long>(
            TrailDurationSeconds() * 1000.0f);
        const int copies = min(history.count, TrailCopyCount());
        // The pearlescent additive shader reads brighter than a classic
        // translucent silhouette, so keep the body soft and let the rim carry
        // the effect.
        const float opacity = TrailOpacity() * 0.65f;
        bool materialForced = false;
        BoneMatrix liftedBones[MAX_STUDIO_BONES] = {};

        // Oldest first gives translucent echoes a stable back-to-front fade.
        for (int ordinal = copies - 1; ordinal >= 0; --ordinal) {
            const int slot = (history.next - 1 - ordinal +
                              MAX_TRAIL_SNAPSHOTS) % MAX_TRAIL_SNAPSHOTS;
            PoseSnapshot& snapshot = history.snapshots[slot];
            if (!snapshot.valid || snapshot.model != info->model ||
                snapshot.boneCount != currentBoneCount)
                continue;

            const unsigned long long ageMs = now - snapshot.capturedAt;
            if (ageMs < 24 || ageMs >= lifeMs) {
                if (ageMs >= lifeMs) snapshot.valid = false;
                continue;
            }

            const float age = static_cast<float>(ageMs) /
                              static_cast<float>(lifeMs);
            const float pulse = 0.94f + 0.06f *
                sinf(static_cast<float>(now % 1000000ULL) * 0.0022f +
                     ordinal * 0.85f);
            const float alpha = opacity * powf(1.0f - age, 1.55f) * pulse;
            if (alpha < 0.025f) continue;

            std::memcpy(liftedBones, snapshot.bones,
                        static_cast<size_t>(currentBoneCount) *
                        sizeof(BoneMatrix));
            const float rise = 2.0f + age * 14.0f;
            for (int bone = 0; bone < currentBoneCount; ++bone)
                liftedBones[bone].m[2][3] += rise;

            SetMaterialAlpha(material, alpha);
            if (!materialForced) {
                ForceMaterial(material);
                materialForced = true;
            }
            g_originalDraw(self, state, info, liftedBones);
        }

        if (materialForced) ForceMaterial(nullptr);
        SetMaterialAlpha(material, opacity);
    }

    struct ActiveDrawGuard {
        ActiveDrawGuard() { g_activeDraws.fetch_add(1, std::memory_order_acquire); }
        ~ActiveDrawGuard() { g_activeDraws.fetch_sub(1, std::memory_order_release); }
    };

    
    
    void __fastcall HookedDrawModelExecute(
        void* self, const void* state, const ModelRenderInfoPrefix* info, void* bones) {
        static std::atomic<bool> reportedEntry{ false };
        if (!reportedEntry.exchange(true, std::memory_order_relaxed))
            Log::WriteRawLiteral("[iosoccer][RAW] DrawModelExecute entry\n");
        ActiveDrawGuard guard;
        if (!g_originalDraw) return;

        const bool visualsVisible = VisualMaster::bVisible;
        const bool needSkeleton = visualsVisible && PlayerVisuals::bSkeleton;
        const bool needRenderOrigin =
            visualsVisible && PlayerVisuals::bControlZone;
        const bool needPlayerCapture = needSkeleton || needRenderOrigin;
        if (g_unloading.load(std::memory_order_acquire) ||
            !visualsVisible ||
            (!bEnabled && !bAfterimage && !needPlayerCapture) || !info ||
            (info->flags & STUDIO_RENDER) == 0 ||
            (info->flags & STUDIO_SHADOW_DEPTH) != 0) {
            g_originalDraw(self, state, info, bones);
            return;
        }

        const int team = PlayerTeam(info);
        if (team != 2 && team != 3) {
            g_originalDraw(self, state, info, bones);
            return;
        }

        const unsigned long long now = GetTickCount64();
        if (needRenderOrigin)
            PlayerVisuals::CaptureRenderOrigin(info->entityIndex, info->origin, now);
        if (needSkeleton)
            CaptureSkeletonPose(state, info, bones, now);

        if ((!bEnabled && !bAfterimage) ||
            (team == 2 && !bHome) || (team == 3 && !bAway)) {
            g_originalDraw(self, state, info, bones);
            return;
        }

        AcquireSRWLockShared(&g_materialLock);
        if (!g_materials.Complete()) {
            ReleaseSRWLockShared(&g_materialLock);
            g_originalDraw(self, state, info, bones);
            return;
        }

        void* visible = team == 2 ? g_materials.visibleHome : g_materials.visibleAway;
        void* hidden = team == 2 ? g_materials.hiddenHome : g_materials.hiddenAway;
        void* trail = team == 2 ? g_materials.trailHome : g_materials.trailAway;
        const bool hologram = g_materials.style == Style::Hologram;
        if (hologram) {
            const float speed = (_finite(flAnimationSpeed) && flAnimationSpeed > 0.05f)
                              ? flAnimationSpeed : 1.0f;
            const float phase = 0.5f + 0.5f * sinf(GetTickCount64() * 0.0045f * speed);
            SetMaterialAlpha(visible, 0.42f + phase * 0.40f);
        } else {
            SetMaterialAlpha(visible, 1.0f);
        }

        if (bAfterimage) {
            CaptureTrailPose(state, info, bones, now);
            DrawTrailPoses(self, state, info, trail, now);
        }

        // The pose trail is independent: with Chams disabled, preserve the
        // game's normal player material for the current model.
        if (!bEnabled) {
            g_originalDraw(self, state, info, bones);
            ReleaseSRWLockShared(&g_materialLock);
            return;
        }

        if (bThroughWalls && hidden) {
            ForceMaterial(hidden);
            g_originalDraw(self, state, info, bones);
            ForceMaterial(nullptr);
        }

        ForceMaterial(visible);
        g_originalDraw(self, state, info, bones);
        ForceMaterial(nullptr);
        ReleaseSRWLockShared(&g_materialLock);
    }

}  // namespace

bool GetSkeletonPose(int entityIndex, SkeletonPose& out) {
    out = {};
    if (entityIndex <= 0 || entityIndex >= MAX_TRAIL_PLAYERS) return false;
    AcquireSRWLockShared(&g_skeletonLock);
    out = g_skeletonPoses[entityIndex];
    ReleaseSRWLockShared(&g_skeletonLock);
    if (!out.valid) return false;
    const unsigned long long now = GetTickCount64();
    if (now < out.capturedAt || now - out.capturedAt > 220) {
        out = {};
        return false;
    }
    return true;
}

void Initialize() {
    g_unloading.store(false, std::memory_order_release);
    g_clientModule = GetModuleHandleA("client.dll");
    g_engineModule = GetModuleHandleA("engine.dll");
    g_materialModule = GetModuleHandleA("materialsystem.dll");
    g_materialSession = GetTickCount64() ^
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&g_materialSession));
    CleanupRuntimeMaterialFiles();

    if (!g_clientModule || !g_engineModule || !g_materialModule ||
        !Interfaces::entityList || !Interfaces::materialSystem) {
        LOG_WARN("Chams: required module/interface missing\n");
        return;
    }

    auto factory = reinterpret_cast<CreateInterfaceFn>(
        GetProcAddress(g_engineModule, "CreateInterface"));
    g_modelRender = factory ? factory("VEngineModel016", nullptr) : nullptr;
    if (!g_modelRender ||
        !ValidObjectMethod(g_modelRender, IDX_MODEL_FORCED_OVERRIDE, g_engineModule) ||
        !ValidObjectMethod(g_modelRender, IDX_MODEL_DRAW_EXECUTE, g_engineModule)) {
        LOG_ERROR("Chams: VEngineModel016 or verified slots unavailable\n");
        g_modelRender = nullptr;
        return;
    }

    if (!g_modelRenderHook.Create(g_modelRender, 32)) {
        LOG_ERROR("Chams: failed to create IVModelRender hook\n");
        g_modelRender = nullptr;
        return;
    }
    g_originalDraw = g_modelRenderHook.Hook<DrawModelExecuteFn>(
        IDX_MODEL_DRAW_EXECUTE, HookedDrawModelExecute);
    if (!g_originalDraw) {
        LOG_ERROR("Chams: failed to hook DrawModelExecute idx19\n");
        g_modelRenderHook.Unhook();
        g_modelRender = nullptr;
        return;
    }

    bRebuild = true;
    LOG_INFO("Chams: DrawModelExecute hook installed (materials deferred)\n");
}

void Update() {
    if (g_unloading.load(std::memory_order_acquire) || !g_originalDraw)
        return;

    if (g_afterimageWasEnabled != bAfterimage) {
        if (!bAfterimage) ClearTrailHistories();
        g_afterimageWasEnabled = bAfterimage;
    }

    if (!bEnabled && !bAfterimage)
        return;
    if (!bRebuild && g_materials.Complete() && g_materials.style == style)
        return;

    const DWORD now = GetTickCount();
    if (now < g_nextBuildAttempt) return;
    g_nextBuildAttempt = now + 2000;

    MaterialSet fresh = {};
    if (!BuildMaterialSet(fresh)) {
        LOG_ERROR("Chams: material rebuild failed; keeping previous set\n");
        return;
    }

    AcquireSRWLockExclusive(&g_materialLock);
    MaterialSet old = g_materials;
    g_materials = fresh;
    ReleaseSet(old);
    ReleaseSRWLockExclusive(&g_materialLock);

    bRebuild = false;
    g_nextBuildAttempt = 0;
    LOG_INFO("Chams: %s materials + player trail ready\n",
             style == Style::Hologram ? "hologram" : "classic");
}

void Shutdown() {
    g_unloading.store(true, std::memory_order_release);
    g_modelRenderHook.Unhook();

    for (int i = 0; i < 400 && g_activeDraws.load(std::memory_order_acquire) > 0; ++i)
        Sleep(5);

    ForceMaterial(nullptr);
    ClearTrailHistories();
    ClearSkeletonPoses();
    PlayerVisuals::ClearRenderOrigins();
    g_afterimageWasEnabled = false;
    AcquireSRWLockExclusive(&g_materialLock);
    ReleaseSet(g_materials);
    ReleaseSRWLockExclusive(&g_materialLock);
    CleanupRuntimeMaterialFiles();

    g_originalDraw = nullptr;
    g_modelRender = nullptr;
    g_clientModule = nullptr;
    g_engineModule = nullptr;
    g_materialModule = nullptr;
    LOG_INFO("Chams: shutdown complete\n");
}

}  // namespace Chams
