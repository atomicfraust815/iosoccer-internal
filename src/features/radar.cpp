#include "features/radar.hpp"
#include "features/auto_gk.hpp"
#include "features/auto_pass.hpp"
#include "features/auto_defense.hpp"
#include "features/player_visuals.hpp"
#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include <Windows.h>
#include <cmath>
#include <cstring>

namespace Radar {

    struct ClientClassPrefix {
        void* createFn;
        void* createEventFn;
        const char* networkName;
    };

    static SRWLOCK g_snapshotLock = SRWLOCK_INIT;
    static Snapshot g_snapshot = {};

    static HMODULE ClientModule() {
        static HMODULE module = GetModuleHandleA("client.dll");
        return module;
    }

    static bool AddrInClient(uintptr_t address) {
        HMODULE module = ClientModule();
        if (!module || !address) return false;
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const uintptr_t base = reinterpret_cast<uintptr_t>(module);
        return address >= base && address < base + nt->OptionalHeader.SizeOfImage;
    }

    static bool FiniteVector(const Vector& value) {
        return _finite(value.x) && _finite(value.y) && _finite(value.z) &&
               fabsf(value.x) < 1000000.0f && fabsf(value.y) < 1000000.0f &&
               fabsf(value.z) < 1000000.0f;
    }

    static const char* EntityClassName(IClientEntity* entity) {
        if (!entity) return nullptr;
        __try {
            auto* networkable = reinterpret_cast<IClientNetworkable*>(
                reinterpret_cast<unsigned char*>(entity) + 16);
            auto* clientClass = reinterpret_cast<ClientClassPrefix*>(networkable->GetClientClass());
            if (!clientClass || !clientClass->networkName ||
                !AddrInClient(reinterpret_cast<uintptr_t>(clientClass->networkName)))
                return nullptr;
            return clientClass->networkName;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }

    static bool EntityOrigin(IClientEntity* entity, Vector& out) {
        if (!entity) return false;
        __try {
            auto* renderable = reinterpret_cast<IClientRenderable*>(
                reinterpret_cast<unsigned char*>(entity) + 8);
            out = renderable->GetRenderOrigin();
            return FiniteVector(out);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static bool IsDormant(IClientEntity* entity) {
        if (!entity) return true;
        __try {
            auto* networkable = reinterpret_cast<IClientNetworkable*>(
                reinterpret_cast<unsigned char*>(entity) + 16);
            return networkable->IsDormant();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return true;
        }
    }

    static void* LocalPlayer() {
        return Interfaces::GetLocalPlayerEntity();
    }

    static void ReadTeamColors(uintptr_t base, TeamArea& out) {
        __try {
            const uintptr_t kit = *reinterpret_cast<uintptr_t*>(base + Offsets::TeamOff::m_pKitInfo);
            if (kit) {
                // The scorebar uses the physical kit colors directly. The HUD
                // classified colors are only used by names/chat and can differ
                // substantially from what the user sees on the scoreboard.
                const unsigned char* primary = reinterpret_cast<const unsigned char*>(
                    kit + Offsets::TeamKitOff::m_PrimaryColor);
                const unsigned char* secondary = reinterpret_cast<const unsigned char*>(
                    kit + Offsets::TeamKitOff::m_SecondaryColor);
                out.colorR = primary[0];
                out.colorG = primary[1];
                out.colorB = primary[2];
                out.secondaryR = secondary[0];
                out.secondaryG = secondary[1];
                out.secondaryB = secondary[2];
                out.colorValid = primary[3] != 0;
                out.secondaryColorValid = secondary[3] != 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out.colorValid = false;
            out.secondaryColorValid = false;
        }
    }

    static bool ReadTeamArea(IClientEntity* entity, TeamArea& out) {
        if (!entity) return false;
        const uintptr_t base = reinterpret_cast<uintptr_t>(entity);
        ReadTeamColors(base, out);
        __try {
            out.goalCenter = *reinterpret_cast<Vector*>(base + Offsets::TeamOff::m_vGoalCenter);
            out.cornerLeft = *reinterpret_cast<Vector*>(base + Offsets::TeamOff::m_vCornerLeft);
            out.cornerRight = *reinterpret_cast<Vector*>(base + Offsets::TeamOff::m_vCornerRight);
            out.penMin = *reinterpret_cast<Vector*>(base + Offsets::TeamOff::m_vPenBoxMin);
            out.penMax = *reinterpret_cast<Vector*>(base + Offsets::TeamOff::m_vPenBoxMax);
            out.valid = FiniteVector(out.goalCenter) && FiniteVector(out.cornerLeft) &&
                        FiniteVector(out.cornerRight) && FiniteVector(out.penMin) &&
                        FiniteVector(out.penMax);
            return out.valid;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out = {};
            return false;
        }
    }

    static void SetFallbackColor(TeamArea& area, unsigned char r, unsigned char g,
                                 unsigned char b) {
        area.colorR = r;
        area.colorG = g;
        area.colorB = b;
        area.colorValid = true;
    }

    static void ResolveTeamColors(Snapshot& snapshot) {
        // Exact first color block used by CHudScoreBar. Do not force the away
        // team to a synthetic alternative: equal colors are valid kit data.
        if (!snapshot.home.colorValid) SetFallbackColor(snapshot.home, 96, 125, 139);
        if (!snapshot.away.colorValid) SetFallbackColor(snapshot.away, 255, 202, 40);
    }

    static void Publish(const Snapshot& next, Snapshot* directOut = nullptr) {
        // Give the game-thread consumer the exact freshly built value without
        // reacquiring this lock in the same command.
        if (directOut) *directOut = next;
        AcquireSRWLockExclusive(&g_snapshotLock);
        g_snapshot = next;
        ReleaseSRWLockExclusive(&g_snapshotLock);
    }

    bool GetSnapshot(Snapshot& out) {
        AcquireSRWLockShared(&g_snapshotLock);
        out = g_snapshot;
        ReleaseSRWLockShared(&g_snapshotLock);
        return out.valid;
    }

    void Run(Snapshot* directOut) {
        Snapshot next = {};
        // AutoGK consumes the local goal geometry from this snapshot even when
        // the visual radar is hidden. Avoid the entity scan only when neither
        // feature needs it.
        if ((!bEnabled && !AutoGK::bEnabled && !AutoPass::NeedsTracking() &&
             !AutoDefense::bEnabled && !PlayerVisuals::NeedsTracking()) ||
            !Interfaces::entityList) {
            Publish(next, directOut);
            return;
        }

        void* local = LocalPlayer();
        if (!local) {
            Publish(next, directOut);
            return;
        }

        __try {
            next.localTeam = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(local) +
                                                     Offsets::EntOff::m_iTeamNum);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            next.localTeam = 0;
        }
        if (next.localTeam != 2 && next.localTeam != 3) {
            Publish(next, directOut);
            return;
        }

        bool haveFallbackBall = false;
        Vector fallbackBall = {};
        const int maxEntities = Interfaces::entityList->GetHighestEntityIndex();
        for (int index = 0; index <= maxEntities; ++index) {
            IClientEntity* entity = Interfaces::entityList->GetClientEntity(index);
            if (!entity) continue;
            const char* className = EntityClassName(entity);
            if (!className) continue;

            if (strstr(className, "SDKPlayer")) {
                if (next.playerCount >= MAX_PLAYERS || IsDormant(entity)) continue;
                int team = 0;
                __try {
                    team = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(entity) +
                                                  Offsets::EntOff::m_iTeamNum);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    continue;
                }
                if (team != 2 && team != 3) continue;
                Vector origin;
                if (!EntityOrigin(entity, origin)) continue;
                float pitch = 0.0f, yaw = 0.0f;
                __try {
                    pitch = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(entity) +
                                                      Offsets::EntOff::m_angEyeAnglesPitch);
                    yaw = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(entity) +
                                                    Offsets::EntOff::m_angEyeAnglesYaw);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    pitch = 0.0f;
                    yaw = 0.0f;
                }
                if (!_finite(pitch)) pitch = 0.0f;
                if (!_finite(yaw)) yaw = 0.0f;
                Player& player = next.players[next.playerCount++];
                player.pos = origin;
                player.pitch = pitch;
                player.yaw = yaw;
                player.entIdx = index;
                player.team = team;
                player.local = reinterpret_cast<void*>(entity) == local;
                __try {
                    const unsigned int holding = *reinterpret_cast<unsigned int*>(
                        reinterpret_cast<uintptr_t>(entity) + Offsets::EntOff::m_pHoldingBall);
                    player.possession = holding != 0 && holding != 0xFFFFFFFFu;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    player.possession = false;
                }
                continue;
            }

            if (strstr(className, "Team")) {
                int team = 0;
                __try {
                    team = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(entity) +
                                                  Offsets::TeamOff::m_iTeamNum);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    continue;
                }
                if (team == 2) ReadTeamArea(entity, next.home);
                else if (team == 3) ReadTeamArea(entity, next.away);
                continue;
            }

            if (strstr(className, "Ball")) {
                Vector origin;
                if (!EntityOrigin(entity, origin)) continue;
                if (strstr(className, "MatchBall")) {
                    next.ball = origin;
                    next.ballValid = true;
                } else if (!haveFallbackBall) {
                    fallbackBall = origin;
                    haveFallbackBall = true;
                }
            }
        }

