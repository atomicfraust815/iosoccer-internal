#include "features/auto_pass.hpp"

#include "features/ball_esp.hpp"
#include "features/engine_client.hpp"
#include "features/net_info.hpp"
#include "features/radar.hpp"
#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#define IN_ATTACK2 (1 << 11)
#define IN_MOVELEFT (1 << 9)
#define IN_MOVERIGHT (1 << 10)

namespace AutoPass {
    namespace {
        constexpr float PI = 3.14159265358979323846f;
        constexpr int MAX_TRACKED_PLAYERS = 64;
        constexpr int BALL_STATE_NORMAL = 2;

        struct MotionState {
            int entIdx = -1;
            Vector pos = {};
            Vector velocity = {};
            Vector acceleration = {};
            ULONGLONG sampleAt = 0;
            ULONGLONG seenAt = 0;
            float volatility = 0.0f;
            bool initialized = false;
        };

        struct Candidate {
            Radar::Player player = {};
            Vector velocity = {};
            Vector acceleration = {};
            float volatility = 0.0f;
            float viewDelta = 0.0f;
            float distance = 0.0f;
            float quickRisk = 0.0f;
            float score = 0.0f;
        };

        struct ShotParams {
            float bestAngle = -25.0f;
            float upFixed = 0.75f;
            float upExponent = 1.0f;
            float upRange = 60.0f;
            float downFixed = 0.25f;
            float downExponent = 3.0f;
            float downRange = 60.0f;
            float minStrength = 800.0f;
            float maxStrength = 1700.0f;
            float gravity = 800.0f;
            float dragRate = 0.0f;
            float spin = 7500.0f;
            float magnus = 100.0f;
            float spinDecay = 0.66f;
        };

        struct Trajectory {
            bool valid = false;
            Vector endpoint = {};
            float flightTime = 0.0f;
            float arrivalSpeed = 0.0f;
            float lateralMiss = 0.0f;
            float heightMiss = 0.0f;
            float launchYaw = 0.0f;
            int pointCount = 0;
            TrajectoryPoint points[MAX_RENDER_PATH] = {};
        };

        struct PassSolution {
            bool valid = false;
            Mode resolvedMode = Mode::ToFeet;
            Vector target = {};
            float yaw = 0.0f;
            float pitch = -5.0f;
            float charge = 0.0f;
            float flightTime = 0.0f;
            float arrivalSpeed = 0.0f;
            float risk = 0.0f;
            LaneState lane = LaneState::Clear;
            int curveSign = 0;
            int pathCount = 0;
            TrajectoryPoint path[MAX_RENDER_PATH] = {};
        };

        SRWLOCK g_snapshotLock = SRWLOCK_INIT;
        RenderSnapshot g_snapshot = {};
        std::atomic<bool> g_ownsInput{ false };
        std::atomic<bool> g_assistActive{ false };
        bool g_assistToggled = false;
        MotionState g_motion[MAX_TRACKED_PLAYERS] = {};
        int g_autoTarget = -1;
        int g_chargeTarget = -1;
        bool g_deliveryLocked = false;
        Mode g_lockedDeliveryMode = Mode::ToFeet;
        int g_previewTarget = -1;
        bool g_sessionOwns = false;
        bool g_firedThisHold = false;
        bool g_wasHolding = false;
        bool g_haveSolution = false;
        PassSolution g_lastSolution = {};
        bool g_haveCommittedSolution = false;
        PassSolution g_committedSolution = {};
        bool g_havePreviewSolution = false;
        PassSolution g_previewSolution = {};
        ULONGLONG g_previewSolvedAt = 0;
        bool g_attemptedLiveSolution = false;
        ULONGLONG g_liveSolvedAt = 0;
        bool g_finalizePending = false;
        bool g_finalizeRelease = false;
        int g_finalizeCommandNumber = 0;
        PassSolution g_finalizeSolution = {};
        ULONGLONG g_chargeStartedAt = 0;
        
        
        
        
        
        bool g_autoCharging = false;
        ULONGLONG g_autoChargeStart = 0;
        bool g_finalizeInjectCharge = false;

        float Clamp(float value, float low, float high) {
            return value < low ? low : (value > high ? high : value);
        }

        
        
        
        
        
        
        void ApplyAmbition() {
            const float a = Clamp(flAmbition, 0.0f, 1.0f);
            flViewCone      = 42.0f + 28.0f * a;      // 42..70 grados
            flMaxDistance   = 1500.0f + 1900.0f * a;  // 1500..3400 u
            flLeadScale     = 0.85f + 0.35f * a;
            flMaxLeadTime   = 0.85f + 0.65f * a;      // 0.85..1.50 s
            flSpaceAhead    = 18.0f + 42.0f * a;      
            
            
            flUnsafeThreshold = 0.98f - 0.16f * a;

            
            flHeadHeight            = 72.0f;
            flHeadPressureThreshold = 0.60f;
            flThroughPowerScale     = 0.94f;

            
            reception   = Reception::Automatic;
            bAutoSelect = true;
            bBlockUnsafe = false;

            
            
            
            
            bSilent = flSmooth <= 0.001f;
        }

        float EffectiveUnsafeThreshold() {
            
            
            
            
            
            return max(0.55f, flUnsafeThreshold);
        }

        bool Finite(const Vector& value) {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
                   fabsf(value.x) < 1000000.0f && fabsf(value.y) < 1000000.0f &&
                   fabsf(value.z) < 1000000.0f;
        }

        Vector Add(const Vector& left, const Vector& right) {
            return { left.x + right.x, left.y + right.y, left.z + right.z };
        }

        Vector Sub(const Vector& left, const Vector& right) {
            return { left.x - right.x, left.y - right.y, left.z - right.z };
        }

        Vector Mul(const Vector& value, float scale) {
            return { value.x * scale, value.y * scale, value.z * scale };
        }

        float Length2D(const Vector& value) {
            return sqrtf(value.x * value.x + value.y * value.y);
        }

        float Length3D(const Vector& value) {
            return sqrtf(value.x * value.x + value.y * value.y + value.z * value.z);
        }

        float Distance2D(const Vector& left, const Vector& right) {
            return Length2D(Sub(left, right));
        }

        float Dot2D(const Vector& left, const Vector& right) {
            return left.x * right.x + left.y * right.y;
        }

        float AngleDiff(float target, float current) {
            float difference = fmodf(target - current, 360.0f);
            if (difference > 180.0f) difference -= 360.0f;
            if (difference < -180.0f) difference += 360.0f;
            return difference;
        }

        float YawTo(const Vector& from, const Vector& to) {
            return atan2f(to.y - from.y, to.x - from.x) * 180.0f / PI;
        }

