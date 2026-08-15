#include "features/auto_defense.hpp"
#include "features/auto_pass.hpp"
#include "features/ball_esp.hpp"
#include "features/engine_client.hpp"
#include "features/radar.hpp"
#include "interfaces/interfaces.hpp"
#include "utils/logger.hpp"

#include <Windows.h>
#include <atomic>
#include <cmath>

// Source button bits.
#define IN_ATTACK    (1 << 0)
#define IN_FORWARD   (1 << 3)
#define IN_BACK      (1 << 4)
#define IN_MOVELEFT  (1 << 9)
#define IN_MOVERIGHT (1 << 10)
#define IN_ATTACK2   (1 << 11)
#define IN_SPEED     (1 << 17)

#define BALL_STATE_NORMAL 2

namespace AutoDefense {
    static constexpr float PI = 3.14159265358979323846f;

    struct Inject {
        bool active = false;
        bool setMove = false;
        Vector worldDirection = {};
        float moveSpeed = 0.0f;
        bool sprint = false;
        bool press = false;
        bool setView = false;
        float viewYaw = 0.0f;
    };

    struct Intercept {
        bool valid = false;
        Vector point = {};
        float time = 0.0f;
        float ourEta = 99.0f;
        float opponentEta = 99.0f;
    };

    static std::atomic<bool> g_ownsInput{ false };
    static Inject g_inject = {};

    static int g_trackedAttacker = -1;
    static int g_lastControllerEnt = -1;
    static int g_lastControllerTeam = 0;
    static ULONGLONG g_lastControllerMs = 0;
    static ULONGLONG g_engagedUntilMs = 0;
    static ULONGLONG g_challengeUntilMs = 0;
    static ULONGLONG g_passUntilMs = 0;
    static ULONGLONG g_secondActionUntilMs = 0;
    static ULONGLONG g_recoverUntilMs = 0;
    static ULONGLONG g_phaseSinceMs = 0;
    static ULONGLONG g_lastDecisionMs = 0;

    static Vector g_previousAttackerVelocity = {};
    static Vector g_previousAttackerPosition = {};
    static bool g_haveAttackerPosition = false;
    static float g_maneuver = 0.0f;
    static float g_separationRate = 0.0f;

    static bool g_haveGuard = false;
    static float g_guardRadius = 0.0f;
    static Vector g_guardDirection = {};

    static float Clamp(float value, float lo, float hi) {
        return value < lo ? lo : (value > hi ? hi : value);
    }

    static float MinF(float a, float b) { return a < b ? a : b; }
    static float MaxF(float a, float b) { return a > b ? a : b; }

    static float Length2D(const Vector& value) {
        return sqrtf(value.x * value.x + value.y * value.y);
    }

    static float Distance2D(const Vector& a, const Vector& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        return sqrtf(dx * dx + dy * dy);
    }

    static float Dot2D(const Vector& a, const Vector& b) {
        return a.x * b.x + a.y * b.y;
    }

    static Vector Normalize2D(const Vector& value, const Vector& fallback = { 0.0f, 1.0f, 0.0f }) {
        const float length = Length2D(value);
        if (length < 0.001f || !_finite(length)) return fallback;
        return { value.x / length, value.y / length, 0.0f };
    }

    static float GetCvarF(const char* name, float fallback) {
        if (!Interfaces::cvar) return fallback;
        ConVar* cvar = Interfaces::cvar->FindVar(name);
        if (cvar && cvar != reinterpret_cast<ConVar*>(Interfaces::cvar))
            return cvar->m_fValue;
        return fallback;
    }

    static bool GetPlayerVelocity(int entIdx, Vector& out) {
        out = {};
        if (!Interfaces::entityList || entIdx < 0) return false;
        void* entity = Interfaces::entityList->GetClientEntity(entIdx);
        return entity && BallESP::GetEntityVelocity(entity, out);
    }

    static float AngleDiff(float target, float current) {
        float difference = target - current;
        while (difference > 180.0f) difference -= 360.0f;
        while (difference < -180.0f) difference += 360.0f;
        return difference;
    }

    static float YawTo(const Vector& from, const Vector& to) {
        return atan2f(to.y - from.y, to.x - from.x) * 180.0f / PI;
    }

    static int WriteWorldMove(CUserCmd* cmd, const Vector& direction,
                              float yawDegrees, float speed, bool sprint) {
        const float yaw = yawDegrees * PI / 180.0f;
        const float c = cosf(yaw);
        const float s = sinf(yaw);
        const float forward = (direction.x * c + direction.y * s) * speed;
        const float side = (direction.x * s - direction.y * c) * speed;

        cmd->forwardmove = forward;
        cmd->sidemove = side;
        cmd->buttons &= ~(IN_FORWARD | IN_BACK | IN_MOVELEFT | IN_MOVERIGHT | IN_SPEED);
        int buttons = 0;
        if (forward > 1.0f) buttons |= IN_FORWARD;
        else if (forward < -1.0f) buttons |= IN_BACK;
        if (side > 1.0f) buttons |= IN_MOVERIGHT;
        else if (side < -1.0f) buttons |= IN_MOVELEFT;
        if (sprint) buttons |= IN_SPEED;
        cmd->buttons |= buttons;
        return buttons;
    }

    static void SetPhase(Phase phase, ULONGLONG now) {
        if (g_phase == phase) return;
        g_phase = phase;
        g_phaseSinceMs = now;
    }

