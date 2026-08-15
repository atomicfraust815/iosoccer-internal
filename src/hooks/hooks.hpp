#pragma once
#include "utils/memory.hpp"
#include "interfaces/interfaces.hpp"
#include <atomic>

namespace Hooks {
    inline VMT_Hook g_ClientModeHook;

    using CreateMoveFn = bool(*)(void* thisptr, float flSampleTime, CUserCmd* pCmd);
    inline CreateMoveFn oCreateMove = nullptr;

    // IClientMode vtable indices (ClientModeSDKNormal, confirmed in IDA):
    //   21 = CreateMove, 27 = OverrideView(CViewSetup*).
    // We hook 27 to capture the frame's CViewSetup (camera origin/angles/fov).
    inline constexpr int kCreateMoveIndex   = 21;
    inline constexpr int kOverrideViewIndex = 27;

    using OverrideViewFn = void(*)(void* thisptr, CViewSetup* pSetup);
    inline OverrideViewFn oOverrideView = nullptr;

    // Guards against unloading the DLL while the game thread is still
    // executing inside hkCreateMove (see Uninstall()).
    inline std::atomic<bool> g_unloading{false};
    inline std::atomic<int>  g_inHook{0};

    // Returns true iff at least the CreateMove hook installed. Failure
    // in secondary hooks (OverrideView) only degrades features but is
    // NOT a hard failure — return still true.
    bool Install();
    void Uninstall();
}
