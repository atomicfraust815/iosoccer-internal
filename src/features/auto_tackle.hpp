#pragma once
#include "interfaces/interfaces.hpp"
#include "features/radar.hpp"
#include "features/ball_esp.hpp"
#include "features/auto_pass.hpp"
#include "features/engine_client.hpp"
#include "offsets.hpp"
#include <atomic>
#include <cmath>
#include <Windows.h>






namespace AutoTackle {
    inline constexpr int IN_ATTACK_BIT  = (1 << 0);
    inline constexpr int IN_DUCK_BIT    = (1 << 2);   // slide (ALT/+duck)
    inline constexpr int IN_FORWARD_BIT = (1 << 3);
    inline constexpr int IN_BACK_BIT    = (1 << 4);
    inline constexpr int IN_MOVELEFT_BIT  = (1 << 9);
    inline constexpr int IN_MOVERIGHT_BIT = (1 << 10);
    inline constexpr int IN_ATTACK2_BIT = (1 << 11);
    inline constexpr int IN_SPEED_BIT   = (1 << 17);
    inline constexpr int BALL_NORMAL    = 2;
    
    
    
    inline constexpr float TACKLE_PITCH = 60.0f;
    inline constexpr float PI_ = 3.14159265358979f;

    inline bool  bEnabled  = false;
    inline int   iToggleKey = 0;
    inline float flRange   = 78.0f;     

    inline bool  g_armed  = false;
    inline bool  g_firing = false;      
    inline bool  g_moving = false;      

    // ---- internos ----
    inline std::atomic<bool> g_ownsInput{ false };
    inline int       g_lastPossTeam = 0;
    inline ULONGLONG g_fireUntil = 0;
    inline ULONGLONG g_cooldownUntil = 0;

    struct Inject {
        bool  active = false;
        bool  setMove = false; float fwd = 0.0f, side = 0.0f; int moveBtns = 0;
        bool  duck = false, attack = false;
        bool  setPitch = false; float pitch = 0.0f; float yaw = 0.0f;
        int   cmdNum = 0;
    };
    inline Inject g_inj;

    inline float AT_Len2D(const Vector& v) { return sqrtf(v.x * v.x + v.y * v.y); }
    inline float AT_Dist2D(const Vector& a, const Vector& b) {
        const float dx = a.x - b.x, dy = a.y - b.y; return sqrtf(dx * dx + dy * dy);
    }
    inline float AT_Cvar(const char* n, float def) {
        if (!Interfaces::cvar) return def;
        ConVar* cv = Interfaces::cvar->FindVar(n);
        return (cv && cv != (ConVar*)Interfaces::cvar) ? cv->m_fValue : def;
    }

    
    
    
    
    
    inline bool AT_SolveIntercept(const Vector& P, const Vector& B, const Vector& V,
                                  float speed, Vector& outPt, float& outT) {
        const float dx = B.x - P.x, dy = B.y - P.y;
        const float a = (V.x * V.x + V.y * V.y) - speed * speed;
        const float b = 2.0f * (dx * V.x + dy * V.y);
        const float c = dx * dx + dy * dy;
        float t = -1.0f;
        if (fabsf(a) < 1.0f) {
            if (fabsf(b) > 1e-3f) { const float r = -c / b; if (r > 0.0f) t = r; }
        } else {
            const float disc = b * b - 4.0f * a * c;
            if (disc >= 0.0f) {
                const float sq = sqrtf(disc);
                const float t1 = (-b - sq) / (2.0f * a);
                const float t2 = (-b + sq) / (2.0f * a);
                float best = 1e9f;
                if (t1 > 0.0f && t1 < best) best = t1;
                if (t2 > 0.0f && t2 < best) best = t2;
                if (best < 1e8f) t = best;
            }
        }
        if (t <= 0.0f) return false;
        outT = t;
        outPt = { B.x + V.x * t, B.y + V.y * t, P.z };
        return true;
    }

    
    