    const char* GetPhaseName() {
        switch (g_phase) {
            case Phase::CloseDown:     return "close down";
            case Phase::Contain:       return "contain";
            case Phase::Challenge:     return "challenge";
            case Phase::InterceptPass: return "intercept pass";
            case Phase::Recover:       return "recover";
            default:                   return "idle";
        }
    }

    static void ClearDuelGeometry() {
        g_trackedAttacker = -1;
        g_engagedUntilMs = 0;
        g_challengeUntilMs = 0;
        g_maneuver = 0.0f;
        g_separationRate = 0.0f;
        g_previousAttackerVelocity = {};
        g_previousAttackerPosition = {};
        g_haveAttackerPosition = false;
        g_haveGuard = false;
        g_guardRadius = 0.0f;
        g_guardDirection = {};
    }

    static void StopCommand() {
        g_inject.active = false;
        g_inject.setMove = false;
        g_inject.press = false;
        g_inject.setView = false;
        g_ownsInput.store(false, std::memory_order_release);
        g_opportunity = false;
        g_moveSpeed = 0.0f;
        g_targetError = 0.0f;
        g_retreating = false;
        g_manualBlend = false;
    }

    static void HardIdle() {
        StopCommand();
        g_active = false;
        g_targetEntIdx = -1;
        SetPhase(Phase::Idle, GetTickCount64());
        ClearDuelGeometry();
        g_lastControllerEnt = -1;
        g_lastControllerTeam = 0;
        g_lastControllerMs = 0;
        g_secondActionUntilMs = 0;
        g_passUntilMs = 0;
        g_recoverUntilMs = 0;
        g_lastDecisionMs = 0;
    }

    static void AdvanceBall2D(Vector& position, Vector& velocity, float& turnRate,
                              float seconds, float dragRate, float spinDecayRate) {
        float remaining = seconds;
        while (remaining > 0.0001f) {
            const float dt = MinF(remaining, 0.02f);
            const Vector oldVelocity = velocity;
            if (fabsf(turnRate) > 0.0001f) {
                const float angle = turnRate * dt;
                const float c = cosf(angle);
                const float s = sinf(angle);
                const float x = velocity.x * c - velocity.y * s;
                const float y = velocity.x * s + velocity.y * c;
                velocity.x = x;
                velocity.y = y;
            }
            const float damping = expf(-MaxF(0.0f, dragRate) * dt);
            velocity.x *= damping;
            velocity.y *= damping;
            position.x += (oldVelocity.x + velocity.x) * (0.5f * dt);
            position.y += (oldVelocity.y + velocity.y) * (0.5f * dt);
            turnRate *= expf(-MaxF(0.0f, spinDecayRate) * dt);
            remaining -= dt;
        }
    }

    static float ClosestOpponentEta(const Radar::Snapshot& radar, int opponentTeam,
                                    const Vector& point, float sprintSpeed,
                                    float reach) {
        float best = 99.0f;
        for (int i = 0; i < radar.playerCount; ++i) {
            const Radar::Player& player = radar.players[i];
            if (player.team != opponentTeam) continue;
            const float eta = MaxF(0.0f, Distance2D(player.pos, point) - reach) /
                              MaxF(100.0f, sprintSpeed);
            if (eta < best) best = eta;
        }
        return best;
    }

    static Intercept FindInterception(const BallESP::MatchBall& ball,
                                      const Radar::Snapshot& radar,
                                      const Radar::Player& local,
                                      int opponentTeam,
                                      float maxTime, float zoneRadius,
                                      float raceTolerance) {
        Intercept result = {};
        Vector localVelocity = {};
        GetPlayerVelocity(local.entIdx, localVelocity);
        const float localSpeed = Clamp(Length2D(localVelocity), 0.0f, 450.0f);
        const float sprintSpeed = GetCvarF("mp_sprintspeed", 350.0f);
        const float reach = GetCvarF("sv_ball_standing_reach", 35.0f);
        const float dragRate = BallESP::GetLinearDragRateValue();
        const float spinDecayRate = BallESP::GetSpinDecayRateValue();

        Vector point = ball.pos;
        Vector velocity = ball.vel;
        float turnRate = ball.turnRate;
        const float observationDelay = Clamp(BallESP::GetObservedStateDelayValue(), 0.0f, 0.16f);
        AdvanceBall2D(point, velocity, turnRate, observationDelay, dragRate, spinDecayRate);

        float elapsed = 0.0f;
        while (elapsed < maxTime) {
            const float dt = MinF(0.04f, maxTime - elapsed);
            AdvanceBall2D(point, velocity, turnRate, dt, dragRate, spinDecayRate);
            elapsed += dt;

            const float distance = Distance2D(local.pos, point);
            if (distance > zoneRadius) continue;

            const Vector toward = Normalize2D({ point.x - local.pos.x,
                                                point.y - local.pos.y, 0.0f });
            const float carriedMomentum = MaxF(0.0f, Dot2D(localVelocity, toward)) *
                                          MinF(elapsed, 0.22f) * 0.35f;
            const float accelerationFactor = 0.72f + 0.18f * Clamp(elapsed / 0.50f, 0.0f, 1.0f);
            const float movementTime = MaxF(0.0f, elapsed - 0.055f);
            const float reachable = reach + carriedMomentum +
                                    sprintSpeed * movementTime * accelerationFactor;
            if (distance > reachable) continue;

            const float ourEta = MaxF(0.0f, distance - reach) /
                                 MaxF(100.0f, sprintSpeed + localSpeed * 0.20f);
            const float opponentEta = ClosestOpponentEta(
                radar, opponentTeam, point, sprintSpeed, reach);
            if (ourEta > opponentEta + raceTolerance) continue;

            result.valid = true;
            result.point = point;
            result.point.z = ball.pos.z;
            result.time = elapsed;
            result.ourEta = ourEta;
            result.opponentEta = opponentEta;
            return result;
        }
        return result;
    }

