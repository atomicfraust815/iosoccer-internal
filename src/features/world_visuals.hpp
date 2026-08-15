#pragma once

// Client-side world material adjustments. Grass tinting is deliberately
// restricted to pitch/grass materials and is updated from EndScene so all
// IMaterialSystem calls stay on the render thread.
namespace WorldVisuals {
    inline bool bGrassColor = false;
    inline float flGrassColor[3] = { 0.24f, 0.82f, 0.30f };
    inline float flGrassStrength = 0.80f;
    inline float flGrassBrightness = 1.0f;

    inline bool bFieldLineColor = false;
    inline float flFieldLineColor[3] = { 1.0f, 1.0f, 1.0f };
    inline float flFieldLineBrightness = 1.0f;

    // Local sky override. The name maps to materials/skybox/<name>{ft,bk,lf,rt,up,dn}.vmt.
    inline bool bSkyboxOverride = false;
    inline char szSkyboxName[64] = "sky_urb01";

    // Visual-only client rain. It deliberately does not touch mp_weather,
    // which also changes the server-side ball surface physics.
    inline bool bRain = false;
    inline float flRainDensity = 0.50f;
    inline float flRainOpacity = 1.0f;
    inline float flRainSpeed = 600.0f;
    inline float flRainLength = 0.10f;
    inline float flRainWidth = 1.50f;
    inline float flRainRadius = 700.0f;
    inline float flRainHeight = 500.0f;
    inline float flRainWind = 0.0f;
    inline float flRainWindDirection = 0.0f;

    inline bool bFogOverride = false;
    inline bool bFogEnabled = true;
    inline bool bFogSkybox = true;
    inline float flFogColor[3] = { 0.62f, 0.66f, 0.70f };
    inline float flFogStart = 500.0f;
    inline float flFogEnd = 4200.0f;
    inline float flFogDensity = 0.72f;

    void RequestRescan();
    void Update();
    void UpdatePrecipitation();
    void Shutdown();
    int GetMatchedMaterialCount();
    int GetMatchedLineCount();
    int GetMatchedWorldCount();
    int GetFogCvarCount();
    int GetNativeRainStatus(); // 0 off, 1 waiting entity, 2 active, 3 error
    int GetNativeRainParticleCount();
    bool HasSkyboxCvar();
    void RefreshSkyboxes();
    int GetSkyboxCount();
    const char* GetSkyboxName(int index);
}