        bool KeyEdge(int key) {
            static bool previous[256] = {};
            if (key <= 0 || key >= 256) return false;
            const bool current = (GetAsyncKeyState(key) & 0x8000) != 0;
            const bool edge = current && !previous[key];
            previous[key] = current;
            return edge;
        }

        float GetCvarF(const char* name, float fallback) {
            if (!Interfaces::cvar) return fallback;
            ConVar* cvar = Interfaces::cvar->FindVar(name);
            if (!cvar || cvar == reinterpret_cast<ConVar*>(Interfaces::cvar)) return fallback;
            __try {
                const float value = cvar->m_pParent ? cvar->m_pParent->m_fValue : cvar->m_fValue;
                return std::isfinite(value) ? value : fallback;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return fallback;
            }
        }

        void Publish(const RenderSnapshot& next) {
            AcquireSRWLockExclusive(&g_snapshotLock);
            g_snapshot = next;
            ReleaseSRWLockExclusive(&g_snapshotLock);
        }

        void ClearSession() {
            g_sessionOwns = false;
            g_firedThisHold = false;
            g_wasHolding = false;
            g_chargeTarget = -1;
            g_deliveryLocked = false;
            g_lockedDeliveryMode = Mode::ToFeet;
            g_haveSolution = false;
            g_lastSolution = {};
            g_haveCommittedSolution = false;
            g_committedSolution = {};
            g_attemptedLiveSolution = false;
            g_liveSolvedAt = 0;
            g_chargeStartedAt = 0;
            g_autoCharging = false;
            g_ownsInput.store(false, std::memory_order_release);
        }

        MotionState* MotionFor(int entIdx, ULONGLONG now) {
            MotionState* freeSlot = nullptr;
            MotionState* oldest = &g_motion[0];
            for (auto& state : g_motion) {
                if (state.entIdx == entIdx) return &state;
                if (state.entIdx < 0 || now - state.seenAt > 2000) {
                    if (!freeSlot) freeSlot = &state;
                }
                if (state.seenAt < oldest->seenAt) oldest = &state;
            }
            MotionState* chosen = freeSlot ? freeSlot : oldest;
            *chosen = {};
            chosen->entIdx = entIdx;
            return chosen;
        }

        void UpdateMotion(const Radar::Player& player, ULONGLONG now,
                          Vector& velocityOut, Vector& accelerationOut,
                          float& volatilityOut) {
            MotionState* state = MotionFor(player.entIdx, now);
            Vector engineVelocity = {};
            bool haveEngineVelocity = false;
            if (Interfaces::entityList && player.entIdx >= 0) {
                IClientEntity* entity = Interfaces::entityList->GetClientEntity(player.entIdx);
                haveEngineVelocity = entity &&
                    BallESP::GetEntityVelocity(entity, engineVelocity) && Finite(engineVelocity) &&
                    Length3D(engineVelocity) < 2200.0f;
            }

            if (!state->initialized || !state->sampleAt || now <= state->sampleAt) {
                state->pos = player.pos;
                state->velocity = haveEngineVelocity ? engineVelocity : Vector{};
                state->acceleration = {};
                state->volatility = 0.0f;
                state->sampleAt = now;
                state->seenAt = now;
                state->initialized = true;
            } else {
                float dt = static_cast<float>(now - state->sampleAt) / 1000.0f;
                dt = Clamp(dt, 0.005f, 0.100f);
                Vector measured = Mul(Sub(player.pos, state->pos), 1.0f / dt);
                const bool haveMeasured = Finite(measured) && Length3D(measured) < 2200.0f;
                Vector raw = state->velocity;
                if (haveEngineVelocity && haveMeasured)
                    raw = Add(Mul(engineVelocity, 0.65f), Mul(measured, 0.35f));
                else if (haveEngineVelocity) raw = engineVelocity;
                else if (haveMeasured) raw = measured;

                const float velocityChange = Length2D(Sub(raw, state->velocity));
                const float alpha = 0.38f + Clamp(velocityChange / 850.0f, 0.0f, 0.42f);
                const Vector filteredVelocity = Add(Mul(state->velocity, 1.0f - alpha), Mul(raw, alpha));
                Vector rawAcceleration = Mul(Sub(filteredVelocity, state->velocity), 1.0f / dt);
                const float accelLength = Length2D(rawAcceleration);
                if (accelLength > 1500.0f)
                    rawAcceleration = Mul(rawAcceleration, 1500.0f / accelLength);
                state->acceleration = Add(Mul(state->acceleration, 0.62f), Mul(rawAcceleration, 0.38f));
                state->velocity = filteredVelocity;
                state->volatility = Clamp(Length2D(state->acceleration) / 1200.0f +
                                                  velocityChange / 900.0f, 0.0f, 1.0f);
                state->pos = player.pos;
                state->sampleAt = now;
                state->seenAt = now;
            }

            velocityOut = state->velocity;
            accelerationOut = state->acceleration;
            volatilityOut = state->volatility;
        }

        int BuildCandidates(const Radar::Snapshot& radar, const Vector& localPos,
                            float viewYaw, Candidate (&out)[MAX_TRACKED_PLAYERS]) {
            const ULONGLONG now = GetTickCount64();
            int count = 0;
            for (int i = 0; i < radar.playerCount && count < MAX_TRACKED_PLAYERS; ++i) {
                const Radar::Player& player = radar.players[i];
                if (player.entIdx < 0 || !Finite(player.pos)) continue;
                Candidate& candidate = out[count++];
                candidate.player = player;
                UpdateMotion(player, now, candidate.velocity, candidate.acceleration,
                             candidate.volatility);
                candidate.distance = Distance2D(localPos, player.pos);
                candidate.viewDelta = AngleDiff(YawTo(localPos, player.pos), viewYaw);
            }
            return count;
        }

        Candidate* FindCandidate(Candidate* candidates, int count, int entIdx) {
            for (int i = 0; i < count; ++i)
                if (candidates[i].player.entIdx == entIdx) return &candidates[i];
            return nullptr;
        }

        float SegmentDistance2D(const Vector& point, const Vector& start, const Vector& end,
                                float& fraction) {
            const Vector segment = Sub(end, start);
            const float lengthSq = segment.x * segment.x + segment.y * segment.y;
            fraction = lengthSq > 0.001f
                ? Clamp(((point.x - start.x) * segment.x + (point.y - start.y) * segment.y) /
                        lengthSq, 0.0f, 1.0f)
                : 0.0f;
            const Vector closest = Add(start, Mul(segment, fraction));
            return Distance2D(point, closest);
        }

