#include "features/auto_gk.hpp"
#include "features/ball_esp.hpp"
#include "features/net_info.hpp"
#include "features/radar.hpp"
#include "interfaces/interfaces.hpp"
#include "utils/logger.hpp"

#include <cmath>
#include <Windows.h>

#define IN_ATTACK     (1 << 0)
#define IN_JUMP       (1 << 1)
#define IN_DUCK       (1 << 2)
#define IN_FORWARD    (1 << 3)
#define IN_BACK       (1 << 4)
#define IN_MOVELEFT   (1 << 9)
#define IN_MOVERIGHT  (1 << 10)
#define IN_SPEED      (1 << 17)
#define BALL_STATE_NORMAL 2
#define BALL_STATE_PENALTY 9

namespace AutoGK {
    static constexpr DWORD REARM_STABLE_MS = 350;
    static constexpr DWORD STEER_CONFIRM_MS = 45;
    static constexpr DWORD STEER_STOP_MS = 30;
    static constexpr DWORD STEER_COOLDOWN_MS = 70;
    static constexpr float PI = 3.14159265f;
    static constexpr float CENTRAL_HALF = 35.0f;
    static constexpr float MAX_THREAT_S = 2.25f;
    static constexpr float CAND_SPEED = 90.0f;
    static constexpr float GOAL_PHYSICAL_HALF_WIDTH = 150.0f;
    static constexpr float LEGACY_THREAT_HALF_WIDTH = 225.0f;
    static constexpr float GOAL_TOP_CENTER = 116.0f;
    
    
    
    static constexpr float NEAR_MISS_HALF_WIDTH = 285.0f;
    static constexpr float NEAR_MISS_TOP_CENTER = 175.0f;
    static constexpr float BALL_FLOOR_OFFSET = 4.5f;
    static constexpr float TARGET_HYST_S = 0.12f;
    static constexpr float HEIGHT_COMPENSATION = 55.0f;

    static float Clamp(float value, float lo, float hi) {
        return value < lo ? lo : (value > hi ? hi : value);
    }

    static float GetCvarF(const char* name, float fallback) {
        if (!Interfaces::cvar) return fallback;
        ConVar* cvar = Interfaces::cvar->FindVar(name);
        if (!cvar || cvar == reinterpret_cast<ConVar*>(Interfaces::cvar) ||
            !std::isfinite(cvar->m_fValue))
            return fallback;
        return cvar->m_fValue;
    }

    
    
    static float CommandDelay() {
        const Net::TimingSnapshot timing = Net::GetTiming();
        if (!timing.valid || !std::isfinite(timing.outgoing)) return 0.0f;
        return Clamp(timing.outgoing, 0.0f, 0.25f);
    }

    struct GoalInfo {
        bool valid = false;
        bool penaltyValid = false;
        Vector center = {};
        Vector penMin = {};
        Vector penMax = {};
    };

    static GoalInfo GetOwnGoal() {
        GoalInfo out;
        Radar::Snapshot snapshot;
        if (!Radar::GetSnapshot(snapshot)) return out;
        const Radar::TeamArea* own = nullptr;
        if (snapshot.localTeam == 2) own = &snapshot.home;
        else if (snapshot.localTeam == 3) own = &snapshot.away;
        if (!own || !own->valid || !std::isfinite(own->goalCenter.x) ||
            !std::isfinite(own->goalCenter.y) || !std::isfinite(own->goalCenter.z))
            return out;
        out.center = own->goalCenter;
        out.penMin = own->penMin;
        out.penMax = own->penMax;
        out.valid = true;
        out.penaltyValid = std::isfinite(out.penMin.x) && std::isfinite(out.penMin.y) &&
                           std::isfinite(out.penMax.x) && std::isfinite(out.penMax.y) &&
                           (out.penMin.x != out.penMax.x || out.penMin.y != out.penMax.y);
        return out;
    }

    static void StepBall(Vector& position, Vector& velocity, float& turnRate,
                         float dt, float gravity, float dragRate,
                         float spinDecayRate, bool haveFloor, float floorZ) {
        const Vector oldVelocity = velocity;
        velocity.z -= gravity * dt;
        const float drag = expf(-dragRate * dt);
        velocity.x *= drag;
        velocity.y *= drag;
        velocity.z *= drag;
        if (turnRate != 0.0f) {
            const float angle = turnRate * dt;
            const float c = cosf(angle), s = sinf(angle);
            const float x = velocity.x * c - velocity.y * s;
            const float y = velocity.x * s + velocity.y * c;
            velocity.x = x;
            velocity.y = y;
        }
        turnRate *= expf(-spinDecayRate * dt);
        position.x += (oldVelocity.x + velocity.x) * 0.5f * dt;
        position.y += (oldVelocity.y + velocity.y) * 0.5f * dt;
        position.z += (oldVelocity.z + velocity.z) * 0.5f * dt;

        
        
        
        if (haveFloor && position.z < floorZ) {
            position.z = floorZ;
            if (velocity.z < -80.0f) velocity.z = -velocity.z * 0.32f;
            else if (velocity.z < 0.0f) velocity.z = 0.0f;
        }
    }

