#pragma once

// Trail configuration shared by the game-thread sampler and the render-thread
// renderer. Trails use the frame-by-frame D3D overlay.
namespace BallTrail {
    enum class Style {
        Simple = 0,
        Count,
    };
    inline Style style = Style::Simple;

    inline const char* StyleName(Style s) {
        return s == Style::Simple ? "Simple" : "?";
    }

    inline float flColorR = 0.15f;
    inline float flColorG = 0.60f;
    inline float flColorB = 1.0f;
    inline float flSecondaryR = 0.10f;
    inline float flSecondaryG = 0.95f;
    inline float flSecondaryB = 1.0f;
    inline float flWidth   = 6.0f;
    inline float flOpacity = 1.0f;
    inline float flEffectScale = 1.0f;
    inline float flAnimSpeed   = 1.0f;
    inline bool  bFade     = true;
    inline float flLifeSec = 1.2f;
}

namespace BallGlow {
    enum class Style { Soft = 0, Pulse, Orbital, Star, Count };
    inline bool bEnabled = false;
    inline Style style = Style::Soft;
    inline float flColorR = 0.15f, flColorG = 0.65f, flColorB = 1.0f;
    inline float flSecondaryR = 0.10f, flSecondaryG = 1.0f, flSecondaryB = 0.85f;
    inline float flSize = 28.0f, flOpacity = 0.75f, flIntensity = 1.0f, flAnimSpeed = 1.0f;
}
