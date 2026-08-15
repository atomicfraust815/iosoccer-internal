#include "features/ball_esp.hpp"
#include "features/ball_trail.hpp"
#include "features/auto_gk.hpp"
#include "features/auto_pass.hpp"
#include "features/aim_shot.hpp"
#include "features/view.hpp"
#include "features/offside.hpp"
#include "features/aerial.hpp"
#include "features/net_info.hpp"
#include "features/radar.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"
#include <cstdio>
#include <atomic>
#include <cmath>
#include <cstring>
#include <Windows.h>

namespace BallESP {

    static HMODULE GetClientModule() {
        static HMODULE hClient = GetModuleHandleA("client.dll");
        return hClient;
    }

    static bool IsAddrInModule(uintptr_t addr, HMODULE module) {
        if (!module || !addr) return false;

        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

        uintptr_t base = reinterpret_cast<uintptr_t>(module);
        uintptr_t end = base + nt->OptionalHeader.SizeOfImage;
        return addr >= base && addr < end;
    }

    // -----------------------------------------------------------------------
    // Entity helpers
    // -----------------------------------------------------------------------
    static bool bFirstRun = true;

    static bool IsFiniteVec(const Vector& v) {
        return _finite(v.x) && _finite(v.y) && _finite(v.z);
    }

