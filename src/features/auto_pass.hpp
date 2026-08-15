#pragma once

#include "interfaces/interfaces.hpp"
#include <Windows.h>

namespace AutoPass {
    enum class Mode : int {
        ToFeet = 0,
        Through = 1,
        ToHead = 2, // internal trajectory + legacy config migration
    };

    enum class Reception : int {
        Automatic = 0,
        ToFeet = 1,
        ToHead = 2,
    };

    enum class LaneState : int {
        Clear = 0,
        Pressured = 1,
        Blocked = 2,
    };

    inline bool bEnabled = false;

    
    
    
    
    inline float flAmbition = 0.60f;

    
    
    
    
    
    
    
    inline float flSmooth = 0.0f;

    
    
    
    
    
    inline int iPassMode = 0;

    // Press once to activate the assistant and again to deactivate it.
    inline int iAssistKey = VK_XBUTTON1; // Mouse 4
    
    
    
    inline bool bQuickPass = true;
    inline int  iQuickPassKey = VK_XBUTTON2; // Mouse 5

    
    
    
    
    
    
    
    
    inline Mode mode = Mode::ToFeet;
    inline Reception reception = Reception::Automatic;
    inline bool bAutoSelect = true;
    inline bool bSilent = true;
    inline bool bBlockUnsafe = false;
    inline int iLockKey = 0;
    inline int iPreviousKey = 0;
    inline int iNextKey = 0;
    inline int iModeKey = 0;

    inline float flViewCone = 55.0f;
    inline float flMaxDistance = 2600.0f;
    inline float flLeadScale = 1.0f;
    inline float flMaxLeadTime = 1.20f;
    inline float flSpaceAhead = 35.0f;
    inline float flUnsafeThreshold = 0.82f;
    inline float flHeadHeight = 72.0f;
    inline float flHeadPressureThreshold = 0.60f;
    inline float flThroughPowerScale = 0.94f;

    inline constexpr int MAX_RENDER_PATH = 24;
    struct TrajectoryPoint {
        Vector pos = {};
        float time = 0.0f;
    };

    struct RenderSnapshot {
        bool active = false;
        bool charging = false;
        bool targetValid = false;
        bool targetLocked = false; 
        bool ballReady = false;
        bool solutionValid = false;
        bool releaseBlocked = false;
        int targetEntIdx = -1;
        Mode passMode = Mode::ToFeet;
        Reception receptionMode = Reception::Automatic;
        bool headReception = false;
        LaneState lane = LaneState::Clear;
        Vector ballPos = {};
        Vector receiverPos = {};
        Vector targetPos = {};
        Vector localPos = {};      
        bool   haveLocal = false;
        float currentCharge = 0.0f;
        float targetCharge = 0.0f;
        float flightTime = 0.0f;
        float risk = 0.0f;
        float receiverSpeed = 0.0f;
        float motionVolatility = 0.0f;
        int curveSign = 0; // -1=A, 0=recto, +1=D
        int pathCount = 0;
        TrajectoryPoint path[MAX_RENDER_PATH] = {};
    };

    void Run(CUserCmd* cmd, float inputSampleTime = 0.0f);
    // Re-applies the staged kick after ClientMode::CreateMove, which may rewrite
    // viewangles/buttons after feature processing.
    void FinalizeCommand(CUserCmd* cmd);
    bool OwnsInput();
    bool NeedsTracking();
    bool IsAssistActive();
    bool GetRenderSnapshot(RenderSnapshot& out);
    void Shutdown();
}
