#pragma once
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include "interfaces/interfaces.hpp"




//   IVEngineClient (VEngineClient014, vtable engine.dll+0x366070):


//     GetLatency=9, GetAvgLatency=10, GetAvgLoss=11, GetAvgChoke=12, GetAvgPackets=14
// flow: FLOW_OUTGOING=0 (cliente->server), FLOW_INCOMING=1 (server->cliente).


namespace Net {
    enum { FLOW_OUTGOING = 0, FLOW_INCOMING = 1 };

    
    inline constexpr int VIDX_GET_NETCHANNELINFO = 72;   // IVEngineClient
    inline constexpr int VIDX_GET_LATENCY        = 9;    
    inline constexpr int VIDX_GET_AVG_LATENCY    = 10;   
    inline constexpr int VIDX_GET_AVG_LOSS       = 11;
    inline constexpr int VIDX_GET_AVG_CHOKE      = 12;
    inline constexpr int VIDX_GET_AVG_PACKETS    = 14;

    inline void* g_engineClient = nullptr;

    inline void* GetEngineClient() {
        if (g_engineClient) return g_engineClient;
        HMODULE h = GetModuleHandleA("engine.dll");
        if (!h) return nullptr;
        using CreateFn = void* (*)(const char*, int*);
        CreateFn cf = (CreateFn)GetProcAddress(h, "CreateInterface");
        if (!cf) return nullptr;
        g_engineClient = cf("VEngineClient014", nullptr);
        return g_engineClient;
    }

