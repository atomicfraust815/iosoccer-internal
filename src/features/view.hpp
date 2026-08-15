#pragma once
#include "interfaces/interfaces.hpp"
#include <atomic>

// Captured camera view parameters, filled from the IClientMode::OverrideView
// hook (idx 27) every frame — the point where the engine hands us the
// CViewSetup for the frame about to be rendered, while the 3D view/projection
// is still meaningful (unlike idx 28, the post-render callback we draw the
// screen-space laser from, where those matrices are gone).
//
// Stage 1 goal here: just capture + expose the setup so we can (a) confirm the

// world->screen transform for a true 3D world-space beam. Nothing consumes the
// matrices yet — this is the documented prerequisite, not the beam itself.
namespace View {
    // The most recent CViewSetup seen at OverrideView. `valid` stays false
    // until the first capture, so consumers can tell captured-once from
    // never-ran without inspecting garbage.
    inline CViewSetup        g_setup   = {};
    inline std::atomic<bool> g_valid   = false;

    // Called from the OverrideView hook (render/game thread). Cheap: a struct
    // copy + a flag. Kept out-of-line so the hook stays tiny.
    void Capture(const CViewSetup* setup);
    bool GetSnapshot(CViewSetup& out);
}