        float QuickLaneRisk(const Vector& ball, const Vector& target, float travelTime,
                            int localTeam, Candidate* candidates, int count) {
            float risk = 0.0f;
            const float sprintSpeed = GetCvarF("mp_sprintspeed", 390.0f);
            for (int i = 0; i < count; ++i) {
                Candidate& opponent = candidates[i];
                if (opponent.player.local || opponent.player.team == localTeam) continue;
                float fraction = 0.0f;
                const float distance = SegmentDistance2D(opponent.player.pos, ball, target, fraction);
                if (fraction < 0.08f || fraction > 0.96f) continue;
                const float ballTime = max(0.05f, travelTime * fraction);
                const float reach = 34.0f + sprintSpeed * max(0.0f, ballTime - 0.12f) * 0.48f;
                const float thisRisk = 1.0f - Clamp((distance - reach) / 180.0f, 0.0f, 1.0f);
                risk = max(risk, thisRisk);
            }
            return risk;
        }

        Candidate* SelectAutomatic(const Radar::Snapshot& radar, const Vector& ball,
                                   const Vector& localPos, float viewYaw, int localTeam,
                                   Candidate* candidates, int count) {
            Candidate* best = nullptr;
            float bestScore = 1e30f;
            const Radar::TeamArea& opponentArea = localTeam == 2 ? radar.away : radar.home;
            const bool haveGoal = opponentArea.valid && Finite(opponentArea.goalCenter);
            const float localGoalDistance = haveGoal ? Distance2D(localPos, opponentArea.goalCenter) : 0.0f;

            for (int i = 0; i < count; ++i) {
                Candidate& candidate = candidates[i];
                if (candidate.player.local || candidate.player.team != localTeam) continue;
                if (candidate.distance < 75.0f || candidate.distance > flMaxDistance) continue;
                const float allowedCone = candidate.player.entIdx == g_autoTarget
                    ? flViewCone * 1.30f : flViewCone;
                if (fabsf(candidate.viewDelta) > allowedCone) continue;
                const float assumedTime = Clamp(Distance2D(ball, candidate.player.pos) / 900.0f,
                                                0.20f, 1.80f);
                candidate.quickRisk = QuickLaneRisk(ball, candidate.player.pos, assumedTime,
                                                    localTeam, candidates, count);
                const float progress = haveGoal
                    ? localGoalDistance - Distance2D(candidate.player.pos, opponentArea.goalCenter)
                    : 0.0f;
                candidate.score = fabsf(candidate.viewDelta) * 2.6f +
                                  candidate.distance * 0.012f +
                                  candidate.quickRisk * 115.0f -
                                  Clamp(progress, -500.0f, 900.0f) * 0.022f +
                                  candidate.volatility * 12.0f;
                if (candidate.player.entIdx == g_autoTarget) candidate.score -= 20.0f;
                if (candidate.score < bestScore) {
                    bestScore = candidate.score;
                    best = &candidate;
                }
            }
            if (best) g_autoTarget = best->player.entIdx;
            else g_autoTarget = -1;
            return best;
        }

        float PitchCoefficient(float pitch, const ShotParams& params) {
            if (pitch <= params.bestAngle) {
                const float denominator = -params.upRange - params.bestAngle;
                const float angle = denominator != 0.0f
                    ? (pitch - params.bestAngle) / denominator * PI * 0.5f : 0.0f;
                return params.upFixed + (1.0f - params.upFixed) *
                    powf(max(0.0f, cosf(angle)), params.upExponent);
            }
            const float denominator = params.downRange - params.bestAngle;
            const float angle = denominator != 0.0f
                ? (pitch - params.bestAngle) / denominator * PI * 0.5f : 0.0f;
            return params.downFixed + (1.0f - params.downFixed) *
                powf(max(0.0f, cosf(angle)), params.downExponent);
        }

        ShotParams ReadShotParams() {
            ShotParams params;
            params.bestAngle = GetCvarF("sv_ball_bestshotangle", -25.0f);
            params.upFixed = GetCvarF("sv_ball_pitchup_fixedcoeff", 0.75f);
            params.upExponent = GetCvarF("sv_ball_pitchup_exponent", 1.0f);
            params.upRange = GetCvarF("mp_pitchup", 60.0f);
            params.downFixed = GetCvarF("sv_ball_pitchdown_fixedcoeff", 0.25f);
            params.downExponent = GetCvarF("sv_ball_pitchdown_exponent", 3.0f);
            params.downRange = GetCvarF("mp_pitchdown", 60.0f);
            params.minStrength = GetCvarF("sv_ball_chargedshot_minstrength", 800.0f);
            params.maxStrength = GetCvarF("sv_ball_chargedshot_maxstrength", 1700.0f);
            params.gravity = BallESP::GetGravityValue();
            params.dragRate = max(0.0f, BallESP::GetLinearDragRateValue());
            params.spin = GetCvarF("sv_ball_spin", 7500.0f);
            params.magnus = GetCvarF("sv_ball_magnus_coeff", 100.0f);
            params.spinDecay = max(0.0f, BallESP::GetSpinDecayRateValue());
            return params;
        }

        bool SimulateToDistance(const Vector& ball, float distance, float pitch, float charge,
                                float groundZ, const ShotParams& params,
                                float& timeOut, float& heightOut, float& speedOut) {
            const float coefficient = PitchCoefficient(pitch, params);
            const float strength = coefficient *
                (params.minStrength + (params.maxStrength - params.minStrength) * charge);
            const float radians = pitch * PI / 180.0f;
            float horizontal = 0.0f;
            float horizontalVelocity = cosf(radians) * strength;
            float z = ball.z;
            float verticalVelocity = -sinf(radians) * strength;
            constexpr float dt = 0.015f;
            const float damping = expf(-params.dragRate * dt);
            const float floorZ = groundZ + 4.5f;
            for (int step = 1; step <= 180; ++step) {
                const float previousHorizontal = horizontal;
                const float previousZ = z;
                horizontal += horizontalVelocity * dt;
                z += verticalVelocity * dt;
                verticalVelocity -= params.gravity * dt;
                horizontalVelocity *= damping;
                verticalVelocity *= damping;
                if (z < floorZ) {
                    z = floorZ;
                    if (verticalVelocity < 0.0f) verticalVelocity = -verticalVelocity * 0.30f;
                    horizontalVelocity *= 0.87f;
                }
                if (horizontal >= distance && horizontal > previousHorizontal) {
                    const float fraction = Clamp((distance - previousHorizontal) /
                                                 (horizontal - previousHorizontal), 0.0f, 1.0f);
                    timeOut = (static_cast<float>(step - 1) + fraction) * dt;
                    heightOut = previousZ + (z - previousZ) * fraction;
                    speedOut = sqrtf(horizontalVelocity * horizontalVelocity +
                                     verticalVelocity * verticalVelocity);
                    return true;
                }
                if (horizontalVelocity < 45.0f) break;
            }
            return false;
        }

