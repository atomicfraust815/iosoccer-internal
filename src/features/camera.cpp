#include "features/camera.hpp"
#include "offsets.hpp"
#include <Windows.h>

namespace Camera {

    
    static void* GetLocalPlayer() {
        return Interfaces::GetLocalPlayerEntity();
    }

    static bool IsValidConVar(ConVar* cv) {
        return cv && cv != reinterpret_cast<ConVar*>(Interfaces::cvar);
    }

    static bool  bLastFirstPerson    = false;
    static float flLastAppliedDist   = 175.f;
    static float flLastAppliedHeight = 15.f;
    static bool  g_cameraApplied     = false;

    static ConVar* g_cvFirstPerson = nullptr;
    static ConVar* g_cvDist        = nullptr;
    static ConVar* g_cvHeight      = nullptr;
    static bool    g_cvarsResolved = false;
    static bool    g_originalCameraCaptured = false;
    static int     g_originalFirstPerson = 0;
    static float   g_originalDist = 175.0f;
    static float   g_originalHeight = 15.0f;

    // FOV changer state.
    static ConVar* g_cvFovFP    = nullptr;   // cl_cam_firstperson_fov (1ra persona)
    static bool    g_fovResolved = false;
    static float   g_flLastFov = -1.f;
    static bool    g_originalFovCaptured = false;
    static float   g_originalFovFP = 90.0f;
    static void*   g_originalFovEntity = nullptr;
    static int     g_originalEntityFov = 90;
    static int     g_originalEntityFovStart = 90;
    static bool    g_visualOverridesWereApplied = false;

