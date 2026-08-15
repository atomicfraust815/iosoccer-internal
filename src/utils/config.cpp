#include <Windows.h>
#include <Shlobj.h>
#pragma comment(lib, "shell32.lib")

#include "utils/config.hpp"
#include "features/camera.hpp"
#include "features/ball_esp.hpp"
#include "features/ball_trail.hpp"
#include "features/auto_gk.hpp"
#include "features/auto_pass.hpp"
#include "features/auto_defense.hpp"
#include "features/auto_tackle.hpp"
#include "features/flick.hpp"
#include "features/hud_control.hpp"
#include "features/aim_shot.hpp"
#include "features/sound.hpp"
#include "features/net_info.hpp"
#include "features/game_events.hpp"
#include "features/offside.hpp"
#include "features/aerial.hpp"
#include "utils/binds_hud.hpp"
#include "features/chams.hpp"
#include "features/world_visuals.hpp"
#include "features/visual_master.hpp"
#include "features/radar.hpp"
#include "features/player_visuals.hpp"
#include "utils/ui_state.hpp"
#include "utils/logger.hpp"
#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
    char g_configDirectory[MAX_PATH] = {};
    char g_legacyPath[MAX_PATH] = {};
    char g_activePath[MAX_PATH] = {};
    char g_activeProfile[Config::MAX_PROFILE_NAME] = "default";
    bool g_pathsReady = false;

    void RebuildActivePath() {
        snprintf(g_activePath, sizeof(g_activePath), "%s\\%s.ini",
                 g_configDirectory, g_activeProfile);
    }

    void InitConfigPaths() {
        if (g_pathsReady) return;

        
        
        
        
        char localAppData[MAX_PATH] = {};
        HRESULT hr = SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localAppData);
        if (SUCCEEDED(hr) && localAppData[0]) {
            snprintf(g_configDirectory, sizeof(g_configDirectory),
                     "%s\\IOSoccer\\configs", localAppData);
            snprintf(g_legacyPath, sizeof(g_legacyPath),
                     "%s\\IOSoccer\\iosoccer_config.ini", localAppData);
        } else {
            
            snprintf(g_configDirectory, sizeof(g_configDirectory), "configs");
            snprintf(g_legacyPath, sizeof(g_legacyPath), "iosoccer_config.ini");
        }
        RebuildActivePath();
        g_pathsReady = true;
    }

    bool NormalizeProfileName(const char* input, char* output, size_t outputSize) {
        if (!input || !output || outputSize < 2) return false;
        while (*input == ' ' || *input == '\t') ++input;

        size_t len = strlen(input);
        while (len > 0 && (input[len - 1] == ' ' || input[len - 1] == '\t' ||
                           input[len - 1] == '\r' || input[len - 1] == '\n')) --len;
        if (len > 4 && _strnicmp(input + len - 4, ".ini", 4) == 0) len -= 4;
        while (len > 0 && (input[len - 1] == ' ' || input[len - 1] == '.')) --len;
        if (len == 0 || len >= outputSize) return false;

        for (size_t i = 0; i < len; ++i) {
            const unsigned char c = static_cast<unsigned char>(input[i]);
            if (c < 32 || strchr("<>:\"/\\|?*", c)) return false;
        }
        memcpy(output, input, len);
        output[len] = '\0';
        return strcmp(output, ".") != 0 && strcmp(output, "..") != 0;
    }
}

namespace Config {

    const char* GetDirectory() {
        InitConfigPaths();
        return g_configDirectory;
    }

    const char* GetPath() {
        InitConfigPaths();
        return g_activePath;
    }

    const char* GetActiveProfile() {
        return g_activeProfile;
    }

    bool EnsureDirectory() {
        InitConfigPaths();
        if (CreateDirectoryA(g_configDirectory, nullptr)) return true;
        return GetLastError() == ERROR_ALREADY_EXISTS;
    }

    bool SetActiveProfile(const char* name) {
        char normalized[MAX_PROFILE_NAME] = {};
        if (!NormalizeProfileName(name, normalized, sizeof(normalized))) return false;
        snprintf(g_activeProfile, sizeof(g_activeProfile), "%s", normalized);
        RebuildActivePath();
        return true;
    }

    int ListProfiles(ProfileInfo* outProfiles, int capacity) {
        if (!outProfiles || capacity <= 0 || !EnsureDirectory()) return 0;
        if (capacity > MAX_PROFILES) capacity = MAX_PROFILES;

        char pattern[MAX_PATH] = {};
        snprintf(pattern, sizeof(pattern), "%s\\*.ini", g_configDirectory);
        WIN32_FIND_DATAA data = {};
        HANDLE find = FindFirstFileA(pattern, &data);
        if (find == INVALID_HANDLE_VALUE) return 0;

        int count = 0;
        do {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            char normalized[MAX_PROFILE_NAME] = {};
            if (!NormalizeProfileName(data.cFileName, normalized, sizeof(normalized))) continue;
            snprintf(outProfiles[count].name, sizeof(outProfiles[count].name), "%s", normalized);
            ++count;
        } while (count < capacity && FindNextFileA(find, &data));
        FindClose(find);

        for (int i = 1; i < count; ++i) {
            ProfileInfo current = outProfiles[i];
            int j = i - 1;
            while (j >= 0 && _stricmp(outProfiles[j].name, current.name) > 0) {
                outProfiles[j + 1] = outProfiles[j];
                --j;
            }
            outProfiles[j + 1] = current;
        }
        return count;
    }

