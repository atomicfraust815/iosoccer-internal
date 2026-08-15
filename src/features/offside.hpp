#pragma once
#include "interfaces/interfaces.hpp"



namespace OffsideLine {
    inline bool  bEnabled = true;
    inline bool  bAttackAssist = true;
    inline bool  bDefenseAssist = true;
    inline bool  bDebug   = false;   

    struct Marker {
        Vector pos = {};
        int entIdx = -1;
        float amount = 0.0f;
        bool valid = false;
    };

    inline constexpr int MAX_OFFSIDE_OPPONENTS = 16;
    struct IndicatorSnapshot {
        bool valid = false;
        int attackState = 0; // 0=normal, 2=offside
        Marker local = {};
        Marker defensiveAnchor = {};
        bool localBreaksLine = false;
        float localCorrection = 0.0f;
        int opponentCount = 0;
        Marker opponents[MAX_OFFSIDE_OPPONENTS] = {};
    };

    void Run();   
    bool GetIndicatorSnapshot(IndicatorSnapshot& out);
}