        PassSolution SolvePass(const Vector& ball, const Vector& target, float groundZ,
                               Mode passMode, const ShotParams& params) {
            PassSolution best;
            best.resolvedMode = passMode;
            best.target = target;
            const float distance = Distance2D(ball, target);
            if (distance < 55.0f || distance > flMaxDistance + 500.0f) return best;
            const bool headPass = passMode == Mode::ToHead;
            const float desiredTime = Clamp(distance /
                (passMode == Mode::Through ? 980.0f : (headPass ? 860.0f : 820.0f)),
                0.18f, 1.90f);
            const float desiredArrivalSpeed = Clamp(
                (passMode == Mode::Through ? 720.0f : (headPass ? 670.0f : 610.0f)) +
                    distance * (headPass ? 0.07f : 0.10f),
                600.0f, passMode == Mode::Through ? 1000.0f : (headPass ? 900.0f : 900.0f));
            float bestCost = 1e30f;
            const float pitchMax = headPass ? -35.0f :
                (passMode == Mode::Through ? -16.0f : -18.0f);
            // The server clamps ground shots with min(groundshot_minangle, aim).
            // Simulate the effective pitch, not a shallower angle it will reject.
            const float startPitch = min(-5.0f,
                GetCvarF("sv_ball_groundshot_minangle", -7.0f));
            auto evaluate = [&](float pitch, float charge) {
                float time = 0.0f, height = 0.0f, arrivalSpeed = 0.0f;
                if (!SimulateToDistance(ball, distance, pitch, charge, groundZ, params,
                                        time, height, arrivalSpeed)) return;
                const float heightError = fabsf(height - target.z);
                const float cost = heightError * 3.4f +
                                   fabsf(arrivalSpeed - desiredArrivalSpeed) * 0.085f +
                                   fabsf(time - desiredTime) * 30.0f +
                                   fabsf(pitch + 5.0f) * (headPass ? 0.22f :
                                       (passMode == Mode::Through ? 0.8f : 1.5f)) +
                                   charge * 4.0f;
                if (cost >= bestCost) return;
                bestCost = cost;
                best.valid = true;
                best.yaw = YawTo(ball, target);
                best.pitch = pitch;
                best.charge = max(0.04f, charge);
                best.flightTime = time;
                best.arrivalSpeed = arrivalSpeed;
            };

            // Coarse-to-fine search: roughly one third of the old simulations while
            // retaining one-percent charge precision around the useful solution.
            for (float pitch = startPitch; pitch >= pitchMax; pitch -= 2.0f)
                for (int chargeStep = 0; chargeStep <= 20; ++chargeStep)
                    evaluate(pitch, static_cast<float>(chargeStep) / 20.0f);

            if (best.valid) {
                const float coarsePitch = best.pitch;
                const float coarseCharge = best.charge;
                for (float pitch = max(pitchMax, coarsePitch - 1.0f);
                     pitch <= min(startPitch, coarsePitch + 1.0f) + 0.001f; pitch += 0.5f) {
                    for (float charge = max(0.0f, coarseCharge - 0.05f);
                         charge <= min(1.0f, coarseCharge + 0.05f) + 0.001f; charge += 0.01f)
                        evaluate(pitch, charge);
                }
            }
            if (best.valid && passMode == Mode::Through) {
                best.charge = Clamp(best.charge * flThroughPowerScale, 0.04f, 1.0f);
                float time = 0.0f, height = 0.0f, arrival = 0.0f;
                if (SimulateToDistance(ball, distance, best.pitch, best.charge, groundZ,
                                       params, time, height, arrival)) {
                    best.flightTime = time;
                    best.arrivalSpeed = arrival;
                }
            }
            return best;
        }

        float ObservedPlayerDelay() {
            return Net::FullCommandDelay(0.35f);
        }

        Vector ClampToField(const Vector& point, const Radar::Snapshot& radar) {
            if (!radar.home.valid || !radar.away.valid) return point;
            const float xMin = min(min(radar.home.cornerLeft.x, radar.home.cornerRight.x),
                                   min(radar.away.cornerLeft.x, radar.away.cornerRight.x)) + 25.0f;
            const float xMax = max(max(radar.home.cornerLeft.x, radar.home.cornerRight.x),
                                   max(radar.away.cornerLeft.x, radar.away.cornerRight.x)) - 25.0f;
            const float yMin = min(min(radar.home.cornerLeft.y, radar.home.cornerRight.y),
                                   min(radar.away.cornerLeft.y, radar.away.cornerRight.y)) + 25.0f;
            const float yMax = max(max(radar.home.cornerLeft.y, radar.home.cornerRight.y),
                                   max(radar.away.cornerLeft.y, radar.away.cornerRight.y)) - 25.0f;
            Vector result = point;
            result.x = Clamp(result.x, xMin, xMax);
            result.y = Clamp(result.y, yMin, yMax);
            return result;
        }