    static const Radar::Player* FindByEnt(const Radar::Snapshot& radar, int entIdx) {
        if (entIdx < 0) return nullptr;
        for (int i = 0; i < radar.playerCount; ++i)
            if (radar.players[i].entIdx == entIdx) return &radar.players[i];
        return nullptr;
    }

    static const Radar::Player* NearestPlayerToPoint(const Radar::Snapshot& radar,
                                                      int team, const Vector& point,
                                                      float& distanceOut) {
        const Radar::Player* best = nullptr;
        distanceOut = 1.0e18f;
        for (int i = 0; i < radar.playerCount; ++i) {
            const Radar::Player& player = radar.players[i];
            if (player.team != team) continue;
            const float distance = Distance2D(player.pos, point);
            if (distance < distanceOut) {
                distanceOut = distance;
                best = &player;
            }
        }
        return best;
    }

    static void UpdateMotionSignals(int attackerEnt, const Vector& attackerVelocity,
                                    const BallESP::MatchBall& ball,
                                    const Radar::Player& attacker, float dt) {
        if (attackerEnt != g_trackedAttacker) {
            g_previousAttackerVelocity = attackerVelocity;
            g_maneuver = 0.0f;
            g_separationRate = 0.0f;
            g_haveGuard = false;
            return;
        }

        const Vector velocityDelta = {
            attackerVelocity.x - g_previousAttackerVelocity.x,
            attackerVelocity.y - g_previousAttackerVelocity.y, 0.0f
        };
        const float impulse = Clamp(Length2D(velocityDelta) / 150.0f, 0.0f, 1.0f);
        const float decay = expf(-dt / 0.28f);
        g_maneuver = MaxF(impulse, g_maneuver * decay);
        g_previousAttackerVelocity = attackerVelocity;

        const Vector separation = { ball.pos.x - attacker.pos.x,
                                    ball.pos.y - attacker.pos.y, 0.0f };
        const Vector separationDir = Normalize2D(separation, {});
        const Vector relativeVelocity = { ball.vel.x - attackerVelocity.x,
                                          ball.vel.y - attackerVelocity.y, 0.0f };
        const float rawRate = Dot2D(relativeVelocity, separationDir);
        const float alpha = Clamp(dt * 11.0f, 0.08f, 0.45f);
        g_separationRate += (rawRate - g_separationRate) * alpha;
    }

    static Vector ResolveAttackerVelocity(const Radar::Player& attacker, float dt,
                                          bool attackerChanged) {
        Vector entityVelocity = {};
        const bool haveEntityVelocity = GetPlayerVelocity(attacker.entIdx, entityVelocity) &&
                                        _finite(entityVelocity.x) && _finite(entityVelocity.y) &&
                                        Length2D(entityVelocity) < 900.0f;
        if (attackerChanged) g_haveAttackerPosition = false;

        Vector measuredVelocity = {};
        bool haveMeasuredVelocity = false;
        if (g_haveAttackerPosition && dt > 0.001f) {
            measuredVelocity.x = (attacker.pos.x - g_previousAttackerPosition.x) / dt;
            measuredVelocity.y = (attacker.pos.y - g_previousAttackerPosition.y) / dt;
            haveMeasuredVelocity = _finite(measuredVelocity.x) &&
                                   _finite(measuredVelocity.y) &&
                                   Length2D(measuredVelocity) < 900.0f;
        }
        g_previousAttackerPosition = attacker.pos;
        g_haveAttackerPosition = true;

        if (haveMeasuredVelocity && haveEntityVelocity) {
            // Position delta reacts immediately; EstimateAbsVelocity damps noise.
            return {
                measuredVelocity.x * 0.62f + entityVelocity.x * 0.38f,
                measuredVelocity.y * 0.62f + entityVelocity.y * 0.38f,
                0.0f
            };
        }
        if (haveMeasuredVelocity) return measuredVelocity;
        if (haveEntityVelocity) return entityVelocity;
        return {};
    }