    bool Save() {
        if (!EnsureDirectory()) return false;
        FILE* f = nullptr;
        if (fopen_s(&f, GetPath(), "w") != 0 || !f) return false;

        fprintf(f, "; iosoccer-internal config\n");
        fprintf(f, "visual_master_key=%d\n", VisualMaster::iToggleKey);
        fprintf(f, "cam_first_person=%d\n", Camera::bFirstPerson ? 1 : 0);
        fprintf(f, "cam_dist=%.2f\n",        Camera::flCamDist);
        fprintf(f, "cam_height=%.2f\n",      Camera::flCamHeight);
        fprintf(f, "cam_fov=%.1f\n",         Camera::flFov);
        fprintf(f, "esp_trail=%d\n",         BallESP::bTrail ? 1 : 0);
        fprintf(f, "esp_prediction=%d\n",    BallESP::bPrediction ? 1 : 0);
        fprintf(f, "esp_prediction_key=%d\n", BallESP::iPredictionToggleKey);
        fprintf(f, "esp_pred_zone=%d\n",     BallESP::bPredZone ? 1 : 0);
        fprintf(f, "esp_pred_allballs=%d\n", BallESP::bPredAllBalls ? 1 : 0);
        fprintf(f, "esp_pred_size=%.2f\n",   BallESP::flPredMarkerSize);
        fprintf(f, "esp_pred_commit=%.2f\n", BallESP::flPredCommitTime);
        fprintf(f, "esp_pred_style=%d\n",    BallESP::iPredStyle);
        fprintf(f, "esp_pred_col=%.3f %.3f %.3f\n",
                BallESP::flPredColor[0], BallESP::flPredColor[1], BallESP::flPredColor[2]);
        fprintf(f, "trail_color_r=%.4f\n",   BallTrail::flColorR);
        fprintf(f, "trail_color_g=%.4f\n",   BallTrail::flColorG);
        fprintf(f, "trail_color_b=%.4f\n",   BallTrail::flColorB);
        fprintf(f, "trail_color2_r=%.4f\n",  BallTrail::flSecondaryR);
        fprintf(f, "trail_color2_g=%.4f\n",  BallTrail::flSecondaryG);
        fprintf(f, "trail_color2_b=%.4f\n",  BallTrail::flSecondaryB);
        fprintf(f, "trail_width=%.2f\n",     BallTrail::flWidth);
        fprintf(f, "trail_opacity=%.3f\n",   BallTrail::flOpacity);
        fprintf(f, "trail_effect=%.3f\n",    BallTrail::flEffectScale);
        fprintf(f, "trail_anim_speed=%.3f\n", BallTrail::flAnimSpeed);
        fprintf(f, "trail_style=%d\n",       (int)BallTrail::style);
        fprintf(f, "trail_fade=%d\n",        BallTrail::bFade ? 1 : 0);
        fprintf(f, "trail_life=%.2f\n",      BallTrail::flLifeSec);
        fprintf(f, "ball_glow=%d\n",         BallGlow::bEnabled ? 1 : 0);
        fprintf(f, "ball_glow_style=%d\n",   (int)BallGlow::style);
        fprintf(f, "ball_glow_color_r=%.4f\n", BallGlow::flColorR);
        fprintf(f, "ball_glow_color_g=%.4f\n", BallGlow::flColorG);
        fprintf(f, "ball_glow_color_b=%.4f\n", BallGlow::flColorB);
        fprintf(f, "ball_glow_color2_r=%.4f\n", BallGlow::flSecondaryR);
        fprintf(f, "ball_glow_color2_g=%.4f\n", BallGlow::flSecondaryG);
        fprintf(f, "ball_glow_color2_b=%.4f\n", BallGlow::flSecondaryB);
        fprintf(f, "ball_glow_size=%.2f\n",  BallGlow::flSize);
        fprintf(f, "ball_glow_opacity=%.3f\n", BallGlow::flOpacity);
        fprintf(f, "ball_glow_intensity=%.3f\n", BallGlow::flIntensity);
        fprintf(f, "ball_glow_anim_speed=%.3f\n", BallGlow::flAnimSpeed);
        fprintf(f, "grass_color_enabled=%d\n", WorldVisuals::bGrassColor ? 1 : 0);
        fprintf(f, "grass_color=%.4f %.4f %.4f\n",
                WorldVisuals::flGrassColor[0], WorldVisuals::flGrassColor[1],
                WorldVisuals::flGrassColor[2]);
        fprintf(f, "grass_color_strength=%.3f\n", WorldVisuals::flGrassStrength);
        fprintf(f, "grass_color_brightness=%.3f\n", WorldVisuals::flGrassBrightness);
        fprintf(f, "field_lines_enabled=%d\n", WorldVisuals::bFieldLineColor ? 1 : 0);
        fprintf(f, "field_lines_color=%.4f %.4f %.4f\n", WorldVisuals::flFieldLineColor[0],
                WorldVisuals::flFieldLineColor[1], WorldVisuals::flFieldLineColor[2]);
        fprintf(f, "field_lines_brightness=%.3f\n", WorldVisuals::flFieldLineBrightness);
        fprintf(f, "skybox_override=%d\n", WorldVisuals::bSkyboxOverride ? 1 : 0);
        fprintf(f, "skybox_name=%s\n", WorldVisuals::szSkyboxName);
        fprintf(f, "native_rain_enabled=%d\n", WorldVisuals::bRain ? 1 : 0);
        fprintf(f, "rain_density=%.3f\n", WorldVisuals::flRainDensity);
        fprintf(f, "rain_opacity=%.3f\n", WorldVisuals::flRainOpacity);
        fprintf(f, "rain_speed=%.2f\n", WorldVisuals::flRainSpeed);
        fprintf(f, "rain_length=%.2f\n", WorldVisuals::flRainLength);
        fprintf(f, "rain_width=%.2f\n", WorldVisuals::flRainWidth);
        fprintf(f, "rain_radius=%.2f\n", WorldVisuals::flRainRadius);
        fprintf(f, "rain_height=%.2f\n", WorldVisuals::flRainHeight);
        fprintf(f, "rain_wind=%.2f\n", WorldVisuals::flRainWind);
        fprintf(f, "rain_wind_direction=%.2f\n", WorldVisuals::flRainWindDirection);
        fprintf(f, "fog_override=%d\n", WorldVisuals::bFogOverride ? 1 : 0);
        fprintf(f, "fog_enabled=%d\n", WorldVisuals::bFogEnabled ? 1 : 0);
        fprintf(f, "fog_skybox=%d\n", WorldVisuals::bFogSkybox ? 1 : 0);
        fprintf(f, "fog_color=%.4f %.4f %.4f\n", WorldVisuals::flFogColor[0],
                WorldVisuals::flFogColor[1], WorldVisuals::flFogColor[2]);
        fprintf(f, "fog_start=%.2f\n", WorldVisuals::flFogStart);
        fprintf(f, "fog_end=%.2f\n", WorldVisuals::flFogEnd);
        fprintf(f, "fog_density=%.3f\n", WorldVisuals::flFogDensity);
        fprintf(f, "gk_enabled=%d\n",        AutoGK::bEnabled ? 1 : 0);
        fprintf(f, "gk_hold_mode=%d\n",      AutoGK::bHoldMode ? 1 : 0);
        fprintf(f, "gk_hold_key=%d\n",       AutoGK::iHoldKey);
        fprintf(f, "gk_toggle_key=%d\n",     AutoGK::iToggleKey);
        
        fprintf(f, "def_hold_mode=%d\n",     AutoDefense::bHoldMode ? 1 : 0);
        fprintf(f, "def_hold_key=%d\n",      AutoDefense::iHoldKey);
        fprintf(f, "def_toggle_key=%d\n",    AutoDefense::iToggleKey);
        fprintf(f, "def_aggro=%.3f\n",       AutoDefense::flAggressiveness);
        fprintf(f, "def_mark_tight=%.3f\n",  AutoDefense::flMarkTightness);
        fprintf(f, "def_camera_mode=%d\n",   AutoDefense::iCameraMode);
        fprintf(f, "flick_key=%d\n",         Flick::iKey);
        fprintf(f, "tackle_key=%d\n",        AutoTackle::iToggleKey);
        fprintf(f, "tackle_range=%.3f\n",    AutoTackle::flRange);
        
        
        fprintf(f, "pass_enabled=%d\n", AutoPass::bEnabled ? 1 : 0);
        fprintf(f, "pass_quick=%d\n", AutoPass::bQuickPass ? 1 : 0);
        fprintf(f, "pass_assist_key=%d\n", AutoPass::iAssistKey);
        fprintf(f, "pass_quick_key=%d\n", AutoPass::iQuickPassKey);
        fprintf(f, "pass_ambition=%.3f\n", AutoPass::flAmbition);
        fprintf(f, "pass_smooth=%.3f\n", AutoPass::flSmooth);
        fprintf(f, "pass_type=%d\n", AutoPass::iPassMode);
        fprintf(f, "gk_sprint_reach=%d\n",   AutoGK::bSprintReach ? 1 : 0);
        fprintf(f, "gk_steering_mode=%d\n",  AutoGK::iSteeringMode);
        fprintf(f, "gk_humanize=%d\n",       AutoGK::bHumanize ? 1 : 0);
        fprintf(f, "gk_dive_frequency=%.1f\n", AutoGK::flDiveFrequency);
        fprintf(f, "gk_reaction_variation=%.1f\n", AutoGK::flReactionVariationMs);
        fprintf(f, "gk_near_miss_reaction=%d\n", AutoGK::bReactToNearMisses ? 1 : 0);
        fprintf(f, "menu_sounds=%d\n",       Sound::bEnabled ? 1 : 0);
        fprintf(f, "net_hud=%d\n",           Net::bShowHud ? 1 : 0);
        fprintf(f, "net_comp=%d\n",          Net::bCompensate ? 1 : 0);
        fprintf(f, "net_comp_scale=%.2f\n",  Net::flScale);
        fprintf(f, "event_feed=%d\n",        GameEvents::bShowFeed ? 1 : 0);
        fprintf(f, "gk_auto_pos=%d\n",       AutoGK::bAutoPosition ? 1 : 0);
        fprintf(f, "gk_show_zone=%d\n",      AutoGK::bShowZone ? 1 : 0);
        fprintf(f, "hud_hide=%d\n",          HudControl::bHideHud ? 1 : 0);
        fprintf(f, "hud_hide_scorebar=%d\n", HudControl::bHideScorebar ? 1 : 0);
        fprintf(f, "hud_hide_names=%d\n",    HudControl::bHideNames ? 1 : 0);
        fprintf(f, "hud_hide_chat=%d\n",     HudControl::bHideChat ? 1 : 0);
        fprintf(f, "hud_hide_misc=%d\n",     HudControl::bHideMisc ? 1 : 0);
        fprintf(f, "radar_enabled=%d\n",     Radar::bEnabled ? 1 : 0);
        fprintf(f, "radar_ball=%d\n",        Radar::bShowBall ? 1 : 0);
        fprintf(f, "radar_position=%d\n",    Radar::iPosition);
        fprintf(f, "radar_width=%.1f\n",     Radar::flWidth);
        fprintf(f, "radar_opacity=%.3f\n",   Radar::flOpacity);
        fprintf(f, "radar_ball_col=%.3f %.3f %.3f\n",
                Radar::flBallColor[0], Radar::flBallColor[1], Radar::flBallColor[2]);
        fprintf(f, "radar_zoom=%.3f\n", Radar::flZoom);
        fprintf(f, "radar_player_size=%.3f\n", Radar::flPlayerMarkerSize);
        fprintf(f, "radar_ball_size=%.3f\n", Radar::flBallMarkerSize);
        fprintf(f, "radar_teammates=%d\n", Radar::bShowTeammates ? 1 : 0);
        fprintf(f, "radar_opponents=%d\n", Radar::bShowOpponents ? 1 : 0);
        fprintf(f, "radar_facing=%d\n", Radar::bShowFacing ? 1 : 0);
        fprintf(f, "radar_possession=%d\n", Radar::bHighlightPossession ? 1 : 0);
        fprintf(f, "radar_vertical=%d\n",   Radar::bVertical ? 1 : 0);
        fprintf(f, "radar_custom_pos=%.1f %.1f\n", Radar::flPosX, Radar::flPosY);
        fprintf(f, "radar_custom_anchor=%.6f %.6f\n", Radar::flAnchorX, Radar::flAnchorY);
        fprintf(f, "ui_menu_pos=%.1f %.1f\n", UiState::flMenuX, UiState::flMenuY);
        fprintf(f, "ui_binds_pos=%.1f %.1f\n", UiState::flBindsX, UiState::flBindsY);
        fprintf(f, "ui_accent=%.4f %.4f %.4f\n", UiState::flAccent[0],
                UiState::flAccent[1], UiState::flAccent[2]);
        // Chams: colors/through-walls persisted, but NOT bEnabled (experimental
        // — always starts OFF on inject so a bad build can't linger).
        fprintf(f, "chams_home_r=%.4f\n",    Chams::homeColor[0]);
        fprintf(f, "chams_home_g=%.4f\n",    Chams::homeColor[1]);
        fprintf(f, "chams_home_b=%.4f\n",    Chams::homeColor[2]);
        fprintf(f, "chams_away_r=%.4f\n",    Chams::awayColor[0]);
        fprintf(f, "chams_away_g=%.4f\n",    Chams::awayColor[1]);
        fprintf(f, "chams_away_b=%.4f\n",    Chams::awayColor[2]);
        fprintf(f, "chams_walls=%d\n",       Chams::bThroughWalls ? 1 : 0);
        fprintf(f, "chams_style=%d\n",       (int)Chams::style);
        fprintf(f, "chams_effect=%.3f\n",    Chams::flEffectIntensity);
        fprintf(f, "chams_anim_speed=%.3f\n", Chams::flAnimationSpeed);
        fprintf(f, "afterimage_enabled=%d\n", Chams::bAfterimage ? 1 : 0);
        fprintf(f, "afterimage_walls=%d\n", Chams::bAfterimageThroughWalls ? 1 : 0);
        fprintf(f, "afterimage_color=%.4f %.4f %.4f\n",
                Chams::afterimageColor[0], Chams::afterimageColor[1],
                Chams::afterimageColor[2]);
        fprintf(f, "afterimage_copies=%.1f\n", Chams::flAfterimageCopies);
        fprintf(f, "afterimage_duration=%.3f\n", Chams::flAfterimageDuration);
        fprintf(f, "afterimage_opacity=%.3f\n", Chams::flAfterimageOpacity);
        fprintf(f, "afterimage_min_speed=%.1f\n", Chams::flAfterimageMinSpeed);
        fprintf(f, "aim_enabled=%d\n",       AimShot::bEnabled ? 1 : 0);
        fprintf(f, "aim_toggle_key=%d\n",    AimShot::iToggleKey);
        fprintf(f, "aim_autofire=%d\n",      AimShot::bAutoFire ? 1 : 0);
        fprintf(f, "aim_smart_power=%d\n",   AimShot::bSmartPower ? 1 : 0);
        fprintf(f, "aim_network_comp=%d\n",   AimShot::bNetworkCompensation ? 1 : 0);
        fprintf(f, "aim_marker_3d=%d\n",      AimShot::bShotMarker3D ? 1 : 0);
        fprintf(f, "aim_marker_path=%d\n",    AimShot::bShotMarkerPath ? 1 : 0);
        fprintf(f, "aim_marker_color=%.4f %.4f %.4f\n",
                AimShot::flShotMarkerColor[0], AimShot::flShotMarkerColor[1],
                AimShot::flShotMarkerColor[2]);
        fprintf(f, "aim_marker_opacity=%.3f\n", AimShot::flShotMarkerOpacity);
        fprintf(f, "aim_marker_size=%.2f\n", AimShot::flShotMarkerSize);
        fprintf(f, "aim_curve_detect=%d\n",  AimShot::bCurveDetect ? 1 : 0);
        fprintf(f, "aim_curve_invert=%d\n",  AimShot::bCurveInvert ? 1 : 0);
        fprintf(f, "aim_control_mode=%d\n",   AimShot::iControlMode);
        fprintf(f, "aim_smooth_type=%d\n",    AimShot::iSmoothType);
        fprintf(f, "aim_v2_profile=%d\n",     AimShot::iAssistProfile);
        fprintf(f, "aim_v2_smooth_type=%d\n", AimShot::iAssistSmoothType);
        fprintf(f, "aim_v2_silent=%d\n",      AimShot::bSilent ? 1 : 0);
        fprintf(f, "aim_assist_fov=%.2f\n",   AimShot::flAssistFov);
        fprintf(f, "aim_mode=%d\n",          AimShot::iAimMode);
        fprintf(f, "aim_profile=%d\n",       AimShot::iProfile);
        fprintf(f, "aim_aggressive_height=%.2f\n", AimShot::flAggressiveCornerHeight);
        fprintf(f, "aim_aggressive_horizontal=%.2f\n", AimShot::flAggressiveCornerHorizontal);
        fprintf(f, "aim_auto_calibrate=%d\n", AimShot::bAutoCalibrate ? 1 : 0);
        fprintf(f, "aim_manual_x=%.3f\n",    AimShot::flManualX);
        fprintf(f, "aim_manual_z=%.3f\n",    AimShot::flManualZ);
        fprintf(f, "aim_open_goal_dist=%.2f\n", AimShot::flOpenGoalDist);
        fprintf(f, "aim_angle_height=%.3f\n", AimShot::flAngleHeight);
        fprintf(f, "aim_open_height=%.3f\n",  AimShot::flOpenHeight);
        for (int i = 0; i < AimShot::CALIBRATION_SLOTS; ++i) {
            fprintf(f, "aim_cal_x_%d=%.4f\n", i, AimShot::flCalibrationX[i]);
            fprintf(f, "aim_cal_z_%d=%.4f\n", i, AimShot::flCalibrationZ[i]);
            fprintf(f, "aim_cal_n_%d=%d\n", i, AimShot::iCalibrationSamples[i]);
        }
        fprintf(f, "offside_enabled=%d\n",   OffsideLine::bEnabled ? 1 : 0);
        fprintf(f, "offside_attack=%d\n",    OffsideLine::bAttackAssist ? 1 : 0);
        fprintf(f, "offside_defense=%d\n",   OffsideLine::bDefenseAssist ? 1 : 0);
        fprintf(f, "offside_debug=%d\n",     OffsideLine::bDebug ? 1 : 0);
        fprintf(f, "player_control_zone=%d\n", PlayerVisuals::bControlZone ? 1 : 0);
        fprintf(f, "player_control_style=%d\n", PlayerVisuals::iControlZoneStyle);
        fprintf(f, "player_control_always=%d\n", PlayerVisuals::bControlZoneAlways ? 1 : 0);
        fprintf(f, "player_control_team_color=%d\n", PlayerVisuals::bControlZoneUseTeamColor ? 1 : 0);
        fprintf(f, "player_control_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flControlZoneColor[0], PlayerVisuals::flControlZoneColor[1],
                PlayerVisuals::flControlZoneColor[2]);
        fprintf(f, "player_nameplates=%d\n", PlayerVisuals::bNameplates ? 1 : 0);
        fprintf(f, "player_nameplates_replace=%d\n", PlayerVisuals::bReplaceGameNames ? 1 : 0);
        fprintf(f, "player_nameplates_distance=%d\n", PlayerVisuals::bNameplateDistance ? 1 : 0);
        fprintf(f, "player_nameplates_local=%d\n", PlayerVisuals::bNameplateShowLocal ? 1 : 0);
        fprintf(f, "player_nameplates_possession=%d\n", PlayerVisuals::bNameplatePossession ? 1 : 0);
        fprintf(f, "player_nameplates_team_colors=%d\n", PlayerVisuals::bNameplateUseTeamColors ? 1 : 0);
        fprintf(f, "player_nameplates_team_line=%d\n", PlayerVisuals::bNameplateTeamLine ? 1 : 0);
        fprintf(f, "player_nameplates_border=%d\n", PlayerVisuals::bNameplateBorder ? 1 : 0);
        fprintf(f, "player_nameplates_shadow=%d\n", PlayerVisuals::bNameplateShadow ? 1 : 0);
        fprintf(f, "player_nameplates_fade=%d\n", PlayerVisuals::bNameplateFade ? 1 : 0);
        fprintf(f, "player_nameplates_filter=%d\n", PlayerVisuals::iNameplateFilter);
        fprintf(f, "player_nameplates_style=%d\n", PlayerVisuals::iNameplateStyle);
        fprintf(f, "player_nameplates_font=%d\n", PlayerVisuals::iNameplateFont);
        fprintf(f, "player_nameplates_maxdist=%.1f\n", PlayerVisuals::flNameplateMaxDistance);
        fprintf(f, "player_nameplates_scale=%.3f\n", PlayerVisuals::flNameplateScale);
        fprintf(f, "player_nameplates_height=%.1f\n", PlayerVisuals::flNameplateHeight);
        fprintf(f, "player_nameplates_opacity=%.3f\n", PlayerVisuals::flNameplateOpacity);
        fprintf(f, "player_nameplates_bg_opacity=%.3f\n", PlayerVisuals::flNameplateBackgroundOpacity);
        fprintf(f, "player_nameplates_text_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flNameplateTextColor[0], PlayerVisuals::flNameplateTextColor[1],
                PlayerVisuals::flNameplateTextColor[2]);
        fprintf(f, "player_nameplates_mate_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flNameplateTeammateColor[0], PlayerVisuals::flNameplateTeammateColor[1],
                PlayerVisuals::flNameplateTeammateColor[2]);
        fprintf(f, "player_nameplates_enemy_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flNameplateOpponentColor[0], PlayerVisuals::flNameplateOpponentColor[1],
                PlayerVisuals::flNameplateOpponentColor[2]);
        fprintf(f, "player_nameplates_bg_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flNameplateBackgroundColor[0], PlayerVisuals::flNameplateBackgroundColor[1],
                PlayerVisuals::flNameplateBackgroundColor[2]);
        fprintf(f, "player_nameplates_border_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flNameplateBorderColor[0], PlayerVisuals::flNameplateBorderColor[1],
                PlayerVisuals::flNameplateBorderColor[2]);
        fprintf(f, "player_snaplines=%d\n", PlayerVisuals::bSnaplines ? 1 : 0);
        fprintf(f, "player_snaplines_filter=%d\n", PlayerVisuals::iSnaplineFilter);
        fprintf(f, "player_snaplines_thickness=%.2f\n",
                PlayerVisuals::flSnaplineThickness);
        fprintf(f, "player_snaplines_opacity=%.3f\n",
                PlayerVisuals::flSnaplineOpacity);
        fprintf(f, "player_snaplines_mate_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flSnaplineTeammateColor[0],
                PlayerVisuals::flSnaplineTeammateColor[1],
                PlayerVisuals::flSnaplineTeammateColor[2]);
        fprintf(f, "player_snaplines_enemy_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flSnaplineOpponentColor[0],
                PlayerVisuals::flSnaplineOpponentColor[1],
                PlayerVisuals::flSnaplineOpponentColor[2]);
        fprintf(f, "player_skeleton=%d\n", PlayerVisuals::bSkeleton ? 1 : 0);
        fprintf(f, "player_skeleton_filter=%d\n", PlayerVisuals::iSkeletonFilter);
        fprintf(f, "player_skeleton_thickness=%.2f\n", PlayerVisuals::flSkeletonThickness);
        fprintf(f, "player_skeleton_opacity=%.3f\n", PlayerVisuals::flSkeletonOpacity);
        fprintf(f, "player_skeleton_mate_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flSkeletonTeammateColor[0],
                PlayerVisuals::flSkeletonTeammateColor[1],
                PlayerVisuals::flSkeletonTeammateColor[2]);
        fprintf(f, "player_skeleton_enemy_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flSkeletonOpponentColor[0],
                PlayerVisuals::flSkeletonOpponentColor[1],
                PlayerVisuals::flSkeletonOpponentColor[2]);
        fprintf(f, "player_look_laser=%d\n", PlayerVisuals::bLookLaser ? 1 : 0);
        fprintf(f, "player_look_laser_filter=%d\n", PlayerVisuals::iLookLaserFilter);
        fprintf(f, "player_look_laser_nearby=%d\n", PlayerVisuals::bLookLaserNearbyOnly ? 1 : 0);
        fprintf(f, "player_look_laser_radius=%.1f\n", PlayerVisuals::flLookLaserNearbyRadius);
        fprintf(f, "player_look_laser_length=%.1f\n", PlayerVisuals::flLookLaserLength);
        fprintf(f, "player_look_laser_thickness=%.2f\n", PlayerVisuals::flLookLaserThickness);
        fprintf(f, "player_look_laser_opacity=%.3f\n", PlayerVisuals::flLookLaserOpacity);
        fprintf(f, "player_look_laser_color=%.4f %.4f %.4f\n",
                PlayerVisuals::flLookLaserColor[0],
                PlayerVisuals::flLookLaserColor[1],
                PlayerVisuals::flLookLaserColor[2]);
        fprintf(f, "player_free_teammate=%d\n", PlayerVisuals::bFreeTeammate ? 1 : 0);
        fprintf(f, "aerial_enabled=%d\n",    Aerial::bEnabled ? 1 : 0);
        fprintf(f, "aerial_hold_mode=%d\n",  Aerial::bHoldMode ? 1 : 0);
        fprintf(f, "aerial_toggle_key=%d\n", Aerial::iToggleKey);
        fprintf(f, "aerial_hold_key=%d\n",   Aerial::iHoldKey);
        fprintf(f, "aerial_all_balls=%d\n",  Aerial::bAllBalls ? 1 : 0);
        fprintf(f, "aerial_show_text=%d\n",  Aerial::bShowText ? 1 : 0);
        fprintf(f, "aerial_auto_jump=%d\n",  Aerial::bAutoJump ? 1 : 0);
        fprintf(f, "aerial_dynamic_timing=%d\n", Aerial::bDynamicJumpTiming ? 1 : 0);
        fprintf(f, "aerial_jump_timing=%.3f\n", Aerial::flAutoJumpTiming);
        fprintf(f, "aerial_jump_range=%.1f\n", Aerial::flAutoJumpRange);
        fprintf(f, "aerial_color=%.4f %.4f %.4f\n", Aerial::flIndicatorColor[0],
                Aerial::flIndicatorColor[1], Aerial::flIndicatorColor[2]);
        fprintf(f, "aerial_model_h=%.1f\n",  Aerial::flModelHeight);
        fprintf(f, "aerial_jump_h=%.1f\n",   Aerial::flJumpHeight);
        fprintf(f, "binds_hud_show=%d\n",    BindsHud::bShow ? 1 : 0);
        fprintf(f, "aim_smooth=%.3f\n",      AimShot::flSmooth);
        fprintf(f, "chams_home=%d\n",        Chams::bHome ? 1 : 0);
        fprintf(f, "chams_away=%d\n",        Chams::bAway ? 1 : 0);

        fclose(f);
        LOG_INFO("Config saved: %s\n", GetPath());
        return true;
    }