        Trajectory SimulateTrajectory(const Vector& ball, const Vector& target,
                                      float pitch, float charge, float launchYaw,
                                      float groundZ, const ShotParams& params,
                                      bool capturePath) {
            Trajectory result;
            result.launchYaw = launchYaw;
            const Vector toTarget = Sub(target, ball);
            const float distance = Length2D(toTarget);
            if (distance < 1.0f) return result;
            const Vector forward = { toTarget.x / distance, toTarget.y / distance, 0.0f };
            const Vector right = { -forward.y, forward.x, 0.0f };
            const float coefficient = PitchCoefficient(pitch, params);
            const float strength = coefficient *
                (params.minStrength + (params.maxStrength - params.minStrength) * charge);
            const float pitchRadians = pitch * PI / 180.0f;
            const float yawRadians = launchYaw * PI / 180.0f;
            Vector position = ball;
            Vector velocity = {
                cosf(pitchRadians) * cosf(yawRadians) * strength,
                cosf(pitchRadians) * sinf(yawRadians) * strength,
                -sinf(pitchRadians) * strength,
            };
            constexpr float dt = 0.015f;
            const float dragStep = expf(-params.dragRate * dt);
            const float floorZ = groundZ + 4.5f;
            if (capturePath) result.points[result.pointCount++] = { position, 0.0f };

            for (int step = 1; step <= 190; ++step) {
                const Vector previous = position;
                const float previousProgress = Dot2D(Sub(previous, ball), forward);
                velocity.z -= params.gravity * dt;
                velocity = Mul(velocity, dragStep);
                position = Add(position, Mul(velocity, dt));
                if (position.z < floorZ) {
                    position.z = floorZ;
                    if (velocity.z < 0.0f) velocity.z = -velocity.z * 0.30f;
                    velocity.x *= 0.87f;
                    velocity.y *= 0.87f;
                }

                const float time = static_cast<float>(step) * dt;
                if (capturePath && (step % 8) == 0 && result.pointCount < MAX_RENDER_PATH - 1)
                    result.points[result.pointCount++] = { position, time };
                const float progress = Dot2D(Sub(position, ball), forward);
                if (progress >= distance && progress > previousProgress) {
                    const float fraction = Clamp((distance - previousProgress) /
                                                 (progress - previousProgress), 0.0f, 1.0f);
                    result.endpoint = Add(previous, Mul(Sub(position, previous), fraction));
                    result.flightTime = (static_cast<float>(step - 1) + fraction) * dt;
                    result.arrivalSpeed = Length3D(velocity);
                    result.lateralMiss = Dot2D(Sub(result.endpoint, target), right);
                    result.heightMiss = result.endpoint.z - target.z;
                    result.valid = true;
                    if (capturePath) {
                        if (result.pointCount >= MAX_RENDER_PATH)
                            result.pointCount = MAX_RENDER_PATH - 1;
                        result.points[result.pointCount++] = { result.endpoint, result.flightTime };
                    }
                    return result;
                }
                if (Length2D(velocity) < 45.0f) break;
            }
            return result;
        }

        
        Trajectory BuildTrajectory(const Vector& ball, const Vector& target,
                                   float pitch, float charge, float groundZ,
                                   const ShotParams& params) {
            return SimulateTrajectory(ball, target, pitch, charge,
                                      YawTo(ball, target), groundZ, params, true);
        }

        float TrajectoryRisk(const Trajectory& trajectory, int localTeam,
                             Candidate* candidates, int count) {
            if (!trajectory.valid || trajectory.pointCount < 2) return 1.0f;
            const float sprintSpeed = GetCvarF("mp_sprintspeed", 390.0f);
            const float observationDelay = ObservedPlayerDelay();
            float risk = 0.0f;
            for (int sample = 1; sample < trajectory.pointCount; ++sample) {
                const float ballTime = trajectory.points[sample].time;
                const Vector& ballPoint = trajectory.points[sample].pos;
                for (int i = 0; i < count; ++i) {
                    const Candidate& opponent = candidates[i];
                    if (opponent.player.local || opponent.player.team == localTeam) continue;
                    const float predictionTime = min(observationDelay + min(ballTime, 0.35f), 0.65f);
                    const Vector predictedOpponent = Add(opponent.player.pos,
                        Mul(opponent.velocity, predictionTime));
                    const float distance = Distance2D(predictedOpponent, ballPoint);
                    const float opponentEta = 0.10f + max(0.0f, distance - 34.0f) /
                                              max(200.0f, sprintSpeed);
                    float thisRisk = Clamp(1.0f - (opponentEta - ballTime) / 0.48f,
                                           0.0f, 1.0f);
                    const float relativeHeight = ballPoint.z - opponent.player.pos.z;
                    if (relativeHeight > 135.0f) thisRisk *= 0.18f;
                    else if (relativeHeight > 100.0f) thisRisk *= 0.48f;
                    thisRisk += opponent.volatility * 0.08f;
                    risk = max(risk, Clamp(thisRisk, 0.0f, 1.0f));
                }
            }
            return risk;
        }

        
        
        
        PassSolution ChooseRoute(const Vector& ball, float groundZ, const ShotParams& params,
                                 int localTeam, Candidate* candidates, int count,
                                 const PassSolution& base) {
            if (!base.valid) return base;
            const Trajectory trajectory = BuildTrajectory(ball, base.target, base.pitch,
                                                          base.charge, groundZ, params);
            PassSolution best = base;
            best.valid = trajectory.valid;
            if (!trajectory.valid) return best;
            best.yaw = trajectory.launchYaw;            // = YawTo(ball, target)
            best.flightTime = trajectory.flightTime;
            best.arrivalSpeed = trajectory.arrivalSpeed;
            best.curveSign = 0;
            best.risk = TrajectoryRisk(trajectory, localTeam, candidates, count);
            best.pathCount = trajectory.pointCount;
            for (int point = 0; point < trajectory.pointCount; ++point)
                best.path[point] = trajectory.points[point];
            if (best.risk >= EffectiveUnsafeThreshold()) best.lane = LaneState::Blocked;
            else if (best.risk >= 0.46f) best.lane = LaneState::Pressured;
            else best.lane = LaneState::Clear;
            return best;
        }

        PassSolution BuildSolutionVariant(const Radar::Snapshot& radar, const Vector& ball,
                                          Candidate& receiver, int localTeam,
                                          Candidate* candidates, int count, Mode passMode,
                                          float groundZ, const ShotParams& params) {
            Vector initialTarget = receiver.player.pos;
            initialTarget.z = groundZ + (passMode == Mode::ToHead ? flHeadHeight : 4.5f);
            PassSolution solution = SolvePass(ball, initialTarget, groundZ, passMode, params);
            float flightTime = solution.valid ? solution.flightTime :
                Clamp(Distance2D(ball, receiver.player.pos) / 850.0f, 0.20f, 1.50f);

            for (int iteration = 0; iteration < 2; ++iteration) {
                float leadTime = 0.0f;
                if (passMode == Mode::Through) {
                    leadTime = min(flMaxLeadTime, flightTime + ObservedPlayerDelay());
                    leadTime *= flLeadScale * (1.0f - receiver.volatility * 0.32f);
                } else {
                    leadTime = min(0.18f, flightTime * 0.18f + ObservedPlayerDelay() * 0.35f);
                }
                Vector predicted = Add(receiver.player.pos, Mul(receiver.velocity, leadTime));
                if (passMode == Mode::Through) {
                    const float accelTime = min(leadTime, 0.32f);
                    predicted = Add(predicted, Mul(receiver.acceleration,
                                                   0.22f * accelTime * accelTime));
                    const float speed = Length2D(receiver.velocity);
                    if (speed > 60.0f)
                        predicted = Add(predicted, Mul(receiver.velocity, flSpaceAhead / speed));
                }
                predicted.z = groundZ + (passMode == Mode::ToHead ? flHeadHeight : 4.5f);
                predicted = ClampToField(predicted, radar);
                solution = SolvePass(ball, predicted, groundZ, passMode, params);
                if (!solution.valid) break;
                flightTime = solution.flightTime;
            }

            return ChooseRoute(ball, groundZ, params, localTeam, candidates, count,
                               solution);
        }