    static void AdvanceObservedState(Vector& position, Vector& velocity,
                                     float& turnRate, float delay,
                                     float gravity, float dragRate,
                                     float spinDecayRate, bool haveFloor,
                                     float floorZ) {
        if (!std::isfinite(delay) || delay <= 0.0f) return;
        delay = min(delay, 0.5f);
        while (delay > 0.0001f) {
            const float dt = min(delay, 0.02f);
            StepBall(position, velocity, turnRate, dt, gravity, dragRate,
                     spinDecayRate, haveFloor, floorZ);
            delay -= dt;
        }
    }

    static bool PredictToPlane(const Vector& ballPos, const Vector& ballVel,
                               float turnRate, float planeY, float maxTime,
                               float gravity, float dragRate, float spinDecayRate,
                               bool haveFloor, float floorZ,
                               Vector& outPos, float& outTime) {
        if ((planeY - ballPos.y) * ballVel.y <= 20.0f) return false;
        constexpr float DT = 0.02f;
        Vector position = ballPos;
        Vector velocity = ballVel;
        float curve = turnRate;
        const int steps = static_cast<int>(ceilf(maxTime / DT));
        for (int i = 0; i < steps; ++i) {
            const Vector previous = position;
            StepBall(position, velocity, curve, DT, gravity, dragRate,
                     spinDecayRate, haveFloor, floorZ);
            if ((previous.y - planeY) * (position.y - planeY) <= 0.0f &&
                previous.y != position.y) {
                const float fraction = (planeY - previous.y) /
                                       (position.y - previous.y);
                outPos.x = previous.x + (position.x - previous.x) * fraction;
                outPos.y = planeY;
                outPos.z = previous.z + (position.z - previous.z) * fraction;
                outTime = (static_cast<float>(i) + fraction) * DT;
                return outTime <= maxTime;
            }
        }
        return false;
    }

    enum class Reject : int {
        None = 0, Invalid, Replay, Held, State, Slow, Away,
        MissGoalWide, MissGoalHigh, TooEarly, NoKeeperCross, Count
    };

    struct Cand {
        bool valid = false;
        Vector ballPos = {};
        Vector ipK = {};
        float goalTime = 0.0f;
        float t2i = 0.0f;
        float dx = 0.0f;
        float localFwd = 0.0f;
        float localRight = 0.0f;
        float up = 0.0f;
        float speed = 0.0f;
        float ballDist = 0.0f;
        bool offTarget = false;
        int entIdx = -1;
        BallESP::BallKind kind = BallESP::BallKind::Unknown;
    };

