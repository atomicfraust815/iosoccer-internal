#include "hooks/hooks.hpp"
#include "interfaces/interfaces.hpp"
#include "features/camera.hpp"
#include "features/ball_esp.hpp"
#include "features/auto_gk.hpp"
#include "features/aim_shot.hpp"
#include "features/auto_pass.hpp"
#include "features/auto_defense.hpp"
#include "features/auto_tackle.hpp"
#include "features/flick.hpp"
#include "features/offside.hpp"
#include "features/aerial.hpp"
#include "features/radar.hpp"
#include "features/player_visuals.hpp"
#include "features/net_info.hpp"
#include "features/hud_control.hpp"
#include "features/world_visuals.hpp"
#include "features/visual_master.hpp"
#include "features/sound.hpp"
#include "features/view.hpp"
#include "offsets.hpp"
#include "utils/logger.hpp"
#include <Windows.h>

namespace Hooks {
    static int cmCalls = 0;
    static Radar::Snapshot g_directRadarSnapshot = {};

    static bool KeyEdge(int vk) {
        if (vk <= 0 || vk >= 256) return false;
        static bool prev[256] = {};
        bool cur = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool edge = cur && !prev[vk];
        prev[vk] = cur;
        return edge;
    }

    // Independent edge state keeps the master bind from consuming another
    // feature's bind when the user intentionally assigns the same key.
    static bool VisualMasterKeyEdge(int vk) {
        if (vk <= 0 || vk >= 256) return false;
        static bool prev[256] = {};
        const bool cur = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool edge = cur && !prev[vk];
        prev[vk] = cur;
        return edge;
    }

    static void HandleHotkeys() {
        static bool menuShown = true;

        if (KeyEdge(VK_INSERT)) {
            menuShown = !menuShown;
        }

        if (VisualMaster::iToggleKey &&
            VisualMasterKeyEdge(VisualMaster::iToggleKey)) {
            VisualMaster::bVisible = !VisualMaster::bVisible;
            LOG_INFO("[diag] Custom visuals toggled %s (key=%d)\n",
                     VisualMaster::bVisible ? "ON" : "OFF",
                     VisualMaster::iToggleKey);
            Sound::Play(Sound::Activate);
        }

        
        
        
        if (AutoGK::iToggleKey && KeyEdge(AutoGK::iToggleKey)) {
            AutoGK::bEnabled = !AutoGK::bEnabled;
            LOG_INFO("[diag] Auto Keeper toggled %s (key=%d)\n", AutoGK::bEnabled ? "ON" : "OFF", AutoGK::iToggleKey);
            Sound::Play(Sound::Activate);
        }
        if (AimShot::iToggleKey && KeyEdge(AimShot::iToggleKey)) {
            AimShot::bEnabled = !AimShot::bEnabled;
            LOG_INFO("[diag] Aim Shot toggled %s (key=%d)\n", AimShot::bEnabled ? "ON" : "OFF", AimShot::iToggleKey);
            Sound::Play(Sound::Activate);
        }
        if (AutoDefense::iToggleKey && KeyEdge(AutoDefense::iToggleKey)) {
            AutoDefense::bEnabled = !AutoDefense::bEnabled;
            LOG_INFO("[diag] Auto Defense toggled %s (key=%d)\n", AutoDefense::bEnabled ? "ON" : "OFF", AutoDefense::iToggleKey);
            Sound::Play(Sound::Activate);
        }
        if (AutoTackle::iToggleKey && KeyEdge(AutoTackle::iToggleKey)) {
            AutoTackle::bEnabled = !AutoTackle::bEnabled;
            LOG_INFO("[diag] Auto Tackle toggled %s (key=%d)\n", AutoTackle::bEnabled ? "ON" : "OFF", AutoTackle::iToggleKey);
            Sound::Play(Sound::Activate);
        }
        if (!Aerial::bHoldMode && Aerial::iToggleKey && KeyEdge(Aerial::iToggleKey)) {
            Aerial::bAutoJump = !Aerial::bAutoJump;
            LOG_INFO("[diag] Auto Jump toggled %s (key=%d)\n",
                     Aerial::bAutoJump ? "ON" : "OFF", Aerial::iToggleKey);
            Sound::Play(Sound::Activate);
        }
        if (BallESP::iPredictionToggleKey && KeyEdge(BallESP::iPredictionToggleKey)) {
            BallESP::bPrediction = !BallESP::bPrediction;
            Sound::Play(Sound::Activate);
        }
        
        
        if (Flick::iKey && KeyEdge(Flick::iKey)) Flick::Request();
        if (!menuShown) return;

        
        if (KeyEdge(VK_F1))  Camera::bFirstPerson = !Camera::bFirstPerson;
        if (KeyEdge(VK_F2))  Camera::flCamDist = max(0.0f, Camera::flCamDist - 25.0f);
        if (KeyEdge(VK_F3))  Camera::flCamDist = min(800.0f, Camera::flCamDist + 25.0f);
        if (KeyEdge(VK_F4))  Camera::flCamHeight = max(-100.0f, Camera::flCamHeight - 10.0f);
        if (KeyEdge(VK_F5))  Camera::flCamHeight = min(300.0f, Camera::flCamHeight + 10.0f);
        if (KeyEdge(VK_F7))  BallESP::bTrail = !BallESP::bTrail;
    }

