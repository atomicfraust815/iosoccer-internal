#pragma once

#include "features/radar.hpp"

namespace PlayerVisuals {
    inline bool bControlZone = true;
    inline bool bControlZoneAlways = false;
    inline bool bControlZoneUseTeamColor = true;
    inline float flControlZoneColor[3] = { 0.61f, 0.83f, 0.35f };
    // 0=perceptivo, 1=pulso.
    inline int iControlZoneStyle = 0;

    inline bool bNameplates = true;
    inline bool bReplaceGameNames = true;
    inline bool bNameplateDistance = true;
    inline bool bNameplateShowLocal = false;
    inline bool bNameplatePossession = true;
    inline bool bNameplateUseTeamColors = true;
    inline bool bNameplateTeamLine = true;
    inline bool bNameplateBorder = true;
    inline bool bNameplateShadow = true;
    inline bool bNameplateFade = true;
    inline int iNameplateFilter = 0; 
    inline int iNameplateStyle = 0;  // 0=minimal, 1=panel, 2=pildora
    inline int iNameplateFont = 0;   // 0=Inter, 1=Lexend, 2=ImGui/default
    inline float flNameplateMaxDistance = 3200.0f;
    inline float flNameplateScale = 1.0f;
    inline float flNameplateHeight = 88.0f;
    inline float flNameplateOpacity = 1.0f;
    inline float flNameplateBackgroundOpacity = 0.72f;
    inline float flNameplateTextColor[3] = { 0.93f, 0.95f, 0.97f };
    inline float flNameplateTeammateColor[3] = { 0.30f, 0.74f, 0.96f };
    inline float flNameplateOpponentColor[3] = { 0.95f, 0.31f, 0.27f };
    inline float flNameplateBackgroundColor[3] = { 0.035f, 0.045f, 0.055f };
    inline float flNameplateBorderColor[3] = { 0.28f, 0.30f, 0.33f };

    inline bool bSnaplines = false;
    inline int iSnaplineFilter = 2; 
    inline float flSnaplineThickness = 1.5f;
    inline float flSnaplineOpacity = 0.78f;
    inline float flSnaplineTeammateColor[3] = { 0.30f, 0.74f, 0.96f };
    inline float flSnaplineOpponentColor[3] = { 0.95f, 0.31f, 0.27f };

    inline bool bSkeleton = false;
    inline int iSkeletonFilter = 2; 
    inline float flSkeletonThickness = 1.35f;
    inline float flSkeletonOpacity = 0.88f;
    inline float flSkeletonTeammateColor[3] = { 0.30f, 0.74f, 0.96f };
    inline float flSkeletonOpponentColor[3] = { 0.95f, 0.31f, 0.27f };

    inline bool bLookLaser = false;
    inline int iLookLaserFilter = 2; 
    inline bool bLookLaserNearbyOnly = false;
    inline float flLookLaserNearbyRadius = 900.0f;
    inline float flLookLaserLength = 950.0f;
    inline float flLookLaserThickness = 1.5f;
    inline float flLookLaserOpacity = 0.76f;
    inline float flLookLaserColor[3] = { 1.0f, 0.20f, 0.16f };

    inline bool bFreeTeammate = true;

    inline constexpr int MAX_PLAYERS = Radar::MAX_PLAYERS;

    struct Player {
        Vector pos = {};
        float pitch = 0.0f;
        float yaw = 0.0f;
        int entIdx = -1;
        int team = 0;
        bool local = false;
        bool possession = false;
        char name[32] = {};
    };

    struct Snapshot {
        bool valid = false;
        int localTeam = 0;
        Radar::TeamArea home = {};
        Radar::TeamArea away = {};
        int playerCount = 0;
        Player players[MAX_PLAYERS] = {};
        int localEntIdx = -1;
        Vector localPos = {};
        bool localHasBall = false;
        float standingReach = 40.0f;
        int freeEntIdx = -1;
        Vector freePos = {};
        float freeScore = 0.0f;
    };

    // Called from CreateMove with Radar's already validated game-thread snapshot.
    void Capture(const Radar::Snapshot& radar);
    // DrawModelExecute publishes the engine-interpolated model origin for the
    // current render frame. Control Zone consumes it without entity calls.
    void CaptureRenderOrigin(int entityIndex, const Vector& origin,
                             unsigned long long capturedAt);
    bool GetRenderOrigin(int entityIndex, Vector& out);
    void ClearRenderOrigins();
    bool GetSnapshot(Snapshot& out);
    bool NeedsTracking();
}