    static Cand Evaluate(const BallESP::MatchBall& ball, const Vector& keeper,
                         const GoalInfo& goal, float gravity, float dragRate,
                         float spinDecayRate, float observedDelay, float yawRad,
                         Reject& rejection) {
        Cand candidate;
        rejection = Reject::Invalid;
        if (!ball.valid) return candidate;
        if (ball.kind == BallESP::BallKind::Replay) {
            rejection = Reject::Replay;
            return candidate;
        }
        if (ball.held) {
            rejection = Reject::Held;
            return candidate;
        }
        if (ball.state != BALL_STATE_NORMAL) {
            rejection = Reject::State;
            return candidate;
        }

        Vector position = ball.pos;
        Vector velocity = ball.vel;
        float curve = ball.turnRate; // medida observada, sin multiplicador manual
        const bool haveFloor = goal.valid;
        const float floorZ = goal.valid ? goal.center.z + BALL_FLOOR_OFFSET : 0.0f;
        AdvanceObservedState(position, velocity, curve, observedDelay,
                             gravity, dragRate, spinDecayRate, haveFloor, floorZ);

        const float speed = sqrtf(velocity.x * velocity.x +
                                  velocity.y * velocity.y +
                                  velocity.z * velocity.z);
        float goalTime = MAX_THREAT_S;
        bool offTarget = false;
        if (goal.valid) {
            Vector goalCross;
            if (!PredictToPlane(position, velocity, curve, goal.center.y,
                                MAX_THREAT_S, gravity, dragRate, spinDecayRate,
                                haveFloor, floorZ, goalCross, goalTime)) {
                rejection = Reject::Away;
                return candidate;
            }
            const float goalOffsetX = fabsf(goalCross.x - goal.center.x);
            const float goalOffsetZ = goalCross.z - goal.center.z;
            const bool missWide = goalOffsetX > GOAL_PHYSICAL_HALF_WIDTH;
            const bool missHigh = goalOffsetZ > GOAL_TOP_CENTER;
            offTarget = missWide || missHigh || goalOffsetZ < -5.0f;

            if (missWide &&
                ((!bHumanize || !bReactToNearMisses)
                     ? goalOffsetX > LEGACY_THREAT_HALF_WIDTH
                     : goalOffsetX > NEAR_MISS_HALF_WIDTH)) {
                rejection = Reject::MissGoalWide;
                return candidate;
            }
            if ((goalOffsetZ < -5.0f || missHigh) &&
                (!bHumanize || !bReactToNearMisses ||
                 goalOffsetZ < -5.0f || goalOffsetZ > NEAR_MISS_TOP_CENTER)) {
                rejection = Reject::MissGoalHigh;
                return candidate;
            }
            
            
            if ((!bHumanize || !bReactToNearMisses) &&
                missWide && goalOffsetX <= LEGACY_THREAT_HALF_WIDTH &&
                !missHigh) {
                offTarget = false;
            }
        } else if (speed < CAND_SPEED) {
            
            
            
            rejection = Reject::Slow;
            return candidate;
        }

        Vector intercept;
        float timeToIntercept = 0.0f;
        const float budget = goal.valid ? min(MAX_THREAT_S, goalTime + 0.05f)
                                        : MAX_THREAT_S;
        if (!PredictToPlane(position, velocity, curve, keeper.y, budget,
                            gravity, dragRate, spinDecayRate, haveFloor, floorZ,
                            intercept, timeToIntercept)) {
            rejection = Reject::NoKeeperCross;
            return candidate;
        }
        if (timeToIntercept > MAX_THREAT_S) {
            rejection = Reject::TooEarly;
            return candidate;
        }

        const float dx = intercept.x - keeper.x;
        const float cf = cosf(yawRad), sf = sinf(yawRad);
        const float bx = position.x - keeper.x;
        const float by = position.y - keeper.y;
        candidate.valid = true;
        candidate.ballPos = position;
        candidate.ipK = intercept;
        candidate.goalTime = goalTime;
        candidate.t2i = timeToIntercept;
        candidate.dx = dx;
        candidate.localFwd = dx * cf;
        candidate.localRight = dx * sf;
        candidate.up = intercept.z - keeper.z;
        candidate.speed = speed;
        candidate.ballDist = sqrtf(bx * bx + by * by);
        candidate.offTarget = offTarget;
        candidate.entIdx = ball.entIdx;
        candidate.kind = ball.kind;
        rejection = Reject::None;
        return candidate;
    }

    static bool BetterThreat(const Cand& candidate, const Cand& current) {
        if (!current.valid) return true;
        if (candidate.t2i + 0.03f < current.t2i) return true;
        if (fabsf(candidate.t2i - current.t2i) <= 0.03f)
            return candidate.kind == BallESP::BallKind::Match &&
                   current.kind != BallESP::BallKind::Match;
        return false;
    }

    struct DivePhysics {
        float duration = 0.66f;
        float horizontalSpeed = 400.0f;
        float sideZStart = -30.0f;
        float sideZEnd = 90.0f;
        float forwardZStart = -20.0f;
        float forwardZEnd = 50.0f;
        float backwardZStart = 25.0f;
        float backwardZEnd = 100.0f;
        float standingReach = 50.0f;
        float feetStart = -15.0f;
        float armsEnd = 105.0f;
    };