    // OverrideView (IClientMode idx 27): the engine hands us the frame's
    // CViewSetup here, before the 3D scene is drawn. We only snapshot it (for
    // the future 3D world-space beam) and pass through untouched — we do NOT
    // modify the camera, so gameplay/view is unaffected.
    void hkOverrideView(void* thisptr, CViewSetup* pSetup) {
        static std::atomic<bool> reportedEntry{ false };
        if (!reportedEntry.exchange(true, std::memory_order_relaxed))
            Log::WriteRawLiteral("[iosoccer][RAW] OverrideView entry\n");
        g_inHook.fetch_add(1, std::memory_order_acquire);

        
        
        
        
        if (!g_unloading.load(std::memory_order_acquire)) {
            // Use the interpolated render origins once per view frame so the
            // offside ribbon stays attached without tick-rate lag.
            OffsideLine::Run();
        }

        if (oOverrideView) oOverrideView(thisptr, pSetup);
        if (!g_unloading.load(std::memory_order_acquire)) {
            // Capture after the original so offsets/FOV/camera mode applied by
            // ClientMode are reflected in the ray and every overlay consumer.
            View::Capture(pSetup);
            BallESP::CaptureGlowRenderSnapshot();
        }
        g_inHook.fetch_sub(1, std::memory_order_release);
    }

    
    
    
    
