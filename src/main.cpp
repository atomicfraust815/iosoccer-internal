#include <Windows.h>
#include "offsets.hpp"
#include "interfaces/interfaces.hpp"
#include "hooks/hooks.hpp"
#include "hooks/d3d9hook.hpp"
#include "features/chams.hpp"
#include "features/world_visuals.hpp"
#include "features/ball_esp.hpp"
#include "features/game_events.hpp"
#include "features/hud_control.hpp"
#include "features/aim_shot.hpp"
#include "features/auto_gk.hpp"
#include "features/auto_defense.hpp"
#include "utils/config.hpp"
#include "utils/logger.hpp"
#include <cstdio>
#include <atomic>





static HMODULE g_hModule = nullptr;
static LPTOP_LEVEL_EXCEPTION_FILTER g_previousExceptionFilter = nullptr;

static LONG WINAPI InternalUnhandledException(EXCEPTION_POINTERS* info)
{
    const DWORD code =
        (info && info->ExceptionRecord) ?
        info->ExceptionRecord->ExceptionCode : 0;
    void* address =
        (info && info->ExceptionRecord) ?
        info->ExceptionRecord->ExceptionAddress : nullptr;

    std::uintptr_t rva = 0;
    if (g_hModule && address) {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(g_hModule);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(
            reinterpret_cast<BYTE*>(g_hModule) + dos->e_lfanew);
        const auto base = reinterpret_cast<std::uintptr_t>(g_hModule);
        const auto fault = reinterpret_cast<std::uintptr_t>(address);
        if (fault >= base &&
            fault < base + nt->OptionalHeader.SizeOfImage)
        {
            rva = fault - base;
        }
    }

    LOG_ERROR("UNHANDLED exception=0x%08lX address=%p internal_rva=0x%llX\n",
        code, address, static_cast<unsigned long long>(rva));

    if (g_previousExceptionFilter &&
        g_previousExceptionFilter != InternalUnhandledException)
    {
        return g_previousExceptionFilter(info);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}










// %LOCALAPPDATA%\IOSoccer\internal-debug.log y a OutputDebugStringA

static constexpr bool kEnableDebugConsole = false;

static void InitializeDebugConsole()
{
    if (!kEnableDebugConsole || !AllocConsole()) return;

    FILE* stream = nullptr;
    freopen_s(&stream, "CONOUT$", "w", stdout);
    freopen_s(&stream, "CONOUT$", "w", stderr);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleA("iosoccer-internal diagnostics");
}

static void PrintSelfCheck() {
    HMODULE hClient = GetModuleHandleA("client.dll");
    HMODULE hEngine = GetModuleHandleA("engine.dll");
    HMODULE hVstdlib = GetModuleHandleA("vstdlib.dll");
    HMODULE hMatSurface = GetModuleHandleA("vguimatsurface.dll");

    std::uintptr_t cmPtrAddr = Offsets::GetClientModePtrAddress(hClient);
    std::uintptr_t absVelAddr = Offsets::GetEstimateAbsVelocityAddress(hClient);
    std::uintptr_t particleCreateAddr = Offsets::GetParticleCreateAddress(hClient);
    std::uintptr_t particleStopAddr = Offsets::GetParticleStopImmediateAddress(hClient);
    std::uintptr_t particleReadAddr = Offsets::GetParticleReadConfigAddress(hClient);
    std::uintptr_t particleMgrPtrAddr = Offsets::GetParticleSystemMgrPtrAddress(hClient);

    LOG_INFO("-------- SELF CHECK --------\n");
    LOG_INFO("modules: client=%p engine=%p vstdlib=%p vguimatsurface=%p\n",
           (void*)hClient, (void*)hEngine, (void*)hVstdlib, (void*)hMatSurface);
    LOG_INFO("offsets: clientModePtr=0x%llX (%s) absVel=0x%llX (%s)\n",
           (unsigned long long)cmPtrAddr,
           Offsets::ClientModeFromPattern() ? "pattern" : "fallback",
           (unsigned long long)absVelAddr,
           Offsets::EstimateAbsVelocityFromPattern() ? "pattern" : "fallback");
    LOG_INFO("particles: create=0x%llX (%s) stopImmediate=0x%llX (%s)\n",
           (unsigned long long)particleCreateAddr,
           Offsets::ParticleCreateFromPattern() ? "pattern" : "fallback",
           (unsigned long long)particleStopAddr,
           Offsets::ParticleStopImmediateFromPattern() ? "pattern" : "fallback");
    LOG_INFO("particle PCF: readConfig=0x%llX (%s) managerPtr=0x%llX (%s)\n",
           (unsigned long long)particleReadAddr,
           Offsets::ParticleReadConfigFromPattern() ? "pattern" : "fallback",
           (unsigned long long)particleMgrPtrAddr,
           Offsets::ParticleSystemMgrFromPattern() ? "pattern" : "fallback");
    LOG_INFO("interfaces: clientMode=%p engineClient=%p localIndex=%d entityList=%p cvar=%p overlay=%p surface=%p matsys=%p\n",
           (void*)Interfaces::clientMode,
           Interfaces::engineClient,
           Interfaces::GetLocalPlayerIndex(),
           (void*)Interfaces::entityList,
           (void*)Interfaces::cvar,
           (void*)Interfaces::debugOverlay,
           (void*)Interfaces::surface,
           (void*)Interfaces::materialSystem);
    LOG_INFO("hooks: createMoveOriginal=%p\n", (void*)Hooks::oCreateMove);
    LOG_INFO("-----------------------------\n");
}







static void FullCleanupBeforeExit()
{
    if (g_previousExceptionFilter) {
        SetUnhandledExceptionFilter(g_previousExceptionFilter);
        g_previousExceptionFilter = nullptr;
    }

    Log::ShutdownFile();
}

static DWORD WINAPI MainThread(LPVOID lpParam) {
    Log::InitializeFile();
    g_previousExceptionFilter =
        SetUnhandledExceptionFilter(InternalUnhandledException);

    InitializeDebugConsole();
    LOG_INFO("diagnostics console enabled\n");
    LOG_INFO("Waiting for interfaces...\n");
    while (!Interfaces::Initialize()) {
        Sleep(1000);
    }

    LOG_INFO("Initializing overlay...\n");
    bool d3dOk = D3D9Hook::Initialize();
    if (!d3dOk) {
        LOG_ERROR("D3D9Hook::Initialize FAILED — aborting init\n");
        Interfaces::Shutdown();
        FullCleanupBeforeExit();
        return 0;
    }

    if (!D3D9Hook::PrepareUiRuntime()) {
        LOG_ERROR("D3D9Hook::PrepareUiRuntime FAILED\n");
        D3D9Hook::Shutdown();
        Interfaces::Shutdown();
        FullCleanupBeforeExit();
        return 0;
    }

    if (!Config::Load())
        LOG_INFO("No config found at %s, using defaults\n", Config::GetPath());

    LOG_INFO("feature state: aim=%s keeper=%s (toggle=%d) defense=%s (toggle=%d)\n",
        AimShot::bEnabled ? "on" : "off",
        AutoGK::bEnabled ? "on" : "off", AutoGK::iToggleKey,
        AutoDefense::bEnabled ? "on" : "off", AutoDefense::iToggleKey);

    LOG_INFO("Installing hooks...\n");
    bool hooksOk = Hooks::Install();
    if (!hooksOk) {
        LOG_ERROR("Hooks::Install FAILED — aborting init\n");
        D3D9Hook::Shutdown();
        Interfaces::Shutdown();
        FullCleanupBeforeExit();
        return 0;
    }
    Chams::Initialize();   // model-render hook (chams stay off until enabled)
    GameEvents::Init();     // suscribe a goal/kickoff/set_piece/foul
    PrintSelfCheck();

    D3D9Hook::SetRuntimeReady(true);

    LOG_INFO("INS=show menu  END=unload\n");
    while (!(GetAsyncKeyState(VK_END) & 0x8000)) {
        Sleep(50);
    }

    LOG_INFO("Unloading...\n");
    D3D9Hook::SetRuntimeReady(false);
    Config::Save();
    GameEvents::Shutdown();   
    Chams::Shutdown();
    Hooks::Uninstall();
    HudControl::bForceHideNames = false;
    HudControl::bHideHud = false;
    HudControl::Apply();
    D3D9Hook::Shutdown();
    WorldVisuals::Shutdown();
    Interfaces::Shutdown();

    
    LOG_INFO("unload: final cleanup\n");
    if (kEnableDebugConsole) FreeConsole();
    FullCleanupBeforeExit();

    
    
    
    
    ExitThread(0);
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD dwReason, LPVOID lpReserved) {
    if (dwReason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
        if (!hThread) return FALSE;
        CloseHandle(hThread);
    }
    return TRUE;
}
