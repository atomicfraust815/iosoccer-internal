#pragma once
#include "interfaces/interfaces.hpp"




namespace AutoDefense {
    inline bool bEnabled   = false;
    inline bool bHoldMode  = false;
    inline int  iToggleKey = 0;
    inline int  iHoldKey   = 0;

    
    inline float flAggressiveness = 0.85f;
    
    inline float flMarkTightness = 1.0f;

    
    inline int iCameraMode = 0;

    enum class Phase : int {
        Idle = 0,
        CloseDown,
        Contain,
        Challenge,
        InterceptPass,
        Recover,
    };

    
    inline bool  g_active       = false;
    inline bool  g_opportunity  = false;
    inline int   g_targetEntIdx = -1;
    inline Phase g_phase        = Phase::Idle;
    inline float g_moveSpeed    = 0.0f;
    inline float g_targetError  = 0.0f;
    inline bool  g_retreating   = false;
    inline bool  g_manualBlend  = false;

    const char* GetPhaseName();
    void Run(CUserCmd* cmd);
    void FinalizeCommand(CUserCmd* cmd);
    bool OwnsInput();
    void Shutdown();
}
