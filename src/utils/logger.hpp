#pragma once
#include <Windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <atomic>
// Leveled logging for the console window (AllocConsole/CONOUT$ in main.cpp).
// Replaces scattered raw printf("[iosoccer] ...") calls so verbosity can be
// dialed down without deleting call sites. Header-only; no separate .cpp
// needed since everything is a thin wrapper around vprintf.
namespace Log {
    enum class Level { Debug = 0, Info = 1, Warn = 2, Error = 3 };

    // Release runtime: keep actionable warnings/errors only. The many INFO
    // diagnostics remain available in source for a targeted debug build, but
    // no longer grow internal-debug.log during ordinary play.
    inline Level g_level = Level::Warn;
    inline HANDLE g_file = INVALID_HANDLE_VALUE;
    inline SRWLOCK g_fileLock = SRWLOCK_INIT;
    inline constexpr unsigned long long kMaxFileBytes = 512ull * 1024ull;
    inline std::atomic<unsigned long long> g_fileBytes{ 0 };

    inline void SetLevel(Level lvl) { g_level = lvl; }

    inline bool ReserveFileBytes(size_t bytes) {
        unsigned long long current = g_fileBytes.load(std::memory_order_relaxed);
        while (current + bytes <= kMaxFileBytes) {
            if (g_fileBytes.compare_exchange_weak(
                    current, current + bytes,
                    std::memory_order_acq_rel, std::memory_order_relaxed))
                return true;
        }
        return false;
    }

    // Crash-boundary trace for callbacks owned by the game (before full CRT
    // init). Keep calls rare (normally once per hook).
    template <size_t N>
    inline void WriteRawLiteral(const char (&line)[N]) {
        HANDLE file = g_file;
        if (file == INVALID_HANDLE_VALUE) return;
        if (!ReserveFileBytes(N - 1)) return;
        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(N - 1), &written, nullptr);
        FlushFileBuffers(file);
    }

    inline bool InitializeFile() {
        char root[MAX_PATH] = {};
        const DWORD len = GetEnvironmentVariableA(
            "LOCALAPPDATA", root, static_cast<DWORD>(sizeof(root)));
        if (!len || len >= sizeof(root)) return false;

        char dir[MAX_PATH] = {};
        sprintf_s(dir, "%s\\IOSoccer", root);
        CreateDirectoryA(dir, nullptr);

        char path[MAX_PATH] = {};
        sprintf_s(path, "%s\\internal-debug.log", dir);
        g_file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        g_fileBytes.store(0, std::memory_order_release);
        return g_file != INVALID_HANDLE_VALUE;
    }

    inline void ShutdownFile() {
        AcquireSRWLockExclusive(&g_fileLock);
        if (g_file != INVALID_HANDLE_VALUE) {
            FlushFileBuffers(g_file);
            CloseHandle(g_file);
            g_file = INVALID_HANDLE_VALUE;
        }
        ReleaseSRWLockExclusive(&g_fileLock);
    }

    inline const char* TagFor(Level lvl) {
        switch (lvl) {
            case Level::Debug: return "DBG";
            case Level::Info:  return "INF";
            case Level::Warn:  return "WRN";
            default:           return "ERR";
        }
    }

    inline void Write(Level lvl, const char* fmt, ...) {
        if (lvl < g_level) return;

        char message[2048] = {};
        va_list args;
        va_start(args, fmt);
        vsnprintf_s(message, sizeof(message), _TRUNCATE, fmt, args);
        va_end(args);

        char line[2304] = {};
        sprintf_s(line, "[iosoccer][%s][tid=%lu] %s",
            TagFor(lvl), GetCurrentThreadId(), message);
        fputs(line, stdout);
        fflush(stdout);
        OutputDebugStringA(line);

        AcquireSRWLockExclusive(&g_fileLock);
        if (g_file != INVALID_HANDLE_VALUE) {
            const size_t lineBytes = strlen(line);
            if (ReserveFileBytes(lineBytes)) {
                DWORD written = 0;
                WriteFile(g_file, line, static_cast<DWORD>(lineBytes),
                    &written, nullptr);
                FlushFileBuffers(g_file);
            }
        }
        ReleaseSRWLockExclusive(&g_fileLock);
    }
}

#define LOG_DEBUG(...) ::Log::Write(::Log::Level::Debug, __VA_ARGS__)
#define LOG_INFO(...)  ::Log::Write(::Log::Level::Info,  __VA_ARGS__)
#define LOG_WARN(...)  ::Log::Write(::Log::Level::Warn,  __VA_ARGS__)
#define LOG_ERROR(...) ::Log::Write(::Log::Level::Error, __VA_ARGS__)