    static DivePhysics ReadDivePhysics() {
        DivePhysics p;
        p.duration = max(0.10f, GetCvarF("mp_keeperdive_move_duration", 0.66f));
        p.horizontalSpeed = max(1.0f, GetCvarF("mp_keeperdivespeed_longside", 400.0f));
        p.sideZStart = GetCvarF("sv_ball_keeper_sidedive_zstart", -30.0f);
        p.sideZEnd = GetCvarF("sv_ball_keeper_sidedive_zend", 90.0f);
        p.forwardZStart = GetCvarF("sv_ball_keeper_forwarddive_zstart", -20.0f);
        p.forwardZEnd = GetCvarF("sv_ball_keeper_forwarddive_zend", 50.0f);
        p.backwardZStart = GetCvarF("sv_ball_keeper_backwarddive_zstart", 25.0f);
        p.backwardZEnd = GetCvarF("sv_ball_keeper_backwarddive_zend", 100.0f);
        p.standingReach = GetCvarF("sv_ball_keeper_standing_reach", 50.0f);
        p.feetStart = GetCvarF("sv_ball_bodypos_feet_start", -15.0f);
        p.armsEnd = GetCvarF("sv_ball_bodypos_keeperarms_end", 105.0f);
        return p;
    }

    static float DiveDisplacement(float time, const DivePhysics& p) {
        time = Clamp(time, 0.0f, p.duration);
        return p.horizontalSpeed *
            (time - time * time * time / (3.0f * p.duration * p.duration));
    }

    
    
    
    
    
    static int LateralButtonForCandidate(const Cand& candidate) {
        float side = candidate.localRight;
        
        
        
        if (fabsf(side) < 0.01f) side = candidate.dx;
        if (fabsf(side) < 0.01f) return 0;
        return side >= 0.0f ? IN_MOVERIGHT : IN_MOVELEFT;
    }

    static int LateralButtonForWorldX(float sign, float yawRad) {
        Cand direction;
        direction.dx = sign;
        direction.localFwd = sign * cosf(yawRad);
        direction.localRight = sign * sinf(yawRad);
        return LateralButtonForCandidate(direction);
    }

    struct DivePlan {
        bool valid = false;
        bool central = false;
        bool highJump = false;
        bool axisLat = true;
        int direction = 0;
        float requiredMotion = 0.0f;
        float lead = 0.0f;
        DWORD holdMs = 250;
    };

    static DivePlan BuildDivePlan(const Cand& candidate,
                                  const DivePhysics& physics,
                                  float commandDelay,
                                  bool penaltyEmergency = false,
                                  bool forceDive = false,
                                  int fallbackDiveDirection = 0) {
        DivePlan plan;
        plan.central = fabsf(candidate.dx) <= CENTRAL_HALF && !forceDive;
        plan.holdMs = static_cast<DWORD>(Clamp((candidate.t2i + 0.10f) * 1000.0f,
                                               250.0f,
                                               (physics.duration + 0.10f) * 1000.0f));

        if (plan.central) {
            const float horizontal = sqrtf(candidate.localFwd * candidate.localFwd +
                                           candidate.localRight * candidate.localRight);
            if (horizontal > physics.standingReach) return plan;
            plan.highJump = candidate.up > physics.armsEnd;
            if (candidate.up < physics.feetStart ||
                candidate.up > physics.armsEnd + HEIGHT_COMPENSATION)
                return plan;
            plan.valid = true;
            plan.requiredMotion = plan.highJump ? 0.18f : 0.0f;
        } else {
            plan.direction = LateralButtonForCandidate(candidate);
            if (plan.direction == 0)
                plan.direction = fallbackDiveDirection;
            plan.axisLat = (plan.direction & (IN_MOVELEFT | IN_MOVERIGHT)) != 0;

            float zStart, zEnd;
            if (plan.axisLat) {
                zStart = physics.sideZStart;
                zEnd = physics.sideZEnd;
            } else if (candidate.localFwd >= 0.0f) {
                zStart = physics.forwardZStart;
                zEnd = physics.forwardZEnd;
            } else {
                zStart = physics.backwardZStart;
                zEnd = physics.backwardZEnd;
            }

            const bool heightReachable =
                (candidate.up >= zStart &&
                 candidate.up <= zEnd + HEIGHT_COMPENSATION) || forceDive;
            if (plan.direction != 0 && heightReachable) {
                
                
                const float horizontal = fabsf(candidate.dx);
                const float handReach = physics.standingReach;
                for (float time = 0.0f; time <= physics.duration + 0.001f; time += 0.01f) {
                    if (horizontal <= handReach + DiveDisplacement(time, physics)) {
                        plan.valid = true;
                        plan.requiredMotion = time;
                        break;
                    }
                }
                
                
                if (!plan.valid && (penaltyEmergency || forceDive)) {
                    plan.valid = true;
                    plan.requiredMotion = physics.duration;
                }
                
                
                if (plan.valid && forceDive)
                    plan.requiredMotion = max(plan.requiredMotion, 0.18f);
            }
        }

        if (plan.valid) {
            plan.lead = Clamp(plan.requiredMotion + commandDelay + 0.02f,
                              0.04f, physics.duration + commandDelay + 0.04f);
            if (penaltyEmergency)
                plan.lead = max(plan.lead, 0.70f);
        }
        return plan;
    }