    static void StageCommand(CUserCmd* cmd, const Radar::Player& local,
                             const Vector& target, bool allowSprint,
                             bool forceSprint, bool press,
                             const Vector& lookTarget,
                             const Vector& feedForward = {}) {
        const Vector error = { target.x - local.pos.x, target.y - local.pos.y, 0.0f };
        const float distance = Length2D(error);
        g_targetError = distance;
        const float deadband = (g_phase == Phase::Contain) ? 2.0f : 3.0f;
        const float runSpeed = GetCvarF("mp_runspeed", 225.0f);
        const float sprintSpeed = GetCvarF("mp_sprintspeed", 350.0f);

        g_inject = {};
        Vector desiredVelocity = feedForward;
        if (distance > deadband) {
            const float responseTime = g_phase == Phase::Contain ? 0.075f :
                                       (g_phase == Phase::CloseDown ? 0.065f : 0.055f);
            const float correctionSpeed = Clamp(
                (distance - deadband) / responseTime, 0.0f, sprintSpeed);
            const Vector correctionDirection = Normalize2D(error);
            desiredVelocity.x += correctionDirection.x * correctionSpeed;
            desiredVelocity.y += correctionDirection.y * correctionSpeed;
        }

        const float desiredSpeed = Length2D(desiredVelocity);
        if (desiredSpeed > 5.0f) {
            const float feedSpeed = Length2D(feedForward);
            const bool enoughRoom = distance > (forceSprint ? 36.0f : 72.0f) ||
                                    feedSpeed > runSpeed * 0.80f;
            const bool sprint = allowSprint && enoughRoom &&
                                desiredSpeed > runSpeed * 0.82f;
            const float speed = MinF(desiredSpeed, sprint ? sprintSpeed : runSpeed);
            g_moveSpeed = speed;
            g_inject.setMove = true;
            g_inject.worldDirection = Normalize2D(desiredVelocity);
            g_inject.moveSpeed = speed;
            g_inject.sprint = sprint;
        }

        g_inject.press = press;
        if (press) cmd->buttons |= IN_ATTACK;

        g_inject.setView = iCameraMode == 1;
        if (g_inject.setView)
            g_inject.viewYaw = YawTo(local.pos, lookTarget);

        g_inject.active = g_inject.setMove || g_inject.press || g_inject.setView;
        g_ownsInput.store(g_inject.active, std::memory_order_release);
    }

    bool OwnsInput() {
        return g_ownsInput.load(std::memory_order_acquire);
    }

    void FinalizeCommand(CUserCmd* cmd) {
        if (!cmd || !g_inject.active) return;

        const float sampledYaw = cmd->viewangles.y;
        float sampledForward = cmd->forwardmove;
        float sampledSide = cmd->sidemove;
        const int sampledButtons = cmd->buttons;
        if (fabsf(sampledForward) <= 1.0f && fabsf(sampledSide) <= 1.0f) {
            const bool sampledSprint = (sampledButtons & IN_SPEED) != 0;
            const float sampledSpeed = sampledSprint
                ? GetCvarF("mp_sprintspeed", 350.0f)
                : GetCvarF("mp_runspeed", 225.0f);
            if (sampledButtons & IN_FORWARD) sampledForward += sampledSpeed;
            if (sampledButtons & IN_BACK) sampledForward -= sampledSpeed;
            if (sampledButtons & IN_MOVERIGHT) sampledSide += sampledSpeed;
            if (sampledButtons & IN_MOVELEFT) sampledSide -= sampledSpeed;
        }
        if (g_inject.setView) {
            const float difference = AngleDiff(g_inject.viewYaw, cmd->viewangles.y);
            const float nextYaw = cmd->viewangles.y + Clamp(difference, -8.5f, 8.5f);
            cmd->viewangles.y = nextYaw;
            Engine::SetViewAngles(cmd->viewangles.x, nextYaw, cmd->viewangles.z);
        }
        if (g_inject.setMove) {
            const float sampledYawRad = sampledYaw * PI / 180.0f;
            const float c = cosf(sampledYawRad);
            const float s = sinf(sampledYawRad);
            Vector manualWorld = {
                sampledForward * c + sampledSide * s,
                sampledForward * s - sampledSide * c,
                0.0f
            };
            const float manualSpeed = Length2D(manualWorld);
            Vector assistWorld = {
                g_inject.worldDirection.x * g_inject.moveSpeed,
                g_inject.worldDirection.y * g_inject.moveSpeed,
                0.0f
            };
            Vector combined = assistWorld;
            g_manualBlend = manualSpeed > 5.0f;
            if (g_manualBlend) {
                const Vector manualDirection = Normalize2D(manualWorld);
                const Vector assistDirection = Normalize2D(assistWorld);
                const float agreement = Dot2D(manualDirection, assistDirection);
                // Manual input always wins if it explicitly opposes the assist.
                const float assistWeight = agreement < -0.20f ? 0.0f :
                                           (agreement < 0.30f ? 0.42f : 0.65f);
                combined.x = manualWorld.x + assistWorld.x * assistWeight;
                combined.y = manualWorld.y + assistWorld.y * assistWeight;
            }

            const bool sprint = g_inject.sprint || (cmd->buttons & IN_SPEED) != 0;
            const float maxSpeed = sprint
                ? GetCvarF("mp_sprintspeed", 350.0f)
                : GetCvarF("mp_runspeed", 225.0f);
            float combinedSpeed = Length2D(combined);
            if (combinedSpeed > maxSpeed) combinedSpeed = maxSpeed;
            if (combinedSpeed > 1.0f) {
                WriteWorldMove(cmd, Normalize2D(combined), cmd->viewangles.y,
                               combinedSpeed, sprint);
                g_moveSpeed = combinedSpeed;
            }
        }
        if (g_inject.press) cmd->buttons |= IN_ATTACK;
        g_inject.active = false;
    }

