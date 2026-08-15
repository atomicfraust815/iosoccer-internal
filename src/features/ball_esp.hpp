#pragma once
#include "interfaces/interfaces.hpp"

namespace BallESP {
    inline bool bTrail      = true;
    inline bool bPrediction = true;
    inline int  iPredictionToggleKey = 0;

    // Experimental: bend the predicted arc with an estimated lateral (Magnus)
    // acceleration so curving shots land closer to the marker. Off by default
    // — the underlying signal is noisy and likely needs in-game tuning.

    // Size multiplier for the prediction landing marker (cross + box).
    
    inline float flPredMarkerSize = 1.0f;

    // How early the landing marker is allowed to commit/appear, in seconds of
    
    // (more advance warning, slightly less accurate on curves); lower = shows
    
    inline float flPredCommitTime = 1.6f;

    
    
    inline bool bPredZone = true;

    
    
    inline int iPredStyle = 0;
    
    inline float flPredColor[3] = { 1.0f, 0.47f, 0.0f };
    
    
    inline bool bPredAllBalls = false;

    void Run(float inputSampleTime = 0.0f);

    // Thread-safe trail snapshot. Run() publishes chronological world-space
    // samples from the game thread; EndScene consumes them without touching
    // entities or engine interfaces from the render thread.
    inline constexpr int TRAIL_RENDER_MAX_PATHS  = 32;
    inline constexpr int TRAIL_RENDER_MAX_POINTS = 112;
    struct TrailRenderPoint {
        Vector pos = {};
        unsigned long tick = 0;
        float speed = 0.0f;
    };
    struct TrailRenderPath {
        int count = 0;
        TrailRenderPoint points[TRAIL_RENDER_MAX_POINTS] = {};
    };
    struct TrailRenderSnapshot {
        int pathCount = 0;
        TrailRenderPath paths[TRAIL_RENDER_MAX_PATHS] = {};
    };
    bool GetTrailRenderSnapshot(TrailRenderSnapshot& out);

    
    
    struct GlowRenderSnapshot {
        int count = 0;
        unsigned long frameTick = 0;
        Vector positions[TRAIL_RENDER_MAX_PATHS] = {};
    };
    void CaptureGlowRenderSnapshot();
    bool GetGlowRenderSnapshot(GlowRenderSnapshot& out);

    
    
    
    int GetAllPredictions(Vector* out, int maxOut);

    
    
    
    struct MatchPred {
        Vector landing    = {};
        float  timeToLand = 0.0f;
        bool   airborne   = false;
        bool   valid      = false;
    };
    bool GetMatchPrediction(MatchPred& out);

    
    
    
    bool GetEntityVelocity(void* ent, Vector& out);

    // --- Data exposed for the Auto-GK (auto_gk.cpp) ---
    // Snapshot of the tracked MATCH ball, refreshed each Run() while BallESP or
    // AutoGK is active. Reuses the full prediction stack (filtered position,
    // game velocity, measured curve turn rate) so the GK's intercept sim gets
    // the same quality inputs as the landing prediction. valid=false when no
    // match ball is currently tracked.
    enum class BallKind : unsigned char {
        Unknown = 0,
        Match,
        Player,
        Base,
        Replay,
    };

    struct MatchBall {
        Vector pos      = {};   // filtered world position
        Vector vel      = {};   // client-estimated/interpolated velocity
        float  turnRate = 0.0f; // curve turn rate (rad/s)
        int    state    = 0;    // ball_state_t (2 = NORMAL / open play)
        int    entIdx   = -1;   // stable identity for multi-ball threat selection
        BallKind kind   = BallKind::Unknown;
        bool   held     = false;// someone is holding the ball (keeper hands, etc.)
        bool   valid    = false;
    };
    const MatchBall& GetMatchBall();

    // All currently tracked balls (for the Auto-GK "all balls" mode). Fills up
    // to maxOut entries, returns the count. Same per-ball data as MatchBall.
    int GetTrackedBalls(MatchBall* out, int maxOut);

    // sv_gravity (cached), for the GK's own ballistic intercept sim.
    float GetGravityValue();

    // Live physics/network parameters shared with AutoGK so its goal-line
    // intercept uses the same model and advances the interpolated observation
    // to the present before deciding when to dive.
    float GetLinearDragRateValue();
    float GetSpinDecayRateValue();
    float GetObservedStateDelayValue();

    // Map-adaptive field ground plane (players' feet median Z). false if no
    
    // pitch surface, not a hardcoded/assumed Z (field height varies per map).
    bool GetFieldGround(float& feetPlaneZ);

    // Local player (keeper) feet position. false if no local player.
    bool GetLocalPlayerOrigin(Vector& out);
}