    inline int AT_MoveToward(CUserCmd* cmd, float wx, float wy, float yawDeg,
                             float speed, bool sprint) {
        const float yaw = yawDeg * PI_ / 180.0f;
        const float c = cosf(yaw), s = sinf(yaw);
        const float fwd  = (wx * c + wy * s) * speed;
        const float side = (wx * s - wy * c) * speed;
        cmd->forwardmove = fwd;
        cmd->sidemove = side;
        cmd->buttons &= ~(IN_FORWARD_BIT | IN_BACK_BIT | IN_MOVELEFT_BIT | IN_MOVERIGHT_BIT);
        int add = 0;
        if (fwd > 1.0f) add |= IN_FORWARD_BIT; else if (fwd < -1.0f) add |= IN_BACK_BIT;
        if (side > 1.0f) add |= IN_MOVERIGHT_BIT; else if (side < -1.0f) add |= IN_MOVELEFT_BIT;
        if (sprint) add |= IN_SPEED_BIT;
        cmd->buttons |= add;
        return add;
    }

    inline bool OwnsInput() { return g_ownsInput.load(std::memory_order_acquire); }

    inline void FinalizeCommand(CUserCmd* cmd) {
        if (!cmd || !g_inj.active) return;
        if (g_inj.cmdNum && cmd->command_number != g_inj.cmdNum) { g_inj.active = false; return; }
        if (g_inj.setMove) {
            cmd->forwardmove = g_inj.fwd;
            cmd->sidemove = g_inj.side;
            cmd->buttons &= ~(IN_FORWARD_BIT | IN_BACK_BIT | IN_MOVELEFT_BIT | IN_MOVERIGHT_BIT | IN_SPEED_BIT);
            cmd->buttons |= g_inj.moveBtns;
        }
        if (g_inj.duck)   cmd->buttons |= IN_DUCK_BIT;
        if (g_inj.attack) cmd->buttons |= IN_ATTACK_BIT;
        if (g_inj.setPitch) {
            cmd->viewangles.x = g_inj.pitch;
            Engine::SetViewAngles(g_inj.pitch, g_inj.yaw, 0.0f);  
        }
        g_inj.active = false;
    }

    inline void ClearInput() {
        g_inj = Inject{};
        g_ownsInput.store(false, std::memory_order_release);
        g_firing = false;
        g_moving = false;
    }

