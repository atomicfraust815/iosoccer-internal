#include "features/offside.hpp"
#include "features/radar.hpp"
#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"

#include <Windows.h>
#include <cmath>
#include <cstring>

namespace OffsideLine {
namespace {
    static SRWLOCK g_snapshotLock = SRWLOCK_INIT;
    static IndicatorSnapshot g_snapshot = {};

    struct ClientClassPrefix {
        void* createFn;
        void* createEventFn;
        const char* networkName;
    };

    struct PlayerSample {
        Vector pos = {};
        void* entity = nullptr;
        int entIdx = -1;
        int team = 0;
        bool valid = false;
    };

    struct RankedPlayer {
        PlayerSample player = {};
        float score = -1e30f;
        bool valid = false;
    };

    struct TeamInfo {
        Vector goal = {};
        float goalY = 0.0f;
        bool valid = false;
    };

    static HMODULE ClientModule() {
        static HMODULE module = GetModuleHandleA("client.dll");
        return module;
    }

    static bool AddressInClient(uintptr_t address) {
        HMODULE module = ClientModule();
        if (!module || !address) return false;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const uintptr_t base = reinterpret_cast<uintptr_t>(module);
        return address >= base && address < base + nt->OptionalHeader.SizeOfImage;
    }

    static const char* EntityClassName(void* entity) {
        if (!entity) return nullptr;
        __try {
            auto* networkable = reinterpret_cast<IClientNetworkable*>(
                reinterpret_cast<unsigned char*>(entity) + 16);
            auto* cc = reinterpret_cast<ClientClassPrefix*>(networkable->GetClientClass());
            if (!cc || !cc->networkName ||
                !AddressInClient(reinterpret_cast<uintptr_t>(cc->networkName))) return nullptr;
            return cc->networkName;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return nullptr;
        }
    }

