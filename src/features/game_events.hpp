#pragma once
#include <Windows.h>




// engine.dll x64 (2026-07-09): manager vtable 0x1803A4F68 AddListener=3 /
// RemoveListener=5; IGameEvent (CGameEvent vtable 0x1803A4EB8) GetName=1 GetInt=6;

namespace GameEvents {
    inline bool bShowFeed  = true;   
    inline bool bInited     = false;

    struct Ev { char text[64]; DWORD time; };
    inline constexpr int MAX = 8;
    inline Ev  g_recent[MAX] = {};
    inline int g_head  = 0;         
    inline int g_count = 0;

    
    inline DWORD g_lastGoalMs     = 0;
    inline DWORD g_lastKickoffMs  = 0;
    inline int   g_lastScoringTeam = -1;

    void Init();
    void Shutdown();
}
