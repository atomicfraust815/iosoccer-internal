#pragma once

#include "interfaces/interfaces.hpp"

namespace Radar {
    inline bool bEnabled = true;
    inline bool bShowBall = true;
    inline int iPosition = 1;          // 0 TL, 1 TR, 2 BL, 3 BR
    inline bool bVertical = true;
    inline float flPosX = -1.0f;       // custom panel top-left; -1 = position preset
    inline float flPosY = -1.0f;
    // Normalized position inside the available screen travel. Unlike absolute
    // pixels this survives Alt-Tab, window resizing and resolution changes.
    inline float flAnchorX = -1.0f;
    inline float flAnchorY = -1.0f;
    inline float flWidth = 330.0f;
    inline float flOpacity = 0.25f;    // field/background only; markers stay readable
    inline float flBallColor[3] = { 1.0f, 0.855f, 0.212f };
    inline float flZoom = 1.0f;
    inline float flPlayerMarkerSize = 1.0f;
    inline float flBallMarkerSize = 1.0f;
    inline bool bShowTeammates = true;
    inline bool bShowOpponents = true;
    inline bool bShowFacing = false;    // legacy config; minimalist radar ignores it
    inline bool bHighlightPossession = false; // legacy config

    inline constexpr int MAX_PLAYERS = 64;

    struct Player {
        Vector pos = {};
        float pitch = 0.0f;
        float yaw = 0.0f;
        int entIdx = -1;
        int team = 0;
        bool local = false;
        bool possession = false;
    };

    struct TeamArea {
        bool valid = false;
        unsigned char colorR = 0;
        unsigned char colorG = 0;
        unsigned char colorB = 0;
        unsigned char secondaryR = 0;
        unsigned char secondaryG = 0;
        unsigned char secondaryB = 0;
        bool colorValid = false;
        bool secondaryColorValid = false;
        Vector goalCenter = {};
        Vector cornerLeft = {};
        Vector cornerRight = {};
        Vector penMin = {};
        Vector penMax = {};
    };

    struct Snapshot {
        bool valid = false;
        int localTeam = 0;
        TeamArea home = {};
        TeamArea away = {};
        int playerCount = 0;
        Player players[MAX_PLAYERS] = {};
        bool ballValid = false;
        Vector ball = {};
    };

    void Run(Snapshot* directOut = nullptr);
    bool GetSnapshot(Snapshot& out);
}