    static bool GetEntityOrigin(void* pEnt, Vector& out) {
        if (!pEnt) return false;
        HMODULE hClient = GetClientModule();
        if (!hClient) return false;

        void* pRenderable = (void*)((uintptr_t)pEnt + 8);
        uintptr_t* vtab = *(uintptr_t**)pRenderable;
        if (!vtab || !IsAddrInModule((uintptr_t)vtab, hClient)) return false;
        uintptr_t fnAddr = vtab[1];
        if (!fnAddr || !IsAddrInModule(fnAddr, hClient)) return false;

        using GetFn = const Vector& (__fastcall*)(void*);
        __try {
            out = ((GetFn)fnAddr)(pRenderable);
            if (IsFiniteVec(out) && fabsf(out.x) < 1000000.0f && fabsf(out.y) < 1000000.0f && fabsf(out.z) < 1000000.0f)
                return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }

        uintptr_t* entVtab = *(uintptr_t**)pEnt;
        if (!entVtab || !IsAddrInModule((uintptr_t)entVtab, hClient)) return false;
        uintptr_t entFn = entVtab[7];
        if (!entFn || !IsAddrInModule(entFn, hClient)) return false;

        __try {
            out = ((GetFn)entFn)(pEnt);
            return IsFiniteVec(out) && fabsf(out.x) < 1000000.0f && fabsf(out.y) < 1000000.0f && fabsf(out.z) < 1000000.0f;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return false;
    }

    struct ClientClass {
        void* createFn;
        void* createEventFn;
        const char* networkName;
    };

    static const char* GetEntityClassName(void* pEnt) {
        if (!pEnt) return nullptr;
        HMODULE hClient = GetClientModule();
        if (!hClient) return nullptr;

        void* netIf = (void*)((uintptr_t)pEnt + 16);
        uintptr_t* vtab = *(uintptr_t**)netIf;
        if (!vtab || !IsAddrInModule((uintptr_t)vtab, hClient)) return nullptr;
        uintptr_t fnAddr = vtab[2];
        if (!fnAddr || !IsAddrInModule(fnAddr, hClient)) return nullptr;

        using GetClassFn = ClientClass* (__fastcall*)(void*);
        __try {
            ClientClass* cc = ((GetClassFn)fnAddr)(netIf);
            if (cc && cc->networkName && IsAddrInModule((uintptr_t)cc->networkName, hClient))
                return cc->networkName;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return nullptr;
    }

    static BallKind ClassifyBallName(const char* name) {
        if (!name) return BallKind::Unknown;
        if (strcmp(name, "CMatchBall") == 0 || strcmp(name, "C_MatchBall") == 0)
            return BallKind::Match;
        if (strcmp(name, "CPlayerBall") == 0 || strcmp(name, "C_PlayerBall") == 0)
            return BallKind::Player;
        if (strcmp(name, "CBall") == 0 || strcmp(name, "C_Ball") == 0)
            return BallKind::Base;
        if (strcmp(name, "CReplayBall") == 0 || strcmp(name, "C_ReplayBall") == 0)
            return BallKind::Replay;
        return BallKind::Unknown;
    }

    static bool IsBallName(const char* name) {
        return ClassifyBallName(name) != BallKind::Unknown;
    }

    // The actual MATCH ball (not a training player_ball). During live play
    // there's only the match ball, but prefer the CMatchBall class explicitly.
    static bool IsMatchBallName(const char* name) {
        return ClassifyBallName(name) == BallKind::Match;
    }

    static bool IsEntityDormant(void* pEnt) {
        if (!pEnt) return true;
        __try {
            auto* networkable = reinterpret_cast<IClientNetworkable*>(
                reinterpret_cast<unsigned char*>(pEnt) + 16);
            return networkable->IsDormant();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return true;
        }
    }

    static bool IsPlayerName(const char* name) {
        if (!name) return false;
        // Server DT class name for players is "CSDKPlayer" (GetClientClass's
        // networkName). Match generously to survive naming quirks.
        return strstr(name, "SDKPlayer") != nullptr;
    }

    // Read a networked field from an entity base at a fixed RecvProp offset,
    // SEH-guarded (a torn-down / dormant entity can otherwise fault). Offsets
    // are IDA-confirmed (see offsets.hpp EntOff).
    static bool ReadEntInt(void* pEnt, std::size_t off, int& out) {
        __try {
            out = *reinterpret_cast<int*>((uintptr_t)pEnt + off);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    static bool ReadEntFloat(void* pEnt, std::size_t off, float& out) {
        __try {
            out = *reinterpret_cast<float*>((uintptr_t)pEnt + off);
            return _finite(out) != 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    // The local player entity (deref the client.dll global). Null when not
    // in-game / spectating with no owned player.
    static void* GetLocalPlayer() {
        return Interfaces::GetLocalPlayerEntity();
    }


    // -----------------------------------------------------------------------
    // Per-ball state
    // -----------------------------------------------------------------------
    static constexpr int MAX_BALLS = 32;
    static constexpr int TRAIL_SIZE = 112;              
    static constexpr DWORD TRAIL_LIFETIME_MS = 3200;    
    static constexpr DWORD TRAIL_SAMPLE_MS = 30;
    static constexpr float TRAIL_SAMPLE_DIST = 1.2f;

    struct TrailPoint {
        Vector pos = {};
        DWORD tick = 0;
        float speed = 0.0f;
    };

    struct BallState {
        int     entIdx      = -1;
        TrailPoint trailBuf[TRAIL_SIZE];
        int     trailIdx    = 0;
        int     trailCount  = 0;
        Vector  prevPos     = {};
        Vector  lastVel     = {};
        bool    velocityInit = false;
        DWORD   lastPredMs  = 0;
        DWORD   lastPredSolveMs = 0;
        DWORD   lastSeenMs  = 0;
        DWORD   lastSampleMs = 0;
        bool    bFirstPosOK = false;

        // Constant-acceleration filter (alpha-beta-gamma / fixed-gain Kalman).
        // filtP/V/A are the smoothed position, velocity and acceleration; the
        // smoothed velocity is what feeds the prediction sim (instead of the
        // smoothed EstimateAbsVelocity derivative), and filtA captures the observed
        // in-air curve. See UpdateFilter().
        Vector  filtP       = {};
        Vector  filtV       = {};
        Vector  filtA       = {};
        DWORD   lastFilterMs = 0;
        bool    bFilterInit = false;

        // Per-arc prediction state. The current ImGui renderer is redrawn every
        // frame, so a valid landing can move through a time-based smoother; it
        // no longer needs the large static deadband required by old duration
        // debug overlays.
        int     predState    = 0;      // 0=IDLE, 2=ACTIVE (see DrawPrediction)
        Vector  predLanding  = {};     // smoothed landing point actually drawn
        float   predTimeToLand = 0.0f; // remaining flight at last physical solve
        bool    predValid    = false;  // draw predLanding?
        Vector  predCand     = {};     // candidate landing awaiting confirmation
        int     predCandCount = 0;
        DWORD   predCandSinceMs = 0;
        DWORD   lastPredLogMs = 0;     // throttle for the prediction diagnostic

        // Curve (Magnus) estimate. The game curves the ball with
        // vel += (spin x vel)*k each physics tick (CBall::VPhysicsUpdate in the
        // server source). For side-curl the spin axis is vertical, so that cross
        // product just ROTATES the horizontal velocity at a ~constant rate — the
        // ball follows a circular horizontal arc. We can't read the spin
        // (not networked to the client), but we CAN measure that turn rate from
        // how the game velocity's heading rotates between ticks, then replicate
        // the arc in SimLanding by rotating the sim velocity at the same rate.
        // (This replaced an additive lateral-accel term that over-integrated.)
        Vector  curvePrevVel  = {};
        float   curveTurnRate = 0.0f;   // rad/s, smoothed horizontal turn rate
        float   verticalSpinAccel = 0.0f; // observed Magnus-like Z accel (u/s^2)
        float   curveOmegaWindow[5] = {}; // recent raw turn samples for median rejection
        int     curveOmegaCount = 0;
        int     curveOmegaIndex = 0;
        DWORD   curveLastMs   = 0;
        bool    curveInit     = false;
    };

    enum { PRED_IDLE = 0, PRED_ACTIVE = 2 };

    static void ResetPredictionState(BallState& st) {
        st.predState = PRED_IDLE;
        st.predValid = false;
        st.predCandCount = 0;
        st.predCandSinceMs = 0;
        st.lastPredMs = 0;
        st.lastPredSolveMs = 0;
        st.predTimeToLand = 0.0f;
    }

    static BallState g_balls[MAX_BALLS];
    static int       g_ballCount = 0;
    static bool      g_ballsInited = false;

    static SRWLOCK g_trailSnapshotLock = SRWLOCK_INIT;
    static TrailRenderSnapshot g_trailSnapshot = {};
    static SRWLOCK g_glowRenderLock = SRWLOCK_INIT;
    static GlowRenderSnapshot g_glowRenderSnapshot = {};

    bool GetTrailRenderSnapshot(TrailRenderSnapshot& out) {
        AcquireSRWLockShared(&g_trailSnapshotLock);
        out = g_trailSnapshot;
        ReleaseSRWLockShared(&g_trailSnapshotLock);
        return out.pathCount > 0;
    }

    bool GetGlowRenderSnapshot(GlowRenderSnapshot& out) {
        AcquireSRWLockShared(&g_glowRenderLock);
        out = g_glowRenderSnapshot;
        ReleaseSRWLockShared(&g_glowRenderLock);
        return out.count > 0;
    }

    void CaptureGlowRenderSnapshot() {
        GlowRenderSnapshot next = {};
        next.frameTick = GetTickCount();

        if ((bTrail || BallGlow::bEnabled) &&
            Interfaces::entityList && g_ballsInited) {
            for (int bi = 0; bi < g_ballCount && next.count < TRAIL_RENDER_MAX_PATHS; ++bi) {
                const BallState& st = g_balls[bi];
                if (st.entIdx < 0 || next.frameTick - st.lastSeenMs > 250) continue;
                IClientEntity* ent = Interfaces::entityList->GetClientEntity(st.entIdx);
                if (!ent || IsEntityDormant((void*)ent)) continue;
                Vector renderPos = {};
                if (!GetEntityOrigin((void*)ent, renderPos)) continue;
                next.positions[next.count++] = renderPos;
            }
        }

        AcquireSRWLockExclusive(&g_glowRenderLock);
        g_glowRenderSnapshot = next;
        ReleaseSRWLockExclusive(&g_glowRenderLock);
    }

    // Ground plane Z for the prediction, recomputed EVERY Run() from the
    // players' feet (median of C_SDKPlayer origins). Soccer pitches are flat,
    // so one shared plane is correct — and deriving it live from the players
    // (rather than from a running-minimum of the ball's own Z) makes it:
    //   - self-resetting (recomputed each frame, no stale/poisoned state that
    //     survives a goal/respawn/map change),
    //   - identical on every client (feet position is networked), so host and
    //     joiner predict the same landing,
    //   - impossible to poison with a stray low ball Z.
    // This replaced the old g_fieldZ running-minimum, which caused the "draws
    // below the map / stops working / differs per client" bugs.
    static float     g_groundZ    = 0.0f;   // = players-feet median + g_ballRestOffset
    static bool      g_hasGround  = false;  // false when no players seen this frame

    // Ball rests with its CENTER ~one radius above the pitch, so the plane the
    // ball's center lands on is feet + this offset. Auto-calibrated (EMA of
    // ball-center-Z minus feet-Z while the ball is slow and near the ground)
    // so it adapts to the actual ball size; a resting ball then reads height≈0
    // instead of being mis-classified as airborne. Clamped to a sane range.
    static constexpr float BALL_PHYS_RADIUS = 4.5f;
    static constexpr float g_ballRestOffset = BALL_PHYS_RADIUS;

    // Snapshot of the tracked match ball, exposed to the Auto-GK (see header).
    static MatchBall g_matchBall = {};
    const MatchBall& GetMatchBall() { return g_matchBall; }

    static MatchPred g_matchPred = {};
    static Vector g_predAll[MAX_BALLS] = {};
    static int    g_predAllCount = 0;

    struct PredictionRenderSnapshot {
        MatchPred match = {};
        int allCount = 0;
        Vector all[MAX_BALLS] = {};
    };
    static SRWLOCK g_predictionSnapshotLock = SRWLOCK_INIT;
    static PredictionRenderSnapshot g_predictionSnapshot = {};

    static void PublishPredictionSnapshot(bool visible) {
        PredictionRenderSnapshot next = {};
        if (visible) {
            next.match = g_matchPred;
            next.allCount = g_predAllCount;
            for (int i = 0; i < g_predAllCount && i < MAX_BALLS; ++i)
                next.all[i] = g_predAll[i];
        }
        AcquireSRWLockExclusive(&g_predictionSnapshotLock);
        g_predictionSnapshot = next;
        ReleaseSRWLockExclusive(&g_predictionSnapshotLock);
    }

    bool GetMatchPrediction(MatchPred& out) {
        AcquireSRWLockShared(&g_predictionSnapshotLock);
        out = g_predictionSnapshot.match;
        ReleaseSRWLockShared(&g_predictionSnapshotLock);
        return out.valid;
    }

    int GetAllPredictions(Vector* out, int maxOut) {
        if (!out || maxOut <= 0) return 0;
        AcquireSRWLockShared(&g_predictionSnapshotLock);
        int n = 0;
        for (int i = 0; i < g_predictionSnapshot.allCount && n < maxOut; ++i)
            out[n++] = g_predictionSnapshot.all[i];
        ReleaseSRWLockShared(&g_predictionSnapshotLock);
        return n;
    }

    // Snapshots of ALL tracked balls this frame (for the GK "all balls" mode).
    static MatchBall g_ballSnaps[MAX_BALLS] = {};
    static int       g_ballSnapCount = 0;
    int GetTrackedBalls(MatchBall* out, int maxOut) {
        int n = 0;
        for (int i = 0; i < g_ballSnapCount && n < maxOut; ++i)
            out[n++] = g_ballSnaps[i];
        return n;
    }

    static bool EstimateEntityVelocity(void* pEnt, Vector& out) {
        HMODULE hClient = GetClientModule();
        if (!hClient) return false;

        const std::uintptr_t velFnAddr = Offsets::GetEstimateAbsVelocityAddress(hClient);
        if (!velFnAddr || !IsAddrInModule(velFnAddr, hClient)) return false;

        using EstimateAbsVelFn = void (__fastcall*)(void*, Vector*);
        auto fn = reinterpret_cast<EstimateAbsVelFn>(velFnAddr);

        __try {
            fn(pEnt, &out);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool GetEntityVelocity(void* ent, Vector& out) { return EstimateEntityVelocity(ent, out); }

    static float Dist3D(const Vector& a, const Vector& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        const float dz = a.z - b.z;
        return sqrtf(dx * dx + dy * dy + dz * dz);
    }

    static float Speed3D(const Vector& v) {
        return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
    }

    static float GetCvarFloat(const char* name, float fallback) {
        if (!Interfaces::cvar || !name) return fallback;
        ConVar* cv = Interfaces::cvar->FindVar(name);
        if (!cv || cv == (ConVar*)Interfaces::cvar || !_finite(cv->m_fValue)) return fallback;
        return cv->m_fValue;
    }

    static float GetObservedStateDelay() {
        return Net::ObservedStateDelay(0.5f);
    }

    // Read live: replicated physics cvars can change after a server/map change.
    static float GetGravity() {
        const float g = GetCvarFloat("sv_gravity", 800.0f);
        return g > 1.0f ? g : 800.0f;
    }

    // VPhysics' exact sphere drag lives in the closed physics backend. Use a
    
    // frame-rate-dependent magic multiplier. 0.20/s matches the old 0.996/20ms
    // baseline, now consistently applied to the full velocity vector.
    static float GetLinearDragRate() {
        if (GetCvarFloat("sv_ball_drag_enabled", 1.0f) < 0.5f) return 0.0f;
        float coeff = GetCvarFloat("sv_ball_dragcoeff", 1.0f);
        if (coeff < 0.0f) coeff = 0.0f;
        if (coeff > 5.0f) coeff = 5.0f;
        return 0.20f * coeff;
    }

    // Maximum plausible horizontal turn from the live kick-spin cvars. The
    // server applies (spin x velocity) * 1e-6 * magnus_coeff, so the resulting
    // heading rate is approximately spin * 1e-6 * coeff. A small margin covers
    // pitch scaling and the random default spin without admitting collision /
    // interpolation spikes as several seconds of fake curve.
    static float GetCurveTurnLimit() {
        static float cached = 0.85f;
        static DWORD lastReadMs = 0;
        const DWORD now = GetTickCount();
        if (!lastReadMs || now - lastReadMs >= 1000) {
            float kickSpin = fabsf(GetCvarFloat("sv_ball_spin", 6000.0f));
            float randomSpin = fabsf(GetCvarFloat("sv_ball_defaultspin", 150.0f));
            float magnus = fabsf(GetCvarFloat("sv_ball_magnus_coeff", 100.0f));
            float limit = (kickSpin + randomSpin) * 1e-6f * magnus * 1.35f;
            if (limit < 0.12f) limit = 0.12f;
            if (limit > 2.00f) limit = 2.00f;
            cached = limit;
            lastReadMs = now;
        }
        return cached;
    }

    // Public wrappers for the Auto-GK (declared in the header).
    float GetGravityValue() { return GetGravity(); }
    float GetLinearDragRateValue() { return GetLinearDragRate(); }
    float GetSpinDecayRateValue() {
        float rate = GetCvarFloat("sv_ball_rotdamping", 0.66f);
        if (rate < 0.0f) rate = 0.0f;
        if (rate > 8.0f) rate = 8.0f;
        return rate;
    }
    float GetObservedStateDelayValue() { return GetObservedStateDelay(); }

    
    
    
    
    bool GetFieldGround(float& feetPlaneZ) {
        if (!g_hasGround) return false;
        feetPlaneZ = g_groundZ - g_ballRestOffset;
        return true;
    }

    bool GetLocalPlayerOrigin(Vector& out) {
        void* localP = GetLocalPlayer();
        if (!localP) return false;
        return GetEntityOrigin(localP, out);
    }

    // Constant-acceleration fixed-gain filter (alpha-beta-gamma). Measurement
    
    // "Balanced" gains (per user): smooth enough to kill jitter, responsive
    
    static constexpr float FILT_G = 0.50f;   // position gain
    static constexpr float FILT_H = 0.35f;   // velocity gain
    static constexpr float FILT_K = 0.05f;   // acceleration gain (low -> smoother velocity)

    static void UpdateFilter(BallState& st, const Vector& z, DWORD now, float inputSampleTime) {
        if (!st.bFilterInit) {
            st.filtP = z;
            st.filtV = { 0.0f, 0.0f, 0.0f };
            st.filtA = { 0.0f, 0.0f, 0.0f };
            st.lastFilterMs = now;
            st.bFilterInit = true;
            return;
        }

        float dt = inputSampleTime;
        if (!_finite(dt) || dt < 0.001f || dt > 0.100f)
            dt = (float)(now - st.lastFilterMs) / 1000.0f;
        if (dt < 0.001f) dt = 0.001f;
        if (dt > 0.100f) dt = 0.100f;
        st.lastFilterMs = now;

        // Teleport / respawn / lost-track guard: a jump this large in one
        
        // the huge residual blow up filtV/filtA.
        if (Dist3D(z, st.filtP) > 400.0f) {
            st.filtP = z;
            st.filtV = { 0.0f, 0.0f, 0.0f };
            st.filtA = { 0.0f, 0.0f, 0.0f };
            st.velocityInit = false;
            st.curveInit = false;
            st.curveTurnRate = 0.0f;
            st.verticalSpinAccel = 0.0f;
            st.curveOmegaCount = 0;
            st.curveOmegaIndex = 0;
            ResetPredictionState(st);
            return;
        }

        // Predict (constant acceleration).
        Vector p = {
            st.filtP.x + st.filtV.x * dt + 0.5f * st.filtA.x * dt * dt,
            st.filtP.y + st.filtV.y * dt + 0.5f * st.filtA.y * dt * dt,
            st.filtP.z + st.filtV.z * dt + 0.5f * st.filtA.z * dt * dt,
        };
        Vector v = {
            st.filtV.x + st.filtA.x * dt,
            st.filtV.y + st.filtA.y * dt,
            st.filtV.z + st.filtA.z * dt,
        };

        // Residual and fixed-gain update.
        const Vector r = { z.x - p.x, z.y - p.y, z.z - p.z };
        const float hOverDt = FILT_H / dt;
        const float kOverDt2 = (2.0f * FILT_K) / (dt * dt);

        st.filtP = { p.x + FILT_G * r.x, p.y + FILT_G * r.y, p.z + FILT_G * r.z };
        st.filtV = { v.x + hOverDt * r.x, v.y + hOverDt * r.y, v.z + hOverDt * r.z };
        st.filtA = {
            st.filtA.x + kOverDt2 * r.x,
            st.filtA.y + kOverDt2 * r.y,
            st.filtA.z + kOverDt2 * r.z,
        };

        // Clamp the acceleration estimate so measurement noise can't make the
        // curve term run away (it feeds the prediction sim).
        constexpr float MAX_A = 4000.0f;
        if (st.filtA.x >  MAX_A) st.filtA.x =  MAX_A; if (st.filtA.x < -MAX_A) st.filtA.x = -MAX_A;
        if (st.filtA.y >  MAX_A) st.filtA.y =  MAX_A; if (st.filtA.y < -MAX_A) st.filtA.y = -MAX_A;
        if (st.filtA.z >  MAX_A) st.filtA.z =  MAX_A; if (st.filtA.z < -MAX_A) st.filtA.z = -MAX_A;
    }

    // Measure the horizontal turn rate of the game velocity (rad/s), which IS
    // the observable effect of the game's Magnus curve (see the note on
    // BallState::curveTurnRate). Only sampled when the ball is moving fast
    // enough that its heading is meaningful; heavily EMA-smoothed and clamped.
    static void UpdateCurveTurnRate(BallState& st, const Vector& v, DWORD now,
                                    float inputSampleTime, bool discontinuity) {
        float dt = inputSampleTime;
        if (!_finite(dt) || dt < 0.001f || dt > 0.100f)
            dt = st.curveLastMs ? (float)(now - st.curveLastMs) / 1000.0f : 0.015f;
        if (dt < 0.001f) dt = 0.001f;
        if (dt > 0.100f) dt = 0.100f;

        if (!st.curveInit || discontinuity) {
            st.curvePrevVel  = v;
            st.curveTurnRate = 0.0f;
            st.verticalSpinAccel = 0.0f;
            st.curveOmegaCount = 0;
            st.curveOmegaIndex = 0;
            st.curveLastMs   = now;
            st.curveInit     = true;
            return;
        }
        st.curveLastMs = now;

        const Vector prev = st.curvePrevVel;   // capture before overwriting
        st.curvePrevVel = v;

        const float vh  = sqrtf(v.x * v.x + v.y * v.y);
        const float pvh = sqrtf(prev.x * prev.x + prev.y * prev.y);

        const float speed = Speed3D(v);
        const float prevSpeed = Speed3D(prev);
        const float verticalEma = 1.0f - expf(-dt / 0.22f);

        // Estimate vertical Magnus/topspin as the observed Z acceleration left
        // after gravity and our drag approximation. Clamp before smoothing to
        // reject interpolation spikes and player/world impacts.
        if (speed > 100.0f && prevSpeed > 100.0f) {
            float extraZ = (v.z - prev.z) / dt + GetGravity() + GetLinearDragRate() * prev.z;
            if (extraZ >  900.0f) extraZ =  900.0f;
            if (extraZ < -900.0f) extraZ = -900.0f;
            st.verticalSpinAccel += (extraZ - st.verticalSpinAccel) * verticalEma;
        } else {
            st.verticalSpinAccel += (0.0f - st.verticalSpinAccel) * verticalEma;
        }

        
        if (vh < 120.0f || pvh < 120.0f) {
            const float decay = 1.0f - expf(-dt / 0.08f);
            st.curveTurnRate += (0.0f - st.curveTurnRate) * decay;
            st.curveOmegaCount = 0;
            st.curveOmegaIndex = 0;
            return;
        }

        // Signed angle between the two headings via the 2D cross and dot — this
        // is the rotation the horizontal velocity underwent between samples.
        const float pux = prev.x / pvh, puy = prev.y / pvh;
        const float cux = v.x / vh,     cuy = v.y / vh;
        const float crossZ = pux * cuy - puy * cux;   // sin(dθ)
        const float dot    = pux * cux + puy * cuy;   // cos(dθ)
        const float dTheta = atan2f(crossZ, dot);     // signed shortest angle
        float omega = dTheta / dt;
        const float maxTurn = GetCurveTurnLimit();

        
        // far beyond what the live spin cvars can produce; this is normally a
        // kick, bounce, player touch or interpolation correction.
        if (!_finite(omega) || fabsf(omega) > maxTurn * 2.25f + 0.10f) {
            const float decay = 1.0f - expf(-dt / 0.10f);
            st.curveTurnRate += (0.0f - st.curveTurnRate) * decay;
            return;
        }
        if (omega >  maxTurn) omega =  maxTurn;
        if (omega < -maxTurn) omega = -maxTurn;

        st.curveOmegaWindow[st.curveOmegaIndex] = omega;
        st.curveOmegaIndex = (st.curveOmegaIndex + 1) % 5;
        if (st.curveOmegaCount < 5) ++st.curveOmegaCount;

        float sorted[5] = {};
        for (int i = 0; i < st.curveOmegaCount; ++i)
            sorted[i] = st.curveOmegaWindow[i];
        for (int i = 1; i < st.curveOmegaCount; ++i) {
            const float value = sorted[i];
            int j = i - 1;
            while (j >= 0 && sorted[j] > value) {
                sorted[j + 1] = sorted[j];
                --j;
            }
            sorted[j + 1] = value;
        }
        float robustOmega = sorted[st.curveOmegaCount / 2];
        if ((st.curveOmegaCount & 1) == 0)
            robustOmega = 0.5f * (robustOmega + sorted[st.curveOmegaCount / 2 - 1]);
        if (fabsf(robustOmega) < 0.025f) robustOmega = 0.0f;

        // Faster than the vertical estimator so the curve is captured before
        // the 45 ms landing confirmation, while the median removes sign jitter.
        const float curveEma = 1.0f - expf(-dt / 0.09f);
        st.curveTurnRate += (robustOmega - st.curveTurnRate) * curveEma;
        if (st.curveTurnRate >  maxTurn) st.curveTurnRate =  maxTurn;
        if (st.curveTurnRate < -maxTurn) st.curveTurnRate = -maxTurn;
    }

    static void PushTrailPoint(BallState& st, const Vector& pos, float speed, DWORD now) {
        st.trailBuf[st.trailIdx] = { pos, now, speed };
        st.trailIdx = (st.trailIdx + 1) % TRAIL_SIZE;
        if (st.trailCount < TRAIL_SIZE) st.trailCount++;
        st.lastSampleMs = now;
    }

    static void PruneTrail(BallState& st, DWORD now) {
        while (st.trailCount > 0) {
            const int oldest = (st.trailIdx - st.trailCount + TRAIL_SIZE) % TRAIL_SIZE;
            const TrailPoint& tp = st.trailBuf[oldest];
            if (now - tp.tick <= TRAIL_LIFETIME_MS) break;
            st.trailCount--;
        }
    }

    static void PublishTrailSnapshot(DWORD now, bool visible) {
        static TrailRenderSnapshot next;
        next.pathCount = 0;

        if (visible) {
            for (int bi = 0; bi < g_ballCount && next.pathCount < TRAIL_RENDER_MAX_PATHS; ++bi) {
                BallState& st = g_balls[bi];
                if (st.entIdx < 0 || now - st.lastSeenMs > 250) continue;

                PruneTrail(st, now);
                if (st.trailCount < 1) continue;

                TrailRenderPath& dst = next.paths[next.pathCount];
                dst.count = 0;
                const int oldest = (st.trailIdx - st.trailCount + TRAIL_SIZE) % TRAIL_SIZE;
                for (int i = 0; i < st.trailCount && dst.count < TRAIL_RENDER_MAX_POINTS; ++i) {
                    const TrailPoint& src = st.trailBuf[(oldest + i) % TRAIL_SIZE];
                    dst.points[dst.count++] = { src.pos, src.tick, src.speed };
                }

                // Keep the visual head attached to the latest measured ball
                // position even between the fixed-rate history samples.
                if (st.bFirstPosOK && dst.count < TRAIL_RENDER_MAX_POINTS) {
                    const TrailRenderPoint& tail = dst.points[dst.count - 1];
                    if (Dist3D(tail.pos, st.prevPos) > 0.1f || now - tail.tick > 8)
                        dst.points[dst.count++] = { st.prevPos, now, Speed3D(st.lastVel) };
                }

                if (dst.count >= 2) ++next.pathCount;
            }
        }

        AcquireSRWLockExclusive(&g_trailSnapshotLock);
        g_trailSnapshot = next;
        ReleaseSRWLockExclusive(&g_trailSnapshotLock);
    }

    #if 0
    static int MixTrailHash(const Vector& p, int idx) {
        int ix = 0;
        int iy = 0;
        int iz = 0;
        std::memcpy(&ix, &p.x, sizeof(int));
        std::memcpy(&iy, &p.y, sizeof(int));
        std::memcpy(&iz, &p.z, sizeof(int));
        return ix ^ iy ^ iz ^ (idx * 127);
    }

    // -----------------------------------------------------------------------
    
    
    
    
    
    // -----------------------------------------------------------------------
    static Vector TrailNorm(const Vector& v) {
        const float l = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
        if (l < 1e-4f) return { 0, 0, 0 };
        return { v.x / l, v.y / l, v.z / l };
    }
    static Vector TrailCross(const Vector& a, const Vector& b) {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }
    static void DrawTrail(BallState& st, DWORD now) {
        PruneTrail(st, now);
        if (st.trailCount < 2) return;

        constexpr DWORD DRAW_INTERVAL_MS = 40;   // ~25 emisiones/seg (throttle)
        if (now - st.lastTrailDrawMs < DRAW_INTERVAL_MS) return;
        st.lastTrailDrawMs = now;

        const float dur = (float)DRAW_INTERVAL_MS / 1000.0f + 0.035f;  // >intervalo, ~1 copia
        const bool  noDepth = BallTrail::bThroughWalls;
        const float op = BallTrail::flOpacity;
        const int   BR = (int)(BallTrail::flColorR * 255.0f);
        const int   BG = (int)(BallTrail::flColorG * 255.0f);
        const int   BB = (int)(BallTrail::flColorB * 255.0f);
        const float W  = BallTrail::flWidth;      
        const BallTrail::Style style = BallTrail::style;
        const float lifeMs = BallTrail::flLifeSec * 1000.0f;
        const float lifeDiv = (lifeMs > 1.0f) ? lifeMs : 1.0f;
        const float tsec = (float)now / 1000.0f;

        const bool haveCam = View::g_valid.load(std::memory_order_acquire);
        const Vector camPos = View::g_setup.origin;

        IVDebugOverlay* ov = Interfaces::debugOverlay;
        if (!ov) return;

        
        auto perpOf = [&](const Vector& a, const Vector& b) -> Vector {
            const Vector seg = TrailNorm({ b.x - a.x, b.y - a.y, b.z - a.z });
            Vector look = haveCam ? TrailNorm({ a.x - camPos.x, a.y - camPos.y, a.z - camPos.z })
                                  : Vector{ 0, 0, 1 };
            Vector p = TrailNorm(TrailCross(seg, look));
            if (p.x == 0 && p.y == 0 && p.z == 0) p = TrailNorm(TrailCross(seg, { 0, 0, 1 }));
            if (p.x == 0 && p.y == 0 && p.z == 0) p = { 1, 0, 0 };
            return p;
        };
        auto clamp255 = [](int x) { return x < 0 ? 0 : (x > 255 ? 255 : x); };
        auto sf = [&](float s) -> float {
            if (style != BallTrail::Style::Speed) return 1.0f;
            float f = s / 1400.0f; if (f > 1.0f) f = 1.0f;
            return 0.55f + 0.9f * f;
        };

        
        
        auto tri2 = [&](const Vector& p0, const Vector& p1, const Vector& p2, int r, int g, int bl, int a) {
            ov->AddTriangleOverlay(p0, p1, p2, r, g, bl, a, noDepth, dur);
            ov->AddTriangleOverlay(p0, p2, p1, r, g, bl, a, noDepth, dur);
        };
        
        auto ribbon = [&](const Vector& a, const Vector& b, float wa, float wb,
                          int r, int g, int bl, int alpha) {
            if (alpha <= 2) return;
            const Vector pp = perpOf(a, b);
            const Vector a0 = { a.x + pp.x * wa, a.y + pp.y * wa, a.z + pp.z * wa };
            const Vector a1 = { a.x - pp.x * wa, a.y - pp.y * wa, a.z - pp.z * wa };
            const Vector b0 = { b.x + pp.x * wb, b.y + pp.y * wb, b.z + pp.z * wb };
            const Vector b1 = { b.x - pp.x * wb, b.y - pp.y * wb, b.z - pp.z * wb };
            if (BallTrail::bGlow) {
                const Vector g0 = { a.x + pp.x * wa * 1.9f, a.y + pp.y * wa * 1.9f, a.z + pp.z * wa * 1.9f };
                const Vector g1 = { a.x - pp.x * wa * 1.9f, a.y - pp.y * wa * 1.9f, a.z - pp.z * wa * 1.9f };
                const Vector h0 = { b.x + pp.x * wb * 1.9f, b.y + pp.y * wb * 1.9f, b.z + pp.z * wb * 1.9f };
                const Vector h1 = { b.x - pp.x * wb * 1.9f, b.y - pp.y * wb * 1.9f, b.z - pp.z * wb * 1.9f };
                const int ga = alpha / 4;
                tri2(g0, g1, h1, r, g, bl, ga);
                tri2(g0, h1, h0, r, g, bl, ga);
            }
            tri2(a0, a1, b1, r, g, bl, alpha);
            tri2(a0, b1, b0, r, g, bl, alpha);
        };
        
        auto ribbonOutline = [&](const Vector& a, const Vector& b, float wa, float wb, int r, int g, int bl) {
            const Vector pp = perpOf(a, b);
            const Vector a0 = { a.x + pp.x * wa, a.y + pp.y * wa, a.z + pp.z * wa };
            const Vector a1 = { a.x - pp.x * wa, a.y - pp.y * wa, a.z - pp.z * wa };
            const Vector b0 = { b.x + pp.x * wb, b.y + pp.y * wb, b.z + pp.z * wb };
            const Vector b1 = { b.x - pp.x * wb, b.y - pp.y * wb, b.z - pp.z * wb };
            ov->AddLineOverlay(a0, b0, r, g, bl, noDepth, dur);
            ov->AddLineOverlay(a1, b1, r, g, bl, noDepth, dur);
        };
        
        auto lineBundle = [&](const Vector& a, const Vector& b, float wid,
                              int r, int g, int bl, bool core) {
            const Vector pp = perpOf(a, b);
            const Vector seg = TrailNorm({ b.x - a.x, b.y - a.y, b.z - a.z });
            const Vector vp = TrailNorm(TrailCross(seg, pp));   // 2do perpendicular
            ov->AddLineOverlay(a, b, r, g, bl, noDepth, dur);
            const Vector ao = { a.x + pp.x * wid, a.y + pp.y * wid, a.z + pp.z * wid };
            const Vector bo = { b.x + pp.x * wid, b.y + pp.y * wid, b.z + pp.z * wid };
            const Vector ao2 = { a.x - pp.x * wid, a.y - pp.y * wid, a.z - pp.z * wid };
            const Vector bo2 = { b.x - pp.x * wid, b.y - pp.y * wid, b.z - pp.z * wid };
            ov->AddLineOverlay(ao, bo, r, g, bl, noDepth, dur);
            ov->AddLineOverlay(ao2, bo2, r, g, bl, noDepth, dur);
            if (BallTrail::bGlow) {
                const Vector av = { a.x + vp.x * wid, a.y + vp.y * wid, a.z + vp.z * wid };
                const Vector bv = { b.x + vp.x * wid, b.y + vp.y * wid, b.z + vp.z * wid };
                const Vector av2 = { a.x - vp.x * wid, a.y - vp.y * wid, a.z - vp.z * wid };
                const Vector bv2 = { b.x - vp.x * wid, b.y - vp.y * wid, b.z - vp.z * wid };
                ov->AddLineOverlay(av, bv, r, g, bl, noDepth, dur);
                ov->AddLineOverlay(av2, bv2, r, g, bl, noDepth, dur);
            }
            (void)core;
        };

        const int oldest = (st.trailIdx - st.trailCount + TRAIL_SIZE) % TRAIL_SIZE;
        const int N = st.trailCount;
        const int STEP = 2;                       // decimado

        auto ageOf = [&](int idx) -> float {
            const TrailPoint& tp = st.trailBuf[(oldest + idx) % TRAIL_SIZE];
            float a = (float)(now - tp.tick) / lifeDiv;
            return a < 0 ? 0 : a;
        };
        auto posOf = [&](int idx) -> Vector {
            const TrailPoint& tp = st.trailBuf[(oldest + idx) % TRAIL_SIZE];
            return { tp.pos.x, tp.pos.y, tp.pos.z + 3.0f };
        };
        auto spdOf = [&](int idx) -> float {
            return st.trailBuf[(oldest + idx) % TRAIL_SIZE].speed;
        };

        for (int i = 0; i + STEP <= N - 1 + STEP; i += STEP) {
            int j = i + STEP; if (j > N - 1) j = N - 1; if (j <= i) break;
            const float ageA = ageOf(i), ageB = ageOf(j);
            if (ageB > 1.0f) continue;            
            const float hA = 1.0f - ageA, hB = 1.0f - ageB;
            const Vector a = posOf(i), b = posOf(j);
            const float sfB = sf(spdOf(j));

            switch (style) {
            case BallTrail::Style::Comet: {
                
                const float fadeA = BallTrail::bFade ? powf(hA, 0.6f) : 1.0f;
                const float fadeB = BallTrail::bFade ? powf(hB, 0.6f) : 1.0f;
                const float alpha = BallTrail::bFade ? hB * hB : 1.0f;
                const float wa = W * fadeA * 1.25f;
                const float wb = W * fadeB * 1.25f;
                ribbon(a, b, wa, wb, BR, BG, BB, clamp255((int)(op * alpha * 255.0f)));
                break;
            }
            case BallTrail::Style::Neon: {
                
                const float ampA = W * 1.6f * hA * sinf(i * 12.9f + tsec * 22.0f);
                const float ampB = W * 1.6f * hB * sinf(j * 12.9f + tsec * 22.0f);
                const Vector pp = perpOf(a, b);
                const Vector ja = { a.x + pp.x * ampA, a.y + pp.y * ampA, a.z + pp.z * ampA };
                const Vector jb = { b.x + pp.x * ampB, b.y + pp.y * ampB, b.z + pp.z * ampB };
                const int cr = (BR + 255) / 2, cg = (BG + 255) / 2, cb = (BB + 255) / 2;
                lineBundle(ja, jb, W * 0.35f, clamp255((int)(BR * op)), clamp255((int)(BG * op)), clamp255((int)(BB * op)), false);
                ov->AddLineOverlay(ja, jb, clamp255(cr), clamp255(cg), clamp255(cb), noDepth, dur);
                break;
            }
            case BallTrail::Style::Speed: {
                // Legacy speed variant: width and brightness follow ball speed.
                const float band = (hB > 0.66f) ? 1.0f : ((hB > 0.33f) ? 0.68f : 0.42f);
                const int fr = clamp255((int)(BR * band * op));
                const int fg = clamp255((int)(BG * band * op));
                const int fb = clamp255((int)(BB * band * op));
                const float wa = W * (BallTrail::bFade ? (0.35f + 0.65f * hA) : 1.0f) * sf(spdOf(i));
                const float wb = W * (BallTrail::bFade ? (0.35f + 0.65f * hB) : 1.0f) * sfB;
                ribbon(a, b, wa, wb, fr, fg, fb, clamp255((int)(op * 255.0f)));   // fill plano opaco
                
                ribbonOutline(a, b, wa,          wb,          14, 14, 16);
                ribbonOutline(a, b, wa * 1.12f,  wb * 1.12f,  14, 14, 16);
                break;
            }
            case BallTrail::Style::Clean: {
                const float taperA = BallTrail::bFade ? (0.25f + 0.75f * hA) : 1.0f;
                const float taperB = BallTrail::bFade ? (0.25f + 0.75f * hB) : 1.0f;
                const float alpha = BallTrail::bFade ? hB : 1.0f;
                ribbon(a, b, W * taperA * 0.65f, W * taperB * 0.65f,
                       BR, BG, BB, clamp255((int)(op * alpha * 255.0f)));
                break;
            }
            default: break;
            }
        }
    }

    // Ballistic simulation to the landing point. Uses live gravity/drag/
    // rotational damping cvars and the observed horizontal + vertical Magnus
    // components. Returns false if it doesn't reach the ground
    // within the step/range budget. Pure function — no per-frame state — so it
    // can be called once per arc from the state machine below.
    // outTimeToLand receives the simulated flight time remaining until impact
    // (seconds) — used by the caller to gate WHEN a ballistic estimate is
    
    // remaining flight means less time left for unmodeled curve to diverge.
    #endif

    static bool SimLanding(const Vector& startPos, const Vector& vel, float groundZ,
                           float turnRate, float verticalSpinAccel, float maxFlightTime,
                           Vector& out, float& outTimeToLand) {
        const float     GRAVITY   = GetGravity();
        constexpr float STEP_DT   = 0.02f;
        constexpr int   MAX_STEPS = 400;
        constexpr float MAX_RANGE = 12000.0f;
        const float dragRate = GetLinearDragRate();
        const float dragStep = expf(-dragRate * STEP_DT);
        float rotDamping = GetCvarFloat("sv_ball_rotdamping", 0.66f);
        if (rotDamping < 0.0f) rotDamping = 0.0f;
        if (rotDamping > 8.0f) rotDamping = 8.0f;
        const float spinDecayStep = expf(-rotDamping * STEP_DT);

        // The curve is modeled as the game does it: the horizontal velocity
        // rotates at `turnRate` rad/s (the measured Magnus turn — see
        // UpdateCurveTurnRate). Rotating (not adding a vector) preserves speed
        // and traces the correct circular arc. Both observed spin components
        // decay using the live rotational damping cvar.
        float w = turnRate;
        float spinAccelZ = verticalSpinAccel;

        Vector stepPos = startPos, prevStep = startPos, simVel = vel;
        // DrawPrediction never accepts a landing beyond its commit window. Do
        // not integrate the remaining five seconds only to discard the result.
        int stepCount = static_cast<int>(ceilf(maxFlightTime / STEP_DT)) + 1;
        if (stepCount < 1) stepCount = 1;
        if (stepCount > MAX_STEPS) stepCount = MAX_STEPS;
        for (int i = 0; i < stepCount; ++i) {
            prevStep = stepPos;
            const Vector oldVel = simVel;
            simVel.z += (-GRAVITY + spinAccelZ) * STEP_DT;
            simVel.x *= dragStep;
            simVel.y *= dragStep;
            simVel.z *= dragStep;
            // Rotate the horizontal velocity by w*dt (the Magnus turn).
            if (w != 0.0f) {
                const float a = w * STEP_DT;
                const float c = cosf(a), s = sinf(a);
                const float nx = simVel.x * c - simVel.y * s;
                const float ny = simVel.x * s + simVel.y * c;
                simVel.x = nx; simVel.y = ny;
            }
            w *= spinDecayStep;
            spinAccelZ *= spinDecayStep;

            // Trapezoidal integration avoids the systematic overshoot of the
            // previous semi-implicit Euler step without increasing call cost.
            stepPos.x += (oldVel.x + simVel.x) * 0.5f * STEP_DT;
            stepPos.y += (oldVel.y + simVel.y) * 0.5f * STEP_DT;
            stepPos.z += (oldVel.z + simVel.z) * 0.5f * STEP_DT;

            const float dx = stepPos.x - startPos.x;
            const float dy = stepPos.y - startPos.y;
            if (dx * dx + dy * dy > MAX_RANGE * MAX_RANGE) return false;

            if (stepPos.z <= groundZ && prevStep.z > groundZ) {
                const float t = (groundZ - prevStep.z) / (stepPos.z - prevStep.z);
                out.x = prevStep.x + (stepPos.x - prevStep.x) * t;
                out.y = prevStep.y + (stepPos.y - prevStep.y) * t;
                out.z = groundZ;
                outTimeToLand = (i + t) * STEP_DT;
                return true;
            }
        }
        return false;
    }

    // Landing prediction: short temporal confirmation, continuous smoothing,
    // and immediate invalidation on state/trajectory discontinuities.
    static void DrawPrediction(BallState& st, DWORD now, bool isMatchBall,
                               int ballState, bool held) {
        constexpr int BALL_STATE_NORMAL = 2;
        constexpr float ON_HEIGHT = 12.0f;
        constexpr float ON_SPEED = 110.0f;
        constexpr float OFF_HEIGHT = 5.0f;
        constexpr float OFF_SPEED = 45.0f;
        constexpr float MAX_HEIGHT = 4000.0f;
        constexpr float CANDIDATE_RADIUS = 36.0f;
        constexpr DWORD CANDIDATE_STABLE_MS = 45;
        constexpr float DISCONTINUITY_RADIUS = 140.0f;
        constexpr float SMOOTH_TAU = 0.070f;

        if (!st.bFirstPosOK || !st.bFilterInit || !g_hasGround) {
            ResetPredictionState(st);
            return;
        }

        // A held/dead/resetting ball cannot have a meaningful free-flight landing.
        if (ballState != BALL_STATE_NORMAL || held) {
            ResetPredictionState(st);
            return;
        }

        const Vector startPos = st.filtP;
        const float gameSpeed = Speed3D(st.lastVel);
        const Vector vel = (st.velocityInit && gameSpeed > 1.0f) ? st.lastVel : st.filtV;
        const float groundZ = g_groundZ;
        const float speed = Speed3D(vel);
        const float height = startPos.z - groundZ;
        const bool doLog = (now - st.lastPredLogMs) > 1000;
        if (doLog) st.lastPredLogMs = now;

        if (st.predState != PRED_ACTIVE) {
            if (height > ON_HEIGHT && height < MAX_HEIGHT && speed > ON_SPEED) {
                st.predState = PRED_ACTIVE;
                st.predValid = false;
                st.predCandCount = 0;
                st.predCandSinceMs = 0;
            } else {
                ResetPredictionState(st);
                if (doLog) LOG_DEBUG("pred: idle h=%.1f spd=%.0f fieldZ=%.1f\n", height, speed, groundZ);
                return;
            }
        } else if (height < OFF_HEIGHT || speed < OFF_SPEED || height > MAX_HEIGHT) {
            ResetPredictionState(st);
            if (doLog) LOG_DEBUG("pred: -> idle h=%.1f spd=%.0f\n", height, speed);
            return;
        }

        float commitTime = flPredCommitTime;
        if (commitTime < 0.2f) commitTime = 0.2f;
        if (commitTime > 3.0f) commitTime = 3.0f;

        // Reuse the last ballistic result between solves. The match ball stays
        // at 40 Hz; secondary/spawn/replay balls use 20 Hz. Rendering and the
        // countdown are still published on every command, so this does not make
        // the marker blink or move at the lower solve frequency.
        const DWORD solveInterval = isMatchBall ? 25u : 50u;
        if (st.lastPredSolveMs && now - st.lastPredSolveMs < solveInterval) {
            if (st.predValid) {
                const float elapsed = (now - st.lastPredSolveMs) * 0.001f;
                const float remaining = fmaxf(0.0f, st.predTimeToLand - elapsed);
                if (isMatchBall) {
                    g_matchPred.landing = st.predLanding;
                    g_matchPred.timeToLand = fmaxf(
                        0.0f, remaining - GetObservedStateDelay());
                    g_matchPred.airborne = remaining > 0.0f;
                    g_matchPred.valid = remaining > 0.0f;
                }
                if (remaining > 0.0f && g_predAllCount < MAX_BALLS)
                    g_predAll[g_predAllCount++] = st.predLanding;
            }
            return;
        }
        st.lastPredSolveMs = now;

        Vector landing = {};
        float timeToLand = 0.0f;
        // Use only the robust horizontal turn estimate. Vertical Magnus remains
        // disabled here because its client-side derivative is substantially
        // noisier and can move the landing time/height in the wrong direction.
        float predictedTurn = st.curveOmegaCount >= 3 ? st.curveTurnRate : 0.0f;
        const float maxTurn = GetCurveTurnLimit();
        if (predictedTurn >  maxTurn) predictedTurn =  maxTurn;
        if (predictedTurn < -maxTurn) predictedTurn = -maxTurn;
        if (fabsf(predictedTurn) < 0.025f) predictedTurn = 0.0f;
        const bool hit = SimLanding(startPos, vel, groundZ, predictedTurn, 0.0f, commitTime,
                                    landing, timeToLand) && timeToLand <= commitTime;

        if (!hit) {
            st.predValid = false;
            st.predTimeToLand = 0.0f;
            st.predCandCount = 0;
            st.predCandSinceMs = 0;
            return;
        }
        st.predTimeToLand = timeToLand;

        float predDt = st.lastPredMs ? (now - st.lastPredMs) * 0.001f : 0.015f;
        if (predDt < 0.001f) predDt = 0.001f;
        if (predDt > 0.100f) predDt = 0.100f;
        st.lastPredMs = now;

        if (!st.predValid) {
            if (st.predCandCount == 0 || Dist3D(landing, st.predCand) > CANDIDATE_RADIUS) {
                st.predCand = landing;
                st.predCandCount = 1;
                st.predCandSinceMs = now;
            } else {
                st.predCand.x += (landing.x - st.predCand.x) * 0.45f;
                st.predCand.y += (landing.y - st.predCand.y) * 0.45f;
                st.predCand.z = groundZ;
                ++st.predCandCount;
                if (st.predCandCount >= 2 && now - st.predCandSinceMs >= CANDIDATE_STABLE_MS) {
                    st.predLanding = st.predCand;
                    st.predValid = true;
                    st.predCandCount = 0;
                    st.predCandSinceMs = 0;
                }
            }
        } else if (Dist3D(landing, st.predLanding) > DISCONTINUITY_RADIUS) {
            // A large jump is normally a bounce/re-kick or a bad one-frame sample.
            st.predValid = false;
            st.predCand = landing;
            st.predCandCount = 1;
            st.predCandSinceMs = now;
        } else {
            const float alpha = 1.0f - expf(-predDt / SMOOTH_TAU);
            st.predLanding.x += (landing.x - st.predLanding.x) * alpha;
            st.predLanding.y += (landing.y - st.predLanding.y) * alpha;
            st.predLanding.z = groundZ;
        }

        if (doLog) {
            LOG_DEBUG("pred: h=%.1f spd=%.0f t2land=%.2f turn=%.2f vspin=%.1f valid=%d raw=(%.0f %.0f) out=(%.0f %.0f)\n",
                      height, gameSpeed, timeToLand, st.curveTurnRate, st.verticalSpinAccel,
                      st.predValid, landing.x, landing.y, st.predLanding.x, st.predLanding.y);
        }

        if (isMatchBall && st.predValid) {
            g_matchPred.landing = st.predLanding;
            // The client observes an interpolated, already-aged sample. The
            // landing remains useful, but its countdown must exclude that age.
            g_matchPred.timeToLand = fmaxf(0.0f, timeToLand - GetObservedStateDelay());
            g_matchPred.airborne = true;
            g_matchPred.valid = true;
        }

        if (st.predValid && g_predAllCount < MAX_BALLS)
            g_predAll[g_predAllCount++] = st.predLanding;
    }

    // -----------------------------------------------------------------------
    // Player look-direction arrows — target collection (see ball_esp.hpp for
    // why this is split from the actual drawing, which now happens in
    // d3d9hook.cpp as a 2D screen-space overlay).
    // -----------------------------------------------------------------------
    // -----------------------------------------------------------------------
    // Run
    // -----------------------------------------------------------------------
    void Run(float inputSampleTime) {
        const DWORD now = GetTickCount();

        // Outputs are frame snapshots: clear first so every early exit publishes
        // an explicitly invalid result instead of leaving the previous kick alive.
        g_matchPred = {};
        g_predAllCount = 0;

        if (!Interfaces::entityList) {
            g_matchBall.valid = false;
            g_ballSnapCount = 0;
            PublishPredictionSnapshot(false);
            PublishTrailSnapshot(now, false);
            return;
        }

        const bool needsTracking = bTrail || BallGlow::bEnabled || bPrediction || AutoGK::bEnabled ||
                                   AimShot::bEnabled || AimShot::bShotMarker3D ||
                                   OffsideLine::bEnabled || Aerial::bEnabled || Aerial::bAutoJump ||
                                   AutoPass::NeedsTracking();
        if (!needsTracking) {
            g_matchBall.valid = false;
            g_ballSnapCount = 0;
            PublishPredictionSnapshot(false);
            PublishTrailSnapshot(now, false);
            return;
        }

        float frameDt = inputSampleTime;
        if (!_finite(frameDt) || frameDt < 0.001f || frameDt > 0.100f)
            frameDt = 0.015f;

        g_matchBall.valid = false;
        g_ballSnapCount = 0;

        if (!g_ballsInited) {
            for (int i = 0; i < MAX_BALLS; ++i)
                g_balls[i].entIdx = -1;
            g_ballsInited = true;
        }

        const int maxEnts = Interfaces::entityList->GetHighestEntityIndex();
        int foundEnts[MAX_BALLS];
        int foundCount = 0;
        int gameplayBallCount = 0;
        int singleGameplayEnt = -1;
        float feetZ[64];
        int feetCount = 0;

        // Radar already validated and copied every player this command. Reuse
        // those origins for the pitch plane instead of invoking each player's
        // renderable a second time from BallESP.
        Radar::Snapshot radarSnapshot = {};
        const bool haveRadarPlayers = Radar::GetSnapshot(radarSnapshot) &&
                                      radarSnapshot.valid &&
                                      radarSnapshot.playerCount > 0;
        if (haveRadarPlayers) {
            for (int i = 0; i < radarSnapshot.playerCount && feetCount < 64; ++i)
                feetZ[feetCount++] = radarSnapshot.players[i].pos.z;
        }

        for (int i = 0; i <= maxEnts; ++i) {
            IClientEntity* ent = Interfaces::entityList->GetClientEntity(i);
            if (!ent) continue;
            const char* cls = GetEntityClassName((void*)ent);
            if (!cls) continue;
            if (IsBallName(cls)) {
                if (IsEntityDormant((void*)ent)) continue;
                if (foundCount < MAX_BALLS) foundEnts[foundCount++] = i;
                if (ClassifyBallName(cls) != BallKind::Replay) {
                    ++gameplayBallCount;
                    singleGameplayEnt = i;
                }
            } else if (!haveRadarPlayers && IsPlayerName(cls) && feetCount < 64) {
                if (IsEntityDormant((void*)ent)) continue;
                Vector feet;
                if (GetEntityOrigin((void*)ent, feet))
                    feetZ[feetCount++] = feet.z;
            }
        }

        const bool onlyActiveBall = gameplayBallCount == 1;

        if (feetCount > 0) {
            for (int a = 1; a < feetCount; ++a) {
                const float key = feetZ[a];
                int b = a - 1;
                while (b >= 0 && feetZ[b] > key) {
                    feetZ[b + 1] = feetZ[b];
                    --b;
                }
                feetZ[b + 1] = key;
            }
            g_groundZ = feetZ[feetCount / 2] + BALL_PHYS_RADIUS;
            g_hasGround = true;
        } else {
            g_hasGround = false;
        }

        if (bFirstRun) {
            LOG_INFO("Found %d ball entities, %d players\n", foundCount, feetCount);
            bFirstRun = false;
        }

        for (int bi = 0; bi < g_ballCount; ++bi) {
            bool found = false;
            for (int fi = 0; fi < foundCount; ++fi) {
                if (g_balls[bi].entIdx == foundEnts[fi]) {
                    found = true;
                    foundEnts[fi] = -1;
                    break;
                }
            }
            if (!found) g_balls[bi] = BallState{};
            if (!found) g_balls[bi].entIdx = -1;
        }

        for (int fi = 0; fi < foundCount; ++fi) {
            if (foundEnts[fi] < 0) continue;
            for (int bi = 0; bi < MAX_BALLS; ++bi) {
                if (g_balls[bi].entIdx >= 0) continue;
                g_balls[bi] = BallState{};
                g_balls[bi].entIdx = foundEnts[fi];
                if (bi >= g_ballCount) g_ballCount = bi + 1;
                break;
            }
        }

        for (int bi = 0; bi < g_ballCount; ++bi) {
            BallState& st = g_balls[bi];
            if (st.entIdx < 0) continue;

            IClientEntity* ent = Interfaces::entityList->GetClientEntity(st.entIdx);
            if (!ent) {
                st = BallState{};
                st.entIdx = -1;
                continue;
            }

            Vector pos;
            if (!GetEntityOrigin((void*)ent, pos)) {
                ResetPredictionState(st);
                continue;
            }

            st.lastSeenMs = now;

            __try {
                UpdateFilter(st, pos, now, frameDt);

                int ballState = 0;
                int holder = -1;
                const bool stateOk = ReadEntInt((void*)ent, Offsets::EntOff::m_eBallState, ballState);
                const bool holderOk = ReadEntInt((void*)ent, Offsets::EntOff::m_pHoldingPlayer, holder);
                const bool held = !holderOk || (unsigned int)holder != 0xFFFFFFFFu;

                if (st.bFirstPosOK) {
                    const float dist = Dist3D(pos, st.prevPos);
                    Vector vel = {};
                    const bool velocityOk = EstimateEntityVelocity((void*)ent, vel) && IsFiniteVec(vel);
                    bool discontinuity = false;

                    if (velocityOk) {
                        if (st.velocityInit) {
                            Vector impulse = {
                                vel.x - st.lastVel.x,
                                vel.y - st.lastVel.y,
                                vel.z - st.lastVel.z + GetGravity() * frameDt,
                            };
                            const float referenceSpeed = fmaxf(Speed3D(vel), Speed3D(st.lastVel));
                            const float threshold = fmaxf(180.0f, referenceSpeed * 0.38f);
                            discontinuity = Speed3D(impulse) > threshold;
                        }

                        if (discontinuity)
                            ResetPredictionState(st);

                        UpdateCurveTurnRate(st, vel, now, frameDt, discontinuity);
                        st.lastVel = vel;
                        st.velocityInit = true;
                    }

                    const float speed = st.velocityInit ? Speed3D(st.lastVel) : Speed3D(st.filtV);
                    if (dist > TRAIL_SAMPLE_DIST || now - st.lastSampleMs >= TRAIL_SAMPLE_MS)
                        PushTrailPoint(st, pos, speed, now);

                    MatchBall snap = {};
                    snap.pos = st.filtP;
                    snap.vel = st.velocityInit ? st.lastVel : st.filtV;
                    snap.turnRate = st.curveTurnRate;
                    snap.state = ballState;
                    snap.entIdx = st.entIdx;
                    snap.kind = ClassifyBallName(GetEntityClassName((void*)ent));
                    snap.held = held;
                    snap.valid = stateOk && holderOk && st.velocityInit;

                    // Replay entities share DT_Ball but are presentation-only. They
                    // must never become gameplay candidates for GK/aim/aerial.
                    if (snap.valid && snap.kind != BallKind::Replay &&
                        g_ballSnapCount < MAX_BALLS)
                        g_ballSnaps[g_ballSnapCount++] = snap;

                    const char* cls = GetEntityClassName((void*)ent);
                    const bool isMatchBall = IsMatchBallName(cls) ||
                                             (onlyActiveBall && st.entIdx == singleGameplayEnt);
                    if (isMatchBall && snap.valid)
                        g_matchBall = snap;

                    if (bPrediction && stateOk && holderOk)
                        DrawPrediction(st, now, isMatchBall, ballState, held);
                    else
                        ResetPredictionState(st);
                } else {
                    st.bFirstPosOK = true;
                    PushTrailPoint(st, pos, 0.0f, now);
                    ResetPredictionState(st);
                }

                st.prevPos = pos;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                st = BallState{};
                st.entIdx = -1;
            }
        }

        while (g_ballCount > 0 && g_balls[g_ballCount - 1].entIdx < 0)
            --g_ballCount;

        PublishPredictionSnapshot(bPrediction);
        PublishTrailSnapshot(now, bTrail || BallGlow::bEnabled);

        static DWORD lastLog = 0;
        if (now - lastLog > 2000 && g_ballCount > 0) {
            int active = 0;
            for (int bi = 0; bi < g_ballCount; ++bi)
                if (g_balls[bi].entIdx >= 0) ++active;
            LOG_DEBUG("%d ball(s) active=%d groundZ=%.1f radius=%.1f pred=%d\n",
                      g_ballCount, active, g_hasGround ? g_groundZ : -1.0f,
                      BALL_PHYS_RADIUS, g_matchPred.valid);
            lastLog = now;
        }
    }
}