    inline void Run(CUserCmd* cmd) {
        g_inj.active = false;
        g_firing = false;
        g_moving = false;
        g_armed = false;
        if (!cmd || !bEnabled) { ClearInput(); return; }

        
        if (AutoPass::OwnsInput() || (cmd->buttons & IN_ATTACK2_BIT)) {
            g_ownsInput.store(false, std::memory_order_release);
            return;
        }

        Radar::Snapshot radar = {};
        Radar::GetSnapshot(radar);
        const Radar::Player* local = nullptr;
        for (int i = 0; i < radar.playerCount; ++i)
            if (radar.players[i].local) { local = &radar.players[i]; break; }
        if (!local || (local->team != 2 && local->team != 3)) {
            g_ownsInput.store(false, std::memory_order_release);
            return;
        }
        g_armed = true;
        const int oppTeam = (local->team == 2) ? 3 : 2;

        
        for (int i = 0; i < radar.playerCount; ++i)
            if (radar.players[i].possession) { g_lastPossTeam = radar.players[i].team; break; }

        const ULONGLONG now = GetTickCount64();
        const bool inFireWindow = now < g_fireUntil;

        const BallESP::MatchBall ball = BallESP::GetMatchBall();
        const bool ballOk = ball.valid && !ball.held &&
                            (ball.state == BALL_NORMAL || ball.state == 0);
        const float ballSpeed = AT_Len2D(ball.vel);

        
        
        
        
        
        float nearestOppToBall = 1e9f;
        for (int i = 0; i < radar.playerCount; ++i) {
            const Radar::Player& p = radar.players[i];
            if (p.team != oppTeam) continue;
            const float d = AT_Dist2D(p.pos, ball.pos);
            if (d < nearestOppToBall) nearestOppToBall = d;
        }
        const bool ballSeparated = nearestOppToBall > 90.0f;  

        const bool enemyPass = ballOk && ballSpeed > 200.0f &&
                               g_lastPossTeam == oppTeam && ballSeparated;

        const float sprintSpeed = AT_Cvar("mp_sprintspeed", 350.0f);
        const float runSpeed    = AT_Cvar("mp_runspeed", 225.0f);

        
        
        
        bool haveCross = false; float dCross = 1e9f, tCross = 0.0f;
        if (enemyPass) {
            const float v2 = ball.vel.x * ball.vel.x + ball.vel.y * ball.vel.y;
            if (v2 > 1.0f) {
                const float relx = local->pos.x - ball.pos.x;
                const float rely = local->pos.y - ball.pos.y;
                const float t = (relx * ball.vel.x + rely * ball.vel.y) / v2;
                if (t >= 0.0f && t <= 1.30f) {
                    const Vector c = { ball.pos.x + ball.vel.x * t,
                                       ball.pos.y + ball.vel.y * t, local->pos.z };
                    dCross = AT_Dist2D(c, local->pos); tCross = t; haveCross = true;
                }
            }
        }

        
        Vector interceptPt = ball.pos; float tMeet = 0.0f; bool haveIntercept = false;
        if (enemyPass &&
            AT_SolveIntercept(local->pos, ball.pos, ball.vel, sprintSpeed * 0.96f,
                              interceptPt, tMeet) && tMeet <= 1.20f) {
            haveIntercept = true;
        }

        
        
        
        bool startTackle = false;
        if (!inFireWindow && now >= g_cooldownUntil && haveCross &&
            dCross <= flRange && tCross <= 0.50f) {
            startTackle = true;
            g_fireUntil = now + 450;
            g_cooldownUntil = g_fireUntil + 350;
        }
        const bool firing = startTackle || inFireWindow;

        
        const float dToIntercept = haveIntercept ? AT_Dist2D(local->pos, interceptPt) : 1e9f;
        const bool reposition = !firing && haveIntercept &&
                                dToIntercept > 8.0f && dToIntercept <= 360.0f;

        if (!firing && !reposition) {
            g_ownsInput.store(false, std::memory_order_release);
            return;
        }

        
        
        
        float workYaw = cmd->viewangles.y;
        if (firing) {
            workYaw = atan2f(ball.pos.y - local->pos.y,
                             ball.pos.x - local->pos.x) * 180.0f / PI_;
        }

        
        
        const Vector aim = firing ? ball.pos : interceptPt;
        Vector mv = { aim.x - local->pos.x, aim.y - local->pos.y, 0.0f };
        const float mvDist = AT_Len2D(mv);

        bool setMove = false; int moveBtns = 0;
        if (mvDist > 6.0f) {
            mv.x /= mvDist; mv.y /= mvDist;

            
            float stamina = -1.0f;
            if (Interfaces::entityList) {
                void* le = Interfaces::entityList->GetClientEntity(local->entIdx);
                if (le) {
                    __try {
                        stamina = *reinterpret_cast<float*>(
                            reinterpret_cast<uintptr_t>(le) + Offsets::EntOff::m_flStamina);
                    } __except (EXCEPTION_EXECUTE_HANDLER) { stamina = -1.0f; }
                }
            }
            bool staminaOk = true;
            if (stamina >= 0.0f && _finite(stamina)) {
                const float frac = (stamina <= 1.5f) ? stamina : (stamina / 100.0f);
                staminaOk = frac > 0.12f;
            }
            const bool sprint = staminaOk;   
            const float speed = sprint ? sprintSpeed : runSpeed;
            moveBtns = AT_MoveToward(cmd, mv.x, mv.y, workYaw, speed, sprint);
            setMove = true;
            g_moving = reposition;
        }

        g_inj.setMove = setMove;
        g_inj.fwd = cmd->forwardmove;
        g_inj.side = cmd->sidemove;
        g_inj.moveBtns = moveBtns;

        
        
        
        cmd->buttons |= IN_ATTACK_BIT;
        g_inj.attack = true;

        if (firing) {
            cmd->buttons |= IN_DUCK_BIT;     // slide
            g_inj.duck = true;
            g_inj.setPitch = true;
            g_inj.pitch = TACKLE_PITCH;      
            g_inj.yaw = workYaw;             
            cmd->viewangles.x = TACKLE_PITCH;
            cmd->viewangles.y = workYaw;
            g_firing = true;
        } else {
            g_inj.duck = g_inj.setPitch = false;
        }

        g_inj.active = true;
        g_inj.cmdNum = cmd->command_number;
        g_ownsInput.store(true, std::memory_order_release);
    }

    inline void Shutdown() {
        ClearInput();
        g_lastPossTeam = 0;
        g_fireUntil = 0;
        g_cooldownUntil = 0;
    }
}
