#pragma once





namespace Sound {
    enum Id { Rollover, Click, ClickRelease, Activate };

    inline bool bEnabled = true;   

    void Play(Id id);
}