        float ReceiverPressure(const PassSolution& feet, int localTeam,
                               Candidate* candidates, int count) {
            if (!feet.valid) return 1.0f;
            const float predictTime = min(0.65f, feet.flightTime + ObservedPlayerDelay());
            const float sprintSpeed = GetCvarF("mp_sprintspeed", 390.0f);
            float pressure = 0.0f;
            for (int i = 0; i < count; ++i) {
                const Candidate& opponent = candidates[i];
                if (opponent.player.local || opponent.player.team == localTeam) continue;
                const Vector predictedOpponent = Add(opponent.player.pos,
                    Mul(opponent.velocity, predictTime));
                const float distance = Distance2D(predictedOpponent, feet.target);
                const float proximity = Clamp((165.0f - distance) / 125.0f, 0.0f, 1.0f);
                const float eta = 0.10f + max(0.0f, distance - 34.0f) /
                                            max(200.0f, sprintSpeed);
                const float timing = Clamp(1.0f - (eta - 0.28f) / 0.48f, 0.0f, 1.0f);
                pressure = max(pressure, Clamp(proximity * 0.72f + timing * 0.28f +
                                               opponent.volatility * 0.05f, 0.0f, 1.0f));
            }
            return pressure;
        }

        PassSolution BuildSolution(const Radar::Snapshot& radar, const Vector& ball,
                                   Candidate& receiver, int localTeam,
                                   Candidate* candidates, int count) {
            float groundZ = receiver.player.pos.z;
            BallESP::GetFieldGround(groundZ);
            const ShotParams params = ReadShotParams();

            
            
            // saliera raro.
            if (g_deliveryLocked)
                return BuildSolutionVariant(radar, ball, receiver, localTeam, candidates,
                                            count, g_lockedDeliveryMode, groundZ, params);

            
            
            
            if (iPassMode == 2) {
                const PassSolution forced = BuildSolutionVariant(
                    radar, ball, receiver, localTeam, candidates, count,
                    Mode::Through, groundZ, params);
                if (forced.valid) return forced;
            }

            
            
            PassSolution grounded = BuildSolutionVariant(radar, ball, receiver, localTeam,
                                                         candidates, count, Mode::ToFeet,
                                                         groundZ, params);
            const float receiverPressure = ReceiverPressure(grounded, localTeam, candidates, count);
            const float earlyThreshold = max(0.35f, flHeadPressureThreshold - 0.08f);
            const bool challenged = !grounded.valid || grounded.risk >= earlyThreshold ||
                                    receiverPressure >= earlyThreshold;
            if (challenged) {
                PassSolution head = BuildSolutionVariant(radar, ball, receiver, localTeam,
                                                         candidates, count, Mode::ToHead,
                                                         groundZ, params);
                if (head.valid) {
                    if (!grounded.valid) {
                        grounded = head;
                    } else {
                        const bool headRouteUsable = head.risk < EffectiveUnsafeThreshold();
                        const bool receiverCloselyMarked =
                            receiverPressure >= flHeadPressureThreshold &&
                            head.risk <= min(0.88f, grounded.risk + 0.18f);
                        const bool avoidsInterception =
                            grounded.risk >= max(0.50f, flHeadPressureThreshold - 0.02f) &&
                            head.risk + 0.05f < grounded.risk;
                        if (headRouteUsable && (receiverCloselyMarked || avoidsInterception))
                            grounded = head;
                    }
                }
            }

            
            
            
            
            
            const float receiverSpeed = Length2D(receiver.velocity);
            
            
            
            
            if (iPassMode == 0 && receiverSpeed > 120.0f && receiver.volatility < 0.55f) {
                PassSolution through = BuildSolutionVariant(radar, ball, receiver, localTeam,
                                                            candidates, count, Mode::Through,
                                                            groundZ, params);
                if (through.valid) {
                    const float ambition = Clamp(flAmbition, 0.0f, 1.0f);
                    
                    
                    const float tolerance = 0.04f + 0.22f * ambition;
                    
                    const float runBonus = Clamp((receiverSpeed - 120.0f) / 200.0f, 0.0f, 1.0f) * 0.08f;
                    if (!grounded.valid || through.risk <= grounded.risk + tolerance + runBonus)
                        return through;
                }
            }
            return grounded;
        }

        bool SelectBall(const Vector& localPos, BallESP::MatchBall& selected) {
            BallESP::MatchBall balls[32] = {};
            const int count = BallESP::GetTrackedBalls(balls, 32);
            float bestDistance = 1e30f;
            bool found = false;
            for (int i = 0; i < count; ++i) {
                if (!balls[i].valid || balls[i].kind == BallESP::BallKind::Replay) continue;
                const float distance = Distance2D(localPos, balls[i].pos);
                if (!found || distance < bestDistance) {
                    selected = balls[i];
                    bestDistance = distance;
                    found = true;
                }
            }
            return found;
        }

        float ExactCharge(void* localPlayer, const ShotParams& params) {
            if (!localPlayer || params.maxStrength <= params.minStrength) return -1.0f;
            __try {
                const bool charging = *reinterpret_cast<bool*>(
                    reinterpret_cast<uintptr_t>(localPlayer) + Offsets::EntOff::m_bIsShotCharging);
                const float strength = *reinterpret_cast<float*>(
                    reinterpret_cast<uintptr_t>(localPlayer) + Offsets::EntOff::m_flChargedShotStrength);
                if (!charging || !std::isfinite(strength) ||
                    strength < params.minStrength * 0.85f || strength > params.maxStrength * 1.15f)
                    return -1.0f;
                return Clamp((strength - params.minStrength) /
                             (params.maxStrength - params.minStrength), 0.0f, 1.0f);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1.0f;
            }
        }

        float ChargeFraction(void* localPlayer, bool holding) {
            if (!holding) {
                g_chargeStartedAt = 0;
                return 0.0f;
            }
            const ULONGLONG now = GetTickCount64();
            if (!g_chargeStartedAt) g_chargeStartedAt = now;
            const ShotParams params = ReadShotParams();
            const float exact = ExactCharge(localPlayer, params);
            if (exact >= 0.0f) return exact;
            const float duration = max(0.05f, GetCvarF("mp_chargedshot_increaseduration", 0.75f));
            const float exponent = max(0.1f, GetCvarF("mp_chargedshot_increaseexponent", 1.0f));
            const float held = static_cast<float>(now - g_chargeStartedAt) / 1000.0f;
            return powf(Clamp(held / duration, 0.0f, 1.0f), exponent);
        }