    // Minimal key=value parser: one setting per line, '#'/';' comments, no
    // sections. Unknown keys are ignored so old/new config files stay
    // forward/backward compatible.
    bool Load() {
        EnsureDirectory();
        FILE* f = nullptr;
        const char* loadedPath = GetPath();
        bool migrateLegacy = false;
        if (fopen_s(&f, loadedPath, "r") != 0 || !f) {
            if (_stricmp(g_activeProfile, "default") != 0 ||
                fopen_s(&f, g_legacyPath, "r") != 0 || !f) {
                return false;
            }
            loadedPath = g_legacyPath;
            migrateLegacy = true;
        }

        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (line[0] == ';' || line[0] == '#' || line[0] == '\n' || line[0] == '\0') continue;

            char* eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            const char* key = line;
            char* valStr = eq + 1;

            char* nl;
            if ((nl = strchr(valStr, '\r')) != nullptr) *nl = '\0';
            if ((nl = strchr(valStr, '\n')) != nullptr) *nl = '\0';

            const int    ival = atoi(valStr);
            const float  fval = static_cast<float>(atof(valStr));

            
            
            if (strcmp(key, "aim_mode") == 0) { AimShot::iAimMode = ival == 1 ? 1 : 0; continue; }
            if (strcmp(key, "aim_profile") == 0) { AimShot::iProfile = min(2, max(0, ival)); continue; }
            if (strcmp(key, "aim_aggressive_height") == 0) {
                AimShot::flAggressiveCornerHeight = min(82.0f, max(58.0f, fval)); continue;
            }
            if (strcmp(key, "aim_aggressive_horizontal") == 0) {
                AimShot::flAggressiveCornerHorizontal = min(99.5f, max(75.0f, fval)); continue;
            }
            if (strcmp(key, "aim_control_mode") == 0) { AimShot::iControlMode = ival == 1 ? 1 : 0; continue; }
            if (strcmp(key, "aim_smooth_type") == 0) { AimShot::iSmoothType = min(3, max(0, ival)); continue; }
            if (strcmp(key, "aim_v2_profile") == 0) { AimShot::iAssistProfile = min(2, max(0, ival)); continue; }
            if (strcmp(key, "aim_v2_smooth_type") == 0) { AimShot::iAssistSmoothType = min(3, max(0, ival)); continue; }
            if (strcmp(key, "aim_v2_silent") == 0) { AimShot::bSilent = ival != 0; continue; }
            if (strcmp(key, "aim_assist_fov") == 0) { AimShot::flAssistFov = min(30.0f, max(1.0f, fval)); continue; }
            if (strcmp(key, "aim_smart_power") == 0) { AimShot::bSmartPower = ival != 0; continue; }
            if (strcmp(key, "aim_network_comp") == 0) { AimShot::bNetworkCompensation = ival != 0; continue; }
            if (strcmp(key, "aim_marker_3d") == 0) { AimShot::bShotMarker3D = ival != 0; continue; }
            if (strcmp(key, "aim_marker_path") == 0) { AimShot::bShotMarkerPath = ival != 0; continue; }
            if (strcmp(key, "aim_marker_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &AimShot::flShotMarkerColor[0],
                         &AimShot::flShotMarkerColor[1], &AimShot::flShotMarkerColor[2]);
                for (int i = 0; i < 3; ++i)
                    AimShot::flShotMarkerColor[i] = min(1.0f, max(0.0f, AimShot::flShotMarkerColor[i]));
                continue;
            }
            if (strcmp(key, "aim_marker_opacity") == 0) {
                AimShot::flShotMarkerOpacity = min(1.0f, max(0.05f, fval)); continue;
            }
            if (strcmp(key, "aim_marker_size") == 0) {
                AimShot::flShotMarkerSize = min(40.0f, max(5.0f, fval)); continue;
            }
            if (strcmp(key, "aim_camera_style") == 0) {
                
                
                AimShot::flSmooth = ival == 1 ? 0.72f : 0.0f;
                continue;
            }
            if (strcmp(key, "aim_auto_calibrate") == 0) { AimShot::bAutoCalibrate = ival != 0; continue; }
            if (strcmp(key, "aim_manual_x") == 0) { AimShot::flManualX = fval; continue; }
            if (strcmp(key, "aim_manual_z") == 0) { AimShot::flManualZ = fval; continue; }
            if (strcmp(key, "aim_open_goal_dist") == 0) { AimShot::flOpenGoalDist = fval; continue; }
            if (strcmp(key, "aim_angle_height") == 0) { AimShot::flAngleHeight = fval; continue; }
            if (strcmp(key, "aim_open_height") == 0) { AimShot::flOpenHeight = fval; continue; }
            
            if (strcmp(key, "def_hold_mode") == 0) { AutoDefense::bHoldMode = ival != 0; continue; }
            if (strcmp(key, "def_hold_key") == 0) { AutoDefense::iHoldKey = ival; continue; }
            if (strcmp(key, "def_toggle_key") == 0) { AutoDefense::iToggleKey = ival; continue; }
            if (strcmp(key, "def_aggro") == 0) { AutoDefense::flAggressiveness = fval; continue; }
            if (strcmp(key, "def_mark_tight") == 0) {
                AutoDefense::flMarkTightness = max(0.4f, min(1.6f, fval)); continue;
            }
            if (strcmp(key, "def_camera_mode") == 0) {
                AutoDefense::iCameraMode = max(0, min(1, ival)); continue;
            }
            if (strcmp(key, "flick_key") == 0) { Flick::iKey = ival; continue; }
            if (strcmp(key, "tackle_key") == 0) { AutoTackle::iToggleKey = ival; continue; }
            if (strcmp(key, "tackle_range") == 0) {
                AutoTackle::flRange = max(40.0f, min(140.0f, fval)); continue;
            }
            if (strcmp(key, "gk_humanize") == 0) {
                AutoGK::bHumanize = ival != 0; continue;
            }
            if (strcmp(key, "gk_dive_frequency") == 0) {
                AutoGK::flDiveFrequency = max(0.0f, min(100.0f, fval)); continue;
            }
            if (strcmp(key, "gk_reaction_variation") == 0) {
                AutoGK::flReactionVariationMs = max(0.0f, min(180.0f, fval)); continue;
            }
            if (strcmp(key, "gk_near_miss_reaction") == 0) {
                AutoGK::bReactToNearMisses = ival != 0; continue;
            }
            if (strncmp(key, "aim_cal_x_", 10) == 0) {
                const int slot = atoi(key + 10);
                if (slot >= 0 && slot < AimShot::CALIBRATION_SLOTS)
                    AimShot::flCalibrationX[slot] = fval;
                continue;
            }
            if (strncmp(key, "aim_cal_z_", 10) == 0) {
                const int slot = atoi(key + 10);
                if (slot >= 0 && slot < AimShot::CALIBRATION_SLOTS)
                    AimShot::flCalibrationZ[slot] = fval;
                continue;
            }
            if (strncmp(key, "aim_cal_n_", 10) == 0) {
                const int slot = atoi(key + 10);
                if (slot >= 0 && slot < AimShot::CALIBRATION_SLOTS)
                    AimShot::iCalibrationSamples[slot] = max(0, ival);
                continue;
            }
            if (strcmp(key, "pass_enabled") == 0) { AutoPass::bEnabled = ival != 0; continue; }
            if (strcmp(key, "pass_quick") == 0) { AutoPass::bQuickPass = ival != 0; continue; }
            if (strcmp(key, "pass_assist_key") == 0) { AutoPass::iAssistKey = ival; continue; }
            if (strcmp(key, "pass_quick_key") == 0) { AutoPass::iQuickPassKey = ival; continue; }
            if (strcmp(key, "pass_ambition") == 0) {
                AutoPass::flAmbition = max(0.0f, min(1.0f, fval));
                continue;
            }
            if (strcmp(key, "pass_smooth") == 0) {
                AutoPass::flSmooth = max(0.0f, min(0.95f, fval));
                continue;
            }
            if (strcmp(key, "pass_type") == 0) {
                AutoPass::iPassMode = max(0, min(2, ival));
                continue;
            }
            
            
            
            if (strncmp(key, "pass_", 5) == 0) continue;

            
            
            if (strcmp(key, "player_control_zone") == 0) { PlayerVisuals::bControlZone = ival != 0; continue; }
            if (strcmp(key, "player_control_style") == 0) { PlayerVisuals::iControlZoneStyle = min(1, max(0, ival)); continue; }
            if (strcmp(key, "player_control_always") == 0) { PlayerVisuals::bControlZoneAlways = ival != 0; continue; }
            if (strcmp(key, "player_control_team_color") == 0) { PlayerVisuals::bControlZoneUseTeamColor = ival != 0; continue; }
            if (strcmp(key, "player_control_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flControlZoneColor[0],
                         &PlayerVisuals::flControlZoneColor[1], &PlayerVisuals::flControlZoneColor[2]); continue;
            }
            if (strcmp(key, "player_nameplates") == 0) { PlayerVisuals::bNameplates = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_replace") == 0) { PlayerVisuals::bReplaceGameNames = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_distance") == 0) { PlayerVisuals::bNameplateDistance = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_local") == 0) { PlayerVisuals::bNameplateShowLocal = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_possession") == 0) { PlayerVisuals::bNameplatePossession = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_team_colors") == 0) { PlayerVisuals::bNameplateUseTeamColors = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_team_line") == 0) { PlayerVisuals::bNameplateTeamLine = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_border") == 0) { PlayerVisuals::bNameplateBorder = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_shadow") == 0) { PlayerVisuals::bNameplateShadow = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_fade") == 0) { PlayerVisuals::bNameplateFade = ival != 0; continue; }
            if (strcmp(key, "player_nameplates_filter") == 0) { PlayerVisuals::iNameplateFilter = min(2, max(0, ival)); continue; }
            if (strcmp(key, "player_nameplates_style") == 0) { PlayerVisuals::iNameplateStyle = min(2, max(0, ival)); continue; }
            if (strcmp(key, "player_nameplates_font") == 0) { PlayerVisuals::iNameplateFont = min(2, max(0, ival)); continue; }
            if (strcmp(key, "player_nameplates_maxdist") == 0) { PlayerVisuals::flNameplateMaxDistance = max(400.0f, min(6000.0f, fval)); continue; }
            if (strcmp(key, "player_nameplates_scale") == 0) { PlayerVisuals::flNameplateScale = max(0.65f, min(1.80f, fval)); continue; }
            if (strcmp(key, "player_nameplates_height") == 0) { PlayerVisuals::flNameplateHeight = max(60.0f, min(140.0f, fval)); continue; }
            if (strcmp(key, "player_nameplates_opacity") == 0) { PlayerVisuals::flNameplateOpacity = max(0.05f, min(1.0f, fval)); continue; }
            if (strcmp(key, "player_nameplates_bg_opacity") == 0) { PlayerVisuals::flNameplateBackgroundOpacity = max(0.0f, min(1.0f, fval)); continue; }
            if (strcmp(key, "player_nameplates_text_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flNameplateTextColor[0], &PlayerVisuals::flNameplateTextColor[1], &PlayerVisuals::flNameplateTextColor[2]); continue;
            }
            if (strcmp(key, "player_nameplates_mate_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flNameplateTeammateColor[0], &PlayerVisuals::flNameplateTeammateColor[1], &PlayerVisuals::flNameplateTeammateColor[2]); continue;
            }
            if (strcmp(key, "player_nameplates_enemy_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flNameplateOpponentColor[0], &PlayerVisuals::flNameplateOpponentColor[1], &PlayerVisuals::flNameplateOpponentColor[2]); continue;
            }
            if (strcmp(key, "player_nameplates_bg_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flNameplateBackgroundColor[0], &PlayerVisuals::flNameplateBackgroundColor[1], &PlayerVisuals::flNameplateBackgroundColor[2]); continue;
            }
            if (strcmp(key, "player_nameplates_border_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flNameplateBorderColor[0], &PlayerVisuals::flNameplateBorderColor[1], &PlayerVisuals::flNameplateBorderColor[2]); continue;
            }
            if (strcmp(key, "player_snaplines") == 0) { PlayerVisuals::bSnaplines = ival != 0; continue; }
            if (strcmp(key, "player_snaplines_filter") == 0) { PlayerVisuals::iSnaplineFilter = min(2, max(0, ival)); continue; }
            
            
            if (strcmp(key, "player_snaplines_origin") == 0) continue;
            if (strcmp(key, "player_snaplines_team_colors") == 0) continue;
            if (strcmp(key, "player_snaplines_thickness") == 0) { PlayerVisuals::flSnaplineThickness = max(0.5f, min(4.0f, fval)); continue; }
            if (strcmp(key, "player_snaplines_opacity") == 0) { PlayerVisuals::flSnaplineOpacity = max(0.05f, min(1.0f, fval)); continue; }
            if (strcmp(key, "player_snaplines_maxdist") == 0) continue;
            if (strcmp(key, "player_snaplines_mate_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flSnaplineTeammateColor[0], &PlayerVisuals::flSnaplineTeammateColor[1], &PlayerVisuals::flSnaplineTeammateColor[2]); continue;
            }
            if (strcmp(key, "player_snaplines_enemy_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flSnaplineOpponentColor[0], &PlayerVisuals::flSnaplineOpponentColor[1], &PlayerVisuals::flSnaplineOpponentColor[2]); continue;
            }
            if (strcmp(key, "player_skeleton") == 0) { PlayerVisuals::bSkeleton = ival != 0; continue; }
            if (strcmp(key, "player_skeleton_filter") == 0) { PlayerVisuals::iSkeletonFilter = min(2, max(0, ival)); continue; }
            if (strcmp(key, "player_skeleton_thickness") == 0) { PlayerVisuals::flSkeletonThickness = max(0.5f, min(4.0f, fval)); continue; }
            if (strcmp(key, "player_skeleton_opacity") == 0) { PlayerVisuals::flSkeletonOpacity = max(0.05f, min(1.0f, fval)); continue; }
            if (strcmp(key, "player_skeleton_mate_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flSkeletonTeammateColor[0], &PlayerVisuals::flSkeletonTeammateColor[1], &PlayerVisuals::flSkeletonTeammateColor[2]); continue;
            }
            if (strcmp(key, "player_skeleton_enemy_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flSkeletonOpponentColor[0], &PlayerVisuals::flSkeletonOpponentColor[1], &PlayerVisuals::flSkeletonOpponentColor[2]); continue;
            }
            if (strcmp(key, "player_look_laser") == 0) { PlayerVisuals::bLookLaser = ival != 0; continue; }
            if (strcmp(key, "player_look_laser_filter") == 0) { PlayerVisuals::iLookLaserFilter = min(2, max(0, ival)); continue; }
            if (strcmp(key, "player_look_laser_nearby") == 0) { PlayerVisuals::bLookLaserNearbyOnly = ival != 0; continue; }
            if (strcmp(key, "player_look_laser_radius") == 0) { PlayerVisuals::flLookLaserNearbyRadius = max(150.0f, min(3000.0f, fval)); continue; }
            if (strcmp(key, "player_look_laser_length") == 0) { PlayerVisuals::flLookLaserLength = max(100.0f, min(3000.0f, fval)); continue; }
            if (strcmp(key, "player_look_laser_thickness") == 0) { PlayerVisuals::flLookLaserThickness = max(0.5f, min(5.0f, fval)); continue; }
            if (strcmp(key, "player_look_laser_opacity") == 0) { PlayerVisuals::flLookLaserOpacity = max(0.05f, min(1.0f, fval)); continue; }
            if (strcmp(key, "player_look_laser_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &PlayerVisuals::flLookLaserColor[0], &PlayerVisuals::flLookLaserColor[1], &PlayerVisuals::flLookLaserColor[2]); continue;
            }
            if (strcmp(key, "player_look_laser_mate_color") == 0 ||
                strcmp(key, "player_look_laser_enemy_color") == 0) continue;
            if (strcmp(key, "player_free_teammate") == 0) { PlayerVisuals::bFreeTeammate = ival != 0; continue; }

            if (strcmp(key, "field_lines_enabled") == 0) { WorldVisuals::bFieldLineColor = ival != 0; continue; }
            if (strcmp(key, "field_lines_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &WorldVisuals::flFieldLineColor[0],
                         &WorldVisuals::flFieldLineColor[1], &WorldVisuals::flFieldLineColor[2]);
                continue;
            }
            if (strcmp(key, "field_lines_brightness") == 0) { WorldVisuals::flFieldLineBrightness = fval; continue; }
            if (strcmp(key, "skybox_override") == 0) { WorldVisuals::bSkyboxOverride = ival != 0; continue; }
            if (strcmp(key, "skybox_name") == 0) {
                snprintf(WorldVisuals::szSkyboxName, sizeof(WorldVisuals::szSkyboxName), "%s", valStr);
                continue;
            }
            if (strcmp(key, "native_rain_enabled") == 0) { WorldVisuals::bRain = ival != 0; continue; }
            if (strcmp(key, "rain_density") == 0) { WorldVisuals::flRainDensity = fval; continue; }
            if (strcmp(key, "rain_opacity") == 0) { WorldVisuals::flRainOpacity = fval; continue; }
            if (strcmp(key, "rain_speed") == 0) { WorldVisuals::flRainSpeed = fval; continue; }
            if (strcmp(key, "rain_length") == 0) {
                WorldVisuals::flRainLength = fval > 1.0f ? 0.10f : fval;
                continue;
            }
            if (strcmp(key, "rain_width") == 0) { WorldVisuals::flRainWidth = fval; continue; }
            if (strcmp(key, "rain_radius") == 0) { WorldVisuals::flRainRadius = fval; continue; }
            if (strcmp(key, "rain_height") == 0) { WorldVisuals::flRainHeight = fval; continue; }
            if (strcmp(key, "rain_wind") == 0) {
                WorldVisuals::flRainWind = fval < 0.0f ? -fval : fval;
                continue;
            }
            if (strcmp(key, "rain_wind_direction") == 0) { WorldVisuals::flRainWindDirection = fval; continue; }
            if (strcmp(key, "fog_override") == 0) { WorldVisuals::bFogOverride = ival != 0; continue; }
            if (strcmp(key, "fog_enabled") == 0) { WorldVisuals::bFogEnabled = ival != 0; continue; }
            if (strcmp(key, "fog_skybox") == 0) { WorldVisuals::bFogSkybox = ival != 0; continue; }
            if (strcmp(key, "fog_color") == 0) {
                sscanf_s(valStr, "%f %f %f", &WorldVisuals::flFogColor[0],
                         &WorldVisuals::flFogColor[1], &WorldVisuals::flFogColor[2]);
                continue;
            }
            if (strcmp(key, "fog_start") == 0) { WorldVisuals::flFogStart = fval; continue; }
            if (strcmp(key, "fog_end") == 0) { WorldVisuals::flFogEnd = fval; continue; }
            if (strcmp(key, "fog_density") == 0) { WorldVisuals::flFogDensity = fval; continue; }
            if (strcmp(key, "radar_zoom") == 0) { Radar::flZoom = fval; continue; }
            if (strcmp(key, "radar_player_size") == 0) { Radar::flPlayerMarkerSize = fval; continue; }
            if (strcmp(key, "radar_ball_size") == 0) { Radar::flBallMarkerSize = fval; continue; }
            if (strcmp(key, "radar_teammates") == 0) { Radar::bShowTeammates = ival != 0; continue; }
            if (strcmp(key, "radar_opponents") == 0) { Radar::bShowOpponents = ival != 0; continue; }
            if (strcmp(key, "radar_facing") == 0) { Radar::bShowFacing = ival != 0; continue; }
            if (strcmp(key, "radar_possession") == 0) { Radar::bHighlightPossession = ival != 0; continue; }
            if (strcmp(key, "ui_accent") == 0) {
                sscanf_s(valStr, "%f %f %f", &UiState::flAccent[0], &UiState::flAccent[1], &UiState::flAccent[2]);
                continue;
            }

            if      (strcmp(key, "visual_master_key") == 0) VisualMaster::iToggleKey = (ival >= 0 && ival < 256) ? ival : 0;
            else if (strcmp(key, "cam_first_person") == 0) Camera::bFirstPerson = ival != 0;
            else if (strcmp(key, "cam_dist")          == 0) Camera::flCamDist    = fval;
            else if (strcmp(key, "cam_height")        == 0) Camera::flCamHeight  = fval;
            else if (strcmp(key, "cam_fov")           == 0) Camera::flFov        = fval;
            else if (strcmp(key, "esp_trail")         == 0) BallESP::bTrail      = ival != 0;
            else if (strcmp(key, "esp_prediction")    == 0) BallESP::bPrediction = ival != 0;
            else if (strcmp(key, "esp_prediction_key")== 0) BallESP::iPredictionToggleKey = (ival >= 0 && ival < 256) ? ival : 0;
            else if (strcmp(key, "esp_pred_zone")     == 0) BallESP::bPredZone     = ival != 0;
            else if (strcmp(key, "esp_pred_allballs") == 0) BallESP::bPredAllBalls = ival != 0;
            else if (strcmp(key, "esp_pred_size")     == 0) BallESP::flPredMarkerSize = fval;
            else if (strcmp(key, "esp_pred_commit")   == 0) BallESP::flPredCommitTime = fval;
            else if (strcmp(key, "esp_pred_style")    == 0) BallESP::iPredStyle = ival;
            else if (strcmp(key, "esp_pred_col")      == 0)
                sscanf_s(valStr, "%f %f %f", &BallESP::flPredColor[0], &BallESP::flPredColor[1], &BallESP::flPredColor[2]);
            else if (strcmp(key, "trail_color_r")     == 0) BallTrail::flColorR  = fval;
            else if (strcmp(key, "trail_color_g")     == 0) BallTrail::flColorG  = fval;
            else if (strcmp(key, "trail_color_b")     == 0) BallTrail::flColorB  = fval;
            else if (strcmp(key, "trail_color2_r")    == 0) BallTrail::flSecondaryR = fval;
            else if (strcmp(key, "trail_color2_g")    == 0) BallTrail::flSecondaryG = fval;
            else if (strcmp(key, "trail_color2_b")    == 0) BallTrail::flSecondaryB = fval;
            else if (strcmp(key, "trail_width")       == 0) BallTrail::flWidth   = fval;
            else if (strcmp(key, "trail_opacity")     == 0) BallTrail::flOpacity = fval;
            else if (strcmp(key, "trail_effect")      == 0) BallTrail::flEffectScale = fval;
            else if (strcmp(key, "trail_anim_speed")  == 0) BallTrail::flAnimSpeed = fval;
            else if (strcmp(key, "trail_style")       == 0) {
                if (ival >= 0 && ival < (int)BallTrail::Style::Count)
                    BallTrail::style = static_cast<BallTrail::Style>(ival);
                else
                    BallTrail::style = BallTrail::Style::Simple;
            }
            else if (strcmp(key, "trail_fade")        == 0) BallTrail::bFade          = ival != 0;
            else if (strcmp(key, "trail_life")        == 0) BallTrail::flLifeSec      = fval;
            else if (strcmp(key, "ball_glow")         == 0) BallGlow::bEnabled        = ival != 0;
            else if (strcmp(key, "ball_glow_style")   == 0) {
                BallGlow::style = (ival == (int)BallGlow::Style::Pulse)
                    ? BallGlow::Style::Pulse : BallGlow::Style::Soft;
            }
            else if (strcmp(key, "ball_glow_color_r") == 0) BallGlow::flColorR = fval;
            else if (strcmp(key, "ball_glow_color_g") == 0) BallGlow::flColorG = fval;
            else if (strcmp(key, "ball_glow_color_b") == 0) BallGlow::flColorB = fval;
            else if (strcmp(key, "ball_glow_color2_r")== 0) BallGlow::flSecondaryR = fval;
            else if (strcmp(key, "ball_glow_color2_g")== 0) BallGlow::flSecondaryG = fval;
            else if (strcmp(key, "ball_glow_color2_b")== 0) BallGlow::flSecondaryB = fval;
            else if (strcmp(key, "ball_glow_size")    == 0) BallGlow::flSize = fval;
            else if (strcmp(key, "ball_glow_opacity")== 0) BallGlow::flOpacity = fval;
            else if (strcmp(key, "ball_glow_intensity")==0) BallGlow::flIntensity = fval;
            else if (strcmp(key, "ball_glow_anim_speed")==0) BallGlow::flAnimSpeed = fval;
            else if (strcmp(key, "grass_color_enabled") == 0) WorldVisuals::bGrassColor = ival != 0;
            else if (strcmp(key, "grass_color") == 0)
                sscanf_s(valStr, "%f %f %f", &WorldVisuals::flGrassColor[0],
                         &WorldVisuals::flGrassColor[1], &WorldVisuals::flGrassColor[2]);
            else if (strcmp(key, "grass_color_strength") == 0) WorldVisuals::flGrassStrength = fval;
            else if (strcmp(key, "grass_color_brightness") == 0) WorldVisuals::flGrassBrightness = fval;
            else if (strcmp(key, "gk_enabled")        == 0) AutoGK::bEnabled             = ival != 0;
            else if (strcmp(key, "gk_hold_mode")      == 0) AutoGK::bHoldMode            = ival != 0;
            else if (strcmp(key, "gk_hold_key")       == 0) AutoGK::iHoldKey             = ival;
            else if (strcmp(key, "gk_toggle_key")     == 0) AutoGK::iToggleKey           = ival;
            
            
            else if (strcmp(key, "gk_autopos_sprint") == 0) AutoGK::bSprintReach         = ival != 0;
            else if (strcmp(key, "gk_sprint_reach")   == 0) AutoGK::bSprintReach         = ival != 0;
            else if (strcmp(key, "gk_steering_mode")  == 0) AutoGK::iSteeringMode        = ival == 0 ? 0 : 1;
            else if (strcmp(key, "menu_sounds")       == 0) Sound::bEnabled                 = ival != 0;
            else if (strcmp(key, "net_hud")           == 0) Net::bShowHud                   = ival != 0;
            else if (strcmp(key, "net_comp")          == 0) Net::bCompensate               = ival != 0;
            else if (strcmp(key, "net_comp_scale")    == 0) Net::flScale                    = fval;
            else if (strcmp(key, "event_feed")        == 0) GameEvents::bShowFeed           = ival != 0;
            else if (strcmp(key, "gk_auto_pos")       == 0) AutoGK::bAutoPosition        = ival != 0;
            else if (strcmp(key, "gk_show_zone")      == 0) AutoGK::bShowZone            = ival != 0;
            else if (strcmp(key, "hud_hide")          == 0) HudControl::bHideHud         = ival != 0;
            else if (strcmp(key, "hud_hide_scorebar") == 0) HudControl::bHideScorebar    = ival != 0;
            else if (strcmp(key, "hud_hide_names")    == 0) HudControl::bHideNames       = ival != 0;
            else if (strcmp(key, "hud_hide_chat")     == 0) HudControl::bHideChat        = ival != 0;
            else if (strcmp(key, "hud_hide_misc")     == 0) HudControl::bHideMisc        = ival != 0;
            else if (strcmp(key, "radar_enabled")     == 0) Radar::bEnabled              = ival != 0;
            else if (strcmp(key, "radar_ball")        == 0) Radar::bShowBall             = ival != 0;
            else if (strcmp(key, "radar_position")    == 0) Radar::iPosition             = (ival >= 0 && ival <= 3) ? ival : 1;
            else if (strcmp(key, "radar_width")       == 0) Radar::flWidth               = fval;
            else if (strcmp(key, "radar_opacity")     == 0) Radar::flOpacity             = fval;
            else if (strcmp(key, "radar_ball_col")    == 0)
                sscanf_s(valStr, "%f %f %f", &Radar::flBallColor[0], &Radar::flBallColor[1], &Radar::flBallColor[2]);
            else if (strcmp(key, "radar_vertical")   == 0) Radar::bVertical = ival != 0;
            else if (strcmp(key, "radar_custom_pos") == 0)
                sscanf_s(valStr, "%f %f", &Radar::flPosX, &Radar::flPosY);
            else if (strcmp(key, "radar_custom_anchor") == 0)
                sscanf_s(valStr, "%f %f", &Radar::flAnchorX, &Radar::flAnchorY);
            else if (strcmp(key, "ui_menu_pos")      == 0)
                sscanf_s(valStr, "%f %f", &UiState::flMenuX, &UiState::flMenuY);
            else if (strcmp(key, "ui_binds_pos")     == 0)
                sscanf_s(valStr, "%f %f", &UiState::flBindsX, &UiState::flBindsY);
            else if (strcmp(key, "chams_home_r")      == 0) Chams::homeColor[0]          = fval;
            else if (strcmp(key, "chams_home_g")      == 0) Chams::homeColor[1]          = fval;
            else if (strcmp(key, "chams_home_b")      == 0) Chams::homeColor[2]          = fval;
            else if (strcmp(key, "chams_away_r")      == 0) Chams::awayColor[0]          = fval;
            else if (strcmp(key, "chams_away_g")      == 0) Chams::awayColor[1]          = fval;
            else if (strcmp(key, "chams_away_b")      == 0) Chams::awayColor[2]          = fval;
            else if (strcmp(key, "chams_walls")       == 0) Chams::bThroughWalls         = ival != 0;
            else if (strcmp(key, "chams_style")       == 0) {
                
                
                // valor viejo/desconocido.
                Chams::style = ival == (int)Chams::Style::Hologram
                             ? Chams::Style::Hologram : Chams::Style::Classic;
            }
            else if (strcmp(key, "chams_effect")      == 0) Chams::flEffectIntensity     = fval;
            else if (strcmp(key, "chams_anim_speed")  == 0) Chams::flAnimationSpeed      = fval;
            else if (strcmp(key, "afterimage_enabled") == 0) Chams::bAfterimage = ival != 0;
            else if (strcmp(key, "afterimage_walls") == 0) Chams::bAfterimageThroughWalls = ival != 0;
            else if (strcmp(key, "afterimage_color") == 0)
                sscanf_s(valStr, "%f %f %f", &Chams::afterimageColor[0],
                         &Chams::afterimageColor[1], &Chams::afterimageColor[2]);
            else if (strcmp(key, "afterimage_copies") == 0)
                Chams::flAfterimageCopies = min(3.0f, max(1.0f, fval));
            else if (strcmp(key, "afterimage_duration") == 0)
                Chams::flAfterimageDuration = min(0.80f, max(0.12f, fval));
            else if (strcmp(key, "afterimage_opacity") == 0)
                Chams::flAfterimageOpacity = min(0.65f, max(0.05f, fval));
            else if (strcmp(key, "afterimage_min_speed") == 0)
                Chams::flAfterimageMinSpeed = min(300.0f, max(0.0f, fval));
            else if (strcmp(key, "aim_enabled")       == 0) AimShot::bEnabled            = ival != 0;
            else if (strcmp(key, "aim_toggle_key")    == 0) AimShot::iToggleKey          = ival;
            else if (strcmp(key, "aim_autofire")      == 0) AimShot::bAutoFire           = ival != 0;
            else if (strcmp(key, "aim_curve_detect")  == 0) AimShot::bCurveDetect        = ival != 0;
            else if (strcmp(key, "aim_curve_invert")  == 0) AimShot::bCurveInvert        = ival != 0;
            else if (strcmp(key, "offside_enabled")   == 0) OffsideLine::bEnabled        = ival != 0;
            else if (strcmp(key, "offside_attack")    == 0) OffsideLine::bAttackAssist   = ival != 0;
            else if (strcmp(key, "offside_defense")   == 0) OffsideLine::bDefenseAssist  = ival != 0;
            else if (strcmp(key, "offside_debug")     == 0) OffsideLine::bDebug          = ival != 0;
            else if (strcmp(key, "aerial_enabled")    == 0) Aerial::bEnabled             = ival != 0;
            else if (strcmp(key, "aerial_hold_mode")  == 0) Aerial::bHoldMode            = ival != 0;
            else if (strcmp(key, "aerial_toggle_key") == 0) Aerial::iToggleKey           = ival;
            else if (strcmp(key, "aerial_hold_key")   == 0) Aerial::iHoldKey             = ival;
            else if (strcmp(key, "aerial_all_balls")  == 0) Aerial::bAllBalls            = ival != 0;
            else if (strcmp(key, "aerial_show_text")  == 0) Aerial::bShowText             = ival != 0;
            else if (strcmp(key, "aerial_auto_jump")  == 0) Aerial::bAutoJump             = ival != 0;
            else if (strcmp(key, "aerial_dynamic_timing") == 0) Aerial::bDynamicJumpTiming = ival != 0;
            else if (strcmp(key, "aerial_jump_timing") == 0)
                Aerial::flAutoJumpTiming = min(0.30f, max(-0.12f, fval));
            else if (strcmp(key, "aerial_jump_range") == 0)
                Aerial::flAutoJumpRange = min(180.0f, max(40.0f, fval));
            else if (strcmp(key, "aerial_color") == 0)
                sscanf_s(valStr, "%f %f %f", &Aerial::flIndicatorColor[0],
                         &Aerial::flIndicatorColor[1], &Aerial::flIndicatorColor[2]);
            else if (strcmp(key, "aerial_model_h")    == 0) Aerial::flModelHeight        = fval;
            else if (strcmp(key, "aerial_jump_h")     == 0) Aerial::flJumpHeight         = fval;
            else if (strcmp(key, "binds_hud_show")    == 0) BindsHud::bShow              = ival != 0;
            else if (strcmp(key, "aim_smooth")        == 0) {
                AimShot::flSmooth = min(1.0f, max(0.0f, fval));
            }
            else if (strcmp(key, "chams_home")        == 0) Chams::bHome                 = ival != 0;
            else if (strcmp(key, "chams_away")        == 0) Chams::bAway                 = ival != 0;
        }

        fclose(f);
        UiState::bApplyMenuPosition = true;
        LOG_INFO("Config loaded: %s\n", loadedPath);
        if (migrateLegacy) {
            if (Save()) LOG_INFO("Config migrated to profile: %s\n", GetPath());
            else LOG_WARN("Could not migrate legacy config to: %s\n", GetPath());
        }
        return true;
    }

    bool SaveProfile(const char* name) {
        char previous[MAX_PROFILE_NAME] = {};
        snprintf(previous, sizeof(previous), "%s", g_activeProfile);
        if (!SetActiveProfile(name)) return false;
        if (Save()) return true;
        SetActiveProfile(previous);
        return false;
    }

    bool LoadProfile(const char* name) {
        char previous[MAX_PROFILE_NAME] = {};
        snprintf(previous, sizeof(previous), "%s", g_activeProfile);
        if (!SetActiveProfile(name)) return false;
        if (Load()) return true;
        SetActiveProfile(previous);
        return false;
    }
}
