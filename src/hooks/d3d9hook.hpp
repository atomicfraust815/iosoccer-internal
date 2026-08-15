#pragma once
#include <cstdint>

// D3D9 Present hook — the render-phase entry point for material-system drawing.
// We grab the IDirect3DDevice9 vtable from a throwaway device (the vtable is
// shared process-wide), then in-place patch Present (index 17). The game's own
// device routes through hkPresent, giving us a per-frame callback on the render
// thread with the backbuffer bound.
namespace D3D9Hook {
    bool Initialize();   // create dummy device, hook Present
    bool PrepareUiRuntime(); // create ImGui context/font on our TLS-ready thread
    void Shutdown();     // unhook + drain in-flight calls
    void SetRuntimeReady(bool value);
    void Render();       // draw entry, called from hkPresent (stage 1: heartbeat)
    void SetVisible(bool vis);
    inline bool ready = false;
}
