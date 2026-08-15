#include "features/view.hpp"
#include "utils/logger.hpp"
#include <Windows.h>
#include <cmath>

namespace View {
    static SRWLOCK g_viewLock = SRWLOCK_INIT;

    void Capture(const CViewSetup* setup) {
        if (!setup) return;

        AcquireSRWLockExclusive(&g_viewLock);
        g_setup = *setup;
        ReleaseSRWLockExclusive(&g_viewLock);
        const bool first = !g_valid.exchange(true, std::memory_order_release);

        // Confirm the (now calibrated) CViewSetup layout parses cleanly: origin
        // = camera world coords, angles = pitch/yaw/roll, fov ~75-110, size =
        // render resolution, zNear/zFar sane.
        if (first) {
            LOG_INFO("View captured @ idx27: origin=(%.1f %.1f %.1f) angles=(%.1f %.1f %.1f) "
                     "fov=%.1f size=%dx%d zNear=%.1f zFar=%.1f aspect=%.3f\n",
                     g_setup.origin.x, g_setup.origin.y, g_setup.origin.z,
                     g_setup.angles.x, g_setup.angles.y, g_setup.angles.z,
                     g_setup.fov, g_setup.width, g_setup.height,
                     g_setup.zNear, g_setup.zFar, g_setup.m_flAspectRatio);
        }
    }

    bool GetSnapshot(CViewSetup& out) {
        if (!g_valid.load(std::memory_order_acquire)) return false;
        AcquireSRWLockShared(&g_viewLock);
        out = g_setup;
        ReleaseSRWLockShared(&g_viewLock);
        return out.width > 0 && out.height > 0 &&
               std::isfinite(out.origin.x) && std::isfinite(out.origin.y) &&
               std::isfinite(out.origin.z) && std::isfinite(out.angles.x) &&
               std::isfinite(out.angles.y) && std::isfinite(out.angles.z);
    }
}
