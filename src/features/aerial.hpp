#pragma once
#include "interfaces/interfaces.hpp"



namespace Aerial {
    inline bool  bEnabled = true;
    inline bool  bHoldMode = false;
    inline int   iToggleKey = 0;
    inline int   iHoldKey = 0;
    inline bool  bAllBalls = true;
    inline bool  bShowText = true;
    inline bool  bAutoJump = true;
    inline bool  bDynamicJumpTiming = true;
    inline float flIndicatorColor[3] = { 0.36f, 0.86f, 0.49f };

    inline float flModelHeight = 72.0f;
    inline float flJumpHeight  = 45.0f;
    
    inline float flAutoJumpTiming = 0.0f;
    
    inline float flAutoJumpRange = 105.0f;

    
    inline Vector g_contestPos = {};
    inline float  g_timeToContest = 0.0f;
    inline float  g_yourArrival = 0.0f;
    inline float  g_opponentArrival = -1.0f;
    inline bool   g_win        = false;
    inline bool   g_valid      = false;
    inline bool   g_autoJumpReady = false;
    inline bool   g_autoJumpTriggered = false;
    inline int    g_trackedBallCount = 0;
    inline int    g_candidateBallCount = 0;
    inline int    g_selectedBallEntIdx = -1;
    inline bool   g_jumpRequired = false;
    inline float  g_requiredJumpHeight = 0.0f;
    inline float  g_jumpServerRemaining = 0.0f;
    inline float  g_jumpLeadTime = 0.0f;
    inline float  g_jumpDistance = 0.0f;
    inline float  g_dynamicJumpDelay = 0.0f;
    inline float  g_contactVerticalSpeed = 0.0f;
    inline float  g_contactHorizontalSpeed = 0.0f;

    void Run();
    bool IsAutoJumpActive();
    
    void FinalizeCommand(CUserCmd* cmd);
}
