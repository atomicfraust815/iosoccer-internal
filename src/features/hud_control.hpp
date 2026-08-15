#pragma once
#include "interfaces/interfaces.hpp"

// HUD hiding via the game's own `hidehud` cvar (a HIDEHUD_* bitmask). CHud::
// IsHidden (hud.cpp) hides any element whose hidden bits intersect the mask,
// and a non-zero `hidehud` overrides everything. `hidehud` is FCVAR_CHEAT, but
// it's only read client-side for rendering, so we write its value fields

// no materialsystem. Bits chosen so STAMINA (HIDEHUD_HEALTH) and the POWER bar
// (HIDEHUD_POWERSHOTBAR) are never included, i.e. they always stay visible.
namespace HudControl {
    inline bool bHideHud      = false;   // master toggle
    inline bool bHideScorebar = true;    // POL 0-0 SWE top bar
    inline bool bHideNames    = true;    // player name labels
    inline bool bHideChat     = true;    // chat / comms
    inline bool bHideMisc     = true;    // misc status elements
    // Custom nameplates can replace only the stock player labels without
    // forcing the rest of the HUD-hiding master switch.
    inline bool bForceHideNames = false;

    // HIDEHUD_* bits (game/shared/sdk shareddefs.h). KEEP = never set these.
    enum {
        HH_CHAT        = 1 << 1,
        HH_SCOREBAR    = 1 << 2,
        HH_POWERSHOTBAR = 1 << 3,   // KEEP (power bar)
        HH_PLAYERNAMES = 1 << 4,
        HH_HEALTH      = 1 << 7,    // KEEP (stamina)
        HH_MISCSTATUS  = 1 << 10,
    };

    // Called every CreateMove tick. Enforces the mask while hiding, restores to
    // 0 once when turned off.
    inline void Apply(bool visualOverridesEnabled = true) {
        if (!Interfaces::cvar) return;
        static ConVar* cv = nullptr;
        if (!cv) cv = Interfaces::cvar->FindVar("hidehud");
        if (!cv || cv == reinterpret_cast<ConVar*>(Interfaces::cvar)) return;

        static bool wasHiding = false;
        if (visualOverridesEnabled && (bHideHud || bForceHideNames)) {
            int mask = 0;
            if (bHideHud && bHideScorebar) mask |= HH_SCOREBAR;
            if ((bHideHud && bHideNames) || bForceHideNames) mask |= HH_PLAYERNAMES;
            if (bHideHud && bHideChat)     mask |= HH_CHAT;
            if (bHideHud && bHideMisc)     mask |= HH_MISCSTATUS;
            // If nothing selected, still force a harmless bit so the override
            // engages (otherwise hidehud==0 falls back to the server's value).
            if (mask == 0) mask = HH_MISCSTATUS;
            cv->m_nValue = mask;
            cv->m_fValue = (float)mask;
            wasHiding = true;
        } else if (wasHiding) {
            cv->m_nValue = 0;
            cv->m_fValue = 0.0f;
            wasHiding = false;
        }
    }
}
