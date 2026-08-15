#include "features/aim_shot.hpp"
#include "features/auto_pass.hpp"
#include "features/ball_esp.hpp"
#include "features/radar.hpp"
#include "features/net_info.hpp"
#include "features/view.hpp"
#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <Windows.h>

#define IN_ATTACK2   (1 << 11)
#define IN_MOVELEFT  (1 << 9)
#define IN_MOVERIGHT (1 << 10)
#define BALL_STATE_NORMAL 2

namespace AimShot {
    static constexpr float PI = 3.14159265358979f;
    static constexpr float GOAL_HALF_WIDTH = 150.0f;
    static constexpr float GOAL_HEIGHT = 120.0f;
    static constexpr int MAX_BALLS = 32;

    static bool  g_finalizePending = false;
    static bool  g_finalizeRelease = false;
    static bool  g_finalizeViewOnly = false;
    static bool  g_finalizeSilent = false;
    static bool  g_silentCommandApplied = false;
    static int   g_finalizeCommandNumber = 0;
    static float g_finalizePitch = 0.0f;
    static float g_finalizeYaw = 0.0f;
    static int   g_finalizeStrafe = 0;
    static SRWLOCK g_shotMarkerLock = SRWLOCK_INIT;
    static ShotMarkerSnapshot g_shotMarkerSnapshot = {};

    static void PublishShotMarker(const ShotMarkerSnapshot& next) {
        AcquireSRWLockExclusive(&g_shotMarkerLock);
        g_shotMarkerSnapshot = next;
        ReleaseSRWLockExclusive(&g_shotMarkerLock);
    }

    bool GetShotMarkerSnapshot(ShotMarkerSnapshot& out) {
        AcquireSRWLockShared(&g_shotMarkerLock);
        out = g_shotMarkerSnapshot;
        ReleaseSRWLockShared(&g_shotMarkerLock);
        return out.valid;
    }

    static float Clamp(float v, float lo, float hi) {
        return v < lo ? lo : (v > hi ? hi : v);
    }

    static float Length2D(float x, float y) {
        return sqrtf(x * x + y * y);
    }

    static float Length3D(const Vector& v) {
        return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    }

    static float Distance3D(const Vector& a, const Vector& b) {
        const Vector d = { a.x - b.x, a.y - b.y, a.z - b.z };
        return Length3D(d);
    }

    static float AngleDiff(float target, float current) {
        float d = target - current;
        while (d > 180.0f) d -= 360.0f;
        while (d < -180.0f) d += 360.0f;
        return d;
    }

    static void ApplyViewOnlyCommand(CUserCmd* cmd, float pitch, float yaw);

    static void WriteAimCommand(CUserCmd* cmd, float pitch, float yaw,
                                int strafe, bool releaseAttack) {
        if (!cmd) return;
        // AIM V1 used to erase the player's lateral input and replace it with
        // +/-400 every command. Besides moving the player, that made the view
        // jerk whenever curve detection changed state. Rotate the existing
        // movement into the corrected yaw and only add the captured curve key.
        ApplyViewOnlyCommand(cmd, pitch, yaw);
        if (strafe < 0) cmd->buttons |= IN_MOVELEFT;
        else if (strafe > 0) cmd->buttons |= IN_MOVERIGHT;
        if (releaseAttack) cmd->buttons &= ~IN_ATTACK2;
    }

    static void StageAimCommand(CUserCmd* cmd, float pitch, float yaw,
                                int strafe, bool releaseAttack,
                                bool immediate = true) {
        if (!cmd) return;
        g_finalizePending = true;
        g_finalizeRelease = releaseAttack;
        g_finalizeViewOnly = false;
        g_finalizeCommandNumber = cmd->command_number;
        g_finalizePitch = pitch;
        g_finalizeYaw = yaw;
        g_finalizeStrafe = strafe;
        if (immediate) {
            WriteAimCommand(cmd, pitch, yaw, strafe, releaseAttack);
        } else {
            // The original CreateMove still needs to see curve/release input,
            // but the exact camera correction is applied only after it runs.
            if (strafe < 0) cmd->buttons |= IN_MOVELEFT;
            else if (strafe > 0) cmd->buttons |= IN_MOVERIGHT;
            if (releaseAttack) cmd->buttons &= ~IN_ATTACK2;
        }
    }

    static void ApplyViewOnlyCommand(CUserCmd* cmd, float pitch, float yaw) {
        if (!cmd) return;
        // Preserve the same world-space movement while yaw changes. Without
        // this, the assist rotates forward/side input and the player turns at
        // the exact moment of the shot.
        const float delta = (yaw - cmd->viewangles.y) * PI / 180.0f;
        const float cosine = cosf(delta);
        const float sine = sinf(delta);
        const float oldForward = cmd->forwardmove;
        const float oldSide = cmd->sidemove;
        cmd->forwardmove = oldForward * cosine + oldSide * sine;
        cmd->sidemove = -oldForward * sine + oldSide * cosine;
        cmd->viewangles.x = pitch;
        cmd->viewangles.y = yaw;
    }

    static void StageViewOnlyCommand(CUserCmd* cmd, float pitch, float yaw,
                                     bool immediate = true,
                                     bool silent = false) {
        if (!cmd) return;
        g_finalizePending = true;
        g_finalizeRelease = false;
        g_finalizeViewOnly = true;
        g_finalizeSilent = silent;
        g_finalizeCommandNumber = cmd->command_number;
        g_finalizePitch = pitch;
        g_finalizeYaw = yaw;
        if (immediate)
            ApplyViewOnlyCommand(cmd, pitch, yaw);
    }

    bool ConsumeSilentCreateMoveResult() {
        const bool applied = g_silentCommandApplied;
        g_silentCommandApplied = false;
        return applied;
    }


    static HMODULE GetClientModule() {
        static HMODULE module = GetModuleHandleA("client.dll");
        return module;
    }

    static bool IsAddrInModule(uintptr_t addr, HMODULE module) {
        if (!module || !addr) return false;
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        const uintptr_t base = reinterpret_cast<uintptr_t>(module);
        return addr >= base && addr < base + nt->OptionalHeader.SizeOfImage;
    }

    struct ClientClass {
        void* createFn;
        void* createEventFn;
        const char* networkName;
    };

    static const char* GetEntityClassName(void* entity) {
        if (!entity) return nullptr;
        HMODULE client = GetClientModule();
        if (!client) return nullptr;
        void* networkable = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(entity) + 16);
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(networkable);
        if (!vtable || !IsAddrInModule(reinterpret_cast<uintptr_t>(vtable), client)) return nullptr;
        const uintptr_t fnAddr = vtable[2];
        if (!IsAddrInModule(fnAddr, client)) return nullptr;
        using Fn = ClientClass* (__fastcall*)(void*);
        __try {
            ClientClass* cc = reinterpret_cast<Fn>(fnAddr)(networkable);
            if (cc && cc->networkName &&
                IsAddrInModule(reinterpret_cast<uintptr_t>(cc->networkName), client))
                return cc->networkName;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return nullptr;
    }

    static bool GetEntityOrigin(void* entity, Vector& out) {
        if (!entity) return false;
        HMODULE client = GetClientModule();
        if (!client) return false;
        void* renderable = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(entity) + 8);
        uintptr_t* vtable = *reinterpret_cast<uintptr_t**>(renderable);
        if (!vtable || !IsAddrInModule(reinterpret_cast<uintptr_t>(vtable), client)) return false;
        const uintptr_t fnAddr = vtable[1];
        if (!IsAddrInModule(fnAddr, client)) return false;
        using Fn = const Vector& (__fastcall*)(void*);
        __try {
            out = reinterpret_cast<Fn>(fnAddr)(renderable);
            return _finite(out.x) && _finite(out.y) && _finite(out.z);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return false;
    }

    static bool IsTeamName(const char* name) {
        return name && strstr(name, "Team");
    }

    static bool IsPlayerName(const char* name) {
        return name && strstr(name, "SDKPlayer");
    }

    static float GetCvarF(const char* name, float fallback) {
        if (!Interfaces::cvar) return fallback;
        ConVar* cvar = Interfaces::cvar->FindVar(name);
        return cvar && cvar != reinterpret_cast<ConVar*>(Interfaces::cvar)
            ? cvar->m_fValue : fallback;
    }

    static void* GetLocalPlayer() {
        return Interfaces::GetLocalPlayerEntity();
    }

    static Vector Forward(float pitchDeg, float yawDeg) {
        const float pitch = pitchDeg * PI / 180.0f;
        const float yaw = yawDeg * PI / 180.0f;
        const float cp = cosf(pitch), sp = sinf(pitch);
        return { cp * cosf(yaw), cp * sinf(yaw), -sp };
    }

    static void CameraRay(const Vector& fallbackOrigin, const CUserCmd* cmd,
                          Vector& origin, float& pitch, float& yaw,
                          Vector& direction) {
        origin = fallbackOrigin;
        pitch = cmd ? cmd->viewangles.x : 0.0f;
        yaw = cmd ? cmd->viewangles.y : 0.0f;
        CViewSetup camera = {};
        if (View::GetSnapshot(camera)) {
            origin = camera.origin;
            pitch = camera.angles.x;
            yaw = camera.angles.y;
        }
        direction = Forward(pitch, yaw);
    }

    static bool RayGoalIntersection(const Vector& origin, float pitch, float yaw,
                                    float goalY, Vector& out) {
        const Vector direction = Forward(pitch, yaw);
        if (fabsf(direction.y) < 0.0001f) return false;
        const float time = (goalY - origin.y) / direction.y;
        if (time <= 0.0f || !_finite(time)) return false;
        out = {
            origin.x + direction.x * time,
            goalY,
            origin.z + direction.z * time
        };
        return _finite(out.x) && _finite(out.y) && _finite(out.z);
    }

    static bool CameraGoalIntersection(const Vector& goalCenter,
                                       const Vector& fallbackOrigin,
                                       const CUserCmd* cmd,
                                       Vector& out) {
        Vector origin = {}, direction = {};
        float pitch = 0.0f, yaw = 0.0f;
        CameraRay(fallbackOrigin, cmd, origin, pitch, yaw, direction);
        return RayGoalIntersection(origin, pitch, yaw, goalCenter.y, out);
    }

    struct ShotParams {
        float bestAng = -25.0f;
        float upFixed = 0.75f, upExp = 1.0f, upRange = 60.0f;
        float dnFixed = 0.25f, dnExp = 3.0f, dnRange = 60.0f;
        float minStr = 800.0f, maxStr = 1700.0f;
        float gravity = 800.0f;
        float groundMinAngle = -7.0f;
        float spin = 7500.0f;
        float defaultSpin = 0.0f;
        float magnusCoeff = 100.0f;
        float dragRate = 0.0f;
        float spinDecay = 0.0f;
        float chargeDuration = 0.75f;
        float chargeExponent = 1.0f;
    };

    static ShotParams ReadShotParams() {
        ShotParams p;
        p.gravity = BallESP::GetGravityValue();
        p.groundMinAngle = GetCvarF("sv_ball_groundshot_minangle", -7.0f);
        p.upRange = GetCvarF("mp_pitchup", 60.0f);
        p.dnRange = GetCvarF("mp_pitchdown", 60.0f);
        p.bestAng = GetCvarF("sv_ball_bestshotangle", -25.0f);
        p.upFixed = GetCvarF("sv_ball_pitchup_fixedcoeff", 0.75f);
        p.upExp = GetCvarF("sv_ball_pitchup_exponent", 1.0f);
        p.dnFixed = GetCvarF("sv_ball_pitchdown_fixedcoeff", 0.25f);
        p.dnExp = GetCvarF("sv_ball_pitchdown_exponent", 3.0f);
        p.minStr = GetCvarF("sv_ball_chargedshot_minstrength", 800.0f);
        p.maxStr = GetCvarF("sv_ball_chargedshot_maxstrength", 1700.0f);
        p.spin = GetCvarF("sv_ball_spin", 7500.0f);
        p.defaultSpin = max(0.0f, GetCvarF("sv_ball_defaultspin", 0.0f));
        p.magnusCoeff = GetCvarF("sv_ball_magnus_coeff", 100.0f);
        p.dragRate = max(0.0f, BallESP::GetLinearDragRateValue());
        p.spinDecay = max(0.0f, BallESP::GetSpinDecayRateValue());
        p.chargeDuration = max(0.05f, GetCvarF("mp_chargedshot_increaseduration", 0.75f));
        p.chargeExponent = max(0.05f, GetCvarF("mp_chargedshot_increaseexponent", 1.0f));
        return p;
    }

    static float PitchCoeff(float pitch, const ShotParams& p) {
        float value = 1.0f;
        if (pitch <= p.bestAng) {
            const float range = fabsf(-p.upRange - p.bestAng) > 0.01f
                ? (-p.upRange - p.bestAng) : -1.0f;
            const float c = max(0.0f, cosf((pitch - p.bestAng) / range * PI * 0.5f));
            value = p.upFixed + (1.0f - p.upFixed) * powf(c, p.upExp);
        } else {
            const float range = fabsf(p.dnRange - p.bestAng) > 0.01f
                ? (p.dnRange - p.bestAng) : 1.0f;
            const float c = max(0.0f, cosf((pitch - p.bestAng) / range * PI * 0.5f));
            value = p.dnFixed + (1.0f - p.dnFixed) * powf(c, p.dnExp);
        }
        return _finite(value) ? Clamp(value, 0.05f, 1.25f) : 0.05f;
    }

