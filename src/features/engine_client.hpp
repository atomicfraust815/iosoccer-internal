#pragma once
#include "features/net_info.hpp"   // reusa Net::GetEngineClient (VEngineClient014)
#include <Windows.h>
#include <cstdio>
#include <cstdarg>





//   ClientCmd=7 (FILTRADO), IsInGame=26, GetLevelName=51,





namespace Engine {
    inline constexpr int VIDX_CLIENTCMD              = 7;
    
    
    
    
    
    inline constexpr int VIDX_GETVIEWANGLES          = 19;
    inline constexpr int VIDX_SETVIEWANGLES          = 20;
    inline constexpr int VIDX_ISINGAME               = 26;
    inline constexpr int VIDX_GETLEVELNAME           = 51;
    inline constexpr int VIDX_EXECUTECLIENTCMD       = 102;
    inline constexpr int VIDX_CLIENTCMD_UNRESTRICTED = 106;

    struct QAng { float x, y, z; };

    template <typename Fn>
    inline Fn VFunc(void* inst, int idx) { return (*reinterpret_cast<Fn**>(inst))[idx]; }

    
    
    
    inline void SetViewAngles(float pitch, float yaw, float roll) {
        void* ec = Net::GetEngineClient();
        if (!ec) return;
        QAng a{ pitch, yaw, roll };
        __try {
            using Fn = void (__fastcall*)(void*, QAng*);
            VFunc<Fn>(ec, VIDX_SETVIEWANGLES)(ec, &a);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    inline bool GetViewAngles(float& pitch, float& yaw, float& roll) {
        void* ec = Net::GetEngineClient();
        if (!ec) return false;
        QAng a{ 0, 0, 0 };
        __try {
            using Fn = void (__fastcall*)(void*, QAng*);
            VFunc<Fn>(ec, VIDX_GETVIEWANGLES)(ec, &a);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        pitch = a.x; yaw = a.y; roll = a.z;
        return true;
    }

    
    inline void CmdRaw(const char* cmd) {
        void* ec = Net::GetEngineClient();
        if (!ec || !cmd || !cmd[0]) return;
        __try {
            using Fn = void (__fastcall*)(void*, const char*);
            VFunc<Fn>(ec, VIDX_CLIENTCMD_UNRESTRICTED)(ec, cmd);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    
    inline void CmdExec(const char* cmd) {
        void* ec = Net::GetEngineClient();
        if (!ec || !cmd || !cmd[0]) return;
        __try {
            using Fn = void (__fastcall*)(void*, const char*);
            VFunc<Fn>(ec, VIDX_EXECUTECLIENTCMD)(ec, cmd);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    // printf-style wrapper over CmdRaw.
    inline void Cmd(const char* fmt, ...) {
        char buf[512];
        va_list ap; va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        CmdRaw(buf);
    }

    inline bool IsInGame() {
        void* ec = Net::GetEngineClient();
        if (!ec) return false;
        __try {
            using Fn = bool (__fastcall*)(void*);
            return VFunc<Fn>(ec, VIDX_ISINGAME)(ec);
        } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    inline const char* GetLevelName() {
        void* ec = Net::GetEngineClient();
        if (!ec) return "";
        __try {
            using Fn = const char* (__fastcall*)(void*);
            const char* n = VFunc<Fn>(ec, VIDX_GETLEVELNAME)(ec);
            return n ? n : "";
        } __except (EXCEPTION_EXECUTE_HANDLER) { return ""; }
    }
}