    bool hkCreateMove(void* thisptr, float flInputSampleTime, CUserCmd* pCmd) {
        static std::atomic<bool> reportedEntry{ false };
        if (!reportedEntry.exchange(true, std::memory_order_relaxed))
            Log::WriteRawLiteral("[iosoccer][RAW] CreateMove entry\n");
        g_inHook.fetch_add(1, std::memory_order_acquire);

        
        
        
        
        if (!g_unloading.load(std::memory_order_acquire)) {
            cmCalls++;
            if (cmCalls == 1)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove #1\n");
            else if (cmCalls == 2)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove #2\n");
            else if (cmCalls == 3)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove #3\n");
            const bool traceFirstCall = (cmCalls == 1);

            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: hotkeys begin\n");
            HandleHotkeys();
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: hotkeys complete\n");

            
            
            Net::CaptureTiming(pCmd ? pCmd->command_number : 0, flInputSampleTime);
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: timing complete\n");

            if (pCmd) Camera::CreateMove(pCmd);
            Camera::Apply(VisualMaster::bVisible);
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: camera complete\n");
            Radar::Run(&g_directRadarSnapshot); // publish + direct game-thread copy
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: radar complete\n");
            BallESP::Run(flInputSampleTime); // reuses radar players; refreshes balls
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: ball complete\n");
            // Build player overlays from Radar's already validated snapshot on
            // the game thread. Do not call entity renderables from OverrideView:
            // an exception there can poison the engine camera callback.
            PlayerVisuals::Capture(g_directRadarSnapshot);
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: player visuals complete\n");

            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: shared diagnostics begin\n");
            // Temporary shared-state diagnostics. These three assists depend on
            // the same local-player/team data and command layout, so one compact
            // snapshot tells us whether an update invalidated a common offset.
            if (pCmd && (AimShot::bEnabled || AutoGK::bEnabled || AutoDefense::bEnabled)) {
                static DWORD lastSharedLog = 0;
                static int lastWatchedButtons = -1;
                const DWORD now = GetTickCount();
                constexpr int kWatchedInputMask =
                    (1 << 0)  | // IN_ATTACK
                    (1 << 1)  | // IN_JUMP
                    (1 << 2)  | // IN_DUCK
                    (1 << 3)  | // IN_FORWARD
                    (1 << 4)  | // IN_BACK
                    (1 << 9)  | // IN_MOVELEFT
                    (1 << 10) | // IN_MOVERIGHT
                    (1 << 11) | // IN_ATTACK2
                    (1 << 17);  // IN_SPEED
                const int watchedButtons = pCmd->buttons &
                    kWatchedInputMask;

                if (watchedButtons != lastWatchedButtons) {
                    lastWatchedButtons = watchedButtons;
                    LOG_INFO("[diag] cmd input: number=%d tick=%d buttons=0x%X fwd=%.1f side=%.1f view=(%.1f %.1f)\n",
                             pCmd->command_number, pCmd->tick_count, pCmd->buttons,
                             pCmd->forwardmove, pCmd->sidemove,
                             pCmd->viewangles.x, pCmd->viewangles.y);
                }

                if (now - lastSharedLog >= 1000) {
                    lastSharedLog = now;
                    void* local = nullptr;
                    int rawTeam = -999;
                    Vector localPos = {};
                    const int localIndex = Interfaces::GetLocalPlayerIndex();
                    __try {
                        local = Interfaces::GetLocalPlayerEntity();
                        if (local)
                            rawTeam = *reinterpret_cast<int*>(reinterpret_cast<uintptr_t>(local) + Offsets::EntOff::m_iTeamNum);
                    } __except (EXCEPTION_EXECUTE_HANDLER) {
                        local = nullptr;
                        rawTeam = -998;
                    }
                    const bool localOriginOk = BallESP::GetLocalPlayerOrigin(localPos);
                    Radar::Snapshot radar = {};
                    Radar::GetSnapshot(radar);
                    const BallESP::MatchBall ball = BallESP::GetMatchBall();
                    LOG_INFO("[diag] shared: localIndex=%d local=%p team@+0x%zX=%d origin=%d(%.0f %.0f %.0f) radar=%d localTeam=%d players=%d goals=%d/%d ball=%d state=%d held=%d\n",
                             localIndex, local, Offsets::EntOff::m_iTeamNum, rawTeam,
                             localOriginOk ? 1 : 0, localPos.x, localPos.y, localPos.z,
                             radar.valid ? 1 : 0, radar.localTeam, radar.playerCount,
                             radar.home.valid ? 1 : 0, radar.away.valid ? 1 : 0,
                             ball.valid ? 1 : 0, ball.state, ball.held ? 1 : 0);
                }
            }

            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: shared diagnostics complete\n");

            if (pCmd) AutoGK::Run(pCmd);   // consumes it, may inject save buttons
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: keeper complete\n");
            if (pCmd) AutoPass::Run(pCmd, flInputSampleTime);
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: pass complete\n");
            
            // input commands. Feeding those into Aim clears its hold/release
            // session before the valid command arrives.
            const bool validAimCommand = pCmd &&
                pCmd->command_number > 0 && pCmd->tick_count > 0;
            if (validAimCommand)
                AimShot::Run(pCmd);           
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: aim complete\n");
            if (pCmd) AutoDefense::Run(pCmd); 
            if (pCmd) AutoTackle::Run(pCmd);  
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: defense complete\n");
            Aerial::Run();                 
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: aerial complete\n");
            
            
            
            HudControl::bForceHideNames = false;
            HudControl::Apply(VisualMaster::bVisible); // enforce, or restore while hidden
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: hud complete\n");
            WorldVisuals::UpdatePrecipitation(); // native CClient_Precipitation, game thread
            if (traceFirstCall)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: weather complete\n");
        }

        const bool traceFirstOriginal = (cmCalls == 1);
        if (traceFirstOriginal)
            Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: original begin\n");
        const bool ret = oCreateMove ? oCreateMove(thisptr, flInputSampleTime, pCmd) : false;
        if (traceFirstOriginal)
            Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: original complete\n");
        if (!g_unloading.load(std::memory_order_acquire) && pCmd) {
            AutoPass::FinalizeCommand(pCmd);
            if (traceFirstOriginal)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: pass finalize complete\n");
            if (pCmd->command_number > 0 && pCmd->tick_count > 0) {
                AimShot::FinalizeCommand(pCmd);
                
                
                AimShot::UpdateShotMarker(pCmd);
            }
            if (traceFirstOriginal)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: aim finalize complete\n");
            AutoDefense::FinalizeCommand(pCmd);
            if (traceFirstOriginal)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: defense finalize complete\n");
            AutoTackle::FinalizeCommand(pCmd);
            Aerial::FinalizeCommand(pCmd);
            Flick::FinalizeCommand(pCmd);   
            if (traceFirstOriginal)
                Log::WriteRawLiteral("[iosoccer][RAW] CreateMove: flick finalize complete\n");
        }
        // Source's CInput calls engine->SetViewAngles(cmd->viewangles) only
        // when ClientMode::CreateMove returns true. A finalized silent shot
        // must therefore return false for this command and this command only.
        const bool suppressVisualAngle =
            AimShot::ConsumeSilentCreateMoveResult();
        g_inHook.fetch_sub(1, std::memory_order_release);
        return suppressVisualAngle ? false : ret;
    }