    void Apply(bool visualOverridesEnabled) {
        if (!Interfaces::cvar) return;

        if (!g_cvarsResolved) {
            g_cvFirstPerson = Interfaces::cvar->FindVar("cl_cam_firstperson");
            g_cvDist        = Interfaces::cvar->FindVar("cl_cam_dist");
            g_cvHeight      = Interfaces::cvar->FindVar("cl_cam_height");
            // Only stop retrying once all three resolved; they may not be
            // registered yet on the very first CreateMove call. FindVar returns
            // the ICvar interface itself when a name is still missing.
            g_cvarsResolved = IsValidConVar(g_cvFirstPerson)
                           && IsValidConVar(g_cvDist)
                           && IsValidConVar(g_cvHeight);

            if (g_cvarsResolved && !g_originalCameraCaptured) {
                g_originalFirstPerson = g_cvFirstPerson->m_nValue;
                g_originalDist = g_cvDist->m_fValue;
                g_originalHeight = g_cvHeight->m_fValue;
                g_originalCameraCaptured = true;
            }

            
            // (confirmed via IDA: dist is clamped to [0,175] — its own
            // default IS the max — height to [-25,25]), which the proper
            // SetValue() path (unlike the old raw write) now respects. Widen
            // both ceilings once, here, to match our own slider ranges
            
            if (g_cvarsResolved && g_cvDist->HasMinValue() && g_cvDist->HasMaxValue()) {
                g_cvDist->SetMinValue(0.0f);
                g_cvDist->SetMaxValue(1000.0f);
            }
            if (g_cvarsResolved && g_cvHeight->HasMinValue() && g_cvHeight->HasMaxValue()) {
                g_cvHeight->SetMinValue(-100.0f);
                g_cvHeight->SetMaxValue(300.0f);
            }
        }

        if (!g_fovResolved) {
            g_cvFovFP = Interfaces::cvar->FindVar("cl_cam_firstperson_fov");
            g_fovResolved = IsValidConVar(g_cvFovFP);
            if (g_fovResolved && !g_originalFovCaptured) {
                g_originalFovFP = g_cvFovFP->m_fValue;
                g_originalFovCaptured = true;
            }
            if (g_fovResolved && g_cvFovFP->HasMinValue() && g_cvFovFP->HasMaxValue()) {
                g_cvFovFP->SetMinValue(1.0f); g_cvFovFP->SetMaxValue(179.0f);
            }
        }

        void* lp = GetLocalPlayer();
        if (!visualOverridesEnabled) {
            if (g_visualOverridesWereApplied) {
                if (g_cvarsResolved && g_originalCameraCaptured) {
                    g_cvFirstPerson->SetValue(g_originalFirstPerson);
                    g_cvDist->SetValue(g_originalDist);
                    g_cvHeight->SetValue(g_originalHeight);
                }
                if (g_fovResolved && g_originalFovCaptured)
                    g_cvFovFP->SetValue(g_originalFovFP);
                if (lp && lp == g_originalFovEntity) {
                    __try {
                        *reinterpret_cast<int*>((uintptr_t)lp + Offsets::EntOff::m_iFOV) =
                            g_originalEntityFov;
                        *reinterpret_cast<int*>((uintptr_t)lp + Offsets::EntOff::m_iFOVStart) =
                            g_originalEntityFovStart;
                    } __except (EXCEPTION_EXECUTE_HANDLER) {}
                }
            }
            g_cameraApplied = false;
            g_flLastFov = -1.0f;
            g_visualOverridesWereApplied = false;
            g_originalFovEntity = nullptr;
            return;
        }

        if (g_cvarsResolved &&
            (!g_cameraApplied ||
             bFirstPerson != bLastFirstPerson ||
             flCamDist != flLastAppliedDist ||
             flCamHeight != flLastAppliedHeight))
        {
            ConVar* cvFP = g_cvFirstPerson;
            ConVar* cvD  = g_cvDist;
            ConVar* cvH  = g_cvHeight;

            // Go through ConVar::SetValue (IConVar vtable) instead of
            // writing m_fValue/m_nValue directly — runs the engine's
            // normal set path (change callback, FCVAR_NOTIFY, etc.)
            // exactly like typing the cvar in console.
            cvFP->SetValue(bFirstPerson ? 1 : 0);
            cvD->SetValue(flCamDist);
            cvH->SetValue(flCamHeight);

            // The engine's SetValue clamps to the cvar's own min/max (if it
            // has one) — unlike the old raw memory write, which silently
            // ignored those bounds. Read back what actually stuck and snap
            // our requested value to it; otherwise, once a hotkey/slider asks
            
            // upward forever while the applied value stays pinned at the
            // ceiling — every subsequent tick sees "changed" and retries the
            // same no-op SetValue, which reads as "can't increase at all".
            flCamDist   = cvD->m_fValue;
            flCamHeight = cvH->m_fValue;

            bLastFirstPerson    = bFirstPerson;
            flLastAppliedDist   = flCamDist;
            flLastAppliedHeight = flCamHeight;
            g_cameraApplied     = true;
        }

        
        
        if (g_fovResolved && flFov != g_flLastFov) {
            g_cvFovFP->SetValue(flFov);
            g_flLastFov = flFov;
        }

        
        
        
        if (lp) {
            if (g_originalFovEntity != lp) {
                __try {
                    const int current = *reinterpret_cast<int*>((uintptr_t)lp + Offsets::EntOff::m_iFOV);
                    const int currentStart = *reinterpret_cast<int*>((uintptr_t)lp + Offsets::EntOff::m_iFOVStart);
                    g_originalEntityFov = current > 0 && current <= 179 ? current : 90;
                    g_originalEntityFovStart = currentStart > 0 && currentStart <= 179
                        ? currentStart : g_originalEntityFov;
                    g_originalFovEntity = lp;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    g_originalFovEntity = nullptr;
                }
            }
            const int fovVal = (int)(flFov + 0.5f);
            __try {
                *reinterpret_cast<int*>((uintptr_t)lp + Offsets::EntOff::m_iFOV)      = fovVal;
                *reinterpret_cast<int*>((uintptr_t)lp + Offsets::EntOff::m_iFOVStart) = fovVal;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        g_visualOverridesWereApplied = g_cameraApplied || g_fovResolved || lp != nullptr;
    }

    void CreateMove(CUserCmd* pCmd) {
        if (!pCmd) return;
    }
}