    template <typename Fn>
    inline Fn VFunc(void* inst, int idx) { return (*reinterpret_cast<Fn**>(inst))[idx]; }

    
    inline void* GetNetChannel() {
        void* ec = GetEngineClient();
        if (!ec) return nullptr;
        __try {
            using GetNCI = void* (__fastcall*)(void*);
            return VFunc<GetNCI>(ec, VIDX_GET_NETCHANNELINFO)(ec);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
    }

    
    
    inline float FlowFloat(void* nc, int vidx, int flow) {
        if (!nc) return -1.0f;
        __try {
            using Fn = float (__fastcall*)(void*, int);
            return VFunc<Fn>(nc, vidx)(nc, flow);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return -1.0f; }
    }

    
    inline float FlowFloat(int vidx, int flow) { return FlowFloat(GetNetChannel(), vidx, flow); }

    inline float GetLatency(int flow = FLOW_OUTGOING)    { return FlowFloat(VIDX_GET_LATENCY, flow); }
    inline float GetAvgLatency(int flow = FLOW_OUTGOING) { return FlowFloat(VIDX_GET_AVG_LATENCY, flow); }
    inline float GetAvgLoss(int flow = FLOW_INCOMING)    { return FlowFloat(VIDX_GET_AVG_LOSS, flow); }
    inline float GetAvgChoke(int flow = FLOW_INCOMING)   { return FlowFloat(VIDX_GET_AVG_CHOKE, flow); }
    inline float GetAvgPackets(int flow = FLOW_OUTGOING) { return FlowFloat(VIDX_GET_AVG_PACKETS, flow); }

    inline bool  Connected() { return GetNetChannel() != nullptr; }

    
    
    
    
    
    
    struct TimingSnapshot {
        bool valid = false;
        bool interpolate = true;
        int commandNumber = 0;
        float inputSampleTime = 0.0f;
        
        
        float incoming = 0.0f;
        float outgoing = 0.0f;
        float roundTrip = 0.0f;
        float lossIncoming = 0.0f;
        float lossOutgoing = 0.0f;
        float chokeIncoming = 0.0f;
        float chokeOutgoing = 0.0f;
        float packetsIncoming = 0.0f;
        float packetsOutgoing = 0.0f;
        float requestedUpdateRate = 66.0f;
        float effectiveUpdateRate = 66.0f;
        float requestedInterpRatio = 1.0f;
        float effectiveInterpRatio = 1.0f;
        float requestedInterp = 0.0f;
        float lerp = 1.0f / 66.0f;
        float maxUnlag = 1.0f;
    };

    inline SRWLOCK g_timingLock = SRWLOCK_INIT;
    inline TimingSnapshot g_timing = {};

    inline float ReadCvarFloat(const char* name, float fallback, bool* found = nullptr) {
        if (found) *found = false;
        if (!Interfaces::cvar || !name) return fallback;
        ConVar* cv = Interfaces::cvar->FindVar(name);
        if (!cv || cv == reinterpret_cast<ConVar*>(Interfaces::cvar) || !std::isfinite(cv->m_fValue))
            return fallback;
        if (found) *found = true;
        return cv->m_fValue;
    }

    inline float ClampFinite(float value, float lo, float hi, float fallback = 0.0f) {
        if (!std::isfinite(value)) value = fallback;
        return (std::max)(lo, (std::min)(value, hi));
    }

    inline void CaptureTiming(int commandNumber = 0, float inputSampleTime = 0.0f) {
        TimingSnapshot next;
        next.commandNumber = commandNumber;
        next.inputSampleTime = std::isfinite(inputSampleTime) ? inputSampleTime : 0.0f;

        
        
        
        void* const nc = GetNetChannel();
        if (nc) {
            next.incoming = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_LATENCY, FLOW_INCOMING), 0.0f, 2.0f);
            next.outgoing = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_LATENCY, FLOW_OUTGOING), 0.0f, 2.0f);
            next.roundTrip = ClampFinite(next.incoming + next.outgoing, 0.0f, 4.0f);
            next.lossIncoming = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_LOSS, FLOW_INCOMING), 0.0f, 1.0f);
            next.lossOutgoing = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_LOSS, FLOW_OUTGOING), 0.0f, 1.0f);
            next.chokeIncoming = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_CHOKE, FLOW_INCOMING), 0.0f, 1.0f);
            next.chokeOutgoing = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_CHOKE, FLOW_OUTGOING), 0.0f, 1.0f);
            next.packetsIncoming = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_PACKETS, FLOW_INCOMING), 0.0f, 1000.0f);
            next.packetsOutgoing = ClampFinite(FlowFloat(nc, VIDX_GET_AVG_PACKETS, FLOW_OUTGOING), 0.0f, 1000.0f);
            next.valid = true;
        }

        next.requestedUpdateRate = ReadCvarFloat("cl_updaterate", 66.0f);
        int effectiveRate = static_cast<int>(next.requestedUpdateRate);
        bool haveMinRate = false, haveMaxRate = false;
        const int minRate = static_cast<int>(ReadCvarFloat("sv_minupdaterate", 1.0f, &haveMinRate));
        const int maxRate = static_cast<int>(ReadCvarFloat("sv_maxupdaterate", 128.0f, &haveMaxRate));
        
        
        
        if (haveMinRate && minRate >= 1)
            effectiveRate = (std::max)(effectiveRate, minRate);
        if (haveMaxRate && maxRate >= 1)
            effectiveRate = (std::min)(effectiveRate, maxRate);
        if (effectiveRate < 1) effectiveRate = 1;
        next.effectiveUpdateRate = static_cast<float>(effectiveRate);

        next.interpolate = ReadCvarFloat("cl_interpolate", 1.0f) != 0.0f;
        next.requestedInterpRatio = ReadCvarFloat("cl_interp_ratio", 1.0f);
        float ratio = next.requestedInterpRatio;
        if (!std::isfinite(ratio) || ratio == 0.0f) ratio = 1.0f;

        bool haveMinRatio = false, haveMaxRatio = false;
        const float minRatio = ReadCvarFloat("sv_client_min_interp_ratio", -1.0f, &haveMinRatio);
        const float maxRatio = ReadCvarFloat("sv_client_max_interp_ratio", ratio, &haveMaxRatio);
        if (haveMinRatio && minRatio >= 0.0f)
            ratio = (std::max)(ratio, minRatio);
        if (haveMaxRatio && maxRatio >= 0.0f)
            ratio = (std::min)(ratio, maxRatio);
        next.effectiveInterpRatio = ratio;

        next.requestedInterp = (std::max)(0.0f, ReadCvarFloat("cl_interp", 0.0f));
        next.lerp = next.interpolate
            ? (std::max)(next.requestedInterp, ratio / next.effectiveUpdateRate)
            : 0.0f;
        next.lerp = ClampFinite(next.lerp, 0.0f, 1.0f);
        next.maxUnlag = ClampFinite(ReadCvarFloat("sv_maxunlag", 1.0f), 0.0f, 1.0f, 1.0f);
        AcquireSRWLockExclusive(&g_timingLock);
        g_timing = next;
        ReleaseSRWLockExclusive(&g_timingLock);
    }

    inline TimingSnapshot GetTiming() {
        TimingSnapshot copy;
        AcquireSRWLockShared(&g_timingLock);
        copy = g_timing;
        ReleaseSRWLockShared(&g_timingLock);
        return copy;
    }

    inline float ObservedStateDelay(float hardCap = 0.5f) {
        const TimingSnapshot t = GetTiming();
        return ClampFinite(t.incoming + t.lerp, 0.0f, hardCap);
    }

    inline float FullCommandDelay(float hardCap = 0.35f) {
        const TimingSnapshot t = GetTiming();
        return ClampFinite(t.incoming + t.outgoing + t.lerp, 0.0f, hardCap);
    }

    
    inline float PingMs() {
        const TimingSnapshot t = GetTiming();
        return t.valid ? t.roundTrip * 1000.0f : -1.0f;
    }

    
    inline float PingSec() { float p = PingMs(); return p < 0.0f ? 0.0f : p / 1000.0f; }

    
    
    
    
    
    inline bool  bCompensate = false;   
    inline float flScale     = 1.0f;    

    
    inline float LeadComp() {
        if (!bCompensate) return 0.0f;
        const TimingSnapshot timing = GetTiming();
        float c = timing.outgoing * flScale;
        if (c < 0.0f) c = 0.0f;
        if (c > 0.5f) c = 0.5f;
        return c;
    }

    
    inline bool bShowHud = false;
}
