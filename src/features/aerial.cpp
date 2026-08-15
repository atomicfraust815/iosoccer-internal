#include "features/aerial.hpp"
#include "features/ball_esp.hpp"
#include "features/net_info.hpp"
#include "features/radar.hpp"
#include "interfaces/interfaces.hpp"
#include "offsets.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <Windows.h>


#define BALL_STATE_NORMAL 2
#define IN_JUMP (1 << 1)

namespace Aerial {

    static bool s_jumpPending = false;
    static bool s_jumpLatched = false;
    static int s_jumpBallEntIdx = -1;
    static ULONGLONG s_lastValidAerialMs = 0;
    static ULONGLONG s_lastJumpMs = 0;
    static ULONGLONG s_jumpHoldUntilMs = 0;
    static float s_lastContestTime = 0.0f;
    static float s_lastContestVelZ = 0.0f;
    static float s_smoothedDynamicDelay = 0.10f;

    bool IsAutoJumpActive() {
        return bAutoJump && (!bHoldMode ||
            (iHoldKey > 0 && (GetAsyncKeyState(iHoldKey) & 0x8000) != 0));
    }

    
    static HMODULE GetClientModule() {
        static HMODULE h = GetModuleHandleA("client.dll");
        return h;
    }
    static bool IsAddrInModule(uintptr_t addr, HMODULE module) {
        if (!module || !addr) return false;
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
        auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
            reinterpret_cast<const unsigned char*>(module) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
        uintptr_t base = reinterpret_cast<uintptr_t>(module);
        return addr >= base && addr < base + nt->OptionalHeader.SizeOfImage;
    }
    struct ClientClass { void* createFn; void* createEventFn; const char* networkName; };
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
            if (_finite(out.x) && _finite(out.y) && _finite(out.z)) return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return false;
    }
    static bool IsPlayerName(const char* n) { return n && strstr(n, "SDKPlayer"); }

    static void* GetLocalPlayer() {
        return Interfaces::GetLocalPlayerEntity();
    }

    static float GetCvarF(const char* name, float def) {
        if (!Interfaces::cvar) return def;
        ConVar* cv = Interfaces::cvar->FindVar(name);
        if (cv && cv != (ConVar*)Interfaces::cvar) return cv->m_fValue;
        return def;
    }

    static float Dist2D(const Vector& a, const Vector& b) {
        const float dx = a.x - b.x, dy = a.y - b.y;
        return sqrtf(dx * dx + dy * dy);
    }

    
    
    
    
    static bool SimContest(const Vector& ballPos, const Vector& vel, float turnRate,
                           float gravity, float reachZ, float groundZ,
                           Vector& outPos, float& outTime) {
        constexpr float DT = 0.02f;
        constexpr int   STEPS = 400;
        constexpr float DRAG = 0.996f;
        constexpr float DECAY = 0.985f;
        Vector p = ballPos, v = vel;
        float  w = turnRate;
        for (int i = 0; i < STEPS; ++i) {
            const Vector prev = p;
            v.z -= gravity * DT;
            v.x *= DRAG; v.y *= DRAG;
            if (w != 0.0f) {
                const float a = w * DT, c = cosf(a), s = sinf(a);
                const float nx = v.x * c - v.y * s, ny = v.x * s + v.y * c;
                v.x = nx; v.y = ny; w *= DECAY;
            }
            p.x += v.x * DT; p.y += v.y * DT; p.z += v.z * DT;

            
            if (v.z < 0.0f && prev.z > reachZ && p.z <= reachZ) {
                const float t = (reachZ - prev.z) / (p.z - prev.z);
                outPos = { prev.x + (p.x - prev.x) * t, prev.y + (p.y - prev.y) * t, reachZ };
                outTime = (i + t) * DT;
                return true;
            }
            
            if (prev.z > groundZ && p.z <= groundZ) {
                const float t = (groundZ - prev.z) / (p.z - prev.z);
                outPos = { prev.x + (p.x - prev.x) * t, prev.y + (p.y - prev.y) * t, groundZ };
                outTime = (i + t) * DT;
                return true;
            }
        }
        return false;
    }

    
    
    
    
    
    
    static bool SimJumpContest(const Vector& ballPos, const Vector& vel, float turnRate,
                               float gravity, float standingZ, float maxJumpHeight,
                               float groundZ, Vector& outPos, float& outTime,
                               float& outRequiredJumpHeight, Vector& outContactVelocity) {
        constexpr float DT = 0.02f;
        constexpr int STEPS = 400;
        constexpr float DRAG = 0.996f;
        constexpr float DECAY = 0.985f;
        Vector p = ballPos, v = vel;
        float w = turnRate;
        float peakZ = p.z;
        float contactZ = standingZ;
        bool contactChosen = false;
        outRequiredJumpHeight = 0.0f;
        outContactVelocity = {};

        for (int i = 0; i < STEPS; ++i) {
            const Vector prev = p;
            v.z -= gravity * DT;
            v.x *= DRAG;
            v.y *= DRAG;
            if (w != 0.0f) {
                const float a = w * DT, c = cosf(a), s = sinf(a);
                const float nx = v.x * c - v.y * s;
                const float ny = v.x * s + v.y * c;
                v.x = nx;
                v.y = ny;
                w *= DECAY;
            }
            p.x += v.x * DT;
            p.y += v.y * DT;
            p.z += v.z * DT;
            peakZ = (std::max)(peakZ, p.z);

            if (!contactChosen && v.z <= 0.0f) {
                const float availableHeight = peakZ - standingZ;
                if (availableHeight > 6.0f) {
                    const float contactCap = maxJumpHeight * 0.82f;
                    outRequiredJumpHeight = (std::min)(contactCap,
                        (std::max)(7.0f, availableHeight * 0.55f));
                    contactZ = standingZ + outRequiredJumpHeight;
                }
                contactChosen = true;
            }

            if (contactChosen && outRequiredJumpHeight > 0.0f &&
                prev.z > contactZ && p.z <= contactZ) {
                const float f = (contactZ - prev.z) / (p.z - prev.z);
                outPos = { prev.x + (p.x - prev.x) * f,
                           prev.y + (p.y - prev.y) * f, contactZ };
                outTime = (i + f) * DT;
                outContactVelocity = v;
                return true;
            }

            if (prev.z > groundZ && p.z <= groundZ) {
                const float f = (groundZ - prev.z) / (p.z - prev.z);
                outPos = { prev.x + (p.x - prev.x) * f,
                           prev.y + (p.y - prev.y) * f, groundZ };
                outTime = (i + f) * DT;
                outRequiredJumpHeight = 0.0f;
                outContactVelocity = v;
                return true;
            }
        }
        return false;
    }

    static float ArriveTime(const Vector& p, const Vector& v, const Vector& target, float sprint) {
        const Vector lead = { p.x + v.x * 0.15f, p.y + v.y * 0.15f, p.z };
        return Dist2D(lead, target) / (sprint > 1.0f ? sprint : 1.0f);
    }

    
    
    
    static bool EvalBall(const BallESP::MatchBall& mb, float groundZ, float gravity,
                         float flModel, float maxJumpHeight, Vector& outContest,
                         float& outT2c, float& outRequiredJumpHeight,
                         Vector& outContactVelocity) {
        const bool playableState = mb.state == BALL_STATE_NORMAL || mb.state == 0;
        if (!mb.valid || mb.held || !playableState) return false;
        if (mb.pos.z < groundZ + flModel && mb.vel.z < 50.0f) return false;
        if (!SimJumpContest(mb.pos, mb.vel, mb.turnRate, gravity,
                            groundZ + flModel, maxJumpHeight, groundZ,
                            outContest, outT2c, outRequiredJumpHeight,
                            outContactVelocity))
            return false;
        if (outT2c < 0.03f) return false;
        return true;
    }

    void Run() {
        const ULONGLONG now = GetTickCount64();
        s_jumpPending = false;
        g_autoJumpReady = false;
        g_autoJumpTriggered = now - s_lastJumpMs <= 350;
        g_trackedBallCount = 0;
        g_candidateBallCount = 0;
        g_selectedBallEntIdx = -1;
        g_jumpRequired = false;
        g_requiredJumpHeight = 0.0f;
        g_jumpServerRemaining = 0.0f;
        g_jumpLeadTime = 0.0f;
        g_jumpDistance = 0.0f;
        g_dynamicJumpDelay = 0.0f;
        g_contactVerticalSpeed = 0.0f;
        g_contactHorizontalSpeed = 0.0f;
        g_valid = false;
        g_timeToContest = 0.0f;
        g_yourArrival = 0.0f;
        g_opponentArrival = -1.0f;
        
        
        
        if ((!bEnabled && !bAutoJump) || !Interfaces::entityList) return;

        float groundZ;
        if (!BallESP::GetFieldGround(groundZ)) return;

        void* localPl = GetLocalPlayer();
        if (!localPl) return;
        const int myTeam = *reinterpret_cast<int*>((uintptr_t)localPl + Offsets::EntOff::m_iTeamNum);
        if (myTeam != 2 && myTeam != 3) return;

        const float gravity = BallESP::GetGravityValue();
        const float sprint = GetCvarF("mp_sprintspeed", 325.0f);

        
        
        Vector myPos, myVel = {};
        if (!GetEntityOrigin(localPl, myPos)) return;
        BallESP::GetEntityVelocity(localPl, myVel);

        BallESP::MatchBall balls[32];
        const int trackedCount = BallESP::GetTrackedBalls(balls, 32);
        g_trackedBallCount = trackedCount;

        
        
        
        
        Vector contest = {}; float t2c = 0.0f;
        int contestBallEntIdx = -1;
        bool contestNeedsJump = false;
        float contestJumpHeight = 0.0f;
        float contestVelZ = 0.0f;
        Vector contestContactVelocity = {};
        bool found = false;
        
        
        if (bAllBalls || bAutoJump) {
            float best = 1e18f;
            for (int i = 0; i < trackedCount; ++i) {
                Vector c; float t; float jumpHeight = 0.0f;
                Vector contactVelocity = {};
                if (!EvalBall(balls[i], groundZ, gravity, flModelHeight,
                              flJumpHeight, c, t, jumpHeight,
                              contactVelocity)) continue;
                ++g_candidateBallCount;
                const bool needsJump = jumpHeight > 1.0f;
                const float arrival = ArriveTime(myPos, myVel, c, sprint);
                const bool reachable = arrival <= t + 0.35f;
                const int tier = reachable ? (needsJump ? 0 : 1) : (needsJump ? 2 : 3);
                const float score = t + tier * 1000.0f;
                if (score < best) {
                    best = score;
                    contest = c;
                    t2c = t;
                    contestBallEntIdx = balls[i].entIdx;
                    contestNeedsJump = needsJump;
                    contestJumpHeight = jumpHeight;
                    contestVelZ = balls[i].vel.z;
                    contestContactVelocity = contactVelocity;
                    found = true;
                }
            }
        } else {
            const BallESP::MatchBall& matchBall = BallESP::GetMatchBall();
            found = EvalBall(matchBall, groundZ, gravity, flModelHeight,
                             flJumpHeight, contest, t2c, contestJumpHeight,
                             contestContactVelocity);
            if (found) {
                g_candidateBallCount = 1;
                contestBallEntIdx = matchBall.entIdx;
                contestNeedsJump = contestJumpHeight > 1.0f;
                contestVelZ = matchBall.vel.z;
            }
        }
        if (!found) return;
        g_selectedBallEntIdx = contestBallEntIdx;

        
        
        const bool restartedTrajectory = contestBallEntIdx == s_jumpBallEntIdx &&
            t2c > 0.35f && t2c > s_lastContestTime + 0.45f;
        const bool relaunchedUpward = contestBallEntIdx == s_jumpBallEntIdx &&
            contestVelZ > 80.0f && s_lastContestVelZ <= 30.0f;
        const bool newTrajectory = now - s_lastValidAerialMs > 260 ||
            contestBallEntIdx != s_jumpBallEntIdx || restartedTrajectory || relaunchedUpward;
        if (newTrajectory) {
            s_jumpLatched = false;
            s_jumpHoldUntilMs = 0;
            s_jumpBallEntIdx = contestBallEntIdx;
        }
        s_lastValidAerialMs = now;
        s_lastContestTime = t2c;
        s_lastContestVelZ = contestVelZ;

        
        const float myArr = ArriveTime(myPos, myVel, contest, sprint);

        
        float bestOppArr = 1e18f;
        Radar::Snapshot radar = {};
        if (Radar::GetSnapshot(radar) && radar.valid) {
            // Radar already classified entities and captured their origins this
            // command. Only velocity reads remain for actual opponents.
            for (int i = 0; i < radar.playerCount; ++i) {
                const Radar::Player& player = radar.players[i];
                if (player.local || player.team == myTeam || player.entIdx < 0)
                    continue;
                IClientEntity* ent = Interfaces::entityList->GetClientEntity(player.entIdx);
                Vector velocity = {};
                if (ent) BallESP::GetEntityVelocity(ent, velocity);
                const float arr = ArriveTime(player.pos, velocity, contest, sprint);
                if (arr < bestOppArr) bestOppArr = arr;
            }
        } else {
            // Fallback when Radar tracking is fully disabled.
            const int maxEnts = Interfaces::entityList->GetHighestEntityIndex();
            for (int i = 1; i <= maxEnts; ++i) {
                IClientEntity* ent = Interfaces::entityList->GetClientEntity(i);
                if (!ent || (void*)ent == localPl) continue;
                const char* cls = GetEntityClassName(ent);
                if (!IsPlayerName(cls)) continue;
                int tn = 0;
                __try {
                    tn = *reinterpret_cast<int*>((uintptr_t)ent + Offsets::EntOff::m_iTeamNum);
                } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
                if (tn == myTeam) continue;
                Vector op, ov = {};
                if (!GetEntityOrigin(ent, op)) continue;
                BallESP::GetEntityVelocity(ent, ov);
                const float arr = ArriveTime(op, ov, contest, sprint);
                if (arr < bestOppArr) bestOppArr = arr;
            }
        }

        
        
        
        static Vector sPos = {}; static bool sHas = false;
        if (!sHas || Dist2D(sPos, contest) > 200.0f) {
            sPos = contest; sHas = true;
        } else {
            sPos.x += (contest.x - sPos.x) * 0.2f;
            sPos.y += (contest.y - sPos.y) * 0.2f;
        }

        g_contestPos = { sPos.x, sPos.y, groundZ };   
        g_timeToContest = t2c;
        g_yourArrival = myArr;
        g_opponentArrival = bestOppArr < 1e17f ? bestOppArr : -1.0f;
        g_win        = (myArr <= bestOppArr);   
        g_valid      = true;
        g_jumpRequired = contestNeedsJump;
        g_requiredJumpHeight = contestJumpHeight;

        if (!IsAutoJumpActive() || s_jumpLatched || !contestNeedsJump ||
            flJumpHeight < 2.0f || gravity < 50.0f) return;

        
        
        
        const float jumpVelocity = sqrtf(2.0f * gravity * flJumpHeight);
        const float heightDisc = (std::max)(0.0f,
            jumpVelocity * jumpVelocity - 2.0f * gravity * contestJumpHeight);
        const float contactRiseTime = (jumpVelocity - sqrtf(heightDisc)) / gravity;
        const float commandDelay = Net::FullCommandDelay(0.28f);
        const float serverRemaining = t2c - commandDelay;

        const float contactHorizontalSpeed = sqrtf(
            contestContactVelocity.x * contestContactVelocity.x +
            contestContactVelocity.y * contestContactVelocity.y);
        const float contactDescentSpeed = (std::max)(0.0f, -contestContactVelocity.z);
        const float descentFactor = (std::min)(1.0f,
            (std::max)(0.0f, (contactDescentSpeed - 80.0f) / 520.0f));
        const float horizontalFactor = (std::min)(1.0f,
            (std::max)(0.0f, (contactHorizontalSpeed - 180.0f) / 850.0f));
        const float heightFactor = (std::min)(1.0f,
            (std::max)(0.0f, contestJumpHeight / (std::max)(2.0f, flJumpHeight)));
        const float rawDynamicDelay = (std::min)(0.20f, (std::max)(0.02f,
            0.19f - 0.11f * descentFactor - 0.035f * horizontalFactor -
            0.025f * heightFactor));
        if (newTrajectory || !_finite(s_smoothedDynamicDelay))
            s_smoothedDynamicDelay = rawDynamicDelay;
        else
            s_smoothedDynamicDelay += (rawDynamicDelay - s_smoothedDynamicDelay) * 0.18f;

        const float manualDelay = flAutoJumpTiming < -0.12f ? -0.12f :
                                  (flAutoJumpTiming > 0.30f ? 0.30f : flAutoJumpTiming);
        const float delay = bDynamicJumpTiming ? s_smoothedDynamicDelay : manualDelay;
        const float jumpLead = (std::max)(0.03f, contactRiseTime - delay);
        g_dynamicJumpDelay = delay;
        g_contactVerticalSpeed = contactDescentSpeed;
        g_contactHorizontalSpeed = contactHorizontalSpeed;
        g_jumpServerRemaining = serverRemaining;
        g_jumpLeadTime = jumpLead;

        
        
        const float standingReach = GetCvarF("sv_ball_standing_reach", 40.0f);
        const float contestDistance = Dist2D(myPos, contest);
        g_jumpDistance = contestDistance;
        const float dx = contest.x - myPos.x;
        const float dy = contest.y - myPos.y;
        const float invDistance = contestDistance > 1.0f ? 1.0f / contestDistance : 0.0f;
        const float closingSpeed = (std::max)(0.0f,
            myVel.x * dx * invDistance + myVel.y * dy * invDistance);
        const float travelTime = (std::min)(0.35f, (std::max)(0.0f, serverRemaining));
        const float accelerationTravel = closingSpeed * travelTime +
                                         0.5f * 1100.0f * travelTime * travelTime;
        const float travelBudget = (std::min)(sprint * travelTime, accelerationTravel);
        const float configuredRange = (std::min)(180.0f,
            (std::max)(40.0f, flAutoJumpRange));
        const float baseRange = (std::max)(standingReach + 20.0f, configuredRange);
        const bool canReach = contestDistance <= baseRange + travelBudget;
        g_autoJumpReady = canReach;

        
        if (g_autoJumpReady && t2c > 0.03f && serverRemaining > -0.18f &&
            serverRemaining <= jumpLead + 0.025f) {
            s_jumpPending = true;
        }
    }

    void FinalizeCommand(CUserCmd* cmd) {
        if (!cmd) {
            s_jumpPending = false;
            return;
        }

        if (!IsAutoJumpActive()) {
            s_jumpPending = false;
            s_jumpHoldUntilMs = 0;
            return;
        }

        const ULONGLONG now = GetTickCount64();
        if (bAutoJump && now < s_jumpHoldUntilMs) {
            cmd->buttons |= IN_JUMP;
            g_autoJumpTriggered = true;
            return;
        }

        
        
        if (bAutoJump && g_valid && (cmd->buttons & IN_JUMP)) {
            s_jumpLatched = true;
            s_jumpPending = false;
            return;
        }
        if (!s_jumpPending) return;
        s_jumpPending = false;
        if (!bAutoJump || !g_valid) return;

        cmd->buttons |= IN_JUMP;
        s_jumpLatched = true;
        s_lastJumpMs = now;
        s_jumpHoldUntilMs = now + 75;
        g_autoJumpTriggered = true;
    }
}