    struct HumanDecision {
        bool valid = false;
        int entIdx = -1;
        bool preferDive = false;
        float reactionDelay = 0.0f;
        float fallbackSide = 1.0f;
    };

    static unsigned MixBits(unsigned value) {
        value ^= value >> 16;
        value *= 0x7FEB352Du;
        value ^= value >> 15;
        value *= 0x846CA68Bu;
        value ^= value >> 16;
        return value;
    }

    static float UnitRandom(unsigned value) {
        return static_cast<float>(MixBits(value) & 0x00FFFFFFu) /
               static_cast<float>(0x01000000u);
    }

    static HumanDecision MakeHumanDecision(const Cand& candidate, DWORD now,
                                           unsigned serial) {
        HumanDecision decision;
        decision.valid = true;
        decision.entIdx = candidate.entIdx;

        unsigned seed = static_cast<unsigned>(now) ^
                        (static_cast<unsigned>(candidate.entIdx + 1) * 0x9E3779B9u) ^
                        (serial * 0x85EBCA6Bu);
        seed ^= static_cast<unsigned>(fabsf(candidate.ballPos.x) * 8.0f);
        seed ^= static_cast<unsigned>(fabsf(candidate.ballPos.y) * 4.0f) << 8;
        seed ^= static_cast<unsigned>(candidate.speed * 2.0f) << 16;

        const float diveChance = Clamp(flDiveFrequency, 0.0f, 100.0f) * 0.01f;
        decision.preferDive = bHumanize && UnitRandom(seed) < diveChance;
        decision.reactionDelay = bHumanize
            ? UnitRandom(seed ^ 0xA511E9B3u) *
              Clamp(flReactionVariationMs, 0.0f, 180.0f) * 0.001f
            : 0.0f;
        decision.fallbackSide =
            UnitRandom(seed ^ 0x63D83595u) < 0.5f ? -1.0f : 1.0f;
        return decision;
    }

    static void MoveLaterallyTowardWorldX(CUserCmd* cmd, float dx, float yawRad,
                                          float speed, bool sprint) {
        if (!cmd || fabsf(dx) < 0.01f || speed <= 0.0f) return;
        Cand direction;
        direction.dx = dx;
        direction.localRight = dx * sinf(yawRad);
        const int lateralButton = LateralButtonForCandidate(direction);
        if (!lateralButton) return;

        cmd->forwardmove = 0.0f;
        cmd->sidemove = lateralButton == IN_MOVERIGHT ? speed : -speed;
        cmd->buttons |= lateralButton;
        if (sprint) cmd->buttons |= IN_SPEED;
    }

    static void SprintToX(CUserCmd* cmd, float dx, float yawRad) {
        if (fabsf(dx) < 8.0f) return;
        MoveLaterallyTowardWorldX(cmd, dx, yawRad,
                                  GetCvarF("mp_sprintspeed", 350.0f), true);
    }

    static bool BallNearOwnPenalty(const Cand& candidate, const GoalInfo& goal) {
        if (!goal.penaltyValid) return candidate.ballDist <= 900.0f;
        const float minX = min(goal.penMin.x, goal.penMax.x) - 140.0f;
        const float maxX = max(goal.penMin.x, goal.penMax.x) + 140.0f;
        const float minY = min(goal.penMin.y, goal.penMax.y) - 180.0f;
        const float maxY = max(goal.penMin.y, goal.penMax.y) + 180.0f;
        return candidate.ballPos.x >= minX && candidate.ballPos.x <= maxX &&
               candidate.ballPos.y >= minY && candidate.ballPos.y <= maxY;
    }

    static void DoAutoPosition(CUserCmd* cmd, const Cand& candidate,
                               const DivePlan& plan, const GoalInfo& goal,
                               float yawRad, float commandDelay) {
        if (!BallNearOwnPenalty(candidate, goal)) return;
        if (fabsf(cmd->forwardmove) > 1.0f || fabsf(cmd->sidemove) > 1.0f) return;
        const float error = candidate.dx;
        if (fabsf(error) < 12.0f) return;

        const float runSpeed = GetCvarF("mp_runspeed", 225.0f);
        const float sprintSpeed = GetCvarF("mp_sprintspeed", 350.0f);
        const float timeBudget = max(0.15f, candidate.t2i - plan.requiredMotion - commandDelay);
        float desiredSpeed = (fabsf(error) - 8.0f) / timeBudget * 1.10f;
        const bool sprint = bSprintReach && desiredSpeed > runSpeed;
        desiredSpeed = Clamp(desiredSpeed, 0.0f, sprint ? sprintSpeed : runSpeed);
        MoveLaterallyTowardWorldX(cmd, error, yawRad, desiredSpeed, sprint);
    }

