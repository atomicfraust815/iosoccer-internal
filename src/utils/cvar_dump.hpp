#pragma once
#include "interfaces/interfaces.hpp"
#include "utils/logger.hpp"






namespace CvarDump {

    inline void One(const char* name) {
        if (!Interfaces::cvar) return;
        ConVar* c = Interfaces::cvar->FindVar(name);
        if (c && c != reinterpret_cast<ConVar*>(Interfaces::cvar))
            LOG_INFO("  %-40s = %.4f\n", name, c->m_fValue);
        else
            LOG_INFO("  %-40s = NOT FOUND\n", name);
    }

    inline void Dump() {
        LOG_INFO("======== LIVE CVAR AUDIT ========\n");

        LOG_INFO("-- Physics / gravity (prediction, GK, aim) --\n");
        One("sv_gravity");
        One("sv_ball_damping");
        One("sv_ball_rotdamping");
        One("sv_ball_dragcoeff");
        One("sv_ball_drag_enabled");
        One("sv_ball_rotinertialimit");

        LOG_INFO("-- Curve / spin (curved aim, curve prediction) --\n");
        One("sv_ball_spin");
        One("sv_ball_magnus_coeff");
        One("sv_ball_defaultspin");

        LOG_INFO("-- Shot power / power bar (aim) --\n");
        One("sv_ball_normalshot_strength");
        One("sv_ball_chargedshot_minstrength");
        One("sv_ball_chargedshot_maxstrength");
        One("mp_chargedshot_increaseduration");
        One("mp_chargedshot_increaseexponent");
        One("mp_chargedshot_idleduration");

        LOG_INFO("-- Shot angles / pitch coefficient (aim) --\n");
        One("sv_ball_bestshotangle");
        One("sv_ball_groundshot_minangle");
        One("sv_ball_volleyshot_minangle");
        One("sv_ball_pitchup_fixedcoeff");
        One("sv_ball_pitchup_exponent");
        One("sv_ball_pitchdown_fixedcoeff");
        One("sv_ball_pitchdown_exponent");
        One("mp_pitchup");
        One("mp_pitchdown");

        LOG_INFO("-- Goalkeeper / dive (Auto-GK) --\n");
        One("mp_keeperdive_move_duration");
        One("mp_keeperdivespeed_longside");
        One("mp_keeperdivespeed_shortside");
        One("mp_keeperdivespeed_z");
        One("sv_ball_keeper_forwarddive_longsidereach");
        One("sv_ball_keeper_forwarddive_shortsidereach");
        One("sv_ball_keeper_forwarddive_zstart");
        One("sv_ball_keeper_forwarddive_zend");

        LOG_INFO("-- Movement / stamina (GK position, reference) --\n");
        One("mp_runspeed");
        One("mp_sprintspeed");
        One("mp_walkspeed");
        One("mp_stamina_max");
        One("mp_stamina_recharge_rate");
        One("sv_ball_sandground_maxshotstrength");

        LOG_INFO("=====================================================\n");
    }
}