        void CopySolutionToRender(RenderSnapshot& render, const PassSolution& solution) {
            render.solutionValid = solution.valid;
            render.headReception = solution.resolvedMode == Mode::ToHead;
            
            
            render.passMode = solution.resolvedMode == Mode::Through
                ? Mode::Through : Mode::ToFeet;
            render.targetPos = solution.target;
            render.targetCharge = solution.charge;
            render.flightTime = solution.flightTime;
            render.risk = solution.risk;
            render.lane = solution.lane;
            render.curveSign = solution.curveSign;
            render.pathCount = min(solution.pathCount, MAX_RENDER_PATH);
            for (int point = 0; point < render.pathCount; ++point)
                render.path[point] = solution.path[point];
        }

        void WriteSolutionCommand(CUserCmd* cmd, const PassSolution& solution,
                                  bool releaseAttack) {
            const float realPitch = cmd->viewangles.x;
            const float realYaw = cmd->viewangles.y;
            const float realRoll = cmd->viewangles.z;
            cmd->viewangles.x = solution.pitch;
            cmd->viewangles.y = solution.yaw;
            
            
            
            
            
            
            if (releaseAttack) {
                cmd->buttons &= ~(IN_MOVELEFT | IN_MOVERIGHT);
                cmd->sidemove = 0.0f;
                cmd->buttons &= ~IN_ATTACK2;
            }
            if (bSilent) Engine::SetViewAngles(realPitch, realYaw, realRoll);
        }

        void StageSolutionCommand(CUserCmd* cmd, const PassSolution& solution,
                                  bool releaseAttack) {
            if (!cmd || !solution.valid) return;
            g_finalizePending = true;
            g_finalizeRelease = releaseAttack;
            g_finalizeCommandNumber = cmd->command_number;
            g_finalizeSolution = solution;
            WriteSolutionCommand(cmd, solution, releaseAttack);
        }

        void ApplyAim(CUserCmd* cmd, const PassSolution& solution) {
            StageSolutionCommand(cmd, solution, true);
        }
    }

    bool OwnsInput() {
        return g_ownsInput.load(std::memory_order_acquire);
    }

    bool NeedsTracking() {
        return bEnabled || OwnsInput();
    }

    bool IsAssistActive() {
        return g_assistActive.load(std::memory_order_acquire);
    }

    bool GetRenderSnapshot(RenderSnapshot& out) {
        AcquireSRWLockShared(&g_snapshotLock);
        out = g_snapshot;
        ReleaseSRWLockShared(&g_snapshotLock);
        return out.active;
    }

    void FinalizeCommand(CUserCmd* cmd) {
        if (!cmd) return;
        
        
        
        if (g_finalizeInjectCharge) {
            cmd->buttons |= IN_ATTACK2;
            g_finalizeInjectCharge = false;
        }
        if (!g_finalizePending) return;
        if (g_finalizeCommandNumber != 0 &&
            cmd->command_number != g_finalizeCommandNumber) {
            g_finalizePending = false;
            return;
        }
        WriteSolutionCommand(cmd, g_finalizeSolution, g_finalizeRelease);
        g_finalizePending = false;
    }

