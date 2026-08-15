#pragma once

// Plain-text key=value config for feature toggles/tunables (Camera, BallESP,
// BallTrail). Deliberately separate from ImGui's own ini (io.IniFilename is
// null so ImGui never writes one) — this only persists gameplay settings.
namespace Config {
    inline constexpr int MAX_PROFILES = 64;
    inline constexpr int MAX_PROFILE_NAME = 64;

    struct ProfileInfo {
        char name[MAX_PROFILE_NAME];
    };

    // Profiles are .ini files inside a generated "configs" directory next
    // to the DLL. GetPath points at the currently active profile.
    const char* GetDirectory();
    const char* GetPath();
    const char* GetActiveProfile();
    bool EnsureDirectory();
    int ListProfiles(ProfileInfo* outProfiles, int capacity);
    bool SetActiveProfile(const char* name);

    bool Save();
    bool Load();
    bool SaveProfile(const char* name);
    bool LoadProfile(const char* name);
}