        if (!next.ballValid && haveFallbackBall) {
            next.ball = fallbackBall;
            next.ballValid = true;
        }

        // During normal dribbling the ball is free VPhysics and no EHANDLE is
        // assigned. In that state, the nearest player inside touch distance is
        // the useful visual possession estimate.
        if (next.ballValid) {
            bool haveOwner = false;
            for (int i = 0; i < next.playerCount; ++i)
                if (next.players[i].possession) { haveOwner = true; break; }
            if (!haveOwner) {
                int closest = -1;
                float closestDistSq = 72.0f * 72.0f;
                for (int i = 0; i < next.playerCount; ++i) {
                    const float dx = next.players[i].pos.x - next.ball.x;
                    const float dy = next.players[i].pos.y - next.ball.y;
                    const float dz = next.players[i].pos.z - next.ball.z;
                    const float distSq = dx * dx + dy * dy + dz * dz * 0.20f;
                    if (distSq < closestDistSq) {
                        closestDistSq = distSq;
                        closest = i;
                    }
                }
                if (closest >= 0) next.players[closest].possession = true;
            }
        }

        ResolveTeamColors(next);

        if (next.home.valid && next.away.valid) {
            const float xMin = min(min(next.home.cornerLeft.x, next.home.cornerRight.x),
                                   min(next.away.cornerLeft.x, next.away.cornerRight.x));
            const float xMax = max(max(next.home.cornerLeft.x, next.home.cornerRight.x),
                                   max(next.away.cornerLeft.x, next.away.cornerRight.x));
            const float yMin = min(min(next.home.cornerLeft.y, next.home.cornerRight.y),
                                   min(next.away.cornerLeft.y, next.away.cornerRight.y));
            const float yMax = max(max(next.home.cornerLeft.y, next.home.cornerRight.y),
                                   max(next.away.cornerLeft.y, next.away.cornerRight.y));
            next.valid = _finite(xMin) && _finite(xMax) && _finite(yMin) && _finite(yMax) &&
                         xMax - xMin > 100.0f && yMax - yMin > 100.0f;
        }
        Publish(next, directOut);
    }
}