    void Run(CUserCmd* cmd) {
        g_inject.active = false;
        if (!cmd || !bEnabled) {
            HardIdle();
            return;
        }
        if (bHoldMode && (iHoldKey == 0 || !(GetAsyncKeyState(iHoldKey) & 0x8000))) {
            HardIdle();
            return;
        }

        g_active = true;
        g_opportunity = false;
        StopCommand();
        if (AutoPass::OwnsInput() || (cmd->buttons & IN_ATTACK2)) return;

        Radar::Snapshot radar = {};
        if (!Radar::GetSnapshot(radar)) return;
        const Radar::Player* local = nullptr;
        for (int i = 0; i < radar.playerCount; ++i) {
            if (radar.players[i].local) {
                local = &radar.players[i];
                break;
            }
        }
        if (!local || (local->team != 2 && local->team != 3)) return;

        const BallESP::MatchBall ball = BallESP::GetMatchBall();
        if (!ball.valid || ball.held ||
            (ball.state != BALL_STATE_NORMAL && ball.state != 0)) return;

        const ULONGLONG now = GetTickCount64();
        const float dt = g_lastDecisionMs
            ? Clamp(static_cast<float>(now - g_lastDecisionMs) * 0.001f, 0.005f, 0.050f)
            : 0.016f;
        g_lastDecisionMs = now;

        const int opponentTeam = local->team == 2 ? 3 : 2;
        const Radar::TeamArea& ownArea = local->team == 2 ? radar.home : radar.away;
        if (!ownArea.valid) return;
        const Vector ownGoal = ownArea.goalCenter;

        float nearestOwnBall = 1.0e18f;
        float nearestOpponentBall = 1.0e18f;
        const Radar::Player* nearestOwn = NearestPlayerToPoint(
            radar, local->team, ball.pos, nearestOwnBall);
        const Radar::Player* nearestOpponent = NearestPlayerToPoint(
            radar, opponentTeam, ball.pos, nearestOpponentBall);

        const float reach = GetCvarF("sv_ball_standing_reach", 35.0f);
        Vector nearestOwnVelocity = {};
        Vector nearestOpponentVelocity = {};
        if (nearestOwn) GetPlayerVelocity(nearestOwn->entIdx, nearestOwnVelocity);
        if (nearestOpponent)
            GetPlayerVelocity(nearestOpponent->entIdx, nearestOpponentVelocity);
        const float ownRelativeSpeed = nearestOwn
            ? Length2D({ ball.vel.x - nearestOwnVelocity.x,
                         ball.vel.y - nearestOwnVelocity.y, 0.0f })
            : 9999.0f;
        const float opponentRelativeSpeed = nearestOpponent
            ? Length2D({ ball.vel.x - nearestOpponentVelocity.x,
                         ball.vel.y - nearestOpponentVelocity.y, 0.0f })
            : 9999.0f;
        const bool stableOwnControl = nearestOwn && nearestOwnBall <= reach + 24.0f &&
            (nearestOwnBall <= reach + 6.0f || ownRelativeSpeed < 190.0f);
        const bool stableOpponentControl = nearestOpponent &&
            nearestOpponentBall <= reach + 26.0f &&
            (nearestOpponentBall <= reach + 6.0f || opponentRelativeSpeed < 190.0f);
        const bool ourTeamControls = stableOwnControl &&
                                     nearestOwnBall <= reach + 14.0f &&
                                     nearestOwnBall + 14.0f < nearestOpponentBall;

        // Controller history is the pass detector. Normal dribbling has no stable
        // EHANDLE, so proximity is combined with relative velocity.
        const Radar::Player* controller = nullptr;
        float controllerDistance = 1.0e18f;
        for (int i = 0; i < radar.playerCount; ++i) {
            const Radar::Player& player = radar.players[i];
            if (!player.possession) continue;
            const float distance = Distance2D(player.pos, ball.pos);
            if (distance < controllerDistance) {
                controller = &player;
                controllerDistance = distance;
            }
        }
        if (!controller) {
            if (nearestOwnBall < nearestOpponentBall && nearestOwnBall <= 68.0f) {
                controller = nearestOwn;
                controllerDistance = nearestOwnBall;
            } else if (nearestOpponent && nearestOpponentBall <= 68.0f) {
                controller = nearestOpponent;
                controllerDistance = nearestOpponentBall;
            }
        }
        bool controllerStable = false;
        if (controller && controllerDistance <= 76.0f) {
            Vector controllerVelocity = {};
            GetPlayerVelocity(controller->entIdx, controllerVelocity);
            const Vector relative = { ball.vel.x - controllerVelocity.x,
                                      ball.vel.y - controllerVelocity.y, 0.0f };
            controllerStable = controllerDistance <= reach + 6.0f ||
                               Length2D(relative) < 190.0f;
            if (controllerStable) {
                g_lastControllerEnt = controller->entIdx;
                g_lastControllerTeam = controller->team;
                g_lastControllerMs = now;
            }
        }

        if (ourTeamControls) {
            g_passUntilMs = 0;
            if (g_phase == Phase::Challenge || g_phase == Phase::InterceptPass ||
                now < g_secondActionUntilMs) {
                if (g_phase != Phase::Recover) {
                    SetPhase(Phase::Recover, now);
                    g_recoverUntilMs = now + 240;
                }
            } else if (now >= g_recoverUntilMs) {
                SetPhase(Phase::Idle, now);
            }
            g_targetEntIdx = -1;
            ClearDuelGeometry();
            return;
        }

        float groundZ = local->pos.z;
        BallESP::GetFieldGround(groundZ);
        const bool groundPlayable = ball.pos.z <= groundZ + 68.0f &&
                                    fabsf(ball.vel.z) < 155.0f;
        const float ballSpeed = Length2D(ball.vel);

        // A pass is handled only when it came from the opponent, is detached
        // from every opponent and its reachable trajectory enters our local zone.
        const bool recentOpponentTouch = g_lastControllerTeam == opponentTeam &&
                                         now - g_lastControllerMs <= 850;
        const bool detachedPass = !stableOpponentControl &&
            (nearestOpponentBall > reach + 9.0f || opponentRelativeSpeed > 250.0f);
        const bool passCandidate = recentOpponentTouch && detachedPass &&
                                   groundPlayable && ballSpeed > 165.0f;
        const float passTolerance = -0.01f + 0.08f * Clamp(flAggressiveness, 0.0f, 1.0f);
        Intercept passIntercept = {};
        if (passCandidate) {
            passIntercept = FindInterception(ball, radar, *local, opponentTeam,
                                             1.10f, 285.0f, passTolerance);
        }
        if (!passIntercept.valid && g_phase == Phase::InterceptPass &&
            now < g_passUntilMs && !stableOpponentControl && groundPlayable &&
            ballSpeed > 120.0f) {
            passIntercept = FindInterception(ball, radar, *local, opponentTeam,
                                             0.60f, 285.0f, passTolerance + 0.03f);
        }

        if (passIntercept.valid) {
            g_passUntilMs = now + 180;
            SetPhase(Phase::InterceptPass, now);
            const Radar::Player* receiver = nullptr;
            float receiverDistance = 0.0f;
            receiver = NearestPlayerToPoint(radar, opponentTeam,
                                            passIntercept.point, receiverDistance);
            g_targetEntIdx = receiver ? receiver->entIdx : g_lastControllerEnt;
            g_opportunity = true;
            const float localBallDistance = Distance2D(local->pos, ball.pos);
            const bool press = localBallDistance <= reach + 9.0f;
            if (press) g_secondActionUntilMs = now + 430;
            StageCommand(cmd, *local, passIntercept.point, true, true, press, ball.pos);
            return;
        }
        if (stableOpponentControl) g_passUntilMs = 0;

        // Select only the nearby carrier. A remote off-ball run never owns input.
        const Radar::Player* attacker = nearestOpponent;
        float attackerBallDistance = nearestOpponentBall;
        const Radar::Player* tracked = FindByEnt(radar, g_trackedAttacker);
        if (tracked) {
            const float trackedBallDistance = Distance2D(tracked->pos, ball.pos);
            const float trackedLocalDistance = Distance2D(tracked->pos, local->pos);
            if (trackedBallDistance <= attackerBallDistance + 30.0f &&
                trackedBallDistance <= 145.0f && trackedLocalDistance <= 690.0f) {
                attacker = tracked;
                attackerBallDistance = trackedBallDistance;
            }
        }

        const float aggro = Clamp(flAggressiveness, 0.0f, 1.0f);
        const float engageRange = 460.0f + 190.0f * aggro;
        const bool carrierPlausible = attacker && attackerBallDistance <= 145.0f;
        const bool duelNearby = carrierPlausible &&
            (Distance2D(local->pos, attacker->pos) <= engageRange ||
             Distance2D(local->pos, ball.pos) <= engageRange);
        if (duelNearby) {
            g_engagedUntilMs = now + 300;
        } else if (!(attacker && now < g_engagedUntilMs &&
                     attackerBallDistance <= 160.0f)) {
            if (now < g_secondActionUntilMs && groundPlayable &&
                Distance2D(local->pos, ball.pos) <= 235.0f) {
                Intercept rebound = FindInterception(ball, radar, *local, opponentTeam,
                                                     0.55f, 235.0f, 0.04f);
                if (rebound.valid) {
                    SetPhase(Phase::Challenge, now);
                    g_opportunity = true;
                    const bool press = Distance2D(local->pos, ball.pos) <= reach + 9.0f;
                    if (press) g_secondActionUntilMs = now + 430;
                    StageCommand(cmd, *local, rebound.point, true, true, press, ball.pos);
                    return;
                }
            }
            if (g_phase == Phase::Recover && now < g_recoverUntilMs) return;
            SetPhase(Phase::Idle, now);
            g_targetEntIdx = -1;
            ClearDuelGeometry();
            return;
        }

        if (!attacker) return;
        const bool attackerChanged = attacker->entIdx != g_trackedAttacker;
        const Vector attackerVelocity = ResolveAttackerVelocity(*attacker, dt, attackerChanged);
        UpdateMotionSignals(attacker->entIdx, attackerVelocity, ball, *attacker, dt);
        if (attackerChanged) {
            g_trackedAttacker = attacker->entIdx;
            g_previousAttackerVelocity = attackerVelocity;
        }
        g_targetEntIdx = attacker->entIdx;

        const Vector goalFromAttacker = Normalize2D({ ownGoal.x - attacker->pos.x,
                                                      ownGoal.y - attacker->pos.y, 0.0f });
        const Vector outwardFromGoal = { -goalFromAttacker.x, -goalFromAttacker.y, 0.0f };
        Vector threatVelocity = attackerVelocity;
        if (attackerBallDistance <= 96.0f && ballSpeed < 650.0f) {
            const float ballWeight = Clamp((96.0f - attackerBallDistance) / 96.0f,
                                           0.12f, 0.38f);
            threatVelocity.x += (ball.vel.x - threatVelocity.x) * ballWeight;
            threatVelocity.y += (ball.vel.y - threatVelocity.y) * ballWeight;
        }
        const float progressSpeed = Dot2D(threatVelocity, goalFromAttacker);
        const float outwardSpeed = Dot2D(threatVelocity, outwardFromGoal);
        const float attackerSpeed = Length2D(threatVelocity);
        const Vector attackerFacing = {
            cosf(attacker->yaw * PI / 180.0f),
            sinf(attacker->yaw * PI / 180.0f), 0.0f
        };
        const float facingGoal = Dot2D(attackerFacing, goalFromAttacker);
        const bool backToGoal = facingGoal < -0.25f && progressSpeed < 85.0f;

        const float controlRadius = reach + 24.0f +
            Clamp(attackerSpeed * 0.035f, 0.0f, 14.0f) + 12.0f * g_maneuver;
        const bool exposed = attackerBallDistance > controlRadius;
        const bool clearlyExposed = attackerBallDistance > controlRadius + 17.0f;
        const Vector ballToLocal = Normalize2D({ local->pos.x - ball.pos.x,
                                                 local->pos.y - ball.pos.y, 0.0f });
        const bool ballComingToUs = Dot2D(ball.vel, ballToLocal) > 70.0f;
        const bool exposureEvidence = clearlyExposed || g_separationRate > 30.0f ||
                                      ballComingToUs;

        const float threatRadius = Distance2D(ownGoal, attacker->pos);
        const float nearGoal = 1.0f - Clamp((threatRadius - 170.0f) / 650.0f, 0.0f, 1.0f);
        const float challengeTolerance = -0.055f + 0.13f * aggro - 0.08f * nearGoal;
        Intercept duelIntercept = {};
        if (exposed && exposureEvidence && groundPlayable) {
            duelIntercept = FindInterception(ball, radar, *local, opponentTeam,
                                             0.82f, engageRange, challengeTolerance);
        }
        if (duelIntercept.valid) g_challengeUntilMs = now + 190;
        if (!exposed || attackerBallDistance < controlRadius - 6.0f)
            g_challengeUntilMs = 0;
        const bool challenge = duelIntercept.valid ||
            (now < g_challengeUntilMs && exposed && groundPlayable);

        if (challenge) {
            if (!duelIntercept.valid) {
                duelIntercept = FindInterception(ball, radar, *local, opponentTeam,
                                                 0.55f, engageRange, challengeTolerance + 0.03f);
            }
            const Vector target = duelIntercept.valid ? duelIntercept.point : ball.pos;
            SetPhase(Phase::Challenge, now);
            g_opportunity = true;
            const bool press = Distance2D(local->pos, ball.pos) <= reach + 9.0f;
            if (press) g_secondActionUntilMs = now + 430;
            StageCommand(cmd, *local, target, true, true, press, ball.pos);
            return;
        }

        // Dynamic duel distance: more room against speed/open field, less near
        // goal, touchline or a receiver with his back to goal.
        float xMin = MinF(radar.home.cornerLeft.x, radar.home.cornerRight.x);
        xMin = MinF(xMin, MinF(radar.away.cornerLeft.x, radar.away.cornerRight.x));
        float xMax = MaxF(radar.home.cornerLeft.x, radar.home.cornerRight.x);
        xMax = MaxF(xMax, MaxF(radar.away.cornerLeft.x, radar.away.cornerRight.x));
        const float fieldHalfWidth = MaxF(150.0f, (xMax - xMin) * 0.5f);
        const float sidelineDistance = MinF(fabsf(attacker->pos.x - xMin),
                                            fabsf(xMax - attacker->pos.x));
        const float sidelineFactor = 1.0f - Clamp(
            sidelineDistance / MaxF(80.0f, fieldHalfWidth * 0.48f), 0.0f, 1.0f);

        float nearestCoverage = 1.0e18f;
        for (int i = 0; i < radar.playerCount; ++i) {
            const Radar::Player& teammate = radar.players[i];
            if (teammate.team != local->team || teammate.local) continue;
            nearestCoverage = MinF(nearestCoverage,
                                   Distance2D(teammate.pos, attacker->pos));
        }
        const float noCover = nearestCoverage > 260.0f ? 1.0f : 0.0f;
        const float speedThreat = Clamp(attackerSpeed / 330.0f, 0.0f, 1.0f);
        const float directThreat = Clamp(progressSpeed / 260.0f, 0.0f, 1.0f);
        const float frontThreat = Clamp((facingGoal + 0.20f) / 1.20f, 0.0f, 1.0f);
        float gap = 29.0f + 6.0f * speedThreat + 13.0f * directThreat +
                    5.0f * frontThreat + 4.0f * noCover;
        gap -= 9.0f * nearGoal + 7.0f * sidelineFactor;
        if (backToGoal) gap -= 7.0f;
        gap += (1.0f - aggro) * 7.0f - aggro * 4.0f;
        gap *= Clamp(flMarkTightness, 0.4f, 1.6f);
        gap = Clamp(gap, 20.0f, 58.0f);

        const float desiredGuardRadius = MaxF(52.0f, threatRadius - gap);
        if (!g_haveGuard) {
            const float localRadius = Distance2D(ownGoal, local->pos);
            g_guardRadius = MinF(desiredGuardRadius, localRadius + 12.0f);
            g_guardDirection = outwardFromGoal;
            g_haveGuard = true;
        } else {
            const float directionAlpha = Clamp(dt * (30.0f + 10.0f * directThreat), 0.0f, 1.0f);
            g_guardDirection = Normalize2D({
                g_guardDirection.x + (outwardFromGoal.x - g_guardDirection.x) * directionAlpha,
                g_guardDirection.y + (outwardFromGoal.y - g_guardDirection.y) * directionAlpha,
                0.0f
            }, outwardFromGoal);

            if (desiredGuardRadius < g_guardRadius) {
                const float inwardRate = 480.0f + 160.0f * directThreat;
                g_guardRadius = MaxF(desiredGuardRadius, g_guardRadius - inwardRate * dt);
            } else {
                // A retreat or circle is already a defensive win: do not chase it.
                const float outwardRate = (outwardSpeed > 18.0f || g_maneuver > 0.32f)
                    ? 0.0f : 14.0f;
                g_guardRadius = MinF(desiredGuardRadius,
                                     g_guardRadius + outwardRate * dt);
            }
        }
        g_guardRadius = Clamp(g_guardRadius, 52.0f,
                              MaxF(52.0f, threatRadius - 12.0f));

        Vector target = {
            ownGoal.x + g_guardDirection.x * g_guardRadius,
            ownGoal.y + g_guardDirection.y * g_guardRadius,
            local->pos.z
        };

        // Occupy the inside shoulder. The offered route remains toward the
        // closest touchline/backward, never through the centre.
        const float lateral = attacker->pos.x - ownGoal.x;
        const float lateralStrength = Clamp(
            (fabsf(lateral) / fieldHalfWidth - 0.08f) / 0.48f, 0.0f, 1.0f);
        const float channelOffset = (4.0f + 12.0f * sidelineFactor) * lateralStrength;

        
        // carrier's velocity is not enough once he is close. Create depth now.
        const float localThreatDistance = Distance2D(local->pos, attacker->pos);
        const float lateralThreatSpeed = sqrtf(MaxF(
            0.0f, attackerSpeed * attackerSpeed - progressSpeed * progressSpeed));
        float retreatPressure = MaxF(progressSpeed, 0.0f);
        if (localThreatDistance < 270.0f && outwardSpeed < 55.0f)
            retreatPressure = MaxF(retreatPressure, lateralThreatSpeed * 0.58f);
        const float localRadius = Distance2D(ownGoal, local->pos);
        const bool retreatNow = localThreatDistance < 340.0f &&
                                retreatPressure > 22.0f && localRadius > 62.0f;
        if (retreatNow) {
            
            
            
            const float leadSeconds = 0.035f + 0.025f * directThreat;
            const float predictedThreatRadius = threatRadius -
                MaxF(progressSpeed, 0.0f) * leadSeconds;
            const float emergencyGap = Clamp(
                gap + retreatPressure * 0.025f, 20.0f, 62.0f);
            const float retreatRadius = MaxF(
                52.0f, predictedThreatRadius - emergencyGap);
            target.x = ownGoal.x + g_guardDirection.x * retreatRadius;
            target.y = ownGoal.y + g_guardDirection.y * retreatRadius;
        }
        if (lateral > 1.0f) target.x -= channelOffset;
        else if (lateral < -1.0f) target.x += channelOffset;
        target.x = Clamp(target.x, xMin + 18.0f, xMax - 18.0f);
        g_retreating = retreatNow;

        const float targetError = Distance2D(local->pos, target);
        const bool closeDown = targetError > 48.0f;
        SetPhase(closeDown ? Phase::CloseDown : Phase::Contain, now);
        const bool urgentRecovery = retreatNow ||
            (progressSpeed > 80.0f && targetError > 42.0f);
        const float radialVelocity = Dot2D(threatVelocity, outwardFromGoal);
        const Vector tangentialVelocity = {
            threatVelocity.x - outwardFromGoal.x * radialVelocity,
            threatVelocity.y - outwardFromGoal.y * radialVelocity, 0.0f
        };
        const float arcScale = Clamp(g_guardRadius / MaxF(1.0f, threatRadius), 0.45f, 1.0f);
        Vector defensiveFeed = {
            tangentialVelocity.x * arcScale,
            tangentialVelocity.y * arcScale, 0.0f
        };
        
        if (radialVelocity < 0.0f) {
            defensiveFeed.x += outwardFromGoal.x * radialVelocity;
            defensiveFeed.y += outwardFromGoal.y * radialVelocity;
        }
        const float feedScale = 0.96f - 0.20f * g_maneuver;
        defensiveFeed.x *= feedScale;
        defensiveFeed.y *= feedScale;
        if (retreatNow) {
            const float desiredRetreatSpeed = Clamp(retreatPressure + 95.0f,
                                                    205.0f, 350.0f);
            const float currentRetreatSpeed = MaxF(0.0f, -radialVelocity) * feedScale;
            const float extraRetreat = MaxF(0.0f,
                                            desiredRetreatSpeed - currentRetreatSpeed);
            defensiveFeed.x += goalFromAttacker.x * extraRetreat;
            defensiveFeed.y += goalFromAttacker.y * extraRetreat;
        }
        const float defensiveFeedSpeed = Length2D(defensiveFeed);
        const bool allowSprint = closeDown || retreatNow ||
                                 defensiveFeedSpeed > 95.0f || urgentRecovery;
        const Vector lookPoint = {
            ball.pos.x * 0.72f + attacker->pos.x * 0.28f,
            ball.pos.y * 0.72f + attacker->pos.y * 0.28f,
            ball.pos.z
        };
        StageCommand(cmd, *local, target, allowSprint, urgentRecovery,
                     false, lookPoint, defensiveFeed);

        static ULONGLONG lastLogMs = 0;
        if (now - lastLogMs >= 1000) {
            lastLogMs = now;
            LOG_INFO("[diag][defense] phase=%s target=%d gap=%.1f err=%.1f "
                     "oppBall=%.1f sep=%.1f prog=%.1f maneuver=%.2f camera=%d\n",
                     GetPhaseName(), g_targetEntIdx, gap, targetError,
                     attackerBallDistance, g_separationRate, progressSpeed,
                     g_maneuver, iCameraMode);
        }
    }

    void Shutdown() {
        HardIdle();
    }
}
