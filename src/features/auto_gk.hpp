#pragma once
#include "interfaces/interfaces.hpp"




namespace AutoGK {
    inline bool bEnabled = false;
    inline bool bHoldMode = false;
    inline int  iHoldKey = 0x06;   // Mouse5
    inline int  iToggleKey = 0x79; // F10

    
    inline bool bAutoPosition = false;
    
    inline bool bSprintReach = true;
    inline bool bShowZone = true;
    
    inline int iSteeringMode = 1;

    
    
    inline bool  bHumanize = true;
    
    inline float flDiveFrequency = 85.0f;
    
    inline float flReactionVariationMs = 80.0f;
    
    inline bool  bReactToNearMisses = true;

    inline Vector g_recommendPos = {};
    inline bool   g_recommendValid = false;
    inline Vector g_interceptPos = {};
    inline bool   g_interceptValid = false;
    inline bool   g_interceptReach = false;

    inline int g_trackedBallCount = 0;
    inline int g_threatCount = 0;
    inline int g_targetEntIndex = -1;

    void Run(CUserCmd* cmd);
}
