#pragma once

// Persistent position for HUD windows. ImGui's .ini persistence is disabled,
// so the binds panel stores its position in iosoccer_config.ini.
namespace UiState {
    inline float flMenuX = -1.0f;
    inline float flMenuY = -1.0f;
    inline float flBindsX = 14.0f;
    inline float flBindsY = 14.0f;
    inline float flAccent[3] = { 0.608f, 0.831f, 0.353f };

    inline bool bApplyMenuPosition = true;
}