    void Run(CUserCmd* cmd, float inputSampleTime) {
        (void)inputSampleTime;
        g_finalizePending = false;
        g_finalizeInjectCharge = false;
        ApplyAmbition();
        RenderSnapshot render = {};
        render.passMode = mode;
        render.receptionMode = reception;
        if (!cmd || !bEnabled) {
            g_assistToggled = false;
            g_assistActive.store(false, std::memory_order_release);
            ClearSession();
            Publish(render);
            return;
        }

        if (iAssistKey == 0) g_assistToggled = true;
        else if (KeyEdge(iAssistKey)) g_assistToggled = !g_assistToggled;
        const bool assist = g_assistToggled;
        g_assistActive.store(assist, std::memory_order_release);

        
        
        
        const bool quickPassEdge = bQuickPass && iQuickPassKey && KeyEdge(iQuickPassKey);
        if (quickPassEdge && assist && !g_autoCharging && !g_firedThisHold) {
            g_autoCharging = true;
            g_autoChargeStart = GetTickCount64();
        }
        Radar::Snapshot radar = {};
        Radar::GetSnapshot(radar);
        const Radar::Player* local = nullptr;
        for (int i = 0; i < radar.playerCount; ++i)
            if (radar.players[i].local) { local = &radar.players[i]; break; }
        if (!local || (local->team != 2 && local->team != 3)) {
            ClearSession();
            Publish(render);
            return;
        }
        render.localPos = local->pos;
        render.haveLocal = true;

        Candidate candidates[MAX_TRACKED_PLAYERS] = {};
        const int candidateCount = BuildCandidates(radar, local->pos, cmd->viewangles.y, candidates);
        BallESP::MatchBall ball = {};
        const bool haveBall = SelectBall(local->pos, ball);
        Candidate* automatic = haveBall
            ? SelectAutomatic(radar, ball.pos, local->pos, cmd->viewangles.y,
                              local->team, candidates, candidateCount)
            : nullptr;

        
        
        
        Candidate* selected = nullptr;
        if (g_chargeTarget >= 0) selected = FindCandidate(candidates, candidateCount, g_chargeTarget);
        if (!selected) selected = automatic;

        
        
        
        
        if (g_autoCharging) {
            const bool timedOut = GetTickCount64() - g_autoChargeStart > 2200;
            if (!assist || !selected || timedOut) {
                
                
                
                
                ClearSession();
            } else {
                cmd->buttons |= IN_ATTACK2;
                g_finalizeInjectCharge = true;
            }
        }

        const bool physicalHolding = (cmd->buttons & IN_ATTACK2) != 0;
        if (g_firedThisHold && physicalHolding) {
            
            
            
            cmd->buttons &= ~IN_ATTACK2;
            g_ownsInput.store(true, std::memory_order_release);
            render.active = true;
            render.charging = false;
            if (selected) {
                render.targetValid = true;
                render.targetEntIdx = selected->player.entIdx;
                render.receiverPos = selected->player.pos;
            }
            Publish(render);
            return;
        }

        if (!physicalHolding) {
            if (g_sessionOwns && g_wasHolding && !g_firedThisHold && g_haveSolution) {
                ApplyAim(cmd, g_lastSolution);
            }
            const bool ownedReleaseTick = g_sessionOwns;
            ClearSession();
            g_ownsInput.store(ownedReleaseTick, std::memory_order_release);
            render.active = assist;
            if (assist && selected && haveBall) {
                
                
                if (g_previewTarget != selected->player.entIdx) {
                    g_previewTarget = selected->player.entIdx;
                    g_havePreviewSolution = false;
                }
                const ULONGLONG now = GetTickCount64();
                if (!g_havePreviewSolution || now - g_previewSolvedAt >= 125) {
                    g_previewSolution = BuildSolution(radar, ball.pos, *selected, local->team,
                                                      candidates, candidateCount);
                    g_havePreviewSolution = true;
                    g_previewSolvedAt = now;
                }
                const PassSolution preview = g_previewSolution;
                render.targetValid = true;
                render.targetLocked = false; // seleccion 100% automatica
                render.targetEntIdx = selected->player.entIdx;
                render.ballPos = ball.pos;
                render.receiverPos = selected->player.pos;
                CopySolutionToRender(render, preview);
                if (!preview.valid) render.targetPos = selected->player.pos;
                render.receiverSpeed = Length2D(selected->velocity);
                render.motionVolatility = selected->volatility;
            }
            Publish(render);
            return;
        }

        if (!g_sessionOwns && assist) {
            g_sessionOwns = true;
            g_chargeTarget = selected ? selected->player.entIdx : -1;
            g_deliveryLocked = false;
            g_lockedDeliveryMode = Mode::ToFeet;
            g_haveCommittedSolution = false;
            g_committedSolution = {};
            g_attemptedLiveSolution = false;
            g_liveSolvedAt = 0;
            g_firedThisHold = false;
            g_chargeStartedAt = GetTickCount64();
        }
        if (!g_sessionOwns) {
            g_ownsInput.store(false, std::memory_order_release);
            Publish(render);
            return;
        }

        g_ownsInput.store(true, std::memory_order_release);
        g_wasHolding = true;
        selected = FindCandidate(candidates, candidateCount, g_chargeTarget);
        const float charge = ChargeFraction(
            Interfaces::entityList ? Interfaces::entityList->GetClientEntity(local->entIdx) : nullptr,
            true);
        render.active = true;
        render.charging = true;
        render.currentCharge = charge;

        if (!selected || !haveBall) {
            g_haveSolution = false;
            Publish(render);
            return;
        }

        const float ballDistance = Distance2D(local->pos, ball.pos);
        const float reach = GetCvarF("sv_ball_standing_reach", 35.0f) + 22.0f;
        const bool ballReady = ballDistance <= reach &&
                               (ball.state == BALL_STATE_NORMAL || ball.state == 0) && !ball.held;
        const ULONGLONG now = GetTickCount64();
        const bool safelyBeforeRelease = !g_haveSolution ||
            charge + 0.14f < g_lastSolution.charge;
        const bool shouldSolve = !g_attemptedLiveSolution ||
            (!g_haveCommittedSolution && safelyBeforeRelease &&
             now - g_liveSolvedAt >= 90);
        if (shouldSolve) {
            PassSolution candidate = BuildSolution(radar, ball.pos, *selected, local->team,
                                                   candidates, candidateCount);
            g_attemptedLiveSolution = true;
            g_liveSolvedAt = now;
            if (candidate.valid) {
                
                
                if (!g_deliveryLocked && candidate.resolvedMode != Mode::Through) {
                    g_deliveryLocked = true;
                    g_lockedDeliveryMode = candidate.resolvedMode;
                }
                g_lastSolution = candidate;
                g_haveSolution = true;
            }
        }
        PassSolution liveSolution = g_haveSolution ? g_lastSolution : PassSolution{};

        const bool liveRouteAllowed = liveSolution.valid &&
            (!bBlockUnsafe || liveSolution.risk < EffectiveUnsafeThreshold());
        if (!g_haveCommittedSolution && ballReady && liveRouteAllowed &&
            charge + 0.14f >= liveSolution.charge) {
            // Freeze aim, power and spin just before release. Receiver/opponent sampling
            // can still jitter, but it can no longer alter the actual kick command.
            g_committedSolution = liveSolution;
            g_haveCommittedSolution = true;
        }
        PassSolution solution = g_haveCommittedSolution
            ? g_committedSolution
            : liveSolution;
        g_haveSolution = solution.valid;
        if (solution.valid) g_lastSolution = solution;

        
        
        
        
        
        if (solution.valid) {
            solution.yaw = YawTo(ball.pos, solution.target);
            g_lastSolution = solution;
            if (g_haveCommittedSolution) g_committedSolution = solution;
        }

        
        
        
        
        
        
        
        bool aimAligned = true;
        if (solution.valid && flSmooth > 0.001f) {
            const float step = Clamp(1.0f - flSmooth, 0.06f, 1.0f);
            PassSolution eased = solution;
            eased.pitch = cmd->viewangles.x + AngleDiff(solution.pitch, cmd->viewangles.x) * step;
            eased.yaw   = cmd->viewangles.y + AngleDiff(solution.yaw,   cmd->viewangles.y) * step;
            
            
            StageSolutionCommand(cmd, eased, false);
            aimAligned = fabsf(AngleDiff(solution.yaw, eased.yaw)) < 1.6f &&
                         fabsf(AngleDiff(solution.pitch, eased.pitch)) < 1.6f;
        }

        render.targetValid = true;
        render.targetLocked = false; // seleccion 100% automatica
        render.ballReady = ballReady;
        render.solutionValid = solution.valid;
        render.targetEntIdx = selected->player.entIdx;
        render.ballPos = ball.pos;
        render.receiverPos = selected->player.pos;
        CopySolutionToRender(render, solution);
        if (!solution.valid) render.targetPos = selected->player.pos;
        render.receiverSpeed = Length2D(selected->velocity);
        render.motionVolatility = selected->volatility;
        render.releaseBlocked = solution.valid && bBlockUnsafe &&
                                solution.risk >= EffectiveUnsafeThreshold();

        
        
        
        
        
        
        const bool aimReady = aimAligned || charge >= solution.charge + 0.05f;
        const bool fireNow = solution.valid && ballReady && aimReady &&
                             charge + 0.012f >= solution.charge &&
                             (!bBlockUnsafe || solution.risk < EffectiveUnsafeThreshold());
        if (fireNow) {
            ApplyAim(cmd, solution);
            cmd->buttons &= ~IN_ATTACK2;
            g_firedThisHold = true;
            
            
            g_autoCharging = false;
            g_finalizeInjectCharge = false;
            LOG_DEBUG("AutoPass release: ent=%d mode=%d charge=%.2f target=%.2f time=%.2f risk=%.2f route=%d committed=%d\n",
                      selected->player.entIdx, static_cast<int>(mode), charge,
                      solution.charge, solution.flightTime, solution.risk,
                      solution.curveSign, g_haveCommittedSolution ? 1 : 0);
        }
        Publish(render);
    }

    void Shutdown() {
        ClearSession();
        g_assistToggled = false;
        g_assistActive.store(false, std::memory_order_release);
        Publish({});
    }
}
