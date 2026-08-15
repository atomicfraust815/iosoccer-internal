#pragma once
#include "interfaces/interfaces.hpp"
#include "features/engine_client.hpp"



namespace Flick {
    inline int  iKey = 0;          
    inline bool g_pending = false; 

    
    
    
    inline void Request() { g_pending = true; }

    
    
    
    
    
    inline void FinalizeCommand(CUserCmd* cmd) {
        if (!g_pending) return;
        g_pending = false;
        if (!cmd) return;
        float yaw = cmd->viewangles.y + 180.0f;
        while (yaw > 180.0f) yaw -= 360.0f;
        while (yaw < -180.0f) yaw += 360.0f;
        cmd->viewangles.y = yaw;
        Engine::SetViewAngles(cmd->viewangles.x, yaw, cmd->viewangles.z);
    }
}
