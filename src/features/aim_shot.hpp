#pragma once
#include "interfaces/interfaces.hpp"




namespace AimShot {
    inline bool bEnabled = true;
    inline int  iToggleKey = 0;
    inline bool bAutoFire = true;
    
    
    inline bool bSmartPower = true;
    
    
    inline bool bNetworkCompensation = true;
    
    
    
    inline bool bShotMarker3D = true;
    inline bool bShotMarkerPath = true;
    inline float flShotMarkerColor[3] = { 0.61f, 0.83f, 0.35f };
    inline float flShotMarkerOpacity = 0.82f;
    inline float flShotMarkerSize = 14.0f;

    
    
    inline int iControlMode = 1;
    inline float flAssistFov = 12.0f;
    
    
    inline bool bSilent = true;

    
    inline int iAimMode = 0;
    inline float flManualX = 0.0f; // -1 izquierda, +1 derecha
    inline float flManualZ = 0.78f; 

    // 0 = seguro, 1 = equilibrado, 2 = agresivo.
    inline int iProfile = 1;
    
    
    inline int iAssistProfile = 2;
    
    
    inline float flAggressiveCornerHeight = 68.0f;
    inline float flAggressiveCornerHorizontal = 98.5f;
    
    
    inline bool bCurveDetect = true;
    inline bool bCurveInvert = false;

    
    
    inline constexpr int CALIBRATION_SLOTS = 12;
    inline bool  bAutoCalibrate = true;
    inline float flCalibrationX[CALIBRATION_SLOTS] = {};
    inline float flCalibrationZ[CALIBRATION_SLOTS] = {};
    inline int   iCalibrationSamples[CALIBRATION_SLOTS] = {};

    
    
    inline float flOpenGoalDist = 350.0f;
    inline float flAngleHeight = 0.80f;
    inline float flOpenHeight = 0.45f;
    
    inline int iSmoothType = 2;
    
    inline int iAssistSmoothType = 2;
    
    inline float flSmooth = 0.0f;

    inline bool bDebug = false;

    inline constexpr int SHOT_MARKER_PATH_POINTS = 28;

    struct ShotMarkerSnapshot {
        bool valid = false;
        bool insideGoal = false;
        bool goalAnchored = false;
        Vector impact = {};
        Vector goalCenter = {};
        float uncertaintyX = 0.0f;
        float uncertaintyZ = 0.0f;
        float approachSignY = 1.0f;
        float charge = 0.0f;
        int pathCount = 0;
        Vector path[SHOT_MARKER_PATH_POINTS] = {};
        unsigned long tick = 0;
    };

    void ResetCalibration();
    int  GetCalibrationSampleCount();
    void Run(CUserCmd* cmd);
    void FinalizeCommand(CUserCmd* cmd);
    bool ConsumeSilentCreateMoveResult();
    void UpdateShotMarker(CUserCmd* cmd);
    bool GetShotMarkerSnapshot(ShotMarkerSnapshot& out);
}
