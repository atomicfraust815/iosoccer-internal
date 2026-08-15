#pragma once
#include "interfaces/interfaces.hpp"

namespace Camera {
    inline bool  bFirstPerson  = false;
    inline float flCamDist     = 175.f;
    inline float flCamHeight   = 15.f;

    
    
    
    inline float flFov         = 90.f;

    void CreateMove(CUserCmd* pCmd);
    // Disabling the visual overrides restores the values captured before this
    
    void Apply(bool visualOverridesEnabled = true);
}
