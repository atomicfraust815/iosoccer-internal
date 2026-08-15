#pragma once

// Master visibility gate for every custom on-screen overlay.  Individual
// feature settings are deliberately left untouched so they come back exactly
// as configured when the master switch is enabled again.
namespace VisualMaster {
    inline bool bVisible = true;
    inline int iToggleKey = 0;
}