    bool Install() {
        if (!Interfaces::clientMode) {
            LOG_ERROR("Install: no clientMode interface\n");
            return false;
        }
        if (!g_ClientModeHook.Create(Interfaces::clientMode)) {
            LOG_ERROR("Failed to create ClientMode VMT hook\n");
            return false;
        }

        oCreateMove = g_ClientModeHook.Hook<CreateMoveFn>(kCreateMoveIndex, hkCreateMove);
        if (!oCreateMove) {
            LOG_ERROR("Failed to hook CreateMove idx%d\n", kCreateMoveIndex);
            g_ClientModeHook.Unhook();
            return false;
        }
        LOG_INFO("CreateMove hook idx%d installed\n", kCreateMoveIndex);

        // Second slot: OverrideView, to snapshot the frame's CViewSetup. Purely
        // observational — failure here just means no view capture, everything
        // else keeps working.
        oOverrideView = g_ClientModeHook.Hook<OverrideViewFn>(kOverrideViewIndex, hkOverrideView);
        if (!oOverrideView)
            LOG_WARN("failed to hook OverrideView idx%d (view capture disabled)\n", kOverrideViewIndex);
        else
            LOG_INFO("OverrideView hook idx%d installed\n", kOverrideViewIndex);

        return true;
    }

    void Uninstall() {
        g_unloading.store(true, std::memory_order_release);

        // Restore the original vtable first so no new game calls can enter
        // this module while it is being unloaded.
        g_ClientModeHook.Unhook();

        // Then wait for any call already in-flight inside hkCreateMove to
        // finish before the caller frees the DLL out from under it.
        for (int i = 0; i < 400 && g_inHook.load(std::memory_order_acquire) > 0; ++i)
            Sleep(5);

        AutoPass::Shutdown();
        AutoDefense::Shutdown();
        AutoTackle::Shutdown();
    }
}
