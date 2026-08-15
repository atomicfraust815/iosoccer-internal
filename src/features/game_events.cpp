#include "features/game_events.hpp"
#include "utils/logger.hpp"
#include <Windows.h>
#include <cstdio>
#include <cstring>



namespace {
    class IGameEvent {
    public:
        virtual ~IGameEvent() {}                                                   // 0
        virtual const char* GetName() const = 0;                                   // 1
        virtual bool  IsReliable() const = 0;                                      // 2
        virtual bool  IsLocal() const = 0;                                         // 3
        virtual bool  IsEmpty(const char* k = nullptr) = 0;                        // 4
        virtual bool  GetBool(const char* k = nullptr, bool d = false) const = 0;  // 5
        virtual int   GetInt(const char* k = nullptr, int d = 0) const = 0;        // 6
        virtual float GetFloat(const char* k = nullptr, float d = 0.0f) const = 0; // 7
        virtual const char* GetString(const char* k = nullptr, const char* d = "") const = 0; // 8
    };

    class IGameEventListener2 {
    public:
        virtual ~IGameEventListener2() {}
        virtual void FireGameEvent(IGameEvent* ev) = 0;   
    };

    class IGameEventManager2 {
    public:
        virtual ~IGameEventManager2() {}                                           // 0
        virtual int  LoadEventsFromFile(const char*) = 0;                          // 1
        virtual void Reset() = 0;                                                  // 2
        virtual bool AddListener(IGameEventListener2*, const char* name, bool serverSide) = 0; // 3
        virtual bool FindListener(IGameEventListener2*, const char* name) = 0;     // 4
        virtual void RemoveListener(IGameEventListener2*) = 0;                     // 5
        // (resto no usado)
    };

    IGameEventManager2* g_mgr = nullptr;

    void PushEvent(const char* text) {
        GameEvents::Ev& e = GameEvents::g_recent[GameEvents::g_head];
        snprintf(e.text, sizeof(e.text), "%s", text);
        e.time = GetTickCount();
        GameEvents::g_head = (GameEvents::g_head + 1) % GameEvents::MAX;
        if (GameEvents::g_count < GameEvents::MAX) GameEvents::g_count++;
    }

    // foul_type_t (ball.h): 2=amarilla, 3=2da amarilla, 4=roja directa.
    enum { FOUL_YELLOW = 2, FOUL_SECOND_YELLOW = 3, FOUL_RED = 4 };

    
    
    void PushCardEvent(int foulType) {
        if (foulType == FOUL_YELLOW) PushEvent("AMARILLA");
        else if (foulType == FOUL_SECOND_YELLOW) PushEvent("2da AMARILLA (roja)");
        else if (foulType == FOUL_RED) PushEvent("ROJA");
    }

    
    
    
    class Listener : public IGameEventListener2 {
    public:
        void FireGameEvent(IGameEvent* ev) override {
            if (!ev) return;
            const char* name = nullptr;
            __try { name = ev->GetName(); } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
            if (!name) return;

            const DWORD now = GetTickCount();
            char buf[64];
            if (!strcmp(name, "goal")) {
                int team = 0;
                __try { team = ev->GetInt("scoring_team", 0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                GameEvents::g_lastGoalMs = now;
                GameEvents::g_lastScoringTeam = team;
                snprintf(buf, sizeof(buf), "GOAL - team %d", team);
                PushEvent(buf);
            } else if (!strcmp(name, "kickoff")) {
                int team = 0;
                __try { team = ev->GetInt("team", 0); } __except (EXCEPTION_EXECUTE_HANDLER) {}
                GameEvents::g_lastKickoffMs = now;
                snprintf(buf, sizeof(buf), "Kickoff (eq. %d)", team);
                PushEvent(buf);
            } else if (!strcmp(name, "set_piece")) {
                PushEvent("Set piece");
            } else if (!strcmp(name, "foul")) {
                int foulType = 0;
                __try { foulType = ev->GetInt("foul_type", 0); }
                __except (EXCEPTION_EXECUTE_HANDLER) {}
                if (foulType == FOUL_YELLOW || foulType == FOUL_SECOND_YELLOW || foulType == FOUL_RED)
                    PushCardEvent(foulType);
                
            }
        }
    };
    Listener g_listener;
}

namespace GameEvents {
    void Init() {
        if (bInited) return;
        HMODULE h = GetModuleHandleA("engine.dll");
        if (!h) return;
        using CreateFn = void* (*)(const char*, int*);
        CreateFn cf = (CreateFn)GetProcAddress(h, "CreateInterface");
        if (!cf) return;
        g_mgr = (IGameEventManager2*)cf("GAMEEVENTSMANAGER002", nullptr);
        if (!g_mgr) { LOG_WARN("GameEvents: manager null\n"); return; }

        const char* evs[] = { "goal", "kickoff", "set_piece", "foul" };
        int ok = 0;
        for (const char* e : evs) {
            __try { if (g_mgr->AddListener(&g_listener, e, false)) ok++; }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        bInited = true;
        LOG_INFO("GameEvents: manager=%p listeners registrados=%d\n", (void*)g_mgr, ok);
    }

    void Shutdown() {
        if (g_mgr && bInited) {
            __try { g_mgr->RemoveListener(&g_listener); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        }
        g_mgr = nullptr;
        bInited = false;
    }
}
