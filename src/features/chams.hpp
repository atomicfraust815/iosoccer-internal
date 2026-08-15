#pragma once

#include "interfaces/interfaces.hpp"

// Player chams using in-memory Source materials. The override exists only
// during IVModelRender::DrawModelExecute and is restored after every pass.
namespace Chams {
    enum class Style : int {
        Classic = 0,
        Hologram = 5,
    };

    inline bool  bEnabled         = false;
    inline bool  bHome            = true;
    inline bool  bAway            = true;
    inline float homeColor[3]     = { 0.15f, 0.45f, 1.0f };
    inline float awayColor[3]     = { 1.0f,  0.25f, 0.2f };
    inline bool  bThroughWalls    = false;
    inline Style style            = Style::Classic;
    inline float flEffectIntensity = 1.0f;
    inline float flAnimationSpeed  = 1.0f;

    
    // previous DrawModelExecute call, so turns/dives keep their silhouette.
    inline bool  bAfterimage             = false;
    inline bool  bAfterimageThroughWalls = false;
    inline float afterimageColor[3]      = { 0.20f, 0.75f, 1.00f };
    inline float flAfterimageCopies      = 3.0f;
    inline float flAfterimageDuration    = 0.38f;
    inline float flAfterimageOpacity     = 0.30f;
    inline float flAfterimageMinSpeed    = 45.0f;

    inline bool  bRebuild          = false;

    inline constexpr int MAX_SKELETON_SEGMENTS = 64;
    struct SkeletonSegment {
        Vector parent = {};
        Vector child = {};
    };
    struct SkeletonPose {
        bool valid = false;
        unsigned long long capturedAt = 0;
        Vector head = {};
        int segmentCount = 0;
        SkeletonSegment segments[MAX_SKELETON_SEGMENTS] = {};
    };

    void Initialize();
    void Update();
    void Shutdown();
    bool GetSkeletonPose(int entityIndex, SkeletonPose& out);
}