    static int DesiredSteerDirection(const Cand& candidate, bool axisLat,
                                     int currentDirection) {
        (void)axisLat;
        const float magnitude = fabsf(candidate.dx);
        if (magnitude < 7.0f) return 0;
        if (magnitude < 14.0f) return currentDirection;
        return LateralButtonForCandidate(candidate);
    }

    static int DirectSteerDirection(const Cand& candidate, bool axisLat) {
        (void)axisLat;
        return LateralButtonForCandidate(candidate);
    }

    void Run(CUserCmd* cmd) {
        static DWORD diveUntil = 0;
        static int diveHold = 0;
        static int diveDir = 0;
        static bool diveCentral = false;
        static bool diveAxisLat = true;
        static bool diveHighJump = false;
        static bool diveForced = false;
        static int diveEnt = -1;
        static int steerPendingDir = 0;
        static DWORD steerPendingSince = 0;
        static DWORD lastSteerSwitch = 0;
        static int trackedEnt = -1;
        static int savedEnt = -1;
        static DWORD savedThreatLostSince = 0;
        static DWORD lastLogMs = 0;
        static DWORD penaltyArmedUntil = 0;
        static HumanDecision humanDecision;
        static DWORD humanDecisionLostSince = 0;
        static unsigned humanDecisionSerial = 0;

        auto clearOutput = []() {
            g_interceptValid = false;
            g_interceptReach = false;
            g_recommendValid = false;
            g_targetEntIndex = -1;
            g_threatCount = 0;
        };

        if (!cmd) return;
        if (!bEnabled || (bHoldMode && !(GetAsyncKeyState(iHoldKey) & 0x8000))) {
            diveUntil = 0;
            diveEnt = -1;
            trackedEnt = -1;
            savedEnt = -1;
            savedThreatLostSince = 0;
            penaltyArmedUntil = 0;
            diveForced = false;
            humanDecision = HumanDecision{};
            humanDecisionLostSince = 0;
            steerPendingDir = 0;
            steerPendingSince = 0;
            g_trackedBallCount = 0;
            clearOutput();
            return;
        }

        const DWORD now = GetTickCount();
        const bool diving = now < diveUntil;
        Vector keeper;
        if (!BallESP::GetLocalPlayerOrigin(keeper)) {
            if (now - lastLogMs > 1000) {
                lastLogMs = now;
                LOG_INFO("[diag][gk] blocked: local player origin unavailable\n");
            }
            if (diving) cmd->buttons |= diveHold | diveDir;
            clearOutput();
            return;
        }

        const float gravity = BallESP::GetGravityValue();
        const float dragRate = BallESP::GetLinearDragRateValue();
        const float spinDecay = BallESP::GetSpinDecayRateValue();
        const float observedDelay = BallESP::GetObservedStateDelayValue();
        const float commandDelay = CommandDelay();
        const GoalInfo goal = GetOwnGoal();
        const DivePhysics physics = ReadDivePhysics();
        const float yawRad = cmd->viewangles.y * PI / 180.0f;

        BallESP::MatchBall balls[32];
        const int ballCount = BallESP::GetTrackedBalls(balls, 32);
        g_trackedBallCount = ballCount;
        Cand candidates[32];
        int candidateCount = 0;
        int rejects[static_cast<int>(Reject::Count)] = {};
        Cand fastest, locked, diveTarget;
        bool penaltySetup = false;

        for (int i = 0; i < ballCount; ++i) {
            if (balls[i].valid && balls[i].kind == BallESP::BallKind::Match &&
                balls[i].state == BALL_STATE_PENALTY) {
                penaltySetup = true;
                penaltyArmedUntil = now + 2000;
                break;
            }
        }

        for (int i = 0; i < ballCount; ++i) {
            Reject reason = Reject::Invalid;
            Cand candidate = Evaluate(balls[i], keeper, goal, gravity, dragRate,
                                      spinDecay, observedDelay, yawRad, reason);
            if (!candidate.valid) {
                ++rejects[static_cast<int>(reason)];
                continue;
            }
            candidates[candidateCount++] = candidate;
            if (candidate.entIdx == trackedEnt) locked = candidate;
            if (candidate.entIdx == diveEnt) diveTarget = candidate;
            if (BetterThreat(candidate, fastest)) fastest = candidate;
        }

        g_threatCount = candidateCount;
        Cand best = fastest;
        if (locked.valid && (diving || !fastest.valid ||
                             locked.t2i <= fastest.t2i + TARGET_HYST_S))
            best = locked;
        trackedEnt = best.valid ? best.entIdx : -1;
        g_targetEntIndex = trackedEnt;

        bool savedStillThreat = false;
        for (int i = 0; i < candidateCount; ++i)
            if (candidates[i].entIdx == savedEnt) {
                savedStillThreat = true;
                break;
            }
        if (savedEnt >= 0) {
            if (savedStillThreat) savedThreatLostSince = 0;
            else if (!savedThreatLostSince) savedThreatLostSince = now;
            else if (now - savedThreatLostSince >= REARM_STABLE_MS) {
                savedEnt = -1;
                savedThreatLostSince = 0;
            }
        }

        const bool penaltyEmergency = best.valid && now < penaltyArmedUntil;

        if (best.valid) {
            humanDecisionLostSince = 0;
            if (!humanDecision.valid || humanDecision.entIdx != best.entIdx)
                humanDecision = MakeHumanDecision(best, now, ++humanDecisionSerial);
        } else if (humanDecision.valid) {
            if (!humanDecisionLostSince) humanDecisionLostSince = now;
            else if (now - humanDecisionLostSince >= REARM_STABLE_MS) {
                humanDecision = HumanDecision{};
                humanDecisionLostSince = 0;
            }
        }

        DivePlan bestPlan;
        bool forceDive = false;
        float reactionDelay = 0.0f;
        if (best.valid) {
            const bool centralDive = bHumanize && humanDecision.valid &&
                                     humanDecision.preferDive &&
                                     fabsf(best.dx) <= CENTRAL_HALF;
            forceDive = best.offTarget || centralDive;
            reactionDelay = bHumanize && humanDecision.valid
                ? humanDecision.reactionDelay : 0.0f;
            float fallbackSide = humanDecision.valid
                ? humanDecision.fallbackSide : 1.0f;
            const float shotSide = best.ballPos.x - (best.ipK.x - best.dx);
            if (fabsf(shotSide) > 2.0f)
                fallbackSide = shotSide > 0.0f ? 1.0f : -1.0f;
            const int fallbackDirection =
                LateralButtonForWorldX(fallbackSide, yawRad);
            bestPlan = BuildDivePlan(best, physics, commandDelay,
                                     penaltyEmergency, forceDive,
                                     fallbackDirection);
        }

        if (best.valid) {
            g_interceptPos = best.ipK;
            g_interceptValid = true;
            g_interceptReach = bestPlan.valid;
            if (bShowZone) {
                g_recommendPos = { best.ipK.x, keeper.y, keeper.z };
                g_recommendValid = true;
            } else {
                g_recommendValid = false;
            }
        } else {
            clearOutput();
            g_trackedBallCount = ballCount;
        }

        if (now - lastLogMs > 1000) {
            lastLogMs = now;
            if (best.valid) {
                LOG_INFO("[diag][gk] balls=%d threats=%d target=%d t2i=%.2f dx=%.0f up=%.0f spd=%.0f lead=%.2f react=%.0fms reach=%d penalty=%d central=%d dive=%d out=%d axisLat=%d goal=%d\n",
                          ballCount, candidateCount, best.entIdx, best.t2i,
                          best.dx, best.up, best.speed, bestPlan.lead,
                          reactionDelay * 1000.0f,
                          bestPlan.valid ? 1 : 0, penaltyEmergency ? 1 : 0,
                          bestPlan.central ? 1 : 0,
                          forceDive ? 1 : 0, best.offTarget ? 1 : 0,
                          bestPlan.axisLat ? 1 : 0, goal.valid ? 1 : 0);
            } else {
                LOG_INFO("[diag][gk] balls=%d threats=0 invalid=%d held=%d state=%d slow=%d away=%d wide=%d high=%d cross=%d goal=%d\n",
                          ballCount, rejects[static_cast<int>(Reject::Invalid)],
                          rejects[static_cast<int>(Reject::Held)],
                          rejects[static_cast<int>(Reject::State)],
                          rejects[static_cast<int>(Reject::Slow)],
                          rejects[static_cast<int>(Reject::Away)],
                          rejects[static_cast<int>(Reject::MissGoalWide)],
                          rejects[static_cast<int>(Reject::MissGoalHigh)],
                          rejects[static_cast<int>(Reject::NoKeeperCross)],
                          goal.valid ? 1 : 0);
            }
        }

        
        
        
        if (penaltySetup && !diving && goal.valid &&
            fabsf(cmd->forwardmove) <= 1.0f && fabsf(cmd->sidemove) <= 1.0f) {
            const float centerError = goal.center.x - keeper.x;
            if (fabsf(centerError) > 4.0f) {
                const float runSpeed = GetCvarF("mp_runspeed", 225.0f);
                const float sprintSpeed = GetCvarF("mp_sprintspeed", 350.0f);
                const bool sprint = bSprintReach && fabsf(centerError) > 70.0f;
                MoveLaterallyTowardWorldX(cmd, centerError, yawRad,
                                          sprint ? sprintSpeed : runSpeed, sprint);
            }
        }

        if (diving) {
            cmd->buttons |= IN_ATTACK | (diveHold & (IN_JUMP | IN_DUCK));
            if (diveCentral) {
                if (diveHighJump) cmd->buttons |= IN_JUMP;
                if (bSprintReach && diveTarget.valid)
                    SprintToX(cmd, diveTarget.dx, yawRad);
            } else if (diveTarget.valid) {
                
                
                
                if (diveForced && fabsf(diveTarget.dx) < 14.0f) {
                    steerPendingDir = diveDir;
                    steerPendingSince = 0;
                } else if (iSteeringMode == 0) {
                    
                    
                    diveDir = DirectSteerDirection(diveTarget, diveAxisLat);
                    steerPendingDir = diveDir;
                    steerPendingSince = 0;
                } else {
                    const int desired = DesiredSteerDirection(diveTarget, diveAxisLat, diveDir);
                    if (desired != diveDir) {
                        if (steerPendingDir != desired) {
                            steerPendingDir = desired;
                            steerPendingSince = now;
                        } else {
                            const DWORD confirmation = desired == 0 ? STEER_STOP_MS : STEER_CONFIRM_MS;
                            if (now - steerPendingSince >= confirmation &&
                                now - lastSteerSwitch >= STEER_COOLDOWN_MS) {
                                diveDir = desired;
                                lastSteerSwitch = now;
                                steerPendingSince = 0;
                            }
                        }
                    } else {
                        steerPendingDir = diveDir;
                        steerPendingSince = 0;
                    }
                }
                cmd->buttons |= diveDir;
            } else {
                cmd->buttons |= diveDir;
            }
            return;
        }

        if (!best.valid) return;
        const bool armed = savedEnt != best.entIdx;
        const bool central = bestPlan.central;

        if (central && bSprintReach && best.t2i < 0.70f)
            SprintToX(cmd, best.dx, yawRad);

        const float humanLead = max(0.02f, bestPlan.lead - reactionDelay);
        const bool willFire = armed && bestPlan.valid && best.t2i <= humanLead;
        if (bAutoPosition && !willFire && !central)
            DoAutoPosition(cmd, best, bestPlan, goal, yawRad, commandDelay);
        if (!willFire) return;

        int hold = IN_ATTACK;
        int direction = 0;
        if (central) {
            if (bestPlan.highJump) hold |= IN_JUMP;
            if (bSprintReach) SprintToX(cmd, best.dx, yawRad);
        } else {
            hold |= bestPlan.axisLat ? IN_JUMP : IN_DUCK;
            direction = bestPlan.direction;
        }

        diveHold = hold;
        diveDir = direction;
        diveCentral = central;
        diveAxisLat = bestPlan.axisLat;
        diveHighJump = bestPlan.highJump;
        diveForced = forceDive;
        diveEnt = best.entIdx;
        steerPendingDir = direction;
        steerPendingSince = 0;
        lastSteerSwitch = now;
        diveUntil = now + bestPlan.holdMs;
        savedEnt = best.entIdx;
        savedThreatLostSince = 0;
        cmd->buttons |= hold | direction;
        LOG_INFO("gk: SAVE ent=%d central=%d axisLat=%d dive=%d out=%d 0x%X dx=%.0f up=%.0f spd=%.0f t2i=%.2f lead=%.2f react=%.0fms hold=%lu\n",
                 best.entIdx, central ? 1 : 0, bestPlan.axisLat ? 1 : 0,
                 forceDive ? 1 : 0, best.offTarget ? 1 : 0,
                 hold | direction, best.dx, best.up, best.speed,
                 best.t2i, humanLead, reactionDelay * 1000.0f,
                 static_cast<unsigned long>(bestPlan.holdMs));
    }
}