    static bool EntityOrigin(void* entity, Vector& out) {
        if (!entity) return false;
        __try {
            auto* renderable = reinterpret_cast<IClientRenderable*>(
                reinterpret_cast<unsigned char*>(entity) + 8);
            out = renderable->GetRenderOrigin();
            return _finite(out.x) && _finite(out.y) && _finite(out.z) &&
                   fabsf(out.x) < 100000.0f && fabsf(out.y) < 100000.0f &&
                   fabsf(out.z) < 100000.0f;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static bool IsDormant(void* entity) {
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

    static int ReadTeam(void* entity) {
        if (!entity) return 0;
        __try {
            return *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(entity) +
                                           Offsets::EntOff::m_iTeamNum);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    static int ReadTeamEntityNumber(void* entity) {
        if (!entity) return 0;
        __try {
            return *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(entity) +
                                           Offsets::TeamOff::m_iTeamNum);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    static void InsertRanked(RankedPlayer (&top)[3], const PlayerSample& player,
                             float direction) {
        const float score = player.pos.y * direction;
        for (int slot = 0; slot < 3; ++slot) {
            if (!top[slot].valid || score > top[slot].score) {
                for (int move = 2; move > slot; --move) top[move] = top[move - 1];
                top[slot].player = player;
                top[slot].score = score;
                top[slot].valid = true;
                break;
            }
        }
    }

    static int SelectLineAnchor(const RankedPlayer (&top)[3]) {
        return top[0].valid ? 0 : -1;
    }

    static void* FindKeeper(const PlayerSample* players, int playerCount,
                            int team, const TeamInfo& info) {
        if (!players || !info.valid) return nullptr;
        void* keeper = nullptr;
        float bestDistanceSq = 1e30f;
        for (int i = 0; i < playerCount; ++i) {
            if (!players[i].valid || players[i].team != team) continue;
            const float dx = players[i].pos.x - info.goal.x;
            const float dy = players[i].pos.y - info.goal.y;
            const float distanceSq = dx * dx + dy * dy;
            if (distanceSq < bestDistanceSq) {
                bestDistanceSq = distanceSq;
                keeper = players[i].entity;
            }
        }
        return keeper;
    }

    static Marker ToMarker(const PlayerSample& player, float amount = 0.0f) {
        Marker marker = {};
        marker.pos = player.pos;
        marker.entIdx = player.entIdx;
        marker.amount = amount;
        marker.valid = player.valid;
        return marker;
    }

    static void Publish(const IndicatorSnapshot& next) {
        AcquireSRWLockExclusive(&g_snapshotLock);
        g_snapshot = next;
        ReleaseSRWLockExclusive(&g_snapshotLock);
    }
}

bool GetIndicatorSnapshot(IndicatorSnapshot& out) {
    AcquireSRWLockShared(&g_snapshotLock);
    out = g_snapshot;
    ReleaseSRWLockShared(&g_snapshotLock);
    return out.valid;
}

void Run() {
    IndicatorSnapshot next = {};
    if (!bEnabled || !Interfaces::entityList) {
        Publish(next);
        return;
    }

    void* localEntity = LocalPlayer();
    if (!localEntity) {
        Publish(next);
        return;
    }
    const int localTeam = ReadTeam(localEntity);
    if (localTeam != 2 && localTeam != 3) {
        Publish(next);
        return;
    }
    const int opponentTeam = localTeam == 2 ? 3 : 2;

    TeamInfo home = {}, away = {};
    PlayerSample players[64] = {};
    int playerCount = 0;
    PlayerSample local = {};

    Radar::Snapshot radar = {};
    if (Radar::GetSnapshot(radar) && radar.valid &&
        radar.localTeam == localTeam) {
        if (radar.home.valid) {
            home.goal = radar.home.goalCenter;
            home.goalY = home.goal.y;
            home.valid = true;
        }
        if (radar.away.valid) {
            away.goal = radar.away.goalCenter;
            away.goalY = away.goal.y;
            away.valid = true;
        }
        for (int i = 0; i < radar.playerCount && playerCount < 64; ++i) {
            const Radar::Player& player = radar.players[i];
            IClientEntity* entity = Interfaces::entityList->GetClientEntity(player.entIdx);
            if (!entity) continue;
            PlayerSample sample = {};
            sample.pos = player.pos;
            sample.entity = entity;
            sample.entIdx = player.entIdx;
            sample.team = player.team;
            sample.valid = true;
            players[playerCount++] = sample;
            if (player.local || entity == localEntity) local = sample;
        }
    } else {
        // Fallback for profiles where every Radar consumer is disabled.
        const int highest = Interfaces::entityList->GetHighestEntityIndex();
        for (int index = 0; index <= highest; ++index) {
            IClientEntity* entity = Interfaces::entityList->GetClientEntity(index);
            if (!entity) continue;
            const char* className = EntityClassName(entity);
            if (!className) continue;

            if (strstr(className, "Team")) {
                const int team = ReadTeamEntityNumber(entity);
                if (team != 2 && team != 3) continue;
                __try {
                    const Vector goal = *reinterpret_cast<Vector*>(
                        reinterpret_cast<uintptr_t>(entity) + Offsets::TeamOff::m_vGoalCenter);
                    TeamInfo& out = team == 2 ? home : away;
                    out.goal = goal;
                    out.goalY = goal.y;
                    out.valid = _finite(goal.x) && _finite(goal.y) && _finite(goal.z);
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                continue;
            }

            if (!strstr(className, "SDKPlayer") || IsDormant(entity) || playerCount >= 64)
                continue;
            const int team = ReadTeam(entity);
            if (team != 2 && team != 3) continue;
            Vector position = {};
            if (!EntityOrigin(entity, position)) continue;
            PlayerSample sample = {};
            sample.pos = position;
            sample.entity = entity;
            sample.entIdx = index;
            sample.team = team;
            sample.valid = true;
            players[playerCount++] = sample;
            if (entity == localEntity) local = sample;
        }
    }

    const TeamInfo myInfo = localTeam == 2 ? home : away;
    const TeamInfo opponentInfo = localTeam == 2 ? away : home;
    if (!local.valid || !myInfo.valid || !opponentInfo.valid) {
        Publish(next);
        return;
    }

    const float attackDirection = opponentInfo.goalY > myInfo.goalY ? 1.0f : -1.0f;
    const float defendDirection = -attackDirection;
    void* ownKeeper = FindKeeper(players, playerCount, localTeam, myInfo);
    void* opponentKeeper = FindKeeper(players, playerCount, opponentTeam, opponentInfo);
    RankedPlayer opponentTop[3] = {};
    RankedPlayer ownTop[3] = {};
    for (int i = 0; i < playerCount; ++i) {
        if (players[i].team == opponentTeam && players[i].entity != opponentKeeper)
            InsertRanked(opponentTop, players[i], attackDirection);
        else if (players[i].team == localTeam && players[i].entity != ownKeeper)
            InsertRanked(ownTop, players[i], defendDirection);
    }

    const int attackAnchorIndex = SelectLineAnchor(opponentTop);
    if (bAttackAssist && localEntity != ownKeeper && attackAnchorIndex >= 0) {
        const float signedDistance = local.pos.y * attackDirection -
                                     opponentTop[attackAnchorIndex].score;
        if (signedDistance > 2.0f) next.attackState = 2;
        next.local = ToMarker(local, signedDistance);
    }

    const int defenseAnchorIndex = SelectLineAnchor(ownTop);
    if (bDefenseAssist && defenseAnchorIndex >= 0) {
        const RankedPlayer& anchor = ownTop[defenseAnchorIndex];
        next.defensiveAnchor = ToMarker(anchor.player);

        const int nextIndex = defenseAnchorIndex + 1;
        if (anchor.player.entity == localEntity && nextIndex < 3 && ownTop[nextIndex].valid) {
            const float gap = anchor.score - ownTop[nextIndex].score;
            if (gap > 16.0f) {
                next.localBreaksLine = true;
                next.localCorrection = gap;
            }
        }

        for (int i = 0; i < playerCount && next.opponentCount < MAX_OFFSIDE_OPPONENTS; ++i) {
            if (players[i].team != opponentTeam || players[i].entity == opponentKeeper) continue;
            const float amount = players[i].pos.y * defendDirection - anchor.score;
            if (amount <= 2.0f) continue;
            next.opponents[next.opponentCount++] = ToMarker(players[i], amount);
        }
    }

    next.valid = next.local.valid || next.defensiveAnchor.valid || next.opponentCount > 0;
    if (bDebug) {
        LOG_INFO("offside indicators: attack=%d amount=%.1f anchor=%d break=%d corr=%.1f rivals=%d\n",
                 next.attackState, next.local.amount, next.defensiveAnchor.entIdx,
                 next.localBreaksLine ? 1 : 0, next.localCorrection, next.opponentCount);
    }
    Publish(next);
}

}