    static void DumpCvarsOnce() {
        static bool done = false;
        if (done) return;
        done = true;
        const ShotParams p = ReadShotParams();
        LOG_INFO("aim model: gravity=%.1f power=%.0f/%.0f spin=%.0f defaultspin=%.0f magnus=%.0f drag=%.3f spinDecay=%.3f\n",
                 p.gravity, p.minStr, p.maxStr, p.spin, p.defaultSpin,
                 p.magnusCoeff, p.dragRate, p.spinDecay);
    }

    static float ExactChargeFraction(void* local, float minStrength, float maxStrength) {
        if (!local || maxStrength <= minStrength) return -1.0f;
        float strength = 0.0f;
        bool charging = false;
        __try {
            charging = *reinterpret_cast<bool*>(reinterpret_cast<uintptr_t>(local) + Offsets::EntOff::m_bIsShotCharging);
            strength = *reinterpret_cast<float*>(reinterpret_cast<uintptr_t>(local) + Offsets::EntOff::m_flChargedShotStrength);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
        if (!charging || !_finite(strength)) return -1.0f;
        if (strength < minStrength * 0.9f || strength > maxStrength * 1.1f) return -1.0f;
        return Clamp((strength - minStrength) / (maxStrength - minStrength), 0.0f, 1.0f);
    }

    static float ChargeFraction(bool holding) {
        static DWORD startedAt = 0;
        const DWORD now = GetTickCount();
        if (!holding) {
            startedAt = 0;
            return 0.0f;
        }
        if (!startedAt) startedAt = now;
        const float duration = max(0.05f, GetCvarF("mp_chargedshot_increaseduration", 0.75f));
        const float exponent = max(0.05f, GetCvarF("mp_chargedshot_increaseexponent", 1.0f));
        return powf(Clamp((now - startedAt) / 1000.0f / duration, 0.0f, 1.0f), exponent);
    }

    static float MarkerChargeFraction(bool holding, const ShotParams& params) {
        static DWORD startedAt = 0;
        const DWORD now = GetTickCount();
        if (!holding) {
            startedAt = 0;
            return 0.0f;
        }
        if (!startedAt) startedAt = now;
        return powf(Clamp((now - startedAt) / 1000.0f / params.chargeDuration,
                          0.0f, 1.0f), params.chargeExponent);
    }

    struct CrossResult {
        bool crossed = false;
        float x = 0.0f;
        float z = 0.0f;
        float time = 0.0f;
    };

    static Vector MakeSpin(int strafe, float pitchCoefficient, const ShotParams& p,
                           float randomX = 0.0f, float randomY = 0.0f,
                           float randomZ = 0.0f) {
        float sideSpin = -static_cast<float>(strafe) * p.spin * pitchCoefficient;
        if (bCurveInvert) sideSpin = -sideSpin;
        return { randomX, randomY, sideSpin + randomZ };
    }

    
    
    static CrossResult SimCross(const Vector& ball, const Vector& launchVelocity,
                                const Vector& initialSpin, float goalY,
                                const ShotParams& params) {
        constexpr float DT = 0.015f;
        constexpr int STEPS = 540;
        const float dragStep = expf(-params.dragRate * DT);
        const float spinStep = expf(-params.spinDecay * DT);
        const float magnusScale = 1e-6f * params.magnusCoeff;
        Vector position = ball;
        Vector velocity = launchVelocity;
        Vector spin = initialSpin;

        for (int i = 0; i < STEPS; ++i) {
            const Vector previousPosition = position;
            const Vector previousVelocity = velocity;
            const Vector magnus = {
                spin.y * velocity.z - spin.z * velocity.y,
                spin.z * velocity.x - spin.x * velocity.z,
                spin.x * velocity.y - spin.y * velocity.x
            };
            velocity.x += magnus.x * magnusScale * DT;
            velocity.y += magnus.y * magnusScale * DT;
            velocity.z += magnus.z * magnusScale * DT;
            velocity.z -= params.gravity * DT;
            velocity.x *= dragStep;
            velocity.y *= dragStep;
            velocity.z *= dragStep;
            spin.x *= spinStep;
            spin.y *= spinStep;
            spin.z *= spinStep;

            position.x += (previousVelocity.x + velocity.x) * 0.5f * DT;
            position.y += (previousVelocity.y + velocity.y) * 0.5f * DT;
            position.z += (previousVelocity.z + velocity.z) * 0.5f * DT;

            if ((previousPosition.y - goalY) * (position.y - goalY) <= 0.0f &&
                previousPosition.y != position.y) {
                const float fraction = (goalY - previousPosition.y) /
                                       (position.y - previousPosition.y);
                CrossResult result;
                result.crossed = true;
                result.x = previousPosition.x + (position.x - previousPosition.x) * fraction;
                result.z = previousPosition.z + (position.z - previousPosition.z) * fraction;
                result.time = (static_cast<float>(i) + fraction) * DT;
                return result;
            }
        }
        return {};
    }

    static CrossResult EvaluateShot(const Vector& ball, float pitch, float yaw,
                                    float goalY, int strafe, float charge, const ShotParams& p,
                                    float randomX = 0.0f, float randomY = 0.0f,
                                    float randomZ = 0.0f) {
        const float coefficient = PitchCoeff(pitch, p);
        const float strength = coefficient *
            (p.minStr + (p.maxStr - p.minStr) * Clamp(charge, 0.0f, 1.0f));
        
        
        
        const float launchPitch = min(p.groundMinAngle, pitch);
        const Vector direction = Forward(launchPitch, yaw);
        const Vector velocity = {
            direction.x * strength,
            direction.y * strength,
            direction.z * strength
        };
        return SimCross(ball, velocity,
                        MakeSpin(strafe, coefficient, p, randomX, randomY, randomZ),
                        goalY, p);
    }

    
    
    
    static bool EvaluateGroundImpact(const Vector& ball, float pitch, float yaw,
                                     int strafe, float charge, float groundZ,
                                     const ShotParams& p, Vector& out,
                                     float& flightTime) {
        constexpr float DT = 0.015f;
        constexpr int STEPS = 400;
        const float coefficient = PitchCoeff(pitch, p);
        const float strength = coefficient *
            (p.minStr + (p.maxStr - p.minStr) * Clamp(charge, 0.0f, 1.0f));
        const Vector direction = Forward(min(p.groundMinAngle, pitch), yaw);
        Vector velocity = { direction.x * strength, direction.y * strength,
                            direction.z * strength };
        Vector spin = MakeSpin(strafe, coefficient, p);
        Vector position = ball;
        const float impactZ = groundZ + 4.5f;
        const float dragStep = expf(-p.dragRate * DT);
        const float spinStep = expf(-p.spinDecay * DT);
        const float magnusScale = 1e-6f * p.magnusCoeff;
        bool leftGround = position.z > impactZ + 2.0f || velocity.z > 10.0f;

        for (int i = 0; i < STEPS; ++i) {
            const Vector previousPosition = position;
            const Vector previousVelocity = velocity;
            const Vector magnus = {
                spin.y * velocity.z - spin.z * velocity.y,
                spin.z * velocity.x - spin.x * velocity.z,
                spin.x * velocity.y - spin.y * velocity.x
            };
            velocity.x += magnus.x * magnusScale * DT;
            velocity.y += magnus.y * magnusScale * DT;
            velocity.z += magnus.z * magnusScale * DT;
            velocity.z -= p.gravity * DT;
            velocity.x *= dragStep;
            velocity.y *= dragStep;
            velocity.z *= dragStep;
            spin.x *= spinStep;
            spin.y *= spinStep;
            spin.z *= spinStep;
            position.x += (previousVelocity.x + velocity.x) * 0.5f * DT;
            position.y += (previousVelocity.y + velocity.y) * 0.5f * DT;
            position.z += (previousVelocity.z + velocity.z) * 0.5f * DT;
            if (position.z > impactZ + 2.0f) leftGround = true;

            if (leftGround && velocity.z < 0.0f &&
                previousPosition.z > impactZ && position.z <= impactZ) {
                const float fraction = (impactZ - previousPosition.z) /
                                       (position.z - previousPosition.z);
                out = {
                    previousPosition.x + (position.x - previousPosition.x) * fraction,
                    previousPosition.y + (position.y - previousPosition.y) * fraction,
                    impactZ
                };
                flightTime = (static_cast<float>(i) + fraction) * DT;
                return true;
            }
        }
        return false;
    }

    
    
    
    static int BuildShotMarkerPath(const Vector& ball, float pitch, float yaw,
                                   int strafe, float charge, float flightTime,
                                   const ShotParams& p, Vector* out, int capacity) {
        if (!out || capacity < 2 || flightTime <= 0.0f || !_finite(flightTime))
            return 0;
        const int count = min(capacity, SHOT_MARKER_PATH_POINTS);
        const float coefficient = PitchCoeff(pitch, p);
        const float strength = coefficient *
            (p.minStr + (p.maxStr - p.minStr) * Clamp(charge, 0.0f, 1.0f));
        const Vector direction = Forward(min(p.groundMinAngle, pitch), yaw);
        Vector velocity = {
            direction.x * strength,
            direction.y * strength,
            direction.z * strength
        };
        Vector spin = MakeSpin(strafe, coefficient, p);
        Vector position = ball;
        Vector previousPosition = ball;
        float currentTime = 0.0f;
        float previousTime = 0.0f;
        constexpr float DT = 0.015f;
        const float dragStep = expf(-p.dragRate * DT);
        const float spinStep = expf(-p.spinDecay * DT);
        const float magnusScale = 1e-6f * p.magnusCoeff;

        out[0] = ball;
        for (int sample = 1; sample < count; ++sample) {
            const float targetTime = flightTime * static_cast<float>(sample) /
                                     static_cast<float>(count - 1);
            while (currentTime < targetTime) {
                previousPosition = position;
                previousTime = currentTime;
                const Vector previousVelocity = velocity;
                const Vector magnus = {
                    spin.y * velocity.z - spin.z * velocity.y,
                    spin.z * velocity.x - spin.x * velocity.z,
                    spin.x * velocity.y - spin.y * velocity.x
                };
                velocity.x += magnus.x * magnusScale * DT;
                velocity.y += magnus.y * magnusScale * DT;
                velocity.z += magnus.z * magnusScale * DT;
                velocity.z -= p.gravity * DT;
                velocity.x *= dragStep;
                velocity.y *= dragStep;
                velocity.z *= dragStep;
                spin.x *= spinStep;
                spin.y *= spinStep;
                spin.z *= spinStep;
                position.x += (previousVelocity.x + velocity.x) * 0.5f * DT;
                position.y += (previousVelocity.y + velocity.y) * 0.5f * DT;
                position.z += (previousVelocity.z + velocity.z) * 0.5f * DT;
                currentTime += DT;
            }
            const float span = max(0.0001f, currentTime - previousTime);
            const float fraction = Clamp((targetTime - previousTime) / span, 0.0f, 1.0f);
            out[sample] = {
                previousPosition.x + (position.x - previousPosition.x) * fraction,
                previousPosition.y + (position.y - previousPosition.y) * fraction,
                previousPosition.z + (position.z - previousPosition.z) * fraction
            };
        }
        return count;
    }

    struct ShotSolution {
        bool valid = false;
        Vector launchPos = {};
        float yaw = 0.0f;
        float pitch = 0.0f;
        float desiredX = 0.0f, desiredY = 0.0f, desiredZ = 0.0f;
        CrossResult rawCross = {};
        float expectedX = 0.0f, expectedZ = 0.0f;
        float missX = 1e9f, missZ = 1e9f, totalMiss = 1e9f;
        float uncertaintyX = 0.0f, uncertaintyZ = 0.0f;
        int robustInside = 0;
        float score = -1e9f;
    };

    static bool SolveNominal(const Vector& ball, float targetX, float targetY,
                             float targetZ, int strafe, float charge,
                             const ShotParams& p, ShotSolution& out) {
        float yaw = atan2f(targetY - ball.y, targetX - ball.x) * 180.0f / PI;
        float pitch = -12.0f;
        CrossResult cross;

        auto bestPitchInRange = [&](float yawValue, float lo, float hi, float step,
                                    float& bestPitch, CrossResult& bestCross) -> bool {
            bool found = false;
            float bestError = 1e30f;
            for (float candidate = hi; candidate >= lo - 0.0001f; candidate -= step) {
                CrossResult current = EvaluateShot(ball, candidate, yawValue, targetY,
                                                   strafe, charge, p);
                if (!current.crossed) continue;
                const float error = fabsf(current.z - targetZ);
                if (error < bestError) {
                    bestError = error;
                    bestPitch = candidate;
                    bestCross = current;
                    found = true;
                }
            }
            return found;
        };

        if (!bestPitchInRange(yaw, -58.0f, -1.0f, 1.0f, pitch, cross)) return false;
        float refinedPitch = pitch;
        if (bestPitchInRange(yaw, max(-58.0f, pitch - 1.1f),
                             min(-1.0f, pitch + 1.1f), 0.10f,
                             refinedPitch, cross))
            pitch = refinedPitch;

        for (int iteration = 0; iteration < 5; ++iteration) {
            cross = EvaluateShot(ball, pitch, yaw, targetY, strafe, charge, p);
            if (!cross.crossed) return false;
            const float xError = targetX - cross.x;
            if (fabsf(xError) < 0.35f) break;
            constexpr float PROBE = 0.20f;
            const CrossResult probe = EvaluateShot(ball, pitch, yaw + PROBE, targetY,
                                                   strafe, charge, p);
            if (!probe.crossed) break;
            const float derivative = (probe.x - cross.x) / PROBE;
            if (fabsf(derivative) < 0.001f) break;
            yaw += Clamp(xError / derivative, -5.0f, 5.0f);

            float localPitch = pitch;
            CrossResult localCross;
            if (bestPitchInRange(yaw, max(-58.0f, pitch - 1.5f),
                                 min(-1.0f, pitch + 1.5f), 0.10f,
                                 localPitch, localCross)) {
                pitch = localPitch;
                cross = localCross;
            }
        }

        float finalPitch = pitch;
        if (bestPitchInRange(yaw, max(-58.0f, pitch - 0.14f),
                             min(-1.0f, pitch + 0.14f), 0.01f,
                             finalPitch, cross))
            pitch = finalPitch;
        cross = EvaluateShot(ball, pitch, yaw, targetY, strafe, charge, p);
        if (!cross.crossed) return false;

        out.yaw = yaw;
        out.pitch = pitch;
        out.rawCross = cross;
        return true;
    }

    struct ProfileSettings {
        float sideMargin;
        float farSideExtra;
        float verticalMargin;
        int requiredRobust;
    };

    static ProfileSettings ProfileFor(int profileIndex) {
        if (profileIndex <= 0) return { 25.0f, 18.0f, 14.0f, 8 };
        
        
        
        if (profileIndex >= 2) return { 2.5f, 3.0f, 5.0f, 6 };
        return { 15.0f, 14.0f, 10.0f, 7 };
    }

    static ProfileSettings CurrentProfile() {
        return ProfileFor(iProfile);
    }

    static ProfileSettings AssistProfile() {
        return ProfileFor(iAssistProfile);
    }

    static float AggressiveCornerHeightNorm() {
        return Clamp(flAggressiveCornerHeight * 0.01f, 0.58f, 0.82f);
    }

    static float AggressiveCornerHorizontalNorm() {
        return Clamp(flAggressiveCornerHorizontal * 0.01f, 0.75f, 0.995f);
    }

    static int CalibrationSlot(float distance, int strafe) {
        int bucket = 0;
        if (distance >= 2300.0f) bucket = 3;
        else if (distance >= 1500.0f) bucket = 2;
        else if (distance >= 900.0f) bucket = 1;
        const int curve = strafe < 0 ? 0 : (strafe > 0 ? 2 : 1);
        return bucket * 3 + curve;
    }

    static void CalibrationBias(float distance, int strafe, float& x, float& z) {
        const int slot = CalibrationSlot(distance, strafe);
        if (!bAutoCalibrate || iCalibrationSamples[slot] <= 0) {
            x = z = 0.0f;
            return;
        }
        x = Clamp(flCalibrationX[slot], -45.0f, 45.0f);
        z = Clamp(flCalibrationZ[slot], -45.0f, 45.0f);
    }

    void ResetCalibration() {
        for (int i = 0; i < CALIBRATION_SLOTS; ++i) {
            flCalibrationX[i] = 0.0f;
            flCalibrationZ[i] = 0.0f;
            iCalibrationSamples[i] = 0;
        }
    }

    int GetCalibrationSampleCount() {
        int total = 0;
        for (int i = 0; i < CALIBRATION_SLOTS; ++i)
            total += iCalibrationSamples[i];
        return total;
    }

    static bool SolveRequested(const Vector& ball, float desiredX, float desiredY,
                               float desiredZ, float goalCenterX, float groundZ,
                               int strafe, float charge, const ShotParams& p,
                               float distance, ShotSolution& out) {
        float biasX = 0.0f, biasZ = 0.0f;
        CalibrationBias(distance, strafe, biasX, biasZ);
        out = {};
        out.launchPos = ball;
        out.desiredX = desiredX;
        out.desiredY = desiredY;
        out.desiredZ = desiredZ;
        if (!SolveNominal(ball, desiredX - biasX, desiredY, desiredZ - biasZ,
                          strafe, charge, p, out))
            return false;

        out.expectedX = out.rawCross.x + biasX;
        out.expectedZ = out.rawCross.z + biasZ;
        out.missX = out.expectedX - desiredX;
        out.missZ = out.expectedZ - desiredZ;
        out.totalMiss = sqrtf(out.missX * out.missX + out.missZ * out.missZ);

        const float spread = p.defaultSpin;
        int inside = 0;
        for (int sx = -1; sx <= 1; sx += 2) {
            for (int sy = -1; sy <= 1; sy += 2) {
                for (int sz = -1; sz <= 1; sz += 2) {
                    const float coefficient = PitchCoeff(out.pitch, p);
                    const float strength = coefficient *
                        (p.minStr + (p.maxStr - p.minStr) * Clamp(charge, 0.0f, 1.0f));
                    const Vector direction = Forward(out.pitch, out.yaw);
                    const Vector velocity = { direction.x * strength,
                                              direction.y * strength,
                                              direction.z * strength };
                    CrossResult sample = SimCross(
                        ball, velocity,
                        MakeSpin(strafe, coefficient, p,
                                 static_cast<float>(sx) * spread,
                                 static_cast<float>(sy) * spread,
                                 static_cast<float>(sz) * spread),
                        desiredY, p);
                    if (!sample.crossed) continue;
                    const float expectedX = sample.x + biasX;
                    const float expectedZ = sample.z + biasZ;
                    out.uncertaintyX = max(out.uncertaintyX, fabsf(expectedX - out.expectedX));
                    out.uncertaintyZ = max(out.uncertaintyZ, fabsf(expectedZ - out.expectedZ));
                    if (fabsf(expectedX - goalCenterX) <= GOAL_HALF_WIDTH - 3.0f &&
                        expectedZ >= groundZ + 3.0f &&
                        expectedZ <= groundZ + GOAL_HEIGHT - 3.0f)
                        ++inside;
                }
            }
        }
        out.robustInside = inside;
        const ProfileSettings profile = iControlMode == 1
            ? AssistProfile() : CurrentProfile();
        const bool silentAssist = iControlMode == 1 && bSilent;
        const float missLimit = silentAssist ? 8.5f : 6.0f;
        const int requiredInside = silentAssist
            ? max(3, profile.requiredRobust - 2)
            : profile.requiredRobust;
        out.valid = out.totalMiss <= missLimit && out.pitch > -50.0f &&
                    out.pitch <= 0.0f && inside >= requiredInside;
        return out.valid;
    }

    static bool FindOpponentGoal(int opponentTeam, Vector& goalCenter) {
        if (!Interfaces::entityList) return false;
        Radar::Snapshot radar = {};
        if (Radar::GetSnapshot(radar) && radar.valid) {
            const Radar::TeamArea& area = opponentTeam == 2 ? radar.home : radar.away;
            if (area.valid && _finite(area.goalCenter.x) &&
                _finite(area.goalCenter.y) && _finite(area.goalCenter.z)) {
                goalCenter = area.goalCenter;
                return true;
            }
        }
        const int highest = Interfaces::entityList->GetHighestEntityIndex();
        for (int i = 0; i <= highest; ++i) {
            IClientEntity* entity = Interfaces::entityList->GetClientEntity(i);
            if (!entity || !IsTeamName(GetEntityClassName(entity))) continue;
            __try {
                const int team = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(entity) + Offsets::TeamOff::m_iTeamNum);
                if (team != opponentTeam) continue;
                const Vector goal = *reinterpret_cast<Vector*>(reinterpret_cast<uintptr_t>(entity) + Offsets::TeamOff::m_vGoalCenter);
                if (!_finite(goal.x) || !_finite(goal.y) || !_finite(goal.z)) continue;
                if (goal.x == 0.0f && goal.y == 0.0f && goal.z == 0.0f) continue;
                goalCenter = goal;
                return true;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        return false;
    }

    struct KeeperInfo {
        bool found = false;
        Vector pos = {};
        Vector vel = {};
        float goalDistance = 1e9f;
    };

    static KeeperInfo FindKeeper(int opponentTeam, const Vector& goalCenter) {
        KeeperInfo result;
        if (!Interfaces::entityList) return result;
        Radar::Snapshot radar = {};
        if (Radar::GetSnapshot(radar) && radar.valid) {
            for (int i = 0; i < radar.playerCount; ++i) {
                const Radar::Player& player = radar.players[i];
                if (player.team != opponentTeam || player.entIdx < 0) continue;
                const float distance = Length2D(player.pos.x - goalCenter.x,
                                                player.pos.y - goalCenter.y);
                if (distance >= result.goalDistance) continue;
                result.found = true;
                result.pos = player.pos;
                result.goalDistance = distance;
                Vector velocity = {};
                IClientEntity* entity = Interfaces::entityList->GetClientEntity(player.entIdx);
                if (entity && BallESP::GetEntityVelocity(entity, velocity))
                    result.vel = velocity;
            }
            return result;
        }
        const int highest = Interfaces::entityList->GetHighestEntityIndex();
        for (int i = 1; i <= highest; ++i) {
            IClientEntity* entity = Interfaces::entityList->GetClientEntity(i);
            if (!entity || !IsPlayerName(GetEntityClassName(entity))) continue;
            int team = 0;
            __try {
                team = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(entity) + Offsets::EntOff::m_iTeamNum);
            } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
            if (team != opponentTeam) continue;
            Vector origin;
            if (!GetEntityOrigin(entity, origin)) continue;
            const float distance = Length2D(origin.x - goalCenter.x, origin.y - goalCenter.y);
            if (distance >= result.goalDistance) continue;
            result.found = true;
            result.pos = origin;
            result.goalDistance = distance;
            Vector velocity = {};
            if (BallESP::GetEntityVelocity(entity, velocity)) result.vel = velocity;
        }
        return result;
    }

    struct KeeperPhysics {
        float duration = 0.66f;
        float horizontalSpeed = 400.0f;
        float sideZStart = -30.0f;
        float sideZEnd = 90.0f;
        float standingReach = 50.0f;
        float feetStart = -15.0f;
        float armsEnd = 105.0f;
    };

    static KeeperPhysics ReadKeeperPhysics() {
        KeeperPhysics p;
        p.duration = max(0.10f, GetCvarF("mp_keeperdive_move_duration", 0.66f));
        p.horizontalSpeed = max(1.0f, GetCvarF("mp_keeperdivespeed_longside", 400.0f));
        p.sideZStart = GetCvarF("sv_ball_keeper_sidedive_zstart", -30.0f);
        p.sideZEnd = GetCvarF("sv_ball_keeper_sidedive_zend", 90.0f);
        p.standingReach = max(1.0f, GetCvarF("sv_ball_keeper_standing_reach", 50.0f));
        p.feetStart = GetCvarF("sv_ball_bodypos_feet_start", -15.0f);
        p.armsEnd = GetCvarF("sv_ball_bodypos_keeperarms_end", 105.0f);
        return p;
    }

    static float KeeperDiveDisplacement(float time, const KeeperPhysics& p) {
        time = Clamp(time, 0.0f, p.duration);
        return p.horizontalSpeed *
            (time - time * time * time / (3.0f * p.duration * p.duration));
    }

    static float KeeperRequiredDiveTime(float displacement,
                                        const KeeperPhysics& physics) {
        if (displacement <= 0.0f) return 0.0f;
        if (displacement > KeeperDiveDisplacement(physics.duration, physics))
            return physics.duration + 0.10f;
        float lo = 0.0f, hi = physics.duration;
        for (int i = 0; i < 12; ++i) {
            const float mid = (lo + hi) * 0.5f;
            if (KeeperDiveDisplacement(mid, physics) >= displacement)
                hi = mid;
            else
                lo = mid;
        }
        return hi;
    }

    struct PressureInfo {
        float score = 0.0f;
        float nearest = 1e9f;
        float eta = 1e9f;
    };

    static PressureInfo AssessShotPressure(int opponentTeam, const Vector& ball) {
        PressureInfo result;
        if (!Interfaces::entityList) return result;
        const float sprintSpeed = max(100.0f, GetCvarF("mp_sprintspeed", 350.0f));
        Radar::Snapshot radar = {};
        if (Radar::GetSnapshot(radar) && radar.valid) {
            for (int i = 0; i < radar.playerCount; ++i) {
                const Radar::Player& player = radar.players[i];
                if (player.team != opponentTeam || player.entIdx < 0) continue;
                const float dx = ball.x - player.pos.x;
                const float dy = ball.y - player.pos.y;
                const float distance = Length2D(dx, dy);
                result.nearest = min(result.nearest, distance);
                if (distance > 330.0f) continue;

                Vector velocity = {};
                IClientEntity* entity = Interfaces::entityList->GetClientEntity(player.entIdx);
                if (entity) BallESP::GetEntityVelocity(entity, velocity);
                float closingSpeed = 0.0f;
                if (distance > 1.0f)
                    closingSpeed = max(0.0f,
                        (velocity.x * dx + velocity.y * dy) / distance);
                const float effectiveSpeed = max(sprintSpeed * 0.72f, closingSpeed);
                const float eta = 0.10f + max(0.0f, distance - 43.0f) / effectiveSpeed;
                result.eta = min(result.eta, eta);
                float score = Clamp(1.0f - eta / 0.72f, 0.0f, 1.0f);
                score += Clamp(closingSpeed / 900.0f, 0.0f, 0.18f);
                if (distance < 68.0f) score = 1.0f;
                result.score = max(result.score, Clamp(score, 0.0f, 1.0f));
            }
            return result;
        }
        const int highest = Interfaces::entityList->GetHighestEntityIndex();
        for (int i = 1; i <= highest; ++i) {
            IClientEntity* entity = Interfaces::entityList->GetClientEntity(i);
            if (!entity || !IsPlayerName(GetEntityClassName(entity))) continue;
            int team = 0;
            __try {
                team = *reinterpret_cast<int*>(
                    reinterpret_cast<uintptr_t>(entity) + Offsets::EntOff::m_iTeamNum);
            } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
            if (team != opponentTeam) continue;

            Vector origin;
            if (!GetEntityOrigin(entity, origin)) continue;
            const float dx = ball.x - origin.x;
            const float dy = ball.y - origin.y;
            const float distance = Length2D(dx, dy);
            result.nearest = min(result.nearest, distance);
            if (distance > 330.0f) continue;

            Vector velocity = {};
            BallESP::GetEntityVelocity(entity, velocity);
            float closingSpeed = 0.0f;
            if (distance > 1.0f)
                closingSpeed = max(0.0f, (velocity.x * dx + velocity.y * dy) / distance);
            const float effectiveSpeed = max(sprintSpeed * 0.72f, closingSpeed);
            const float eta = 0.10f + max(0.0f, distance - 43.0f) / effectiveSpeed;
            result.eta = min(result.eta, eta);
            float score = Clamp(1.0f - eta / 0.72f, 0.0f, 1.0f);
            score += Clamp(closingSpeed / 900.0f, 0.0f, 0.18f);
            if (distance < 68.0f) score = 1.0f;
            result.score = max(result.score, Clamp(score, 0.0f, 1.0f));
        }
        return result;
    }

    static Vector PredictCommandBall(const BallESP::MatchBall& ball, float groundZ) {
        if (!bNetworkCompensation) return ball.pos;
        const float speed = Length3D(ball.vel);
        
        
        if (!_finite(speed) || speed < 15.0f || speed > 650.0f) return ball.pos;
        const float delay = Net::FullCommandDelay(0.18f);
        if (delay <= 0.001f) return ball.pos;

        Vector delta = { ball.vel.x * delay, ball.vel.y * delay, ball.vel.z * delay };
        const float horizontal = Length2D(delta.x, delta.y);
        if (horizontal > 48.0f) {
            const float scale = 48.0f / horizontal;
            delta.x *= scale;
            delta.y *= scale;
        }
        delta.z = Clamp(delta.z, -18.0f, 18.0f);
        Vector predicted = {
            ball.pos.x + delta.x,
            ball.pos.y + delta.y,
            Clamp(ball.pos.z + delta.z, groundZ + 4.0f, groundZ + 135.0f)
        };
        return predicted;
    }

    struct Candidate {
        float x = 0.0f;
        float z = 0.0f;
        float preliminary = -1e9f;
    };

    static float KeeperSeparationScore(const KeeperInfo& keeper,
                                       const KeeperPhysics& physics,
                                       float targetX, float targetZ,
                                       float groundZ, float flightTime) {
        if (!keeper.found) return 3.0f;
        constexpr float REACTION_DELAY = 0.10f;
        constexpr float HEIGHT_COMPENSATION = 55.0f;
        
        
        const float keeperX = keeper.pos.x +
            keeper.vel.x * min(Clamp(flightTime, 0.0f, 0.32f), REACTION_DELAY + 0.18f);
        const float diveTime = Clamp(flightTime - REACTION_DELAY, 0.0f, physics.duration);
        const float progress = Clamp(diveTime / physics.duration, 0.0f, 1.0f);
        const float diveDisplacement = KeeperDiveDisplacement(diveTime, physics);
        
        
        
        
        const float effectiveReachX = physics.standingReach +
            diveDisplacement * 0.55f;
        const float low = physics.feetStart +
            (physics.sideZStart - physics.feetStart) * progress;
        const float high = physics.armsEnd +
            (physics.sideZEnd + HEIGHT_COMPENSATION - physics.armsEnd) * progress;
        const float keeperCenterZ = groundZ + (low + high) * 0.5f;
        const float reachZ = max(12.0f, (high - low) * 0.5f);
        const float lateral = fabsf(targetX - keeperX);
        const float dx = lateral / max(1.0f, effectiveReachX);
        const float dz = fabsf(targetZ - keeperCenterZ) / max(1.0f, reachZ);
        const float requiredTime = KeeperRequiredDiveTime(
            max(0.0f, lateral - physics.standingReach), physics);
        const float timingCost = requiredTime /
            max(0.08f, min(diveTime, physics.duration));
        return sqrtf(dx * dx + dz * dz * 0.35f) +
            Clamp(timingCost, 0.0f, 1.5f) * 0.55f;
    }

    static bool SelectTarget(const Vector& ball, const Vector& goalCenter,
                             float groundZ, const KeeperInfo& keeper,
                             const KeeperPhysics& keeperPhysics, int strafe,
                             float charge, const ShotParams& params,
                             ShotSolution& best) {
        const float distance = Length2D(goalCenter.x - ball.x, goalCenter.y - ball.y);
        const float farFactor = Clamp((distance - 700.0f) / 2200.0f, 0.0f, 1.0f);
        const ProfileSettings profile = CurrentProfile();
        const float sideMargin = profile.sideMargin + profile.farSideExtra * farFactor;
        const float verticalMargin = profile.verticalMargin +
            (iProfile >= 2 ? 3.0f : 8.0f) * farFactor;
        const float usableWidth = max(55.0f, GOAL_HALF_WIDTH - sideMargin);
        const float lowZ = groundZ + verticalMargin;
        const float highZ = groundZ + GOAL_HEIGHT - verticalMargin;

        if (iAimMode == 1) {
            const float x = goalCenter.x + Clamp(flManualX, -1.0f, 1.0f) * usableWidth;
            const float z = lowZ + Clamp(flManualZ, 0.0f, 1.0f) * (highZ - lowZ);
            return SolveRequested(ball, x, goalCenter.y, z, goalCenter.x, groundZ,
                                  strafe, charge, params, distance, best);
        }

        const bool openGoal = !keeper.found || keeper.goalDistance > 430.0f + distance * 0.025f;
        float xNorms[5] = { -0.95f, -0.52f, 0.0f, 0.52f, 0.95f };
        float zNorms[3];
        
        // Balanced abre zonas laterales/altas utiles y Aggressive aprovecha casi
        
        
        if (iProfile <= 0) {
            xNorms[0] = -0.90f; xNorms[1] = -0.45f;
            xNorms[3] = 0.45f; xNorms[4] = 0.90f;
            zNorms[0] = 0.18f; zNorms[1] = 0.39f; zNorms[2] = 0.60f;
        } else if (iProfile >= 2) {
            const float cornerX = AggressiveCornerHorizontalNorm();
            xNorms[0] = -cornerX; xNorms[1] = -0.72f;
            xNorms[3] = 0.72f; xNorms[4] = cornerX;
            zNorms[0] = 0.23f; zNorms[1] = 0.56f;
            zNorms[2] = AggressiveCornerHeightNorm();
        } else {
            xNorms[0] = -0.96f; xNorms[1] = -0.58f;
            xNorms[3] = 0.58f; xNorms[4] = 0.96f;
            zNorms[0] = 0.20f; zNorms[1] = 0.48f; zNorms[2] = 0.74f;
        }

        std::array<Candidate, 15> candidates = {};
        int count = 0;
        const float estimatedStrength = params.minStr +
            (params.maxStr - params.minStr) * Clamp(charge, 0.0f, 1.0f);
        const float estimatedTime = Clamp(distance / max(700.0f, estimatedStrength),
                                          0.20f, 2.4f);
        for (float xNorm : xNorms) {
            for (float zNorm : zNorms) {
                Candidate candidate;
                candidate.x = goalCenter.x + xNorm * usableWidth;
                candidate.z = lowZ + zNorm * (highZ - lowZ);
                if (openGoal) {
                    candidate.preliminary = 210.0f
                        - fabsf(xNorm) * 75.0f
                        - fabsf(zNorm - 0.42f) * 75.0f;
                } else {
                    const float separation = KeeperSeparationScore(
                        keeper, keeperPhysics, candidate.x, candidate.z,
                        groundZ, estimatedTime);
                    candidate.preliminary = separation * 135.0f
                        + fabsf(xNorm) * 14.0f + zNorm * 18.0f;
                    const float keeperSide = keeper.pos.x - goalCenter.x;
                    if ((candidate.x - goalCenter.x) * keeperSide < 0.0f)
                        candidate.preliminary += 24.0f;
                }
                if (iProfile >= 2) {
                    
                    
                    candidate.preliminary += fabsf(xNorm) * 50.0f
                        + zNorm * 18.0f
                        + fabsf(xNorm) * zNorm * 70.0f;
                    candidate.preliminary -= farFactor *
                        (zNorm * 22.0f + fabsf(xNorm) * 4.0f);
                } else {
                    candidate.preliminary -= farFactor *
                        (zNorm * 62.0f + fabsf(xNorm) * 28.0f);
                }
                candidates[count++] = candidate;
            }
        }

        std::sort(candidates.begin(), candidates.begin() + count,
                  [](const Candidate& a, const Candidate& b) {
                      return a.preliminary > b.preliminary;
                  });

        bool found = false;
        const int solveCount = min(count, 6);
        for (int i = 0; i < solveCount; ++i) {
            ShotSolution solution;
            if (!SolveRequested(ball, candidates[i].x, goalCenter.y, candidates[i].z,
                                goalCenter.x, groundZ, strafe, charge, params,
                                distance, solution))
                continue;
            const float separation = KeeperSeparationScore(
                keeper, keeperPhysics, solution.expectedX, solution.expectedZ,
                groundZ, solution.rawCross.time);
            solution.score = candidates[i].preliminary + separation * 80.0f
                + solution.robustInside * 42.0f
                - (solution.uncertaintyX + solution.uncertaintyZ) * 1.8f
                - solution.totalMiss * 16.0f;
            
            
            
            const float upperEdge = solution.expectedZ + solution.uncertaintyZ;
            const float riskStart = groundZ +
                (iProfile >= 2 ? 90.0f : (iProfile <= 0 ? 80.0f : 88.0f));
            const float hardCeiling = groundZ +
                (iProfile >= 2 ? 102.0f : (iProfile <= 0 ? 100.0f : 106.0f));
            const float highRisk = max(0.0f, upperEdge - riskStart);
            const float riskScale = iProfile >= 2
                ? (1.20f + farFactor * 0.80f)
                : (3.2f + farFactor * 3.0f);
            solution.score -= highRisk * riskScale;
            if (upperEdge > hardCeiling)
                continue;
            if (!found || solution.score > best.score) {
                best = solution;
                found = true;
            }
        }
        return found;
    }

    static float ChargeTimeForFraction(float fraction, const ShotParams& params) {
        return params.chargeDuration *
            powf(Clamp(fraction, 0.0f, 1.0f), 1.0f / params.chargeExponent);
    }

    static bool SelectPowerAndTarget(const Vector& ball, const Vector& goalCenter,
                                     float groundZ, const KeeperInfo& keeper,
                                     const KeeperPhysics& keeperPhysics, int strafe,
                                     float currentCharge, const PressureInfo& pressure,
                                     const ShotParams& params, ShotSolution& best,
                                     float& selectedCharge) {
        float charges[3] = { 1.0f, 1.0f, 1.0f };
        int count = 1;
        const bool urgentPressure =
            pressure.score >= 0.35f && pressure.eta <= 0.50f;
        if (bSmartPower && urgentPressure) {
            const float urgent = 0.68f + (1.0f - pressure.score) * 0.10f;
            const float medium = 0.84f + (1.0f - pressure.score) * 0.08f;
            charges[0] = Clamp(max(currentCharge + 0.015f, urgent), 0.62f, 1.0f);
            charges[1] = Clamp(max(charges[0], medium), charges[0], 1.0f);
            charges[2] = 1.0f;
            count = 3;
        }

        bool found = false;
        float lastCharge = -1.0f;
        for (int i = 0; i < count; ++i) {
            const float candidateCharge = charges[i];
            if (fabsf(candidateCharge - lastCharge) < 0.015f) continue;
            lastCharge = candidateCharge;

            ShotSolution solution;
            if (!SelectTarget(ball, goalCenter, groundZ, keeper, keeperPhysics,
                              strafe, candidateCharge, params, solution))
                continue;

            const float wait = max(0.0f,
                ChargeTimeForFraction(candidateCharge, params) -
                ChargeTimeForFraction(currentCharge, params));
            float adjustedScore = solution.score - pressure.score * wait * 420.0f;
            if (pressure.eta < 10.0f && wait > pressure.eta)
                adjustedScore -= 180.0f + (wait - pressure.eta) * 700.0f;
            solution.score = adjustedScore;
            if (!found || solution.score > best.score) {
                best = solution;
                selectedCharge = candidateCharge;
                found = true;
            }
        }
        return found;
    }

    static bool BuildAssistTarget(const Vector& cameraAim,
                                  const Vector& goalCenter, float groundZ,
                                  float distance, int preferredSide,
                                  Vector& target) {
        // Aim Assist only accepts an intention reasonably close to the goal.
        // It may rescue a small miss, but never turns a shot aimed elsewhere.
        const float sideTolerance = GOAL_HALF_WIDTH +
            (bSilent ? 220.0f : 105.0f);
        const float lowTolerance = bSilent ? 100.0f : 42.0f;
        const float highTolerance = bSilent ? 170.0f : 78.0f;
        if (fabsf(cameraAim.x - goalCenter.x) > sideTolerance ||
            cameraAim.z < groundZ - lowTolerance ||
            cameraAim.z > groundZ + GOAL_HEIGHT + highTolerance)
            return false;

        const ProfileSettings profile = AssistProfile();
        const float farFactor = Clamp((distance - 700.0f) / 2200.0f, 0.0f, 1.0f);
        const float sideMargin = profile.sideMargin + profile.farSideExtra * farFactor;
        const float verticalMargin = profile.verticalMargin +
            (iAssistProfile >= 2 ? 3.0f : 8.0f) * farFactor;
        const float usableWidth = max(55.0f, GOAL_HALF_WIDTH - sideMargin);
        const float lowZ = groundZ + verticalMargin;
        const float highZ = groundZ + GOAL_HEIGHT - verticalMargin;

        target = {
            Clamp(cameraAim.x, goalCenter.x - usableWidth,
                  goalCenter.x + usableWidth),
            goalCenter.y,
            Clamp(cameraAim.z, lowZ, highZ)
        };

        // V2 always finishes in a useful scoring lane. A clear camera side is
        // respected; when the player looks through the middle, preferredSide
        // comes from the last deliberate gesture or the side away from keeper.
        float normalizedSide = Clamp(
            (target.x - goalCenter.x) / usableWidth, -1.0f, 1.0f);
        float normalizedHeight = Clamp(
            (target.z - lowZ) / max(1.0f, highZ - lowZ), 0.0f, 1.0f);
        const float sideIntent = fabsf(normalizedSide);
        int side = normalizedSide < -0.055f ? -1
                 : (normalizedSide > 0.055f ? 1 : preferredSide);
        if (side == 0) side = normalizedSide < 0.0f ? -1 : 1;

        const float aggressiveCornerX = AggressiveCornerHorizontalNorm();
        const float minimumCorner = bSilent
            ? (iAssistProfile >= 2 ? max(0.75f, aggressiveCornerX - 0.06f)
              : (iAssistProfile == 1 ? 0.78f : 0.68f))
            : (iAssistProfile >= 2 ? max(0.75f, aggressiveCornerX - 0.10f)
              : (iAssistProfile == 1 ? 0.68f : 0.56f));
        const float maximumCorner = bSilent
            ? (iAssistProfile >= 2 ? aggressiveCornerX
              : (iAssistProfile == 1 ? 0.95f : 0.88f))
            : (iAssistProfile >= 2 ? aggressiveCornerX
              : (iAssistProfile == 1 ? 0.90f : 0.82f));
        const float authoredSide = Clamp(
            (sideIntent - 0.04f) / 0.96f, 0.0f, 1.0f);
        normalizedSide = static_cast<float>(side) *
            (minimumCorner + (maximumCorner - minimumCorner) *
             sqrtf(authoredSide));
        target.x = goalCenter.x + normalizedSide * usableWidth;

        // Looking high means an upper-corner finish, but low intent remains
        // low. This keeps authorship while preventing a vague middle/middle
        // camera ray from becoming the final shot destination.
        if (normalizedHeight >= 0.38f) {
            const float aggressiveHeight = AggressiveCornerHeightNorm();
            const float minimumHigh = bSilent
                ? (iAssistProfile >= 2 ? max(0.58f, aggressiveHeight - 0.06f)
                  : (iAssistProfile == 1 ? 0.76f : 0.68f))
                : (iAssistProfile >= 2 ? max(0.58f, aggressiveHeight - 0.10f)
                  : (iAssistProfile == 1 ? 0.68f : 0.58f));
            const float maximumHigh = iAssistProfile >= 2 ? aggressiveHeight : 0.96f;
            const float authoredHigh = Clamp(
                (normalizedHeight - 0.38f) / 0.62f, 0.0f, 1.0f);
            normalizedHeight = max(normalizedHeight,
                minimumHigh + (maximumHigh - minimumHigh) * authoredHigh);
            if (iAssistProfile >= 2)
                normalizedHeight = min(normalizedHeight, maximumHigh);
            target.z = lowZ + normalizedHeight * (highZ - lowZ);
        } else if (normalizedHeight < 0.20f) {
            target.z = lowZ + normalizedHeight * 0.72f * (highZ - lowZ);
        }
        return true;
    }

    static bool SelectAssistPowerAndTarget(
        const Vector& ball, const Vector& goalCenter, float groundZ,
        const Vector& desired, int strafe, float currentCharge,
        const PressureInfo& pressure, const ShotParams& params,
        ShotSolution& best, float& selectedCharge) {
        float charges[3] = { 1.0f, 1.0f, 1.0f };
        int count = 1;
        const bool urgentPressure =
            pressure.score >= 0.35f && pressure.eta <= 0.50f;
        if (bSmartPower && urgentPressure) {
            charges[0] = Clamp(max(currentCharge + 0.015f,
                0.68f + (1.0f - pressure.score) * 0.10f), 0.62f, 1.0f);
            charges[1] = Clamp(max(charges[0],
                0.84f + (1.0f - pressure.score) * 0.08f), charges[0], 1.0f);
            charges[2] = 1.0f;
            count = 3;
        }

        bool found = false;
        float previousCharge = -1.0f;
        const float distance = Length2D(goalCenter.x - ball.x,
                                        goalCenter.y - ball.y);
        for (int i = 0; i < count; ++i) {
            const float candidateCharge = charges[i];
            if (fabsf(candidateCharge - previousCharge) < 0.015f) continue;
            previousCharge = candidateCharge;
            ShotSolution solution;
            if (!SolveRequested(ball, desired.x, desired.y, desired.z,
                                goalCenter.x, groundZ, strafe,
                                candidateCharge, params, distance, solution))
                continue;

            const float wait = max(0.0f,
                ChargeTimeForFraction(candidateCharge, params) -
                ChargeTimeForFraction(currentCharge, params));
            solution.score = solution.robustInside * 42.0f
                - (solution.uncertaintyX + solution.uncertaintyZ) * 1.8f
                - solution.totalMiss * 16.0f
                - pressure.score * wait * 420.0f;
            if (pressure.eta < 10.0f && wait > pressure.eta)
                solution.score -= 180.0f + (wait - pressure.eta) * 700.0f;
            if (!found || solution.score > best.score) {
                best = solution;
                selectedCharge = candidateCharge;
                found = true;
            }
        }
        return found;
    }

    static const BallESP::MatchBall* FindBallById(const BallESP::MatchBall* balls,
                                                   int count, int entIdx) {
        for (int i = 0; i < count; ++i)
            if (balls[i].valid && balls[i].entIdx == entIdx) return &balls[i];
        return nullptr;
    }

    static const BallESP::MatchBall* PickShotBall(const BallESP::MatchBall* balls,
                                                   int count, const Vector& player,
                                                   bool havePlayer) {
        const BallESP::MatchBall* best = nullptr;
        float bestDistance = 240.0f * 240.0f;
        for (int i = 0; i < count; ++i) {
            if (!balls[i].valid || balls[i].held) continue;
            if (balls[i].state != BALL_STATE_NORMAL && balls[i].state != 0) continue;
            if (!havePlayer) return &balls[i];
            const float dx = balls[i].pos.x - player.x;
            const float dy = balls[i].pos.y - player.y;
            const float dz = balls[i].pos.z - player.z;
            const float distance = dx * dx + dy * dy + dz * dz;
            if (distance < bestDistance) {
                bestDistance = distance;
                best = &balls[i];
            }
        }
        return best;
    }

    struct PendingCalibration {
        bool active = false;
        int entIdx = -1;
        int strafe = 0;
        int samples = 0;
        DWORD releasedAt = 0;
        DWORD lastSeenAt = 0;
        float goalY = 0.0f;
        float groundZ = 0.0f;
        float distance = 0.0f;
        float predictedX = 0.0f;
        float predictedZ = 0.0f;
        Vector previousPos = {};
        Vector previousVel = {};
    };

    static PendingCalibration g_pendingCalibration;

    static void StartCalibration(const BallESP::MatchBall& ball,
                                 const ShotSolution& solution, float groundZ,
                                 int strafe) {
        if (!bAutoCalibrate || !solution.valid) return;
        PendingCalibration pending;
        pending.active = true;
        pending.entIdx = ball.entIdx;
        pending.strafe = strafe;
        pending.releasedAt = pending.lastSeenAt = GetTickCount();
        pending.goalY = solution.desiredY;
        pending.groundZ = groundZ;
        pending.distance = Length2D(solution.desiredX - solution.launchPos.x,
                                    solution.desiredY - solution.launchPos.y);
        pending.predictedX = solution.rawCross.x;
        pending.predictedZ = solution.rawCross.z;
        pending.previousPos = ball.pos;
        pending.previousVel = {};
        g_pendingCalibration = pending;
    }

    static void UpdateCalibration(const BallESP::MatchBall* balls, int count) {
        if (!g_pendingCalibration.active) return;
        PendingCalibration& pending = g_pendingCalibration;
        const DWORD now = GetTickCount();
        if (now - pending.releasedAt > 5000) {
            pending.active = false;
            return;
        }
        const BallESP::MatchBall* ball = FindBallById(balls, count, pending.entIdx);
        if (!ball) {
            if (now - pending.lastSeenAt > 300) pending.active = false;
            return;
        }
        pending.lastSeenAt = now;
        if (ball->held) {
            pending.active = false;
            return;
        }

        const float travel = Distance3D(ball->pos, pending.previousPos);
        if (pending.samples > 0) {
            const Vector velocityChange = {
                ball->vel.x - pending.previousVel.x,
                ball->vel.y - pending.previousVel.y,
                ball->vel.z - pending.previousVel.z
            };
            if (travel > 300.0f || Length3D(velocityChange) > 950.0f) {
                pending.active = false;
                return;
            }
        }

        if ((pending.previousPos.y - pending.goalY) *
            (ball->pos.y - pending.goalY) <= 0.0f &&
            pending.previousPos.y != ball->pos.y) {
            const float fraction = (pending.goalY - pending.previousPos.y) /
                (ball->pos.y - pending.previousPos.y);
            const float actualX = pending.previousPos.x +
                (ball->pos.x - pending.previousPos.x) * fraction;
            const float actualZ = pending.previousPos.z +
                (ball->pos.z - pending.previousPos.z) * fraction;
            if (fabsf(actualX - pending.predictedX) <= 80.0f &&
                fabsf(actualZ - pending.predictedZ) <= 80.0f &&
                actualZ > pending.groundZ - 25.0f &&
                actualZ < pending.groundZ + GOAL_HEIGHT + 70.0f) {
                const int slot = CalibrationSlot(pending.distance, pending.strafe);
                const float sampleX = Clamp(actualX - pending.predictedX, -45.0f, 45.0f);
                const float sampleZ = Clamp(actualZ - pending.predictedZ, -45.0f, 45.0f);
                const float alpha = iCalibrationSamples[slot] < 3 ? 0.30f : 0.12f;
                flCalibrationX[slot] += (sampleX - flCalibrationX[slot]) * alpha;
                flCalibrationZ[slot] += (sampleZ - flCalibrationZ[slot]) * alpha;
                if (iCalibrationSamples[slot] < 10000) ++iCalibrationSamples[slot];
                if (bDebug)
                    LOG_INFO("aim calibration: slot=%d n=%d sample=(%.1f %.1f) learned=(%.1f %.1f)\n",
                             slot, iCalibrationSamples[slot], sampleX, sampleZ,
                             flCalibrationX[slot], flCalibrationZ[slot]);
            }
            pending.active = false;
            return;
        }

        pending.previousPos = ball->pos;
        pending.previousVel = ball->vel;
        ++pending.samples;
    }

    struct AimSession {
        bool wasHolding = false;
        bool fired = false;
        bool armed = false;
        bool assistCorrecting = false;
        bool assistViewInitialized = false;
        int assistIntentSide = 0;
        int entIdx = -1;
        int strafe = 0;
        float lastCharge = 0.0f;
        float targetCharge = 1.0f;
        float pressure = 0.0f;
        float groundZ = 0.0f;
        DWORD lastSolveAttempt = 0;
        Vector goalCenter = {};
        Vector assistDesired = {};
        float assistAppliedPitch = 0.0f;
        float assistAppliedYaw = 0.0f;
        float assistVelocityPitch = 0.0f;
        float assistVelocityYaw = 0.0f;
        DWORD assistLastAimInputAt = 0;
        DWORD assistBallSeenAt = 0;
        BallESP::MatchBall assistBall = {};
        ShotSolution solution = {};
    };

    static AimSession g_session;

    static void ClearHoldState() {
        const DWORD lastAttempt = g_session.lastSolveAttempt;
        g_session = {};
        g_session.lastSolveAttempt = lastAttempt;
    }

    static bool SolveUserAssist(CUserCmd* cmd,
                                const BallESP::MatchBall& shotBall,
                                float charge, bool captureUserTarget,
                                ShotSolution& solution, int& strafeOut,
                                float& groundOut) {
        void* local = GetLocalPlayer();
        if (!local) return false;
        int myTeam = 0;
        __try {
            myTeam = *reinterpret_cast<int*>(
                reinterpret_cast<uintptr_t>(local) + Offsets::EntOff::m_iTeamNum);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        if (myTeam != 2 && myTeam != 3) return false;

        Vector goalCenter = {};
        if (!FindOpponentGoal(myTeam == 2 ? 3 : 2, goalCenter)) return false;
        float groundZ = goalCenter.z;
        BallESP::GetFieldGround(groundZ);
        const ShotParams params = ReadShotParams();
        const Vector solveBall = PredictCommandBall(shotBall, groundZ);
        const float distance = Length2D(goalCenter.x - solveBall.x,
                                        goalCenter.y - solveBall.y);
        const int opponentTeam = myTeam == 2 ? 3 : 2;
        int strafe = 0;
        if (bCurveDetect) {
            if (cmd->buttons & IN_MOVELEFT) strafe = -1;
            else if (cmd->buttons & IN_MOVERIGHT) strafe = 1;
        }

        Vector desired = g_session.assistDesired;
        // camviewangles is the player's independent third-person camera input.
        // In silent mode it remains untouched while viewangles carries the
        // ballistic command sent to the server.
        float userPitch = bSilent ? cmd->camviewangles.x : cmd->viewangles.x;
        float userYaw = bSilent ? cmd->camviewangles.y : cmd->viewangles.y;
        if (!_finite(userPitch) || !_finite(userYaw)) {
            userPitch = cmd->viewangles.x;
            userYaw = cmd->viewangles.y;
        }
        float fovReferencePitch = min(params.groundMinAngle,
                                      userPitch);
        if (captureUserTarget) {
            Vector userAim = {};
            if (!RayGoalIntersection(solveBall, fovReferencePitch,
                                     userYaw, goalCenter.y, userAim))
                return false;

            const float lateralIntent = userAim.x - goalCenter.x;
            if (fabsf(lateralIntent) > 8.0f)
                g_session.assistIntentSide = lateralIntent < 0.0f ? -1 : 1;
            if (g_session.assistIntentSide == 0) {
                const KeeperInfo keeper = FindKeeper(opponentTeam, goalCenter);
                if (keeper.found)
                    g_session.assistIntentSide =
                        keeper.pos.x >= goalCenter.x ? -1 : 1;
            }
            if (!BuildAssistTarget(userAim, goalCenter, groundZ, distance,
                                   g_session.assistIntentSide,
                                   desired))
                return false;
        } else {
            // Frozen intent: do not feed the assisted camera back into the
            // target. A deliberate mouse gesture explicitly captures again.
        }

        const float shotCharge = Clamp(charge, 0.02f, 1.0f);
        bool solved = SolveRequested(
            solveBall, desired.x, desired.y, desired.z,
            goalCenter.x, groundZ, strafe, shotCharge,
            params, distance, solution);
        if (!solved && bSilent) {
            // A post-hugging upper corner can fail the RNG envelope even when
            // the nominal trajectory is valid. Keep assistance alive with two
            // still-aggressive fallbacks instead of dropping to raw center aim.
            const float side = desired.x < goalCenter.x ? -1.0f : 1.0f;
            const Vector fallbacks[2] = {
                { goalCenter.x + side * 126.0f, goalCenter.y,
                  Clamp(desired.z, groundZ + 12.0f, groundZ + 88.0f) },
                { goalCenter.x + side * 112.0f, goalCenter.y,
                  Clamp(desired.z, groundZ + 16.0f, groundZ + 82.0f) }
            };
            for (const Vector& fallback : fallbacks) {
                if (SolveRequested(solveBall, fallback.x, fallback.y,
                                   fallback.z, goalCenter.x, groundZ,
                                   strafe, shotCharge, params, distance,
                                   solution)) {
                    desired = fallback;
                    solved = true;
                    break;
                }
            }
        }
        if (!solved) return false;
        if (captureUserTarget) {
            // FOV is a maximum correction, not an all-or-nothing gate. The
            // corridor check above already proves goal intent; clamp excessive
            // components so valid shots never randomly lose assistance.
            if (!bSilent) {
                const float assistFov = Clamp(flAssistFov, 1.0f, 30.0f);
                solution.pitch = fovReferencePitch + Clamp(
                    AngleDiff(solution.pitch, fovReferencePitch),
                    -assistFov, assistFov);
                solution.yaw = userYaw + Clamp(
                    AngleDiff(solution.yaw, userYaw),
                    -assistFov, assistFov);
            }
            g_session.assistDesired = desired;
        }
        g_session.goalCenter = goalCenter;
        g_session.groundZ = groundZ;
        strafeOut = strafe;
        groundOut = groundZ;
        return true;
    }

    static void StageSmoothAssist(CUserCmd* cmd,
                                  const ShotSolution& solution,
                                  float charge) {
        if (!g_session.assistViewInitialized) {
            g_session.assistAppliedPitch = cmd->viewangles.x;
            g_session.assistAppliedYaw = cmd->viewangles.y;
            g_session.assistViewInitialized = true;
        }
        const float progress = Clamp((charge - 0.52f) / 0.48f, 0.0f, 1.0f);
        const float pitchDiff = AngleDiff(solution.pitch,
                                          g_session.assistAppliedPitch);
        const float yawDiff = AngleDiff(solution.yaw,
                                        g_session.assistAppliedYaw);
        float pitchStep = pitchDiff;
        float yawStep = yawDiff;
        if (iAssistSmoothType == 1) {
            const float maxStep = 0.24f + progress * 1.10f;
            pitchStep = Clamp(pitchDiff, -maxStep, maxStep);
            yawStep = Clamp(yawDiff, -maxStep, maxStep);
        } else if (iAssistSmoothType == 0) {
            const float factor = 0.12f + progress * 0.24f;
            pitchStep *= factor;
            yawStep *= factor;
        } else {
            // Damped velocity response: accelerate into the correction, then
            // naturally settle as the error shrinks instead of moving by a
            // perfectly proportional robotic fraction every command.
            const float response = iAssistSmoothType == 2
                ? (0.17f + progress * 0.14f)
                : (0.12f + progress * 0.11f);
            const float damping = iAssistSmoothType == 2 ? 0.38f : 0.30f;
            const float desiredPitchVelocity = pitchDiff * response;
            const float desiredYawVelocity = yawDiff * response;
            g_session.assistVelocityPitch +=
                (desiredPitchVelocity - g_session.assistVelocityPitch) * damping;
            g_session.assistVelocityYaw +=
                (desiredYawVelocity - g_session.assistVelocityYaw) * damping;
            const float maxVelocity = iAssistSmoothType == 2
                ? (0.42f + progress * 0.72f)
                : (0.30f + progress * 0.52f);
            pitchStep = Clamp(g_session.assistVelocityPitch,
                              -maxVelocity, maxVelocity);
            yawStep = Clamp(g_session.assistVelocityYaw,
                            -maxVelocity, maxVelocity);
        }
        g_session.assistAppliedPitch += pitchStep;
        g_session.assistAppliedYaw += yawStep;
        StageViewOnlyCommand(cmd, g_session.assistAppliedPitch,
                             g_session.assistAppliedYaw);
    }

    static bool HasDeliberateAimInput(const CUserCmd* cmd) {
        if (!cmd) return false;
        return std::abs(static_cast<int>(cmd->mousedx)) >= 2 ||
               std::abs(static_cast<int>(cmd->mousedy)) >= 2;
    }

    static void RunReleaseOnlyAssist(CUserCmd* cmd,
                                     const BallESP::MatchBall* balls,
                                     int ballCount) {
        const bool holding = (cmd->buttons & IN_ATTACK2) != 0;
        void* local = GetLocalPlayer();

        if (holding) {
            g_session.wasHolding = true;
            g_session.fired = false;
            if (!local) {
                g_session.armed = false;
                ChargeFraction(false);
                return;
            }

            Vector playerPos = {};
            const bool havePlayer = GetEntityOrigin(local, playerPos);
            const BallESP::MatchBall* observedBall = g_session.armed
                ? FindBallById(balls, ballCount, g_session.entIdx)
                : PickShotBall(balls, ballCount, playerPos, havePlayer);
            const DWORD now = GetTickCount();
            if (observedBall) {
                g_session.assistBall = *observedBall;
                g_session.assistBallSeenAt = now;
            }
            const BallESP::MatchBall* shotBall = observedBall;
            if (!shotBall && g_session.assistBall.valid &&
                now - g_session.assistBallSeenAt <= 180)
                shotBall = &g_session.assistBall;
            if (!shotBall) {
                g_session.armed = false;
                g_session.assistCorrecting = false;
                g_session.assistViewInitialized = false;
                ChargeFraction(true);
                return;
            }

            if (g_session.entIdx != shotBall->entIdx) {
                g_session.assistCorrecting = false;
                g_session.assistViewInitialized = false;
                g_session.assistIntentSide = 0;
                g_session.assistVelocityPitch = 0.0f;
                g_session.assistVelocityYaw = 0.0f;
                g_session.assistLastAimInputAt = 0;
            }

            const ShotParams params = ReadShotParams();
            float charge = ChargeFraction(true);
            const float exactCharge = ExactChargeFraction(
                local, params.minStr, params.maxStr);
            if (exactCharge >= 0.0f) charge = max(charge, exactCharge);
            g_session.lastCharge = Clamp(charge, 0.0f, 1.0f);
            g_session.entIdx = shotBall->entIdx;
            g_session.armed = true;

            const bool deliberateAimInput = HasDeliberateAimInput(cmd);
            if (deliberateAimInput) {
                g_session.assistLastAimInputAt = now;
                // Never fight a hold/flick. The first stable command starts
                // from the camera position where the user actually left it.
                g_session.assistViewInitialized = false;
                g_session.assistVelocityPitch = 0.0f;
                g_session.assistVelocityYaw = 0.0f;
            }
            const bool aimSettled = !deliberateAimInput &&
                (g_session.assistLastAimInputAt == 0 ||
                 now - g_session.assistLastAimInputAt >= 38);

            // Observe a held look or mini-flick first. Correction begins once
            // the camera has settled, so V2 complements the gesture instead
            // of dragging against it.
            if (g_session.lastCharge >= 0.58f) {
                int currentStrafe = 0;
                if (bCurveDetect) {
                    if (cmd->buttons & IN_MOVELEFT) currentStrafe = -1;
                    else if (cmd->buttons & IN_MOVERIGHT) currentStrafe = 1;
                }

                // The ballistic solver is intentionally expensive (hundreds of
                // candidate trajectories). Camera smoothing still runs on every
                // command, but the physical solution only needs refreshing at a
                // visual-rate cadence or after a meaningful intent change.
                const bool strafeChanged = g_session.assistCorrecting &&
                                           currentStrafe != g_session.strafe;
                const DWORD solveInterval = deliberateAimInput || strafeChanged
                    ? 28u : (bSilent ? 55u : 45u);
                const bool shouldSolve = !g_session.assistCorrecting ||
                    now - g_session.lastSolveAttempt >= solveInterval;
                if (shouldSolve) {
                    g_session.lastSolveAttempt = now;
                    ShotSolution solution = {};
                    int strafe = 0;
                    float groundZ = 0.0f;
                    const bool captureTarget = bSilent ||
                                               !g_session.assistCorrecting ||
                                               deliberateAimInput;
                    if (SolveUserAssist(cmd, *shotBall, g_session.lastCharge,
                                        captureTarget, solution, strafe, groundZ)) {
                        if (!bSilent && g_session.assistCorrecting) {
                            const float solutionBlend = captureTarget ? 0.58f : 0.20f;
                            solution.pitch = g_session.solution.pitch + AngleDiff(
                                solution.pitch, g_session.solution.pitch) * solutionBlend;
                            solution.yaw = g_session.solution.yaw + AngleDiff(
                                solution.yaw, g_session.solution.yaw) * solutionBlend;
                        }
                        g_session.assistCorrecting = true;
                        g_session.solution = solution;
                        g_session.strafe = strafe;
                    }
                }

                // Keep visible correction perfectly smooth between cached solves.
                // True silent remains release-only and never touches the camera.
                if (!bSilent && aimSettled && g_session.assistCorrecting)
                    StageSmoothAssist(cmd, g_session.solution, g_session.lastCharge);
            }
            return;
        }

        if (!g_session.wasHolding || !g_session.armed || !local) {
            if (bSilent && g_session.wasHolding) {
                LOG_INFO("[aim-v2-silent] release skipped: armed=%d local=%d\n",
                         g_session.armed ? 1 : 0, local ? 1 : 0);
            }
            ClearHoldState();
            ChargeFraction(false);
            return;
        }

        const BallESP::MatchBall* shotBall = FindBallById(
            balls, ballCount, g_session.entIdx);
        if (!shotBall && g_session.assistBall.valid &&
            GetTickCount() - g_session.assistBallSeenAt <= 220)
            shotBall = &g_session.assistBall;
        if (shotBall && !shotBall->held) {
            ShotSolution solution = {};
            int strafe = 0;
            float groundZ = 0.0f;
            const bool releaseGesture = HasDeliberateAimInput(cmd);
            bool solved = SolveUserAssist(
                cmd, *shotBall, g_session.lastCharge,
                bSilent || !g_session.assistCorrecting || releaseGesture,
                solution, strafe, groundZ);
            if (!solved && bSilent && g_session.assistCorrecting) {
                solution = g_session.solution;
                strafe = g_session.strafe;
                groundZ = g_session.groundZ;
                solved = solution.valid;
            }
            if (solved) {
                if (bSilent) {
                    // Shooter-style silent aim: the outgoing release command
                    // gets the exact ballistic solution; camviewangles and the
                    // camera itself remain on the user's visible direction.
                    // Finalize-only. Returning false from ClientMode::CreateMove
                    // suppresses the outer engine->SetViewAngles(cmd) copy,
                    // which is the actual Source silent-aim contract.
                    StageViewOnlyCommand(cmd, solution.pitch, solution.yaw,
                                         false, true);
                    LOG_INFO("[aim-v2-silent] staged cmd=%d charge=%.2f target=(%.1f %.1f) angle=(%.2f %.2f) robust=%d\n",
                             cmd->command_number, g_session.lastCharge,
                             solution.desiredX, solution.desiredZ,
                             solution.pitch, solution.yaw,
                             solution.robustInside);
                } else {
                    // Visible V2 closes only a bounded remainder.
                    const float basePitch = g_session.assistViewInitialized
                        ? g_session.assistAppliedPitch : cmd->viewangles.x;
                    const float baseYaw = g_session.assistViewInitialized
                        ? g_session.assistAppliedYaw : cmd->viewangles.y;
                    const float finalPitch = basePitch + Clamp(
                        AngleDiff(solution.pitch, basePitch), -1.10f, 1.10f);
                    const float finalYaw = baseYaw + Clamp(
                        AngleDiff(solution.yaw, baseYaw), -1.40f, 1.40f);
                    StageViewOnlyCommand(cmd, finalPitch, finalYaw);
                }
                StartCalibration(*shotBall, solution, groundZ, strafe);
            } else if (bSilent) {
                LOG_INFO("[aim-v2-silent] release skipped: solver failed charge=%.2f cached=%d\n",
                         g_session.lastCharge,
                         g_session.assistCorrecting ? 1 : 0);
            }
        } else if (bSilent) {
            LOG_INFO("[aim-v2-silent] release skipped: shot ball unavailable\n");
        }

        ClearHoldState();
        ChargeFraction(false);
    }

    static bool ResolveAtRelease(const BallESP::MatchBall* balls, int count,
                                 float charge, ShotSolution& result,
                                 const BallESP::MatchBall*& ballOut) {
        if (!g_session.armed) return false;
        const BallESP::MatchBall* ball = FindBallById(balls, count, g_session.entIdx);
        if (!ball || ball->held) return false;
        const ShotParams params = ReadShotParams();
        const Vector launchPos = PredictCommandBall(*ball, g_session.groundZ);
        const float distance = Length2D(g_session.solution.desiredX - launchPos.x,
                                        g_session.solution.desiredY - launchPos.y);
        if (!SolveRequested(launchPos, g_session.solution.desiredX,
                            g_session.solution.desiredY, g_session.solution.desiredZ,
                            g_session.goalCenter.x, g_session.groundZ,
                            g_session.strafe, Clamp(charge, 0.02f, 1.0f),
                            params, distance, result))
            return false;
        ballOut = ball;
        return true;
    }

    void Run(CUserCmd* cmd) {
        if (!cmd) return;
        g_finalizePending = false;
        g_finalizeViewOnly = false;
        g_finalizeSilent = false;
        g_silentCommandApplied = false;

        BallESP::MatchBall balls[MAX_BALLS];
        const int ballCount = BallESP::GetTrackedBalls(balls, MAX_BALLS);
        UpdateCalibration(balls, ballCount);

        static DWORD lastDiagMs = 0;
        auto LogBlocked = [&](const char* reason) {
            const DWORD now = GetTickCount();
            if (now - lastDiagMs < 1000) return;
            lastDiagMs = now;
            LOG_INFO("[diag][aim] %s | enabled=%d attack2=%d buttons=0x%X balls=%d armed=%d charge=%.2f\n",
                     reason, bEnabled ? 1 : 0,
                     (cmd->buttons & IN_ATTACK2) ? 1 : 0, cmd->buttons,
                     ballCount, g_session.armed ? 1 : 0, g_session.lastCharge);
        };

        if (AutoPass::OwnsInput()) {
            if (bEnabled) LogBlocked("blocked: Auto Pass owns input");
            ClearHoldState();
            ChargeFraction(false);
            return;
        }

        const bool holding = (cmd->buttons & IN_ATTACK2) != 0;
        if (!bEnabled) {
            ClearHoldState();
            ChargeFraction(false);
            return;
        }
        DumpCvarsOnce();

        // Aim Assist is deliberately separate from automatic aim: while the
        // user holds the shot it only observes charge/ball state. The sole
        // correction happens on the user's release command.
        if (iControlMode == 1) {
            RunReleaseOnlyAssist(cmd, balls, ballCount);
            return;
        }

        if (!holding) {
            if (g_session.wasHolding && !g_session.fired && g_session.armed) {
                ShotSolution releaseSolution;
                const BallESP::MatchBall* releaseBall = nullptr;
                if (ResolveAtRelease(balls, ballCount, g_session.lastCharge,
                                     releaseSolution, releaseBall)) {
                    StageAimCommand(cmd, releaseSolution.pitch, releaseSolution.yaw,
                                    g_session.strafe, true, false);
                    StartCalibration(*releaseBall, releaseSolution,
                                     g_session.groundZ, g_session.strafe);
                } else {
                    // Snapshot missing for one tick: retain the last robust solution
                    // rather than silently dropping the click assistance.
                    StageAimCommand(cmd, g_session.solution.pitch,
                                    g_session.solution.yaw, g_session.strafe, true,
                                    false);
                }
            }
            ClearHoldState();
            ChargeFraction(false);
            LogBlocked("idle: waiting for IN_ATTACK2");
            return;
        }

        if (g_session.fired) {
            StageAimCommand(cmd, g_session.solution.pitch, g_session.solution.yaw,
                            g_session.strafe, true, false);
            g_session.wasHolding = true;
            return;
        }
        g_session.wasHolding = true;

        void* local = GetLocalPlayer();
        if (!local) { LogBlocked("blocked: local player pointer unavailable"); return; }
        int myTeam = 0;
        __try {
            myTeam = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(local) + Offsets::EntOff::m_iTeamNum);
        } __except (EXCEPTION_EXECUTE_HANDLER) { LogBlocked("blocked: team read fault"); return; }
        if (myTeam != 2 && myTeam != 3) { LogBlocked("blocked: local team is not 2/3"); return; }
        const int opponentTeam = myTeam == 2 ? 3 : 2;

        Vector playerPos = {};
        const bool havePlayer = GetEntityOrigin(local, playerPos);
        const BallESP::MatchBall* shotBall = g_session.armed
            ? FindBallById(balls, ballCount, g_session.entIdx)
            : PickShotBall(balls, ballCount, playerPos, havePlayer);
        if (!shotBall) { LogBlocked("blocked: no usable shot ball"); return; }

        const ShotParams params = ReadShotParams();
        const float localCharge = ChargeFraction(true);
        float charge = localCharge;
        const float exactCharge = ExactChargeFraction(local, params.minStr, params.maxStr);
        
        
        
        if (!(bAutoFire && bSmartPower) && exactCharge >= 0.0f)
            charge = exactCharge;
        g_session.lastCharge = charge;

        const PressureInfo pressure = AssessShotPressure(opponentTeam, shotBall->pos);
        const bool urgentPressure =
            pressure.score >= 0.35f && pressure.eta <= 0.50f;
        float armThreshold = flSmooth > 0.05f ? 0.84f : 0.94f;
        if (iControlMode == 1)
            armThreshold = 0.45f;
        if (bAutoFire && bSmartPower && urgentPressure)
            armThreshold = 0.60f;
        const bool refreshAssist = iControlMode == 1 && charge >= armThreshold;
        if ((!g_session.armed || refreshAssist) && charge >= armThreshold) {
            const DWORD now = GetTickCount();
            const DWORD solveInterval = iControlMode == 1 ? 45 : 160;
            if (now - g_session.lastSolveAttempt >= solveInterval) {
                g_session.lastSolveAttempt = now;
                int strafe = 0;
                if (bCurveDetect) {
                    if (cmd->buttons & IN_MOVELEFT) strafe = -1;
                    else if (cmd->buttons & IN_MOVERIGHT) strafe = 1;
                }
                Vector goalCenter;
                if (!FindOpponentGoal(opponentTeam, goalCenter)) {
                    LogBlocked("blocked: opponent goal entity unavailable");
                    return;
                }
                float groundZ = goalCenter.z;
                BallESP::GetFieldGround(groundZ);
                const KeeperInfo keeper = FindKeeper(opponentTeam, goalCenter);
                const KeeperPhysics keeperPhysics = ReadKeeperPhysics();
                const Vector solveBall = PredictCommandBall(*shotBall, groundZ);
                ShotSolution solution;
                float targetCharge = bAutoFire ? 1.0f : max(0.02f, charge);
                bool solved = false;
                if (iControlMode == 1) {
                    Vector cameraAim = {}, desired = {};
                    const float distance = Length2D(goalCenter.x - solveBall.x,
                                                    goalCenter.y - solveBall.y);
                    if (CameraGoalIntersection(goalCenter, solveBall, cmd, cameraAim) &&
                        BuildAssistTarget(cameraAim, goalCenter, groundZ,
                                          distance, 0, desired)) {
                        if (bAutoFire) {
                            solved = SelectAssistPowerAndTarget(
                                solveBall, goalCenter, groundZ, desired, strafe,
                                charge, pressure, params, solution, targetCharge);
                        } else {
                            solved = SolveRequested(
                                solveBall, desired.x, desired.y, desired.z,
                                goalCenter.x, groundZ, strafe, targetCharge,
                                params, distance, solution);
                        }
                        if (solved) {
                            const float correction = max(
                                fabsf(AngleDiff(solution.pitch, cmd->viewangles.x)),
                                fabsf(AngleDiff(solution.yaw, cmd->viewangles.y)));
                            const float assistFov = Clamp(flAssistFov, 1.0f, 30.0f);
                            if (correction > assistFov) solved = false;
                        }
                    }
                } else if (bAutoFire) {
                    solved = SelectPowerAndTarget(
                        solveBall, goalCenter, groundZ, keeper, keeperPhysics,
                        strafe, charge, pressure, params, solution, targetCharge);
                } else {
                    solved = SelectTarget(
                        solveBall, goalCenter, groundZ, keeper, keeperPhysics,
                        strafe, targetCharge, params, solution);
                }
                if (solved) {
                    g_session.armed = true;
                    g_session.entIdx = shotBall->entIdx;
                    g_session.strafe = strafe;
                    g_session.targetCharge = targetCharge;
                    g_session.pressure = pressure.score;
                    g_session.groundZ = groundZ;
                    g_session.goalCenter = goalCenter;
                    g_session.solution = solution;
                } else {
                    if (iControlMode == 1) g_session.armed = false;
                    LogBlocked("blocked: ballistic solver found no target");
                }
            }
        }

        if (!g_session.armed) { LogBlocked("waiting: charge below arm threshold"); return; }

        
        
        
        const float aimLeadCharge = iSmoothType == 3 ? 0.0f
            : (iControlMode == 1 ? 0.10f : (flSmooth > 0.05f ? 0.16f : 0.06f));
        if (bAutoFire &&
            charge < max(0.02f, g_session.targetCharge - aimLeadCharge))
            return;

        const bool chargeReady = charge + 0.005f >= g_session.targetCharge;
        bool aligned = true;
        if (flSmooth > 0.001f || iSmoothType == 3) {
            const float pitchDiff = AngleDiff(g_session.solution.pitch, cmd->viewangles.x);
            const float yawDiff = AngleDiff(g_session.solution.yaw, cmd->viewangles.y);
            const float amount = Clamp(flSmooth, 0.0f, 1.0f);
            if (iSmoothType == 3) {
                
                
                aligned = chargeReady;
                if (chargeReady)
                    StageAimCommand(cmd, g_session.solution.pitch,
                                    g_session.solution.yaw,
                                    g_session.strafe, false, false);
            } else {
                float pitchStep = pitchDiff;
                float yawStep = yawDiff;
                if (iSmoothType == 1) {
                    const float maxStep = 0.35f + (1.0f - amount) * 5.5f;
                    pitchStep = Clamp(pitchDiff, -maxStep, maxStep);
                    yawStep = Clamp(yawDiff, -maxStep, maxStep);
                } else if (iSmoothType == 2) {
                    const float error = max(fabsf(pitchDiff), fabsf(yawDiff));
                    const float factor = Clamp(
                        0.045f + (1.0f - amount) * 0.30f +
                        Clamp(error / 18.0f, 0.0f, 1.0f) *
                            (0.42f + (1.0f - amount) * 0.18f),
                        0.045f, 0.92f);
                    pitchStep *= factor;
                    yawStep *= factor;
                } else {
                    const float factor = Clamp(1.0f - amount, 0.06f, 1.0f);
                    pitchStep *= factor;
                    yawStep *= factor;
                }
                cmd->viewangles.x += pitchStep;
                cmd->viewangles.y += yawStep;
                aligned = fabsf(AngleDiff(g_session.solution.pitch, cmd->viewangles.x)) < 1.15f &&
                          fabsf(AngleDiff(g_session.solution.yaw, cmd->viewangles.y)) < 1.15f;
                StageAimCommand(cmd, cmd->viewangles.x, cmd->viewangles.y,
                                g_session.strafe, false);
            }
        } else {
            StageAimCommand(cmd, g_session.solution.pitch, g_session.solution.yaw,
                            g_session.strafe, false, false);
        }

        if (bAutoFire && chargeReady && aligned) {
            ShotSolution releaseSolution;
            const BallESP::MatchBall* releaseBall = nullptr;
            if (ResolveAtRelease(balls, ballCount, charge,
                                 releaseSolution, releaseBall)) {
                StageAimCommand(cmd, releaseSolution.pitch, releaseSolution.yaw,
                                g_session.strafe, true, false);
                g_session.solution = releaseSolution;
                g_session.fired = true;
                StartCalibration(*releaseBall, releaseSolution,
                                 g_session.groundZ, g_session.strafe);
            }
        }

        static DWORD lastDebug = 0;
        const DWORD now = GetTickCount();
        if (bDebug && now - lastDebug > 300) {
            lastDebug = now;
            const ShotSolution& s = g_session.solution;
            LOG_INFO("aim: profile=%d mode=%d curve=%d charge=%.2f targetPower=%.2f pressure=%.2f target=(%.1f %.1f %.1f) aim=(%.2f %.2f) miss=(%.2f %.2f) spread=(%.1f %.1f) robust=%d/8 t=%.2f\n",
                     iProfile, iAimMode, g_session.strafe, charge,
                     g_session.targetCharge, g_session.pressure,
                     s.desiredX, s.desiredY, s.desiredZ, s.pitch, s.yaw,
                     s.missX, s.missZ, s.uncertaintyX, s.uncertaintyZ,
                     s.robustInside, s.rawCross.time);
        }
    }

    void UpdateShotMarker(CUserCmd* cmd) {
        static DWORD lastSolveAt = 0;
        auto invalidate = [&]() {
            ShotMarkerSnapshot empty;
            PublishShotMarker(empty);
            MarkerChargeFraction(false, ShotParams{});
            lastSolveAt = 0;
        };

        if (!cmd || (!bShotMarker3D && !bShotMarkerPath) ||
            AutoPass::OwnsInput()) {
            invalidate();
            return;
        }
        const bool charging = (cmd->buttons & IN_ATTACK2) != 0;
        // Shot Prediction represents a charged shot only. Without an active
        // charge bar there is no marker, line or resting camera projection.
        if (!charging) {
            invalidate();
            return;
        }

        void* local = GetLocalPlayer();
        if (!local) { invalidate(); return; }
        int myTeam = 0;
        __try {
            myTeam = *reinterpret_cast<int*>(
                reinterpret_cast<uintptr_t>(local) + Offsets::EntOff::m_iTeamNum);
        } __except (EXCEPTION_EXECUTE_HANDLER) { invalidate(); return; }
        if (myTeam != 2 && myTeam != 3) { invalidate(); return; }

        Vector playerPos = {};
        if (!GetEntityOrigin(local, playerPos)) { invalidate(); return; }
        Vector goalCenter = {};
        if (!FindOpponentGoal(myTeam == 2 ? 3 : 2, goalCenter)) {
            invalidate();
            return;
        }
        const float goalDistance = Length2D(goalCenter.x - playerPos.x,
                                            goalCenter.y - playerPos.y);

        BallESP::MatchBall balls[MAX_BALLS];
        const int ballCount = BallESP::GetTrackedBalls(balls, MAX_BALLS);
        const BallESP::MatchBall* shotBall =
            PickShotBall(balls, ballCount, playerPos, true);
        // The shot marker describes the local player's next touch/shot, not an
        // arbitrary ball elsewhere on the field. Normal dribbling has no holder
        // EHANDLE, so ownership is the verified standing reach plus interpolation
        // tolerance, matching the visual possession heuristic.
        if (!shotBall) { invalidate(); return; }
        const float ballDx = shotBall->pos.x - playerPos.x;
        const float ballDy = shotBall->pos.y - playerPos.y;
        const float ballDz = fabsf(shotBall->pos.z - playerPos.z);
        const float controlRadius = Clamp(
            GetCvarF("sv_ball_standing_reach", 40.0f) + 32.0f,
            55.0f, 90.0f);
        if (Length2D(ballDx, ballDy) > controlRadius || ballDz > 115.0f) {
            invalidate();
            return;
        }
        float groundZ = goalCenter.z;
        BallESP::GetFieldGround(groundZ);
        Vector referenceOrigin = { playerPos.x, playerPos.y, groundZ + 4.5f };
        if (shotBall) referenceOrigin = shotBall->pos;
        const bool useShotPhysics = charging && shotBall != nullptr;

        const ShotParams params = ReadShotParams();
        float charge = 0.0f;
        if (charging) {
            charge = MarkerChargeFraction(true, params);
            const float exactCharge = ExactChargeFraction(local, params.minStr, params.maxStr);
            if (exactCharge >= 0.0f) charge = max(charge, exactCharge);
            if (bEnabled && g_session.wasHolding)
                charge = max(charge, g_session.lastCharge);
            charge = Clamp(charge, 0.0f, 1.0f);
        } else {
            MarkerChargeFraction(false, params);
        }

        const DWORD now = GetTickCount();
        if (lastSolveAt && now - lastSolveAt < 35)
            return;
        lastSolveAt = now;

        const Vector launchPos = shotBall
            ? PredictCommandBall(*shotBall, groundZ)
            : referenceOrigin;
        Vector cameraAim = {};
        const bool cameraOnGoalSide =
            CameraGoalIntersection(goalCenter, referenceOrigin, cmd, cameraAim);
        int strafe = 0;
        if (cmd->buttons & IN_MOVELEFT) strafe = -1;
        else if (cmd->buttons & IN_MOVERIGHT) strafe = 1;

        CrossResult nominalGoal = {};
        if (useShotPhysics) {
            nominalGoal = EvaluateShot(
                launchPos, cmd->viewangles.x, cmd->viewangles.y,
                goalCenter.y, strafe, charge, params);
        }
        const bool cameraGoalCorridor = cameraOnGoalSide &&
            fabsf(cameraAim.x - goalCenter.x) <= GOAL_HALF_WIDTH + 210.0f &&
            cameraAim.z >= groundZ - 150.0f &&
            cameraAim.z <= groundZ + GOAL_HEIGHT + 220.0f;
        const bool physicsGoalCorridor = nominalGoal.crossed &&
            fabsf(nominalGoal.x - goalCenter.x) <= GOAL_HALF_WIDTH + 450.0f &&
            nominalGoal.z >= groundZ - 150.0f &&
            nominalGoal.z <= groundZ + GOAL_HEIGHT + 360.0f;
        const bool goalAnchored = goalDistance <= 1500.0f &&
            (useShotPhysics ? physicsGoalCorridor : cameraGoalCorridor);

        Vector expectedImpact = {};
        Vector markerPath[SHOT_MARKER_PATH_POINTS] = {};
        int markerPathCount = 0;
        if (goalAnchored && !useShotPhysics) {
            
            
            
            
            
            Vector minimumShotAim = {};
            const bool haveMinimumShotAim = RayGoalIntersection(
                launchPos, params.groundMinAngle, cmd->viewangles.y,
                goalCenter.y, minimumShotAim);
            expectedImpact = {
                cameraAim.x,
                goalCenter.y,
                haveMinimumShotAim
                ? max(cameraAim.z, minimumShotAim.z)
                : max(cameraAim.z, groundZ + 4.5f)
            };
            if (bShotMarkerPath) {
                markerPathCount = SHOT_MARKER_PATH_POINTS;
                for (int i = 0; i < markerPathCount; ++i) {
                    const float t = static_cast<float>(i) /
                                    static_cast<float>(markerPathCount - 1);
                    markerPath[i] = {
                        launchPos.x + (expectedImpact.x - launchPos.x) * t,
                        launchPos.y + (expectedImpact.y - launchPos.y) * t,
                        launchPos.z + (expectedImpact.z - launchPos.z) * t
                    };
                }
            }
        } else if (goalAnchored) {
            
            
            
            const float distance = Length2D(goalCenter.x - launchPos.x,
                                            goalCenter.y - launchPos.y);
            float biasX = 0.0f, biasZ = 0.0f;
            CalibrationBias(distance, strafe, biasX, biasZ);
            expectedImpact = {
                nominalGoal.x + biasX,
                goalCenter.y,
                nominalGoal.z + biasZ
            };
            if (bShotMarkerPath) {
                markerPathCount = BuildShotMarkerPath(
                    launchPos, cmd->viewangles.x, cmd->viewangles.y,
                    strafe, charge, nominalGoal.time, params,
                    markerPath, SHOT_MARKER_PATH_POINTS);
                for (int i = 0; i < markerPathCount; ++i) {
                    const float t = markerPathCount > 1
                        ? static_cast<float>(i) / static_cast<float>(markerPathCount - 1)
                        : 1.0f;
                    markerPath[i].x += biasX * t;
                    markerPath[i].z = max(markerPath[i].z + biasZ * t,
                                          groundZ + 4.5f);
                }
                if (markerPathCount > 0)
                    markerPath[markerPathCount - 1] = expectedImpact;
            }
        } else if (!useShotPhysics) {
            
            
            
            Vector rayOrigin = {}, rayDirection = {};
            float rayPitch = 0.0f, rayYaw = 0.0f;
            CameraRay(referenceOrigin, cmd, rayOrigin, rayPitch, rayYaw,
                      rayDirection);
            float rayTime = 900.0f;
            const float markerGround = groundZ + 4.5f;
            if (rayDirection.z < -0.001f) {
                const float groundTime = (markerGround - rayOrigin.z) /
                                         rayDirection.z;
                if (_finite(groundTime) && groundTime > 0.0f)
                    rayTime = Clamp(groundTime, 160.0f, 1800.0f);
            }
            expectedImpact = {
                rayOrigin.x + rayDirection.x * rayTime,
                rayOrigin.y + rayDirection.y * rayTime,
                Clamp(rayOrigin.z + rayDirection.z * rayTime,
                      markerGround, groundZ + 500.0f)
            };
            if (bShotMarkerPath) {
                markerPathCount = SHOT_MARKER_PATH_POINTS;
                for (int i = 0; i < markerPathCount; ++i) {
                    const float t = static_cast<float>(i) /
                                    static_cast<float>(markerPathCount - 1);
                    markerPath[i] = {
                        launchPos.x + (expectedImpact.x - launchPos.x) * t,
                        launchPos.y + (expectedImpact.y - launchPos.y) * t,
                        launchPos.z + (expectedImpact.z - launchPos.z) * t
                    };
                }
            }
        } else {
            float flightTime = 0.0f;
            if (!EvaluateGroundImpact(
                    launchPos, cmd->viewangles.x, cmd->viewangles.y,
                    strafe, charge, groundZ, params,
                    expectedImpact, flightTime)) {
                invalidate();
                return;
            }
            if (bShotMarkerPath)
                markerPathCount = BuildShotMarkerPath(
                    launchPos, cmd->viewangles.x, cmd->viewangles.y,
                    strafe, charge, flightTime, params,
                    markerPath, SHOT_MARKER_PATH_POINTS);
            if (markerPathCount > 0) {
                for (int i = 0; i < markerPathCount; ++i)
                    markerPath[i].z = max(markerPath[i].z, groundZ + 4.5f);
                markerPath[markerPathCount - 1] = expectedImpact;
            }
        }

        ShotMarkerSnapshot marker;
        expectedImpact.z = max(expectedImpact.z, groundZ + 4.5f);
        marker.approachSignY = expectedImpact.y >= playerPos.y ? 1.0f : -1.0f;
        marker.goalAnchored = goalAnchored;
        marker.impact = expectedImpact;
        marker.goalCenter = goalCenter;
        marker.charge = charge;
        marker.pathCount = markerPathCount;
        for (int i = 0; i < marker.pathCount; ++i)
            marker.path[i] = markerPath[i];
        if (marker.pathCount > 0)
            marker.path[marker.pathCount - 1] = marker.impact;
        marker.tick = now;

        marker.insideGoal = goalAnchored &&
            fabsf(expectedImpact.x - goalCenter.x) <= GOAL_HALF_WIDTH - 3.0f &&
            expectedImpact.z >= groundZ + 3.0f &&
            expectedImpact.z <= groundZ + GOAL_HEIGHT - 3.0f;
        const float markerDistance = Distance3D(launchPos, expectedImpact);
        marker.valid = _finite(expectedImpact.x) && _finite(expectedImpact.y) &&
            _finite(expectedImpact.z) && markerDistance >= 20.0f &&
            markerDistance <= 6000.0f;
        PublishShotMarker(marker);
    }

    void FinalizeCommand(CUserCmd* cmd) {
        if (!g_finalizePending || !cmd) return;
        if (g_finalizeCommandNumber != 0 &&
            cmd->command_number != g_finalizeCommandNumber) {
            g_finalizePending = false;
            g_finalizeViewOnly = false;
            g_finalizeSilent = false;
            return;
        }
        if (g_finalizeViewOnly) {
            ApplyViewOnlyCommand(cmd, g_finalizePitch, g_finalizeYaw);
        } else {
            WriteAimCommand(cmd, g_finalizePitch, g_finalizeYaw,
                            g_finalizeStrafe, g_finalizeRelease);
        }
        if (g_finalizeSilent) {
            g_silentCommandApplied = true;
            LOG_INFO("[aim-v2-silent] finalized cmd=%d; CreateMove will return false\n",
                     cmd->command_number);
        }
        g_finalizePending = false;
        g_finalizeViewOnly = false;
        g_finalizeSilent = false;
    }
}
