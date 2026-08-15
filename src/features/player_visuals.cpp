#include "features/player_visuals.hpp"
#include "interfaces/interfaces.hpp"
#include "utils/logger.hpp"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace PlayerVisuals {
    namespace {
        SRWLOCK g_snapshotLock = SRWLOCK_INIT;
        Snapshot g_snapshot = {};

        struct RenderOriginSample {
            bool valid = false;
            Vector origin = {};
            unsigned long long capturedAt = 0;
        };

        SRWLOCK g_renderOriginLock = SRWLOCK_INIT;
        RenderOriginSample g_renderOrigins[MAX_PLAYERS + 1] = {};

        int g_selectedFree = -1;
        ULONGLONG g_lastFreeSwitch = 0;

        float StandingBallReach() {
            static ConVar* reach = nullptr;
            if (!reach && Interfaces::cvar) {
                __try {
                    reach = Interfaces::cvar->FindVar("sv_ball_standing_reach");
                    if (reach == reinterpret_cast<ConVar*>(Interfaces::cvar))
                        reach = nullptr;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    reach = nullptr;
                }
            }
            float value = 40.0f;
            if (reach) {
                __try {
                    ConVar* parent = reach->m_pParent ? reach->m_pParent : reach;
                    value = parent->m_fValue;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    value = 40.0f;
                }
            }
            if (!_finite(value) || value < 10.0f || value > 150.0f) value = 40.0f;
            return value;
        }

        float Clamp(float value, float lo, float hi) {
            return value < lo ? lo : (value > hi ? hi : value);
        }

        float Distance2D(const Vector& a, const Vector& b) {
            const float dx = a.x - b.x;
            const float dy = a.y - b.y;
            return sqrtf(dx * dx + dy * dy);
        }

        float SegmentClearance(const Vector& point, const Vector& a, const Vector& b) {
            const float abX = b.x - a.x;
            const float abY = b.y - a.y;
            const float lengthSq = abX * abX + abY * abY;
            if (lengthSq < 1.0f) return Distance2D(point, a);
            const float t = Clamp(((point.x - a.x) * abX + (point.y - a.y) * abY) /
                                  lengthSq, 0.0f, 1.0f);
            Vector closest = { a.x + abX * t, a.y + abY * t, point.z };
            return Distance2D(point, closest);
        }

        int FindKeeper(const Snapshot& snapshot, int team, const Vector& goal) {
            int keeper = -1;
            float best = 1.0e30f;
            for (int i = 0; i < snapshot.playerCount; ++i) {
                const Player& p = snapshot.players[i];
                if (p.team != team) continue;
                const float distance = Distance2D(p.pos, goal);
                if (distance < best) {
                    best = distance;
                    keeper = p.entIdx;
                }
            }
            return keeper;
        }

        struct FreeCandidate {
            int entIdx = -1;
            Vector pos = {};
            float score = -1.0f;
            bool eligible = false;
        };

        FreeCandidate EvaluateFree(const Snapshot& snapshot, const Player& candidate,
                                   int ownKeeper, const Vector& opponentGoal) {
            FreeCandidate result = {};
            result.entIdx = candidate.entIdx;
            result.pos = candidate.pos;
            if (candidate.local || candidate.team != snapshot.localTeam ||
                candidate.entIdx == ownKeeper) return result;

            const float passDistance = Distance2D(snapshot.localPos, candidate.pos);
            if (passDistance < 140.0f || passDistance > 2300.0f) return result;

            float nearestOpponent = 900.0f;
            float laneClearance = 900.0f;
            for (int i = 0; i < snapshot.playerCount; ++i) {
                const Player& opponent = snapshot.players[i];
                if (opponent.team == snapshot.localTeam) continue;
                nearestOpponent = (std::min)(nearestOpponent,
                    Distance2D(opponent.pos, candidate.pos));
                laneClearance = (std::min)(laneClearance,
                    SegmentClearance(opponent.pos, snapshot.localPos, candidate.pos));
            }

            // A teammate is only advertised as free when both the receiving
            // space and the direct passing lane are genuinely usable.
            result.eligible = nearestOpponent >= 115.0f && laneClearance >= 68.0f;
            if (!result.eligible) return result;

            const float space = Clamp((nearestOpponent - 100.0f) / 310.0f, 0.0f, 1.0f);
            const float lane = Clamp((laneClearance - 55.0f) / 230.0f, 0.0f, 1.0f);
            const float distanceFit = Clamp(1.0f - fabsf(passDistance - 850.0f) / 1450.0f,
                                            0.0f, 1.0f);
            const float localGoalDistance = Distance2D(snapshot.localPos, opponentGoal);
            const float candidateGoalDistance = Distance2D(candidate.pos, opponentGoal);
            const float progress = Clamp(0.5f + (localGoalDistance - candidateGoalDistance) /
                                                1800.0f, 0.0f, 1.0f);
            result.score = space * 0.43f + lane * 0.37f + distanceFit * 0.12f + progress * 0.08f;
            return result;
        }

        void SelectFreeTeammate(Snapshot& next) {
            next.freeEntIdx = -1;
            if (!bFreeTeammate || !next.localHasBall || next.localEntIdx < 0) {
                g_selectedFree = -1;
                return;
            }

            const Radar::TeamArea& ownArea = next.localTeam == 2 ? next.home : next.away;
            const Radar::TeamArea& opponentArea = next.localTeam == 2 ? next.away : next.home;
            if (!ownArea.valid || !opponentArea.valid) return;
            const int keeper = FindKeeper(next, next.localTeam, ownArea.goalCenter);

            FreeCandidate best = {};
            FreeCandidate current = {};
            for (int i = 0; i < next.playerCount; ++i) {
                const FreeCandidate candidate = EvaluateFree(next, next.players[i], keeper,
                                                             opponentArea.goalCenter);
                if (!candidate.eligible) continue;
                if (candidate.entIdx == g_selectedFree) current = candidate;
                if (!best.eligible || candidate.score > best.score) best = candidate;
            }

            if (!best.eligible) {
                g_selectedFree = -1;
                return;
            }

            const ULONGLONG now = GetTickCount64();
            FreeCandidate chosen = best;
            if (current.eligible && current.entIdx != best.entIdx) {
                const bool minimumHold = now - g_lastFreeSwitch < 700;
                const bool meaningfulGain = best.score > current.score + 0.14f;
                if (minimumHold || !meaningfulGain) chosen = current;
            }
            if (chosen.entIdx != g_selectedFree) {
                g_selectedFree = chosen.entIdx;
                g_lastFreeSwitch = now;
            }
            next.freeEntIdx = chosen.entIdx;
            next.freePos = chosen.pos;
            next.freeScore = chosen.score;
        }

        void Publish(const Snapshot& next) {
            AcquireSRWLockExclusive(&g_snapshotLock);
            g_snapshot = next;
            ReleaseSRWLockExclusive(&g_snapshotLock);
        }
    }

    bool NeedsTracking() {
        return bControlZone || bNameplates || bSnaplines || bSkeleton ||
               bLookLaser || bFreeTeammate;
    }

    bool GetSnapshot(Snapshot& out) {
        AcquireSRWLockShared(&g_snapshotLock);
        out = g_snapshot;
        ReleaseSRWLockShared(&g_snapshotLock);
        return out.valid;
    }

    void CaptureRenderOrigin(int entityIndex, const Vector& origin,
                             unsigned long long capturedAt) {
        if (entityIndex <= 0 || entityIndex > MAX_PLAYERS ||
            !_finite(origin.x) || !_finite(origin.y) || !_finite(origin.z) ||
            fabsf(origin.x) > 100000.0f || fabsf(origin.y) > 100000.0f ||
            fabsf(origin.z) > 100000.0f) {
            return;
        }

        AcquireSRWLockExclusive(&g_renderOriginLock);
        RenderOriginSample& sample = g_renderOrigins[entityIndex];
        sample.valid = true;
        sample.origin = origin;
        sample.capturedAt = capturedAt;
        ReleaseSRWLockExclusive(&g_renderOriginLock);
    }

    bool GetRenderOrigin(int entityIndex, Vector& out) {
        out = {};
        if (entityIndex <= 0 || entityIndex > MAX_PLAYERS) return false;

        RenderOriginSample sample = {};
        AcquireSRWLockShared(&g_renderOriginLock);
        sample = g_renderOrigins[entityIndex];
        ReleaseSRWLockShared(&g_renderOriginLock);

        if (!sample.valid) return false;
        const unsigned long long now = GetTickCount64();
        // Normally this is the same frame. Expire quickly so an off-screen or
        // dormant player falls back to the validated CreateMove snapshot.
        if (now < sample.capturedAt || now - sample.capturedAt > 100) return false;
        out = sample.origin;
        return true;
    }

    void ClearRenderOrigins() {
        AcquireSRWLockExclusive(&g_renderOriginLock);
        ZeroMemory(g_renderOrigins, sizeof(g_renderOrigins));
        ReleaseSRWLockExclusive(&g_renderOriginLock);
    }

    void Capture(const Radar::Snapshot& radar) {
        static std::atomic<bool> reportedCapture{ false };
        const bool traceFirst = !reportedCapture.exchange(
            true, std::memory_order_relaxed);
        if (traceFirst)
            Log::WriteRawLiteral("[iosoccer][RAW] PlayerVisuals capture begin\n");
        AcquireSRWLockExclusive(&g_snapshotLock);
        ZeroMemory(&g_snapshot, sizeof(g_snapshot));
        Snapshot& next = g_snapshot;
        if (!NeedsTracking()) {
            ReleaseSRWLockExclusive(&g_snapshotLock);
            return;
        }
        if (!radar.valid) {
            ReleaseSRWLockExclusive(&g_snapshotLock);
            return;
        }
        if (traceFirst)
            Log::WriteRawLiteral("[iosoccer][RAW] PlayerVisuals radar snapshot complete\n");

        next.localTeam = radar.localTeam;
        
        
        
        
        next.standingReach = StandingBallReach();
        next.home = radar.home;
        next.away = radar.away;
        for (int i = 0; i < radar.playerCount && next.playerCount < MAX_PLAYERS; ++i) {
            const Radar::Player& source = radar.players[i];
            Player& target = next.players[next.playerCount++];
            target.pos = source.pos;
            target.pitch = source.pitch;
            target.yaw = source.yaw;
            target.entIdx = source.entIdx;
            target.team = source.team;
            target.local = source.local;
            target.possession = source.possession;
            
            
            
            // nativo permanece visible.
            target.name[0] = '\0';
            if (target.local) {
                next.localEntIdx = target.entIdx;
                next.localPos = target.pos;
                next.localHasBall = target.possession;
            }
        }
        if (traceFirst)
            Log::WriteRawLiteral("[iosoccer][RAW] PlayerVisuals player copy complete\n");

        SelectFreeTeammate(next);
        next.valid = next.localEntIdx >= 0 && next.playerCount > 0;
        ReleaseSRWLockExclusive(&g_snapshotLock);
        if (traceFirst)
            Log::WriteRawLiteral("[iosoccer][RAW] PlayerVisuals publish complete\n");
    }
}
