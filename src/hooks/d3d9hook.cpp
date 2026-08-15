#include "d3d9hook.hpp"
#include "utils/memory.hpp"
#include "utils/iat_hook.hpp"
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
#include "features/view.hpp"
#include "utils/config.hpp"
#include "utils/ui_state.hpp"
#include "utils/logger.hpp"

#include <Windows.h>
#include <shellapi.h>
#include <d3d9.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <atomic>
#include <algorithm>
#include <vector>
#include <cmath>
#include <cfloat>
#include <cstring>
#include <cstdio>

#include "thirdparty/imgui/imgui.h"
#include "thirdparty/imgui/imgui_internal.h"   
#include "thirdparty/imgui/imgui_impl_dx9.h"
#include "thirdparty/imgui/imgui_impl_win32.h"
#include "thirdparty/fonts/menu_fonts.h"       // Intermedium (OTF) + LexendDeca (TTF) embebidos
#include "resources/ui_resources.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "windowscodecs.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// D3D9 device hook + ImGui overlay. Device pointer is a shaderapidx9.dll global
// (IDA: qword_1800A5190, RVA 0xA5190). We in-place hook its vtable EndScene(42)

//
// Source's legacy mouse-look recenters the OS cursor via SetCursorPos every
// frame and reads the delta back via GetCursorPos, which fights ImGui for the
// cursor (visible as the "recenters itself" bug) and eats clicks. We neutralize
// that via IAT hooks on SetCursorPos/GetCursorPos/ClipCursor (data-table swap,

// raw input is in use.
namespace D3D9Hook {

    static constexpr std::uintptr_t DEVICE_GLOBAL_RVA = 0xA5190;
    static constexpr size_t kEndSceneIndex = 42;
    static constexpr size_t kResetIndex = 16;
    using EndSceneFn = HRESULT(__stdcall*)(IDirect3DDevice9*);
    using ResetFn = HRESULT(__stdcall*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);

    static VMT_Hook   g_deviceHook;
    static EndSceneFn g_oEndScene = nullptr;
    
    
    
    
    
    static VMT_Hook   g_resetHook;
    static ResetFn    g_oReset = nullptr;
    static std::atomic<bool> g_unloading{false};
    static std::atomic<bool> g_runtimeReady{false};
    static std::atomic<int>  g_inScene{0};

    static bool     g_imguiInit   = false;
    static bool     g_imguiFailed = false;
    static bool     g_uiPrepared  = false;
    static bool     g_menuVisible = true;
    static bool     g_windowFocused = true;
    static HWND     g_hwnd        = nullptr;
    static WNDPROC  g_oWndProc    = nullptr;

    static ImFont*  g_fontText   = nullptr;  
    static ImFont*  g_fontHeader = nullptr;  // LexendDeca (titulos / jerarquia)
    static ImFont*  g_fontIcons  = nullptr;  
    static IDirect3DTexture9* g_texBall = nullptr;
    static IDirect3DTexture9* g_texGkGlove = nullptr;
    static IDirect3DTexture9* g_texLambda = nullptr;
    static IDirect3DTexture9* g_texExperimental = nullptr;
    static bool g_uiTexturesDisabled = false;
    
    
    
    static constexpr bool kEnableUiTextureResources = true;
    
    
    
    
    
    static constexpr bool kEnableFontRasterization = true;

    static IDirect3DTexture9* LoadPngResourceTexture(IDirect3DDevice9* dev, int resourceId,
                                                      bool monochromeMask,
                                                      UINT targetWidth = 0,
                                                      UINT targetHeight = 0,
                                                      float cropLeft = 0.0f,
                                                      float cropTop = 0.0f,
                                                      float cropRight = 1.0f,
                                                      float cropBottom = 1.0f,
                                                      bool luminanceMask = false) {
        if (!dev) return nullptr;

        HMODULE self = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&LoadPngResourceTexture), &self);
        if (!self) return nullptr;

        HRSRC resource = FindResourceA(self, MAKEINTRESOURCEA(resourceId), RT_RCDATA);
        if (!resource) return nullptr;
        HGLOBAL loaded = LoadResource(self, resource);
        const DWORD resourceSize = SizeofResource(self, resource);
        BYTE* resourceData = loaded ? static_cast<BYTE*>(LockResource(loaded)) : nullptr;
        if (!resourceData || resourceSize == 0) return nullptr;

        struct ComScope {
            HRESULT hr;
            bool mustUninitialize;
            ComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)),
                         mustUninitialize(SUCCEEDED(hr)) {}
            ~ComScope() { if (mustUninitialize) CoUninitialize(); }
        } com;
        if (FAILED(com.hr) && com.hr != RPC_E_CHANGED_MODE) return nullptr;

        using Microsoft::WRL::ComPtr;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICBitmapClipper> clipper;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;

        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr)) hr = factory->CreateStream(&stream);
        if (SUCCEEDED(hr)) hr = stream->InitializeFromMemory(resourceData, resourceSize);
        if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromStream(stream.Get(), nullptr,
                                                                 WICDecodeMetadataCacheOnLoad, &decoder);
        if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
        if (FAILED(hr)) return nullptr;

        UINT sourceWidth = 0, sourceHeight = 0;
        if (FAILED(frame->GetSize(&sourceWidth, &sourceHeight)) ||
            sourceWidth == 0 || sourceHeight == 0)
            return nullptr;

        IWICBitmapSource* bitmapSource = frame.Get();
        const bool cropped = cropLeft > 0.0f || cropTop > 0.0f ||
                             cropRight < 1.0f || cropBottom < 1.0f;
        if (cropped) {
            LONG left = (LONG)(sourceWidth * cropLeft + 0.5f);
            LONG top = (LONG)(sourceHeight * cropTop + 0.5f);
            LONG right = (LONG)(sourceWidth * cropRight + 0.5f);
            LONG bottom = (LONG)(sourceHeight * cropBottom + 0.5f);
            if (left < 0) left = 0;
            if (top < 0) top = 0;
            if (right > (LONG)sourceWidth) right = (LONG)sourceWidth;
            if (bottom > (LONG)sourceHeight) bottom = (LONG)sourceHeight;
            WICRect rect = { left, top, right - left, bottom - top };
            if (rect.Width <= 0 || rect.Height <= 0 ||
                FAILED(factory->CreateBitmapClipper(&clipper)) ||
                FAILED(clipper->Initialize(bitmapSource, &rect)))
                return nullptr;
            bitmapSource = clipper.Get();
        }

        if (targetWidth > 0 && targetHeight > 0) {
            if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
                FAILED(scaler->Initialize(bitmapSource, targetWidth, targetHeight,
                                          WICBitmapInterpolationModeFant)))
                return nullptr;
            bitmapSource = scaler.Get();
        }

        if (FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(bitmapSource, GUID_WICPixelFormat32bppBGRA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)))
            return nullptr;

        UINT width = 0, height = 0;
        if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0) return nullptr;

        const UINT stride = width * 4;
        std::vector<BYTE> pixels((size_t)stride * height);
        if (FAILED(converter->CopyPixels(nullptr, stride, (UINT)pixels.size(), pixels.data()))) return nullptr;

        if (monochromeMask && luminanceMask) {
            unsigned int brightest = 1;
            for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                const unsigned int luminance = (std::max)(
                    (unsigned int)pixels[i + 0],
                    (std::max)((unsigned int)pixels[i + 1],
                               (unsigned int)pixels[i + 2]));
                if (luminance > brightest) brightest = luminance;
            }
            for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                const unsigned int luminance = (std::max)(
                    (unsigned int)pixels[i + 0],
                    (std::max)((unsigned int)pixels[i + 1],
                               (unsigned int)pixels[i + 2]));
                pixels[i + 3] = luminance <= 2
                    ? 0 : (BYTE)((luminance * 255u + brightest / 2u) / brightest);
                pixels[i + 0] = 255;
                pixels[i + 1] = 255;
                pixels[i + 2] = 255;
            }
        } else if (monochromeMask) {
            for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                if (pixels[i + 3] <= 8) {
                    pixels[i + 3] = 0;
                } else {
                    pixels[i + 0] = 255;
                    pixels[i + 1] = 255;
                    pixels[i + 2] = 255;
                }
            }
        }

        IDirect3DTexture9* texture = nullptr;
        hr = dev->CreateTexture(width, height, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8,
                                D3DPOOL_DEFAULT, &texture, nullptr);
        if (FAILED(hr) || !texture) return nullptr;

        D3DLOCKED_RECT lock{};
        hr = texture->LockRect(0, &lock, nullptr, D3DLOCK_DISCARD);
        if (FAILED(hr)) {
            texture->Release();
            return nullptr;
        }
        for (UINT row = 0; row < height; ++row) {
            memcpy(static_cast<BYTE*>(lock.pBits) + (size_t)row * lock.Pitch,
                   pixels.data() + (size_t)row * stride, stride);
        }
        texture->UnlockRect(0);
        return texture;
    }

    static IDirect3DTexture9* SafeLoadPngResourceTexture(
        IDirect3DDevice9* dev, int resourceId, bool monochromeMask,
        UINT targetWidth = 0, UINT targetHeight = 0,
        float cropLeft = 0.0f, float cropTop = 0.0f,
        float cropRight = 1.0f, float cropBottom = 1.0f,
        bool luminanceMask = false) {
        __try {
            return LoadPngResourceTexture(
                dev, resourceId, monochromeMask, targetWidth, targetHeight,
                cropLeft, cropTop, cropRight, cropBottom, luminanceMask);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log::WriteRawLiteral("[iosoccer][RAW] UI texture loader exception\n");
            g_uiTexturesDisabled = true;
            return nullptr;
        }
    }

    static void LoadUiTextures(IDirect3DDevice9* dev) {
        // Resource/WIC loading is cosmetic and is the current manual-map crash
        
        // fallbacks until these assets are moved out of Win32 resources.
        if (!kEnableUiTextureResources) {
            g_uiTexturesDisabled = true;
            return;
        }
        if (g_uiTexturesDisabled) return;
        Log::WriteRawLiteral("[iosoccer][RAW] UI textures: ball begin\n");
        if (!g_texBall)
            g_texBall = SafeLoadPngResourceTexture(dev, IDR_UI_BALL_PNG, false);
        if (g_uiTexturesDisabled) return;
        Log::WriteRawLiteral("[iosoccer][RAW] UI textures: ball complete\n");
        if (!g_texGkGlove)
            g_texGkGlove = SafeLoadPngResourceTexture(dev, IDR_UI_GK_GLOVE_PNG, true,
                                                      22, 26, 0.16f, 0.10f, 0.84f, 0.90f);
        if (g_uiTexturesDisabled) return;
        Log::WriteRawLiteral("[iosoccer][RAW] UI textures: glove complete\n");
        if (!g_texLambda)
            g_texLambda = SafeLoadPngResourceTexture(dev, IDR_UI_LAMBDA_PNG, true,
                                                     28, 29, 0.10f, 0.08f, 0.93f, 0.94f);
        if (g_uiTexturesDisabled) return;
        Log::WriteRawLiteral("[iosoccer][RAW] UI textures: lambda complete\n");
        if (!g_texExperimental)
            g_texExperimental = SafeLoadPngResourceTexture(
                dev, IDR_UI_EXPERIMENTAL_PNG, true,
                24, 24, 0.0f, 0.0f, 1.0f, 1.0f, true);
        if (g_uiTexturesDisabled) return;
        Log::WriteRawLiteral("[iosoccer][RAW] UI textures: complete\n");
    }

    static void ReleaseUiTextures() {
        if (g_texBall) { g_texBall->Release(); g_texBall = nullptr; }
        if (g_texGkGlove) { g_texGkGlove->Release(); g_texGkGlove = nullptr; }
        if (g_texLambda) { g_texLambda->Release(); g_texLambda = nullptr; }
        if (g_texExperimental) { g_texExperimental->Release(); g_texExperimental = nullptr; }
    }

    // ------------------------------------------------------------------
    // Input-fighting fix: swallow the engine's cursor recenter/read calls
    
    // code-byte trampoline).
    // ------------------------------------------------------------------
    using SetCursorPosFn = BOOL(WINAPI*)(int, int);
    using GetCursorPosFn = BOOL(WINAPI*)(LPPOINT);
    using ClipCursorFn   = BOOL(WINAPI*)(const RECT*);
    using SetCursorFn    = HCURSOR(WINAPI*)(HCURSOR);

    static SetCursorPosFn g_oSetCursorPos = nullptr;
    static GetCursorPosFn g_oGetCursorPos = nullptr;
    static ClipCursorFn   g_oClipCursor   = nullptr;
    static SetCursorFn    g_oSetCursor    = nullptr;
    static std::vector<IatHook::Patch> g_inputPatches;
    static POINT g_frozenPos = { 0, 0 };
    static bool g_overlayOwnsOsCursor = false;
    static int g_showCursorRestoreCount = 0;
    static HCURSOR g_savedOsCursor = nullptr;

    // ------------------------------------------------------------------
    // Virtual cursor: the engine may confine/recenter the OS cursor via a
    // path we can't reach through IAT (dynamic GetProcAddress, ordinal
    // import, or another module). Raw input mouse deltas (WM_INPUT) come
    // straight from the HID driver and are unaffected by ClipCursor/
    // SetCursorPos, so we track our own on-screen position from those
    // deltas and hand it to ImGui directly, sidestepping the fight
    
    // ------------------------------------------------------------------
    static POINT g_virtualMouse = { 0, 0 };

    static bool MenuOwnsCursor() {
        return VisualMaster::bVisible && g_menuVisible && g_windowFocused;
    }

    static void ClampVirtualMouse() {
        RECT rc;
        if (!g_hwnd || !GetClientRect(g_hwnd, &rc)) return;
        if (g_virtualMouse.x < 0) g_virtualMouse.x = 0;
        if (g_virtualMouse.y < 0) g_virtualMouse.y = 0;
        if (g_virtualMouse.x > rc.right) g_virtualMouse.x = rc.right;
        if (g_virtualMouse.y > rc.bottom) g_virtualMouse.y = rc.bottom;
    }

    static void ResetVirtualMouse() {
        RECT rc;
        if (g_hwnd && GetClientRect(g_hwnd, &rc)) {
            g_virtualMouse.x = (rc.right - rc.left) / 2;
            g_virtualMouse.y = (rc.bottom - rc.top) / 2;
        } else {
            g_virtualMouse.x = 640; g_virtualMouse.y = 360;
        }
    }

    static void UpdateVirtualMouseFromRawInput(LPARAM lParam) {
        UINT size = 0;
        GetRawInputData((HRAWINPUT)lParam, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
        if (size == 0 || size > sizeof(RAWINPUT)) return;
        BYTE buffer[sizeof(RAWINPUT)];
        if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER)) != size) return;
        auto* ri = reinterpret_cast<RAWINPUT*>(buffer);
        if (ri->header.dwType != RIM_TYPEMOUSE) return;
        if (ri->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) return;   // only handle relative deltas

        g_virtualMouse.x += ri->data.mouse.lLastX;
        g_virtualMouse.y += ri->data.mouse.lLastY;

        ClampVirtualMouse();
    }

    static BOOL WINAPI hkSetCursorPos(int x, int y) {
        if (MenuOwnsCursor()) return TRUE;   // swallow the engine's recenter
        return g_oSetCursorPos ? g_oSetCursorPos(x, y) : SetCursorPos(x, y);
    }
    static BOOL WINAPI hkGetCursorPos(LPPOINT p) {
        if (MenuOwnsCursor()) {
            if (p) *p = g_frozenPos;      // report "no movement" to the engine
            return TRUE;
        }
        return g_oGetCursorPos ? g_oGetCursorPos(p) : GetCursorPos(p);
    }
    static BOOL WINAPI hkClipCursor(const RECT* r) {
        if (MenuOwnsCursor()) return ClipCursor(nullptr);   
        return g_oClipCursor ? g_oClipCursor(r) : ClipCursor(r);
    }
    static HCURSOR WINAPI hkSetCursor(HCURSOR cursor) {
        // Some Source modules call SetCursor directly after WM_SETCURSOR. Block
        // those restores too, otherwise the OS arrow appears beside ImGui's.
        if (MenuOwnsCursor())
            return g_oSetCursor ? g_oSetCursor(nullptr) : ::SetCursor(nullptr);
        return g_oSetCursor ? g_oSetCursor(cursor) : ::SetCursor(cursor);
    }

    static void TryHookInputIn(HMODULE mod) {
        if (!mod) return;
        IatHook::Patch p;
        if (IatHook::Hook(mod, "user32.dll", "SetCursorPos", (void*)hkSetCursorPos, p)) {
            g_inputPatches.push_back(p);
            if (!g_oSetCursorPos) g_oSetCursorPos = (SetCursorPosFn)p.orig;
        }
        if (IatHook::Hook(mod, "user32.dll", "GetCursorPos", (void*)hkGetCursorPos, p)) {
            g_inputPatches.push_back(p);
            if (!g_oGetCursorPos) g_oGetCursorPos = (GetCursorPosFn)p.orig;
        }
        if (IatHook::Hook(mod, "user32.dll", "ClipCursor", (void*)hkClipCursor, p)) {
            g_inputPatches.push_back(p);
            if (!g_oClipCursor) g_oClipCursor = (ClipCursorFn)p.orig;
        }
        if (IatHook::Hook(mod, "user32.dll", "SetCursor", (void*)hkSetCursor, p)) {
            g_inputPatches.push_back(p);
            if (!g_oSetCursor) g_oSetCursor = (SetCursorFn)p.orig;
        }
    }

    static void InstallInputHooks() {
        const char* mods[] = { "engine.dll", "client.dll", "vguimatsurface.dll", "vgui2.dll",
                               "inputsystem.dll", "shaderapidx9.dll" };
        for (const char* m : mods) TryHookInputIn(GetModuleHandleA(m));
        LOG_INFO("Input: patched %d IAT slot(s) (SetCursorPos=%p GetCursorPos=%p ClipCursor=%p SetCursor=%p)\n",
               (int)g_inputPatches.size(), (void*)g_oSetCursorPos, (void*)g_oGetCursorPos,
               (void*)g_oClipCursor, (void*)g_oSetCursor);
    }

    static void RemoveInputHooks() {
        for (auto& p : g_inputPatches) IatHook::Unhook(p);
        g_inputPatches.clear();
    }

    static HCURSOR SetOsCursor(HCURSOR cursor) {
        return g_oSetCursor ? g_oSetCursor(cursor) : ::SetCursor(cursor);
    }

    
    // Windows cursor. ShowCursor is a counter rather than a boolean: remember
    // every decrement and undo exactly those decrements when ownership ends.
    // We also restore the previous HCURSOR; changing only the visibility
    // counter would leave the nullptr installed by the overlay.
    static void AcquireOverlayCursor() {
        if (g_overlayOwnsOsCursor) return;

        g_savedOsCursor = SetOsCursor(nullptr);
        g_showCursorRestoreCount = 0;
        for (int guard = 0; guard < 16; ++guard) {
            const int displayCount = ::ShowCursor(FALSE);
            ++g_showCursorRestoreCount;
            if (displayCount < 0) break;
        }
        g_overlayOwnsOsCursor = true;
    }

    static void ReleaseOverlayCursor() {
        if (!g_overlayOwnsOsCursor) return;

        for (int i = 0; i < g_showCursorRestoreCount; ++i)
            ::ShowCursor(TRUE);
        g_showCursorRestoreCount = 0;

        SetOsCursor(g_savedOsCursor);
        g_savedOsCursor = nullptr;
        g_overlayOwnsOsCursor = false;
    }

    static void UpdateOverlayCursorOwnership(bool shouldOwn) {
        if (shouldOwn) AcquireOverlayCursor();
        else ReleaseOverlayCursor();
    }

    // ------------------------------------------------------------------
    static LRESULT CALLBACK hkWndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
        if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
            g_windowFocused = msg == WM_SETFOCUS;
            if (g_imguiInit && ImGui::GetCurrentContext()) {
                ImGui_ImplWin32_WndProcHandler(h, msg, w, l);
                if (msg == WM_KILLFOCUS) {
                    ImGui::GetIO().ClearInputMouse();
                    ReleaseOverlayCursor();
                } else {
                    ClampVirtualMouse();
                }
            }
            return CallWindowProcW(g_oWndProc, h, msg, w, l);
        }

        if (MenuOwnsCursor()) {
            if (msg == WM_INPUT) {
                UpdateVirtualMouseFromRawInput(l);
                return 0; // raw position is submitted exactly once in EndScene
            }
            if (msg == WM_SETCURSOR) {
                if (g_oSetCursor) g_oSetCursor(nullptr); else ::SetCursor(nullptr);
                return TRUE;
            }
            // Do not feed the recentered OS position into ImGui. Mixing this
            // stream with g_virtualMouse caused two cursors and unstable drags.
            if (msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE ||
                msg == WM_MOUSELEAVE || msg == WM_NCMOUSELEAVE)
                return 0;
            ImGui_ImplWin32_WndProcHandler(h, msg, w, l);
            ImGuiIO& io = ImGui::GetIO();
            switch (msg) {
                case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
                case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN:
                case WM_MBUTTONUP: case WM_XBUTTONDOWN: case WM_XBUTTONUP:
                case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
                    return 0;
                case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
                case WM_SYSKEYDOWN: case WM_SYSKEYUP:
                    if (io.WantCaptureKeyboard) return 0;
                    break;
            }
        }
        return CallWindowProcW(g_oWndProc, h, msg, w, l);
    }

    
    static ImVec4 ACC   = ImVec4(0.608f, 0.831f, 0.353f, 1.0f);
    static ImVec4 ACCd  = ImVec4(0.31f,  0.43f,  0.19f,  1.0f);
    static const ImU32  MENU_BG_MAIN  = IM_COL32(29, 30, 34, 255);
    static const ImU32  MENU_BG_DARK  = IM_COL32(19, 20, 22, 255);
    static const ImU32  MENU_BG_PANEL = IM_COL32(15, 16, 18, 255);
    static const ImU32  MENU_BORDER   = IM_COL32(38, 40, 44, 255);
    static ImU32 MENU_ACCENT = IM_COL32(155, 212, 90, 255);
    static void UpdateAccentPalette() {
        auto channel = [](float value, float fallback) {
            if (!_finite(value)) value = fallback;
            return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
        };
        const float r = channel(UiState::flAccent[0], 0.608f);
        const float g = channel(UiState::flAccent[1], 0.831f);
        const float b = channel(UiState::flAccent[2], 0.353f);
        UiState::flAccent[0] = r; UiState::flAccent[1] = g; UiState::flAccent[2] = b;
        ACC = ImVec4(r, g, b, 1.0f);
        ACCd = ImVec4(r * 0.51f, g * 0.51f, b * 0.51f, 1.0f);
        MENU_ACCENT = IM_COL32((int)(r * 255.0f + 0.5f), (int)(g * 255.0f + 0.5f),
                               (int)(b * 255.0f + 0.5f), 255);
    }
    static ImU32 AccentColor(float brightness, int alpha) {
        auto byte = [brightness](float v) {
            int out = (int)(v * brightness * 255.0f + 0.5f);
            return out < 0 ? 0 : (out > 255 ? 255 : out);
        };
        return IM_COL32(byte(ACC.x), byte(ACC.y), byte(ACC.z), alpha);
    }
    static void ApplyMenuTheme() {
        UpdateAccentPalette();
        ImGuiStyle& st = ImGui::GetStyle();
        ImVec4* c = st.Colors;

        c[ImGuiCol_WindowBg]           = ImVec4(0.059f, 0.063f, 0.071f, 0.99f);
        c[ImGuiCol_ChildBg]            = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        c[ImGuiCol_PopupBg]            = ImVec4(0.071f, 0.075f, 0.082f, 0.99f);
        c[ImGuiCol_Border]             = ImVec4(0.15f, 0.16f, 0.18f, 0.78f);
        c[ImGuiCol_BorderShadow]       = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

        c[ImGuiCol_FrameBg]            = ImVec4(0.090f, 0.094f, 0.106f, 1.0f);
        c[ImGuiCol_FrameBgHovered]     = ImVec4(0.125f, 0.132f, 0.145f, 1.0f);
        c[ImGuiCol_FrameBgActive]      = ImVec4(0.15f, 0.16f, 0.17f, 1.0f);

        c[ImGuiCol_ScrollbarBg]        = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        c[ImGuiCol_ScrollbarGrab]      = ImVec4(0.16f, 0.17f, 0.18f, 0.9f);
        c[ImGuiCol_ScrollbarGrabHovered] = ACCd;
        c[ImGuiCol_ScrollbarGrabActive]  = ACC;

        c[ImGuiCol_CheckMark]          = ACC;
        c[ImGuiCol_SliderGrab]         = ACC;
        c[ImGuiCol_SliderGrabActive]   = ACC;

        c[ImGuiCol_Button]             = ImVec4(0.090f, 0.094f, 0.106f, 1.0f);
        c[ImGuiCol_ButtonHovered]      = ImVec4(0.14f, 0.15f, 0.16f, 1.0f);
        c[ImGuiCol_ButtonActive]       = ACCd;

        c[ImGuiCol_Header]             = ImVec4(0.11f, 0.12f, 0.13f, 1.0f);
        c[ImGuiCol_HeaderHovered]      = ImVec4(0.16f, 0.17f, 0.18f, 1.0f);
        c[ImGuiCol_HeaderActive]       = ACCd;

        c[ImGuiCol_Separator]          = ImVec4(0.15f, 0.16f, 0.18f, 0.8f);
        c[ImGuiCol_SeparatorHovered]   = ACCd;
        c[ImGuiCol_SeparatorActive]    = ACC;

        c[ImGuiCol_Text]               = ImVec4(0.88f, 0.89f, 0.91f, 1.0f);
        c[ImGuiCol_TextDisabled]       = ImVec4(0.34f, 0.35f, 0.38f, 1.0f);

        c[ImGuiCol_PlotLines]          = ACC;
        c[ImGuiCol_PlotHistogram]      = ACC;

        st.WindowRounding    = 10.0f;
        st.FrameRounding     = 5.0f;
        st.GrabRounding      = 6.0f;
        st.ScrollbarRounding = 6.0f;
        st.ChildRounding     = 8.0f;
        st.PopupRounding     = 6.0f;
        st.WindowBorderSize  = 1.0f;
        st.FrameBorderSize   = 0.0f;
        st.ScrollbarSize     = 7.0f;
    }

    static bool SafeInitWin32Backend(HWND hwnd) {
        __try {
            return ImGui_ImplWin32_Init(hwnd);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log::WriteRawLiteral("[iosoccer][RAW] ImGui Win32 backend exception\n");
            return false;
        }
    }

    static ImGuiContext* SafeCreateImGuiContext() {
        __try {
            IMGUI_CHECKVERSION();
            return ImGui::CreateContext();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log::WriteRawLiteral("[iosoccer][RAW] ImGui context exception\n");
            return nullptr;
        }
    }

    static void* ImGuiProcessHeapAlloc(size_t size, void*) {
        return size ? HeapAlloc(GetProcessHeap(), 0, size) : nullptr;
    }

    static void ImGuiProcessHeapFree(void* ptr, void*) {
        if (ptr)
            HeapFree(GetProcessHeap(), 0, ptr);
    }

    static bool SafeInitDX9Backend(IDirect3DDevice9* dev) {
        __try {
            return ImGui_ImplDX9_Init(dev);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log::WriteRawLiteral("[iosoccer][RAW] ImGui DX9 backend exception\n");
            return false;
        }
    }

    static ImFont* SafeAddDefaultFont(ImFontAtlas* atlas) {
        __try {
            
            
            
            
            return atlas ? atlas->AddFontDefaultBitmap() : nullptr;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log::WriteRawLiteral("[iosoccer][RAW] ImGui default font exception\n");
            return nullptr;
        }
    }

    static DWORD g_fontExceptionCode = 0;
    static void* g_fontExceptionAddress = nullptr;

    static LONG CaptureFontException(EXCEPTION_POINTERS* exceptionInfo) {
        if (exceptionInfo && exceptionInfo->ExceptionRecord) {
            g_fontExceptionCode = exceptionInfo->ExceptionRecord->ExceptionCode;
            g_fontExceptionAddress = exceptionInfo->ExceptionRecord->ExceptionAddress;
        }
        return EXCEPTION_EXECUTE_HANDLER;
    }

    static void LogCapturedFontException(const char* stage) {
        MEMORY_BASIC_INFORMATION mbi{};
        void* allocationBase = nullptr;
        uintptr_t rva = 0;
        if (g_fontExceptionAddress &&
            VirtualQuery(g_fontExceptionAddress, &mbi, sizeof(mbi)) == sizeof(mbi)) {
            allocationBase = mbi.AllocationBase;
            rva = reinterpret_cast<uintptr_t>(g_fontExceptionAddress) -
                  reinterpret_cast<uintptr_t>(allocationBase);
        }
        LOG_ERROR("font stage=%s exception=0x%08lX address=%p base=%p rva=0x%llX\n",
                  stage ? stage : "unknown", g_fontExceptionCode,
                  g_fontExceptionAddress, allocationBase,
                  static_cast<unsigned long long>(rva));
    }

    static bool SafeBuildFontAtlas(ImFontAtlas* atlas) {
        __try {
            return atlas && atlas->Build();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log::WriteRawLiteral("[iosoccer][RAW] ImGui font atlas exception\n");
            return false;
        }
    }

    static bool InitImGui(IDirect3DDevice9* dev) {
        if (!g_uiPrepared || !ImGui::GetCurrentContext()) {
            Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: UI runtime not prepared\n");
            return false;
        }
        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: resolve window\n");
        D3DDEVICE_CREATION_PARAMETERS cp{};
        if (SUCCEEDED(dev->GetCreationParameters(&cp)) && cp.hFocusWindow)
            g_hwnd = cp.hFocusWindow;
        if (!g_hwnd) g_hwnd = GetForegroundWindow();
        g_windowFocused = g_hwnd && GetForegroundWindow() == g_hwnd;

        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: before Win32 backend\n");
        if (!SafeInitWin32Backend(g_hwnd)) {
            Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: Win32 backend failed\n");
            return false;
        }
        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: after Win32 backend\n");
        if (!SafeInitDX9Backend(dev)) {
            Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: DX9 backend failed\n");
            return false;
        }
        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: after DX9 backend\n");

        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: load textures\n");
        LoadUiTextures(dev);

        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: install wndproc/input\n");
        if (g_hwnd)
            g_oWndProc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)hkWndProc);

        InstallInputHooks();
        ResetVirtualMouse();
        if (g_menuVisible) GetCursorPos(&g_frozenPos);

        g_imguiInit = true;
        Log::WriteRawLiteral("[iosoccer][RAW] InitImGui: complete\n");
        return true;
    }

    // Standard Source AngleVectors (degrees) — forward/right/up basis.
    static void ArrowAngleVectors(const QAngle& ang, Vector& fwd, Vector& right, Vector& up) {
        const float d2r = 3.14159265f / 180.0f;
        const float sp = sinf(ang.x * d2r), cp = cosf(ang.x * d2r);   // pitch
        const float sy = sinf(ang.y * d2r), cy = cosf(ang.y * d2r);   // yaw
        const float sr = sinf(ang.z * d2r), cr = cosf(ang.z * d2r);   // roll
        fwd   = { cp * cy, cp * sy, -sp };
        right = { -sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp };
        up    = {  cr * sp * cy + sr * sy,  cr * sp * sy - sr * cy,  cr * cp };
    }

    // World -> screen using OUR OWN projection from the captured CViewSetup
    // (View::g_setup, calibrated). Deliberately does NOT call the engine's
    // IVDebugOverlay::ScreenPosition — that relies on the engine's current
    // view/render state, which is no longer valid at EndScene (idx42) and
    // faults (access violation reading -1 inside engine.dll). Doing the
    // pinhole projection ourselves is self-contained: a math error just
    // mis-places the marker, it can never crash. Returns false when the point
    // is behind the camera. `outX/outY` are pixel coords.
    static bool ArrowWorldToScreen(const Vector& p, float& outX, float& outY) {
        const CViewSetup& v = View::g_setup;
        if (v.width <= 0 || v.height <= 0) return false;

        Vector fwd, right, up;
        ArrowAngleVectors(v.angles, fwd, right, up);

        const Vector d = { p.x - v.origin.x, p.y - v.origin.y, p.z - v.origin.z };
        const float z = d.x * fwd.x + d.y * fwd.y + d.z * fwd.z;   // depth along view dir
        if (z < 0.1f) return false;                                // behind camera / too close

        const float x = d.x * right.x + d.y * right.y + d.z * right.z;
        const float y = d.x * up.x    + d.y * up.y    + d.z * up.z;

        const float d2r = 3.14159265f / 180.0f;
        const float tanX = tanf(v.fov * 0.5f * d2r);
        const float tanY = tanX * ((float)v.height / (float)v.width);   // vertical fov from aspect
        if (tanX < 1e-4f || tanY < 1e-4f) return false;

        outX = (float)v.width  * 0.5f * (1.0f + x / (z * tanX));
        outY = (float)v.height * 0.5f * (1.0f - y / (z * tanY));
        return true;
    }

    
    
    
    
    struct RainDrop {
        Vector pos = {};
        float brightness = 1.0f;
        bool active = false;
    };

    static float RainRandom01() {
        static unsigned int state = 0x71A5C39Du;
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return (state & 0x00FFFFFFu) / 16777215.0f;
    }

    static void DrawRainOverlay() {
        static std::vector<RainDrop> drops;
        static DWORD lastTick = 0;
        if (!WorldVisuals::bRain || !View::g_valid.load(std::memory_order_acquire)) {
            drops.clear();
            lastTick = 0;
            return;
        }

        const CViewSetup& view = View::g_setup;
        if (view.width <= 0 || view.height <= 0) return;
        const DWORD now = GetTickCount();
        float dt = lastTick ? static_cast<float>(now - lastTick) * 0.001f : (1.0f / 60.0f);
        lastTick = now;
        dt = (std::max)(0.001f, (std::min)(dt, 0.050f));

        const float density = (std::max)(0.05f, (std::min)(WorldVisuals::flRainDensity, 1.0f));
        const int targetCount = 35 + static_cast<int>(density * 465.0f);
        if (static_cast<int>(drops.size()) != targetCount) drops.resize(targetCount);

        const float speed = (std::max)(350.0f, (std::min)(WorldVisuals::flRainSpeed, 1800.0f));
        const float wind = (std::max)(-450.0f, (std::min)(WorldVisuals::flRainWind, 450.0f));
        const float streakLength = (std::max)(10.0f, (std::min)(WorldVisuals::flRainLength, 100.0f));
        const float opacity = (std::max)(0.05f, (std::min)(WorldVisuals::flRainOpacity, 1.0f));
        Vector viewForward = {}, viewRight = {}, viewUp = {};
        ArrowAngleVectors(view.angles, viewForward, viewRight, viewUp);
        const float radians = 3.14159265f / 180.0f;
        const float tanX = tanf(view.fov * 0.5f * radians);
        const float tanY = tanX * (static_cast<float>(view.height) / static_cast<float>(view.width));
        if (tanX < 1e-4f || tanY < 1e-4f) return;

        auto resetDrop = [&](RainDrop& drop) {
            // Spawn directly inside the current view frustum instead of in a
            // cylinder around the camera. The old cylinder collapsed toward
            // the local player with IOSoccer's high third-person camera.
            const float layer = RainRandom01();
            float depth = 0.0f;
            if (layer < 0.24f)
                depth = 90.0f + RainRandom01() * 310.0f;
            else if (layer < 0.72f)
                depth = 400.0f + RainRandom01() * 760.0f;
            else
                depth = 1160.0f + RainRandom01() * 1440.0f;

            const float normalizedX = RainRandom01() * 2.30f - 1.15f;
            const float normalizedY = RainRandom01() * 2.30f - 1.15f;
            const float lateral = normalizedX * depth * tanX;
            const float vertical = normalizedY * depth * tanY;
            drop.pos.x = view.origin.x + viewForward.x * depth + viewRight.x * lateral + viewUp.x * vertical;
            drop.pos.y = view.origin.y + viewForward.y * depth + viewRight.y * lateral + viewUp.y * vertical;
            drop.pos.z = view.origin.z + viewForward.z * depth + viewRight.z * lateral + viewUp.z * vertical;
            drop.brightness = 0.55f + RainRandom01() * 0.45f;
            drop.active = true;
        };

        ImDrawList* draw = ImGui::GetBackgroundDrawList();
        for (RainDrop& drop : drops) {
            if (!drop.active) resetDrop(drop);
            drop.pos.x += wind * dt;
            drop.pos.y += wind * 0.20f * dt;
            drop.pos.z -= speed * dt;

            const Vector relative = {
                drop.pos.x - view.origin.x,
                drop.pos.y - view.origin.y,
                drop.pos.z - view.origin.z
            };
            const float viewDepth = relative.x * viewForward.x + relative.y * viewForward.y + relative.z * viewForward.z;
            if (viewDepth < 55.0f || viewDepth > 2900.0f) {
                resetDrop(drop);
                continue;
            }

            const float velocityLength = sqrtf(wind * wind * 1.04f + speed * speed);
            const float invVelocity = velocityLength > 1.0f ? 1.0f / velocityLength : 0.0f;
            Vector tail = {
                drop.pos.x - wind * invVelocity * streakLength,
                drop.pos.y - wind * 0.20f * invVelocity * streakLength,
                drop.pos.z + speed * invVelocity * streakLength
            };
            float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
            if (!ArrowWorldToScreen(drop.pos, x0, y0) || !ArrowWorldToScreen(tail, x1, y1)) {
                resetDrop(drop);
                continue;
            }
            if (!_finite(x0) || !_finite(y0) || !_finite(x1) || !_finite(y1)) continue;
            const float marginX = view.width * 0.12f;
            const float marginY = view.height * 0.15f;
            if ((x0 < -marginX && x1 < -marginX) ||
                (x0 > view.width + marginX && x1 > view.width + marginX) ||
                (y0 < -marginY && y1 < -marginY) ||
                (y0 > view.height + marginY && y1 > view.height + marginY)) {
                resetDrop(drop);
                continue;
            }

            const float perspective = (std::max)(0.28f, (std::min)(900.0f / viewDepth, 1.65f));
            const float distanceFade = (std::max)(0.30f, 1.0f - viewDepth / 3600.0f);
            const int alpha = static_cast<int>(255.0f * opacity * drop.brightness * distanceFade);
            draw->AddLine(ImVec2(x0, y0), ImVec2(x1, y1),
                          IM_COL32(160, 190, 210, (std::min)(80, alpha / 3)),
                          1.3f + perspective * 0.9f);
            draw->AddLine(ImVec2(x0, y0), ImVec2(x1, y1),
                          IM_COL32(215, 232, 242, (std::min)(225, alpha)),
                          (std::max)(0.55f, perspective * 0.72f));
        }
    }

    static void DrawAutoPassOverlay() {
        AutoPass::RenderSnapshot s = {};
        if (!AutoPass::GetRenderSnapshot(s) ||
            !View::g_valid.load(std::memory_order_acquire)) return;

        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const float tsec = (float)GetTickCount() / 1000.0f;

        
        if (s.targetValid) {
            const ImU32 mk = s.lane == AutoPass::LaneState::Blocked
                ? IM_COL32(232, 70, 75, 245)
                : (s.lane == AutoPass::LaneState::Pressured
                    ? IM_COL32(235, 180, 58, 245)
                    : AccentColor(1.0f, 245));
            Vector head = s.receiverPos; head.z += 92.0f;
            float rx, ry;
            if (ArrowWorldToScreen(head, rx, ry)) {
                const float bob = sinf(tsec * 4.0f) * 3.0f;   // leve pulso vertical
                const float cy = ry + bob;
                const float w = 12.0f, h = 15.0f;
                const ImVec2 a(rx - w, cy - h), b(rx + w, cy - h), c(rx, cy);
                dl->AddTriangleFilled(a, b, c, mk);                       // chevron ↓
                dl->AddTriangle(a, b, c, IM_COL32(8, 10, 11, 230), 2.0f); // contorno oscuro
            }
        }

        
        if (s.haveLocal) {
            const char* mode = s.passMode == AutoPass::Mode::Through ? "THROUGH BALL"
                : (s.receptionMode == AutoPass::Reception::ToHead ? "PASS TO HEAD"
                : (s.receptionMode == AutoPass::Reception::ToFeet ? "PASS TO FEET"
                : "AUTO PASS"));
            char label[96] = {};
            snprintf(label, sizeof(label), "%s  |  TARGET %s", mode,
                     s.targetLocked ? "LOCKED" : "AUTO");
            Vector head = s.localPos; head.z += 84.0f;
            float lx, ly;
            if (ArrowWorldToScreen(head, lx, ly)) {
                const ImU32 acc = MENU_ACCENT;
                const ImVec2 ts = ImGui::CalcTextSize(label);
                const ImVec2 pos(lx - ts.x * 0.5f, ly - 6.0f);
                dl->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f),
                            IM_COL32(5, 7, 8, 225), label);
                dl->AddText(pos, acc, label);
            }
        }
    }

    // Player look-direction arrows — a flat arrow lying ON THE PITCH under each
    // opponent, drawn as a world-space decal but rendered through ImGui so it's
    // both crash-free and flicker-free:
    //   - Geometry (tip/wings/notch) is built in WORLD space, flat on the
    //     ground plane at the player's feet, offset forward along their eye
    //     yaw — exactly like the original 3D version, so it looks painted on
    //     the grass and is perspective-correct (naturally larger up close,
    
    //   - Each of the 4 corners is projected to screen with our OWN
    //     ArrowWorldToScreen (from View::g_setup) — no engine ScreenPosition
    //     call (that crashed at EndScene), so it stays glued to the world spot
    //     as the camera moves instead of a flat HUD icon that floats/swims.
    
    
    
    
    struct ViewBasis {
        Vector origin{}, fwd{}, right{}, up{};
        float  tanX = 0, tanY = 0;
        int    width = 0, height = 0;
        bool   valid = false;
    };
    static ViewBasis GetViewBasis() {
        ViewBasis vb;
        const CViewSetup& v = View::g_setup;
        if (v.width <= 0 || v.height <= 0) return vb;
        ArrowAngleVectors(v.angles, vb.fwd, vb.right, vb.up);
        vb.origin = v.origin;
        const float d2r = 3.14159265f / 180.0f;
        vb.tanX = tanf(v.fov * 0.5f * d2r);
        vb.tanY = vb.tanX * ((float)v.height / (float)v.width);
        vb.width = v.width; vb.height = v.height;
        vb.valid = (vb.tanX > 1e-4f && vb.tanY > 1e-4f);
        return vb;
    }
    static float ViewDepth(const ViewBasis& vb, const Vector& p) {
        const Vector d = { p.x - vb.origin.x, p.y - vb.origin.y, p.z - vb.origin.z };
        return d.x * vb.fwd.x + d.y * vb.fwd.y + d.z * vb.fwd.z;
    }
    static ImVec2 ProjectPt(const ViewBasis& vb, const Vector& p) {
        const Vector d = { p.x - vb.origin.x, p.y - vb.origin.y, p.z - vb.origin.z };
        const float z = d.x * vb.fwd.x   + d.y * vb.fwd.y   + d.z * vb.fwd.z;
        const float x = d.x * vb.right.x + d.y * vb.right.y + d.z * vb.right.z;
        const float y = d.x * vb.up.x    + d.y * vb.up.y    + d.z * vb.up.z;
        return ImVec2((float)vb.width  * 0.5f * (1.0f + x / (z * vb.tanX)),
                      (float)vb.height * 0.5f * (1.0f - y / (z * vb.tanY)));
    }

    #if 0 // Retired 2026-07-22: full-field ribbon replaced by player indicators.
    
    // IVDebugOverlay, this has no tick-lived geometry to accumulate, while the
    // existing scene depth buffer still hides it behind players and props.
    struct OffsideD3DVertex {
        float x, y, z, rhw;
        D3DCOLOR color;
    };
    static constexpr DWORD OFFSIDE_D3D_FVF = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;

    // CEngineClient::WorldToScreenMatrix is slot 36 in the current
    // VEngineClient014 (verified against engine.dll, 2026-07-22). Using its
    // clip-Z is essential: reconstructing Z from CViewSetup looked correct in
    // XY but did not match the depth written by player models.
    struct OffsideProjection {
        float m[4][4] = {};
        bool minusOneToOne = false;
        bool reverseDepth = false;
    };

    static float OffsideClipComponent(const float row[4], const Vector& p) {
        return row[0] * p.x + row[1] * p.y + row[2] * p.z + row[3];
    }

    static bool GetOffsideProjection(OffsideProjection& out) {
        constexpr int VIDX_WORLD_TO_SCREEN_MATRIX = 36;
        void* engine = Net::GetEngineClient();
        if (!engine) return false;
        __try {
            using Fn = const float* (__fastcall*)(void*);
            const float* matrix = Net::VFunc<Fn>(engine, VIDX_WORLD_TO_SCREEN_MATRIX)(engine);
            if (!matrix) return false;
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    const float value = matrix[r * 4 + c];
                    if (!_finite(value) || fabsf(value) > 1000000.0f) return false;
                    out.m[r][c] = value;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }

        const CViewSetup& view = View::g_setup;
        Vector fwd = {}, right = {}, up = {};
        ArrowAngleVectors(view.angles, fwd, right, up);
        const float nearDistance = (std::max)(1.0f, view.zNear * 1.05f);
        float farDistance = view.zFar > nearDistance + 10.0f
            ? view.zFar * 0.75f : nearDistance + 10000.0f;
        const Vector nearPoint = {
            view.origin.x + fwd.x * nearDistance,
            view.origin.y + fwd.y * nearDistance,
            view.origin.z + fwd.z * nearDistance,
        };
        const Vector farPoint = {
            view.origin.x + fwd.x * farDistance,
            view.origin.y + fwd.y * farDistance,
            view.origin.z + fwd.z * farDistance,
        };
        const float nearW = OffsideClipComponent(out.m[3], nearPoint);
        const float farW = OffsideClipComponent(out.m[3], farPoint);
        if (fabsf(nearW) < 1e-5f || fabsf(farW) < 1e-5f) return false;
        const float rawNear = OffsideClipComponent(out.m[2], nearPoint) / nearW;
        const float rawFar = OffsideClipComponent(out.m[2], farPoint) / farW;
        if (!_finite(rawNear) || !_finite(rawFar) || fabsf(rawFar - rawNear) < 1e-6f)
            return false;
        out.minusOneToOne = (std::min)(rawNear, rawFar) < -0.25f;
        const float mappedNear = out.minusOneToOne ? rawNear * 0.5f + 0.5f : rawNear;
        const float mappedFar = out.minusOneToOne ? rawFar * 0.5f + 0.5f : rawFar;
        out.reverseDepth = mappedNear > mappedFar;
        return true;
    }

    static bool MakeOffsideVertex(const OffsideProjection& projection,
                                  const D3DVIEWPORT9& viewport, const Vector& world,
                                  D3DCOLOR color, OffsideD3DVertex& out) {
        const float clipW = OffsideClipComponent(projection.m[3], world);
        if (!_finite(clipW) || clipW <= 0.001f) return false;
        const float ndcX = OffsideClipComponent(projection.m[0], world) / clipW;
        const float ndcY = OffsideClipComponent(projection.m[1], world) / clipW;
        float depth = OffsideClipComponent(projection.m[2], world) / clipW;
        if (!_finite(ndcX) || !_finite(ndcY) || !_finite(depth)) return false;
        if (projection.minusOneToOne) depth = depth * 0.5f + 0.5f;
        depth = (std::max)(0.0f, (std::min)(depth, 1.0f));
        const float screenX = viewport.X + viewport.Width * (0.5f + ndcX * 0.5f);
        const float screenY = viewport.Y + viewport.Height * (0.5f - ndcY * 0.5f);
        const float screenZ = viewport.MinZ + depth * (viewport.MaxZ - viewport.MinZ);
        out = { screenX, screenY, screenZ, 1.0f / clipW, color };
        return true;
    }

    static void DrawOffsideDepthTested(IDirect3DDevice9* dev) {
        if (!dev || !OffsideLine::bEnabled ||
            !View::g_valid.load(std::memory_order_acquire)) return;

        OffsideLine::Seg opponent = {}, own = {};
        if (!OffsideLine::GetSnapshot(opponent, own)) return;
        OffsideProjection projection = {};
        if (!GetOffsideProjection(projection)) return;
        D3DVIEWPORT9 viewport = {};
        if (FAILED(dev->GetViewport(&viewport)) || viewport.Width == 0 || viewport.Height == 0)
            return;

        IDirect3DSurface9* depthSurface = nullptr;
        if (FAILED(dev->GetDepthStencilSurface(&depthSurface)) || !depthSurface) return;
        depthSurface->Release();

        constexpr int kRibbonSlices = 48;
        constexpr int kMaxVertices = kRibbonSlices * 6 * 2;
        OffsideD3DVertex vertices[kMaxVertices] = {};
        int vertexCount = 0;
        auto appendRibbon = [&](const OffsideLine::Seg& seg) {
            if (!seg.valid) return;
            const float width = OffsideLine::flWidth < 0.5f ? 0.5f : OffsideLine::flWidth;
            const D3DCOLOR color = D3DCOLOR_ARGB(190, seg.r, seg.g, seg.bl);
            for (int slice = 0; slice < kRibbonSlices; ++slice) {
                if (vertexCount + 6 > kMaxVertices) break;
                const float t0 = static_cast<float>(slice) / kRibbonSlices;
                const float t1 = static_cast<float>(slice + 1) / kRibbonSlices;
                const float x0 = seg.a.x + (seg.b.x - seg.a.x) * t0;
                const float x1 = seg.a.x + (seg.b.x - seg.a.x) * t1;
                const Vector p[4] = {
                    { x0, seg.a.y - width, seg.a.z },
                    { x1, seg.a.y - width, seg.a.z },
                    { x1, seg.a.y + width, seg.a.z },
                    { x0, seg.a.y + width, seg.a.z },
                };
                OffsideD3DVertex q[4] = {};
                bool visible = true;
                for (int i = 0; i < 4; ++i) {
                    if (!MakeOffsideVertex(projection, viewport, p[i], color, q[i])) {
                        visible = false;
                        break;
                    }
                }
                if (!visible) continue; // clip only this near/behind-camera slice
                vertices[vertexCount++] = q[0]; vertices[vertexCount++] = q[1];
                vertices[vertexCount++] = q[2]; vertices[vertexCount++] = q[0];
                vertices[vertexCount++] = q[2]; vertices[vertexCount++] = q[3];
            }
        };
        appendRibbon(opponent);
        appendRibbon(own);
        if (vertexCount == 0) return;

        DWORD oldZEnable = 0, oldZWrite = 0, oldZFunc = 0, oldAlphaBlend = 0;
        DWORD oldSrcBlend = 0, oldDstBlend = 0, oldCull = 0, oldLighting = 0;
        DWORD oldFog = 0, oldAlphaTest = 0, oldScissor = 0, oldFill = 0;
        DWORD oldColorOp = 0, oldColorArg = 0, oldAlphaOp = 0, oldAlphaArg = 0;
        DWORD oldFvf = 0;
        dev->GetRenderState(D3DRS_ZENABLE, &oldZEnable);
        dev->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWrite);
        dev->GetRenderState(D3DRS_ZFUNC, &oldZFunc);
        dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldAlphaBlend);
        dev->GetRenderState(D3DRS_SRCBLEND, &oldSrcBlend);
        dev->GetRenderState(D3DRS_DESTBLEND, &oldDstBlend);
        dev->GetRenderState(D3DRS_CULLMODE, &oldCull);
        dev->GetRenderState(D3DRS_LIGHTING, &oldLighting);
        dev->GetRenderState(D3DRS_FOGENABLE, &oldFog);
        dev->GetRenderState(D3DRS_ALPHATESTENABLE, &oldAlphaTest);
        dev->GetRenderState(D3DRS_SCISSORTESTENABLE, &oldScissor);
        dev->GetRenderState(D3DRS_FILLMODE, &oldFill);
        dev->GetTextureStageState(0, D3DTSS_COLOROP, &oldColorOp);
        dev->GetTextureStageState(0, D3DTSS_COLORARG1, &oldColorArg);
        dev->GetTextureStageState(0, D3DTSS_ALPHAOP, &oldAlphaOp);
        dev->GetTextureStageState(0, D3DTSS_ALPHAARG1, &oldAlphaArg);
        dev->GetFVF(&oldFvf);

        IDirect3DBaseTexture9* oldTexture = nullptr;
        IDirect3DVertexShader9* oldVs = nullptr;
        IDirect3DPixelShader9* oldPs = nullptr;
        IDirect3DVertexDeclaration9* oldDecl = nullptr;
        IDirect3DVertexBuffer9* oldVb = nullptr;
        IDirect3DIndexBuffer9* oldIb = nullptr;
        UINT oldOffset = 0, oldStride = 0;
        dev->GetTexture(0, &oldTexture);
        dev->GetVertexShader(&oldVs);
        dev->GetPixelShader(&oldPs);
        dev->GetVertexDeclaration(&oldDecl);
        dev->GetStreamSource(0, &oldVb, &oldOffset, &oldStride);
        dev->GetIndices(&oldIb);

        dev->SetVertexShader(nullptr);
        dev->SetPixelShader(nullptr);
        dev->SetTexture(0, nullptr);
        dev->SetFVF(OFFSIDE_D3D_FVF);
        dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRS_ZFUNC,
                            projection.reverseDepth ? D3DCMP_GREATEREQUAL : D3DCMP_LESSEQUAL);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_LIGHTING, FALSE);
        dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, vertexCount / 3, vertices,
                             sizeof(OffsideD3DVertex));

        dev->SetRenderState(D3DRS_ZENABLE, oldZEnable);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, oldZWrite);
        dev->SetRenderState(D3DRS_ZFUNC, oldZFunc);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, oldAlphaBlend);
        dev->SetRenderState(D3DRS_SRCBLEND, oldSrcBlend);
        dev->SetRenderState(D3DRS_DESTBLEND, oldDstBlend);
        dev->SetRenderState(D3DRS_CULLMODE, oldCull);
        dev->SetRenderState(D3DRS_LIGHTING, oldLighting);
        dev->SetRenderState(D3DRS_FOGENABLE, oldFog);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, oldAlphaTest);
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, oldScissor);
        dev->SetRenderState(D3DRS_FILLMODE, oldFill);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, oldColorOp);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, oldColorArg);
        dev->SetTextureStageState(0, D3DTSS_ALPHAOP, oldAlphaOp);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, oldAlphaArg);
        dev->SetTexture(0, oldTexture);
        if (oldFvf) dev->SetFVF(oldFvf); else dev->SetVertexDeclaration(oldDecl);
        dev->SetVertexShader(oldVs);
        dev->SetPixelShader(oldPs);
        dev->SetStreamSource(0, oldVb, oldOffset, oldStride);
        dev->SetIndices(oldIb);

        if (oldTexture) oldTexture->Release();
        if (oldVs) oldVs->Release();
        if (oldPs) oldPs->Release();
        if (oldDecl) oldDecl->Release();
        if (oldVb) oldVb->Release();
        if (oldIb) oldIb->Release();
    }

    
    
    
    
    
    
    #endif

    // Per-frame smooth trail. The game thread publishes raw chronological
    // samples; this renderer evens their spacing, applies Catmull-Rom smoothing,
    // projects once, then paints ordered glow/body/core antialiased layers.
    static void DrawBallTrailOverlay() {
        if (!BallESP::bTrail && !BallGlow::bEnabled)
            return;
        if (!View::g_valid.load(std::memory_order_acquire)) return;

        const ViewBasis vb = GetViewBasis();
        if (!vb.valid) return;

        static BallESP::TrailRenderSnapshot snapshot;
        const bool haveTrail = BallESP::GetTrailRenderSnapshot(snapshot);
        BallESP::GlowRenderSnapshot glowSnapshot = {};
        const bool needRenderHeads = BallESP::bTrail || BallGlow::bEnabled;
        const bool haveRenderHeads = needRenderHeads &&
                                     BallESP::GetGlowRenderSnapshot(glowSnapshot) &&
                                     GetTickCount() - (DWORD)glowSnapshot.frameTick <= 100;
        if ((!BallESP::bTrail || !haveTrail) && !haveRenderHeads) return;

        struct CurvePt { Vector pos; float speed; float age; };
        struct ScreenPt { ImVec2 p; float depth; float speed; float head; bool valid; };
        struct RGB { float r, g, b; };
        constexpr int MAX_RESAMPLED = 80;
        constexpr int MAX_CURVE = MAX_RESAMPLED * 2;
        constexpr float NEAR_Z = 40.0f;

        const DWORD now = GetTickCount();
        float lifeMs = BallTrail::flLifeSec * 1000.0f;
        if (lifeMs < 100.0f) lifeMs = 100.0f;
        const float opacity = BallTrail::flOpacity < 0.0f ? 0.0f :
                              (BallTrail::flOpacity > 1.0f ? 1.0f : BallTrail::flOpacity);
        const RGB base = { BallTrail::flColorR, BallTrail::flColorG, BallTrail::flColorB };
        const RGB secondary = { BallTrail::flSecondaryR, BallTrail::flSecondaryG, BallTrail::flSecondaryB };
        float effectScale = BallTrail::flEffectScale;
        if (effectScale < 0.25f) effectScale = 0.25f;
        if (effectScale > 3.0f) effectScale = 3.0f;
        float animSpeed = BallTrail::flAnimSpeed;
        if (animSpeed < 0.0f) animSpeed = 0.0f;
        if (animSpeed > 4.0f) animSpeed = 4.0f;
        const float animT = (float)now * 0.001f * animSpeed;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();

        auto clamp01 = [](float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); };
        auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
        auto lerpVec = [&](const Vector& a, const Vector& b, float t) -> Vector {
            return { lerp(a.x, b.x, t), lerp(a.y, b.y, t), lerp(a.z, b.z, t) };
        };
        auto dist = [](const Vector& a, const Vector& b) {
            const float x = b.x - a.x, y = b.y - a.y, z = b.z - a.z;
            return sqrtf(x * x + y * y + z * z);
        };
        auto catmull = [](const Vector& p0, const Vector& p1, const Vector& p2,
                          const Vector& p3, float t) -> Vector {
            const float t2 = t * t, t3 = t2 * t;
            return {
                0.5f * (2.0f * p1.x + (-p0.x + p2.x) * t +
                        (2.0f*p0.x - 5.0f*p1.x + 4.0f*p2.x - p3.x) * t2 +
                        (-p0.x + 3.0f*p1.x - 3.0f*p2.x + p3.x) * t3),
                0.5f * (2.0f * p1.y + (-p0.y + p2.y) * t +
                        (2.0f*p0.y - 5.0f*p1.y + 4.0f*p2.y - p3.y) * t2 +
                        (-p0.y + 3.0f*p1.y - 3.0f*p2.y + p3.y) * t3),
                0.5f * (2.0f * p1.z + (-p0.z + p2.z) * t +
                        (2.0f*p0.z - 5.0f*p1.z + 4.0f*p2.z - p3.z) * t2 +
                        (-p0.z + 3.0f*p1.z - 3.0f*p2.z + p3.z) * t3)
            };
        };
        auto speedColor = [&](float speed) -> RGB {
            const float t = clamp01(speed / 1600.0f);
            const RGB low  = { 0.12f, 0.55f, 1.00f };
            const RGB mid  = { 0.45f, 1.00f, 0.25f };
            const RGB high = { 1.00f, 0.18f, 0.04f };
            if (t < 0.5f) {
                const float q = t * 2.0f;
                return { lerp(low.r, mid.r, q), lerp(low.g, mid.g, q), lerp(low.b, mid.b, q) };
            }
            const float q = (t - 0.5f) * 2.0f;
            return { lerp(mid.r, high.r, q), lerp(mid.g, high.g, q), lerp(mid.b, high.b, q) };
        };
        auto color32 = [&](RGB c, float alpha) -> ImU32 {
            const int r = (int)(clamp01(c.r) * 255.0f + 0.5f);
            const int g = (int)(clamp01(c.g) * 255.0f + 0.5f);
            const int b = (int)(clamp01(c.b) * 255.0f + 0.5f);
            const int a = (int)(clamp01(alpha) * 255.0f + 0.5f);
            return IM_COL32(r, g, b, a);
        };
        auto mixWhite = [&](RGB c, float amount) -> RGB {
            return { lerp(c.r, 1.0f, amount), lerp(c.g, 1.0f, amount), lerp(c.b, 1.0f, amount) };
        };
        auto mixColor = [&](RGB a, RGB b, float amount) -> RGB {
            return { lerp(a.r, b.r, amount), lerp(a.g, b.g, amount), lerp(a.b, b.b, amount) };
        };
        auto drawStar = [&](const ImVec2& center, float outerRadius, float innerRadius,
                            float rotation, ImU32 color) {
            ImVec2 points[10];
            constexpr float PI = 3.14159265f;
            for (int i = 0; i < 10; ++i) {
                const float starRadius = (i & 1) ? innerRadius : outerRadius;
                const float angle = rotation + (float)i * PI / 5.0f;
                points[i] = ImVec2(center.x + cosf(angle) * starRadius,
                                   center.y + sinf(angle) * starRadius);
            }
            dl->AddConvexPolyFilled(points, 10, color);
        };
        auto drawBallGlow = [&](const Vector& world) {
            if (!BallGlow::bEnabled) return;
            const float depth = ViewDepth(vb, world);
            if (depth < NEAR_Z) return;
            const ImVec2 center = ProjectPt(vb, world);
            if (!_finite(center.x) || !_finite(center.y)) return;

            const RGB glowBase = { BallGlow::flColorR, BallGlow::flColorG, BallGlow::flColorB };
            const RGB glowSecondary = { BallGlow::flSecondaryR, BallGlow::flSecondaryG, BallGlow::flSecondaryB };
            const float glowOpacity = clamp01(BallGlow::flOpacity);
            float glowIntensity = BallGlow::flIntensity;
            if (glowIntensity < 0.25f) glowIntensity = 0.25f;
            if (glowIntensity > 3.0f) glowIntensity = 3.0f;
            float glowSpeed = BallGlow::flAnimSpeed;
            if (glowSpeed < 0.0f) glowSpeed = 0.0f;
            if (glowSpeed > 4.0f) glowSpeed = 4.0f;
            const float glowT = (float)now * 0.001f * glowSpeed;
            float radius = BallGlow::flSize * (float)vb.height / (2.0f * depth * vb.tanY);
            if (radius < 5.0f) radius = 5.0f;
            if (radius > 72.0f) radius = 72.0f;
            radius *= 0.82f + 0.18f * glowIntensity;

            
            
            const bool animated = BallGlow::style == BallGlow::Style::Pulse;
            const float wave = animated ? (0.5f + 0.5f * sinf(glowT * 3.0f)) : 0.5f;
            const float breathe = animated ? (0.94f + wave * 0.10f) : 1.0f;
            const float auraRadius = radius * 2.45f * breathe;
            if (center.x + auraRadius < 0.0f || center.y + auraRadius < 0.0f ||
                center.x - auraRadius > (float)vb.width ||
                center.y - auraRadius > (float)vb.height)
                return;
            // Six overlapping layers are visually indistinguishable at normal
            // ball size but emit substantially fewer ImGui vertices per ball.
            for (int layer = 0; layer < 6; ++layer) {
                const float k = (float)layer / 5.0f;
                const float layerRadius = auraRadius * (1.0f - k * 0.68f);
                const RGB layerColor = mixColor(glowBase, glowSecondary, k * 0.72f);
                const float alpha = glowOpacity * glowIntensity *
                                    (0.010f + k * 0.010f) *
                                    (animated ? (0.82f + wave * 0.24f) : 1.0f);
                dl->AddCircleFilled(center, layerRadius, color32(layerColor, alpha), 28);
            }
            dl->AddCircleFilled(center, radius * 0.52f,
                                color32(glowSecondary, glowOpacity * 0.055f * glowIntensity), 20);
            
            
            dl->AddCircle(center, radius * 0.82f,
                          color32(glowSecondary, glowOpacity * 0.72f), 24,
                          1.15f + glowIntensity * 0.18f);
        };

        if (haveRenderHeads) {
            for (int i = 0; i < glowSnapshot.count; ++i)
            {
                if (BallGlow::bEnabled) drawBallGlow(glowSnapshot.positions[i]);
            }
        }

        if (!BallESP::bTrail || !haveTrail) return;
        for (int pathIdx = 0; pathIdx < snapshot.pathCount; ++pathIdx) {
            const BallESP::TrailRenderPath& path = snapshot.paths[pathIdx];
            CurvePt raw[BallESP::TRAIL_RENDER_MAX_POINTS];
            int rawCount = 0;
            for (int i = 0; i < path.count && rawCount < BallESP::TRAIL_RENDER_MAX_POINTS; ++i) {
                const BallESP::TrailRenderPoint& src = path.points[i];
                const float age = (float)(now - (DWORD)src.tick) / lifeMs;
                if (age > 1.0f || !_finite(src.pos.x) || !_finite(src.pos.y) || !_finite(src.pos.z)) continue;
                Vector p = src.pos;
                if (rawCount > 0 && dist(raw[rawCount - 1].pos, p) < 0.20f) {
                    raw[rawCount - 1] = { p, src.speed, clamp01(age) };
                    continue;
                }
                raw[rawCount++] = { p, src.speed, clamp01(age) };
            }
            if (rawCount < 1) continue;

            
            
            
            if (haveRenderHeads && pathIdx < glowSnapshot.count) {
                const Vector renderHead = glowSnapshot.positions[pathIdx];
                const Vector delta = { renderHead.x - raw[rawCount - 1].pos.x,
                                       renderHead.y - raw[rawCount - 1].pos.y,
                                       renderHead.z - raw[rawCount - 1].pos.z };
                if (dist(raw[rawCount - 1].pos, renderHead) < 180.0f) {
                    for (int i = 0; i < rawCount; ++i) {
                        raw[i].pos.x += delta.x;
                        raw[i].pos.y += delta.y;
                        raw[i].pos.z += delta.z;
                    }
                    raw[rawCount - 1].age = 0.0f;
                }
            }

            if (!BallESP::bTrail || rawCount < 2) continue;

            float cumulative[BallESP::TRAIL_RENDER_MAX_POINTS] = {};
            for (int i = 1; i < rawCount; ++i)
                cumulative[i] = cumulative[i - 1] + dist(raw[i - 1].pos, raw[i].pos);
            const float totalLen = cumulative[rawCount - 1];
            if (totalLen < 0.5f) continue;

            int resampleCount = (int)(totalLen / 8.0f) + 1;
            if (resampleCount < 2) resampleCount = 2;
            if (resampleCount > MAX_RESAMPLED) resampleCount = MAX_RESAMPLED;
            CurvePt even[MAX_RESAMPLED];
            int seg = 1;
            for (int i = 0; i < resampleCount; ++i) {
                const float target = totalLen * (float)i / (float)(resampleCount - 1);
                while (seg < rawCount - 1 && cumulative[seg] < target) ++seg;
                const float span = cumulative[seg] - cumulative[seg - 1];
                const float t = span > 1e-4f ? (target - cumulative[seg - 1]) / span : 0.0f;
                even[i] = { lerpVec(raw[seg - 1].pos, raw[seg].pos, t),
                            lerp(raw[seg - 1].speed, raw[seg].speed, t),
                            lerp(raw[seg - 1].age, raw[seg].age, t) };
            }

            CurvePt curve[MAX_CURVE];
            int curveCount = 0;
            for (int i = 0; i < resampleCount - 1 && curveCount < MAX_CURVE - 1; ++i) {
                const Vector& p0 = even[i > 0 ? i - 1 : i].pos;
                const Vector& p1 = even[i].pos;
                const Vector& p2 = even[i + 1].pos;
                const Vector& p3 = even[i + 2 < resampleCount ? i + 2 : i + 1].pos;
                for (int sub = 0; sub < 2 && curveCount < MAX_CURVE - 1; ++sub) {
                    const float t = (float)sub * 0.5f;
                    curve[curveCount++] = { catmull(p0, p1, p2, p3, t),
                                            lerp(even[i].speed, even[i + 1].speed, t),
                                            lerp(even[i].age, even[i + 1].age, t) };
                }
            }
            curve[curveCount++] = even[resampleCount - 1];
            if (curveCount < 2) continue;

            ScreenPt screen[MAX_CURVE];
            for (int i = 0; i < curveCount; ++i) {
                const float depth = ViewDepth(vb, curve[i].pos);
                ImVec2 p = {};
                bool valid = depth >= NEAR_Z;
                if (valid) {
                    p = ProjectPt(vb, curve[i].pos);
                    valid = _finite(p.x) && _finite(p.y);
                }
                screen[i] = { p, depth, curve[i].speed, 1.0f - clamp01(curve[i].age), valid };
            }

            auto segmentWidth = [&](const ScreenPt& a, const ScreenPt& b) {
                const float depth = (a.depth + b.depth) * 0.5f;
                float px = BallTrail::flWidth * (float)vb.height / (2.0f * depth * vb.tanY);
                if (px < 1.25f) px = 1.25f;
                if (px > 14.0f) px = 14.0f;
                const float h = (a.head + b.head) * 0.5f;
                if (BallTrail::bFade) px *= 0.20f + 0.80f * powf(h, 0.62f);
                if (BallTrail::style == BallTrail::Style::Simple) px *= 0.68f;
                return px;
            };
            auto segmentAlpha = [&](const ScreenPt& a, const ScreenPt& b) {
                const float h = (a.head + b.head) * 0.5f;
                return opacity * (BallTrail::bFade ? powf(h, 1.35f) : 1.0f);
            };
            auto normal2D = [](const ImVec2& a, const ImVec2& b) {
                const float dx = b.x - a.x, dy = b.y - a.y;
                const float len = sqrtf(dx * dx + dy * dy);
                return len > 0.001f ? ImVec2(-dy / len, dx / len) : ImVec2(0.0f, 1.0f);
            };
            auto offset2D = [](const ImVec2& p, const ImVec2& n, float amount) {
                return ImVec2(p.x + n.x * amount, p.y + n.y * amount);
            };

            switch (BallTrail::style) {
            case BallTrail::Style::Simple: {
                for (int i = 1; i < curveCount; ++i) {
                    const ScreenPt& a = screen[i - 1];
                    const ScreenPt& b = screen[i];
                    if (!a.valid || !b.valid) continue;
                    const float alpha = segmentAlpha(a, b);
                    if (alpha < 0.01f) continue;
                    const float width = segmentWidth(a, b) * 0.58f;
                    dl->AddLine(a.p, b.p, color32(base, alpha), width < 1.0f ? 1.0f : width);
                }
                break;
            }

            default: break;
            }
        }
    }

    
    static void Draw3DRing(const Vector& c, float r, ImU32 col, ImDrawList* dl, float thick) {
        const int N = 22;
        float px = 0, py = 0; bool have = false;
        for (int i = 0; i <= N; ++i) {
            const float a = (float)i / (float)N * 6.2831853f;
            const Vector p = { c.x + cosf(a) * r, c.y + sinf(a) * r, c.z };
            float x, y;
            if (ArrowWorldToScreen(p, x, y)) {
                if (have) dl->AddLine(ImVec2(px, py), ImVec2(x, y), col, thick);
                px = x; py = y; have = true;
            } else have = false;
        }
    }

    
    
    
    static void DrawAutoGKMarker() {
        if (!AutoGK::bEnabled || !AutoGK::g_interceptValid) return;
        if (!View::g_valid.load(std::memory_order_acquire)) return;

        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImU32 col = AutoGK::g_interceptReach ? IM_COL32(40, 230, 60, 255)
                                                   : IM_COL32(230, 50, 40, 255);
        const Vector ip = AutoGK::g_interceptPos;
        Draw3DRing(ip, 12.0f, col, dl, 2.0f);

        
        float gz;
        if (BallESP::GetFieldGround(gz)) {
            const Vector bot = { ip.x, ip.y, gz };
            float x1, y1, x2, y2;
            if (ArrowWorldToScreen(ip, x1, y1) && ArrowWorldToScreen(bot, x2, y2))
                dl->AddLine(ImVec2(x1, y1), ImVec2(x2, y2), col, 1.5f);
        }
    }

    
    
    static void DrawGKZone() {
        if (!AutoGK::bEnabled || !AutoGK::bShowZone || !AutoGK::g_recommendValid) return;
        if (!View::g_valid.load(std::memory_order_acquire)) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImU32 col = IM_COL32(60, 200, 255, 235);
        Draw3DRing(AutoGK::g_recommendPos, 30.0f, col, dl, 3.0f);
        Draw3DRing(AutoGK::g_recommendPos, 15.0f, col, dl, 2.0f);
    }

    
    // alfa dado.
    static ImU32 PredCol(int a) {
        auto cl = [](float f) { int v = (int)(f * 255.0f + 0.5f); return v < 0 ? 0 : (v > 255 ? 255 : v); };
        return IM_COL32(cl(BallESP::flPredColor[0]), cl(BallESP::flPredColor[1]), cl(BallESP::flPredColor[2]), a);
    }

    
    
    static void Draw3DDisc(const Vector& c, float r, ImU32 col, ImDrawList* dl) {
        const int N = 24;
        ImVec2 pts[N]; int m = 0;
        for (int i = 0; i < N; ++i) {
            const float a = (float)i / (float)N * 6.2831853f;
            const Vector p = { c.x + cosf(a) * r, c.y + sinf(a) * r, c.z };
            float x, y;
            if (!ArrowWorldToScreen(p, x, y)) return;
            pts[m++] = ImVec2(x, y);
        }
        dl->AddConvexPolyFilled(pts, m, col);
    }

    
    
    static void DrawPredBeam(const Vector& L, ImU32 core, ImU32 glow, ImDrawList* dl, float tsec) {
        const float H = 60.0f + 10.0f * sinf(tsec * 3.0f);   
        const Vector top = { L.x, L.y, L.z + H };
        float bx, by, tx, ty;
        if (!ArrowWorldToScreen(L, bx, by) || !ArrowWorldToScreen(top, tx, ty)) return;
        dl->AddLine(ImVec2(bx, by), ImVec2(tx, ty), glow, 7.0f);
        dl->AddLine(ImVec2(bx, by), ImVec2(tx, ty), core, 2.5f);
        dl->AddCircleFilled(ImVec2(tx, ty), 4.0f, core);
    }

    
    static void DrawPredMarker(const Vector& L, ImDrawList* dl, float tsec) {
        const float sz = BallESP::flPredMarkerSize;
        float cx = 0, cy = 0; const bool haveC = ArrowWorldToScreen(L, cx, cy);
        auto centerDot = [&]() { if (haveC) dl->AddCircleFilled(ImVec2(cx, cy), 3.5f, IM_COL32(255, 255, 255, 235)); };

        switch (BallESP::iPredStyle) {
        default:
        case 0: {   
            Draw3DRing(L, 26.0f * sz, PredCol(235), dl, 2.5f);
            const float ph = fmodf(tsec * 0.9f, 1.0f);
            Draw3DRing(L, (14.0f + ph * 40.0f) * sz, PredCol((int)(200 * (1.0f - ph))), dl, 2.5f);
            centerDot();
            break;
        }
        case 1: {   
            const float pulse = 0.6f + 0.4f * sinf(tsec * 5.0f);
            Draw3DRing(L, 30.0f * sz, PredCol((int)(120 + 135 * pulse)), dl, 2.5f);
            Draw3DRing(L, 15.0f * sz, PredCol(235), dl, 2.0f);
            auto tick = [&](float ang) {
                const Vector a = { L.x + cosf(ang) * 32.0f * sz, L.y + sinf(ang) * 32.0f * sz, L.z };
                const Vector b = { L.x + cosf(ang) * 44.0f * sz, L.y + sinf(ang) * 44.0f * sz, L.z };
                float ax, ay, bx, by;
                if (ArrowWorldToScreen(a, ax, ay) && ArrowWorldToScreen(b, bx, by))
                    dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by), PredCol(235), 2.5f);
            };
            tick(0.0f); tick(1.5708f); tick(3.14159f); tick(4.71239f);
            centerDot();
            break;
        }
        case 2: {   
            Draw3DDisc(L, 16.0f * sz, PredCol(55), dl);
            Draw3DRing(L, 34.0f * sz, PredCol(235), dl, 3.0f);
            DrawPredBeam(L, PredCol(255), PredCol(70), dl, tsec);
            break;
        }
        case 3: {   
            const float pulse = 0.5f + 0.5f * sinf(tsec * 3.2f);
            Draw3DDisc(L, 40.0f * sz, PredCol(45), dl);
            Draw3DRing(L, 40.0f * sz, PredCol((int)(150 + 105 * pulse)), dl, 2.2f + 1.4f * pulse);
            Draw3DDisc(L, 18.0f * sz, PredCol(90), dl);
            centerDot();
            break;
        }
        }
    }

    
    static void DrawPredictionZone() {
        if (!BallESP::bPrediction) return;
        if (!View::g_valid.load(std::memory_order_acquire)) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const float tsec = (float)GetTickCount() / 1000.0f;
        if (BallESP::bPredAllBalls) {
            Vector all[32];
            const int n = BallESP::GetAllPredictions(all, 32);
            for (int i = 0; i < n; ++i) DrawPredMarker(all[i], dl, tsec);
        } else {
            BallESP::MatchPred p = {};
            if (BallESP::GetMatchPrediction(p))
                DrawPredMarker(p.landing, dl, tsec);
        }
    }

    
    
    
    static void DrawAimShotMarker3D() {
        static Vector smoothed = {};
        static Vector smoothedPath[AimShot::SHOT_MARKER_PATH_POINTS] = {};
        static int smoothedPathCount = 0;
        static bool haveSmoothed = false;
        static DWORD lastFrameAt = 0;

        if ((!AimShot::bShotMarker3D && !AimShot::bShotMarkerPath) ||
            !View::g_valid.load(std::memory_order_acquire)) {
            haveSmoothed = false;
            smoothedPathCount = 0;
            lastFrameAt = 0;
            return;
        }
        const DWORD now = GetTickCount();
        AimShot::ShotMarkerSnapshot marker = {};
        if (!AimShot::GetShotMarkerSnapshot(marker)) {
            haveSmoothed = false;
            smoothedPathCount = 0;
            lastFrameAt = 0;
            return;
        }

        float dt = lastFrameAt ? static_cast<float>(now - lastFrameAt) * 0.001f
                               : (1.0f / 60.0f);
        lastFrameAt = now;
        dt = (std::max)(0.001f, (std::min)(0.050f, dt));
        const Vector delta = {
            marker.impact.x - smoothed.x,
            marker.impact.y - smoothed.y,
            marker.impact.z - smoothed.z
        };
        const float jump = sqrtf(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
        const bool resetSmoothing = !haveSmoothed || jump > 600.0f;
        float smoothingAlpha = 1.0f;
        if (resetSmoothing) {
            smoothed = marker.impact;
            haveSmoothed = true;
        } else {
            smoothingAlpha = 1.0f - expf(-11.0f * dt);
            smoothed.x += delta.x * smoothingAlpha;
            smoothed.y += delta.y * smoothingAlpha;
            smoothed.z += delta.z * smoothingAlpha;
        }
        const int incomingPathCount = (std::max)(0, (std::min)(
            AimShot::SHOT_MARKER_PATH_POINTS, marker.pathCount));
        if (incomingPathCount >= 2) {
            if (resetSmoothing || smoothedPathCount != incomingPathCount) {
                smoothedPathCount = incomingPathCount;
                for (int i = 0; i < smoothedPathCount; ++i)
                    smoothedPath[i] = marker.path[i];
            } else {
                for (int i = 0; i < smoothedPathCount; ++i) {
                    smoothedPath[i].x += (marker.path[i].x - smoothedPath[i].x) * smoothingAlpha;
                    smoothedPath[i].y += (marker.path[i].y - smoothedPath[i].y) * smoothingAlpha;
                    smoothedPath[i].z += (marker.path[i].z - smoothedPath[i].z) * smoothingAlpha;
                }
            }
        } else {
            smoothedPathCount = 0;
        }
        Vector renderPos = smoothed;
        renderPos.z += sinf(static_cast<float>(now) * 0.0021f) * 0.55f;

        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        auto byte = [](float value) {
            int out = static_cast<int>(value * 255.0f + 0.5f);
            return out < 0 ? 0 : (out > 255 ? 255 : out);
        };
        const float opacity = (std::max)(0.05f,
            (std::min)(1.0f, AimShot::flShotMarkerOpacity));
        const int alpha = byte(opacity);
        const int r = byte(AimShot::flShotMarkerColor[0]);
        const int g = byte(AimShot::flShotMarkerColor[1]);
        const int b = byte(AimShot::flShotMarkerColor[2]);
        const ImU32 core = IM_COL32(r, g, b, alpha);
        const ImU32 soft = IM_COL32(r, g, b, byte(opacity * 0.34f));
        const float markerSize = (std::max)(5.0f,
            (std::min)(40.0f, AimShot::flShotMarkerSize));

        if (AimShot::bShotMarkerPath && smoothedPathCount >= 2) {
            ImVec2 screen[AimShot::SHOT_MARKER_PATH_POINTS] = {};
            bool visible[AimShot::SHOT_MARKER_PATH_POINTS] = {};
            float cumulative[AimShot::SHOT_MARKER_PATH_POINTS] = {};
            Vector previousWorld = smoothedPath[0];
            for (int i = 0; i < smoothedPathCount; ++i) {
                const Vector world = i == smoothedPathCount - 1
                    ? renderPos : smoothedPath[i];
                if (i > 0) {
                    const float dx = world.x - previousWorld.x;
                    const float dy = world.y - previousWorld.y;
                    const float dz = world.z - previousWorld.z;
                    cumulative[i] = cumulative[i - 1] +
                        sqrtf(dx * dx + dy * dy + dz * dz);
                }
                float x = 0.0f, y = 0.0f;
                visible[i] = ArrowWorldToScreen(world, x, y);
                screen[i] = ImVec2(x, y);
                previousWorld = world;
            }

            const float totalLength = cumulative[smoothedPathCount - 1];
            if (totalLength > 1.0f) {
                const ImU32 lineShadow = IM_COL32(2, 5, 6, byte(opacity * 0.34f));
                const ImU32 lineBase = IM_COL32(r, g, b, byte(opacity * 0.20f));
                const float phase = fmodf(static_cast<float>(now) * 0.00042f, 1.18f);
                const float headT = (std::min)(1.0f, phase);
                constexpr float tailLength = 0.24f;

                for (int i = 0; i + 1 < smoothedPathCount; ++i) {
                    if (!visible[i] || !visible[i + 1]) continue;
                    dl->AddLine(screen[i], screen[i + 1], lineShadow, 3.4f);
                    dl->AddLine(screen[i], screen[i + 1], lineBase, 1.15f);

                    const float segmentT = (cumulative[i] + cumulative[i + 1]) *
                                           0.5f / totalLength;
                    if (segmentT > headT) continue;
                    const float behind = headT - segmentT;
                    const float glow = behind < tailLength
                        ? 1.0f - behind / tailLength : 0.0f;
                    const float revealAlpha = opacity * (0.30f + glow * 0.70f);
                    const ImU32 reveal = IM_COL32(r, g, b, byte(revealAlpha));
                    dl->AddLine(screen[i], screen[i + 1], reveal,
                                1.55f + glow * 1.15f);
                }

                const float headDistance = headT * totalLength;
                for (int i = 0; i + 1 < smoothedPathCount; ++i) {
                    if (headDistance < cumulative[i] ||
                        headDistance > cumulative[i + 1]) continue;
                    if (!visible[i] || !visible[i + 1]) break;
                    const float span = max(0.001f, cumulative[i + 1] - cumulative[i]);
                    const float t = (headDistance - cumulative[i]) / span;
                    const ImVec2 head(
                        screen[i].x + (screen[i + 1].x - screen[i].x) * t,
                        screen[i].y + (screen[i + 1].y - screen[i].y) * t);
                    dl->AddCircleFilled(head, 5.2f, lineShadow, 18);
                    dl->AddCircleFilled(head, 3.3f, core, 18);
                    dl->AddCircleFilled(head, 1.15f,
                        IM_COL32(235, 250, 255, byte(opacity * 0.82f)), 10);
                    break;
                }
            }
        }

        // Rings and trajectory are independent. Line-only mode ends here.
        if (!AimShot::bShotMarker3D) return;

        float cx = 0.0f, cy = 0.0f;
        if (!ArrowWorldToScreen(renderPos, cx, cy)) return;
        CViewSetup view = {};
        if (!View::GetSnapshot(view)) return;
        Vector viewFwd = {}, viewRight = {}, viewUp = {};
        ArrowAngleVectors(view.angles, viewFwd, viewRight, viewUp);
        const Vector silhouetteEdge = {
            renderPos.x + viewRight.x * markerSize,
            renderPos.y + viewRight.y * markerSize,
            renderPos.z + viewRight.z * markerSize
        };
        float ex = 0.0f, ey = 0.0f;
        if (!ArrowWorldToScreen(silhouetteEdge, ex, ey)) return;
        const float radiusPx = (std::max)(2.0f,
            sqrtf((ex - cx) * (ex - cx) + (ey - cy) * (ey - cy)));

        auto worldRing = [&](float axX, float axY, float axZ,
                             float bxX, float bxY, float bxZ,
                             float scale, ImU32 color, float thickness) {
            constexpr int segments = 40;
            bool previousValid = false;
            ImVec2 previous = {};
            for (int i = 0; i <= segments; ++i) {
                const float angle = 6.28318531f * static_cast<float>(i) /
                                    static_cast<float>(segments);
                const float ca = cosf(angle) * markerSize * scale;
                const float sa = sinf(angle) * markerSize * scale;
                Vector point = {
                    renderPos.x + axX * ca + bxX * sa,
                    renderPos.y + axY * ca + bxY * sa,
                    renderPos.z + axZ * ca + bxZ * sa
                };
                float x = 0.0f, y = 0.0f;
                const bool valid = ArrowWorldToScreen(point, x, y);
                if (valid && previousValid)
                    dl->AddLine(previous, ImVec2(x, y), color, thickness);
                previous = ImVec2(x, y);
                previousValid = valid;
            }
        };

        if (marker.goalAnchored) {
            
            worldRing(1, 0, 0, 0, 0, 1, 1.0f, core, 1.7f);
            worldRing(1, 0, 0, 0, 0, 1, 0.66f, core, 1.35f);
            worldRing(1, 0, 0, 0, 0, 1, 0.32f, core, 1.2f);
            worldRing(1, 0, 0, 0, 1, 0, 1.0f, soft, 1.1f);
        } else {
            
            
            worldRing(1, 0, 0, 0, 1, 0, 1.0f, core, 1.7f);
            worldRing(1, 0, 0, 0, 1, 0, 0.66f, core, 1.35f);
            worldRing(1, 0, 0, 0, 1, 0, 0.32f, core, 1.2f);
            worldRing(1, 0, 0, 0, 0, 1, 1.0f, soft, 1.1f);
        }
        dl->AddCircleFilled(ImVec2(cx, cy), (std::max)(1.5f, radiusPx * 0.09f),
                            core, 14);
    }

    static ImU32 PlayerTeamColor(const PlayerVisuals::Snapshot& snapshot, int team,
                                 int alpha) {
        const Radar::TeamArea& area = team == 2 ? snapshot.home : snapshot.away;
        if (area.colorValid)
            return IM_COL32(area.colorR, area.colorG, area.colorB, alpha);
        return team == 2 ? IM_COL32(75, 185, 238, alpha)
                         : IM_COL32(242, 90, 75, alpha);
    }

    static float PlayerDistance2D(const Vector& a, const Vector& b) {
        const float dx = a.x - b.x;
        const float dy = a.y - b.y;
        return sqrtf(dx * dx + dy * dy);
    }

    static int ColorByte(float value) {
        const int byte = (int)(value * 255.0f + 0.5f);
        return byte < 0 ? 0 : (byte > 255 ? 255 : byte);
    }

    static ImU32 PlayerCustomColor(const float color[3], int alpha) {
        return IM_COL32(ColorByte(color[0]), ColorByte(color[1]), ColorByte(color[2]),
                        alpha < 0 ? 0 : (alpha > 255 ? 255 : alpha));
    }

    static ImU32 ControlZoneColor(const PlayerVisuals::Snapshot& snapshot,
                                  const PlayerVisuals::Player& player, int alpha) {
        return PlayerVisuals::bControlZoneUseTeamColor
            ? PlayerTeamColor(snapshot, player.team, alpha)
            : PlayerCustomColor(PlayerVisuals::flControlZoneColor, alpha);
    }

    static void DrawSnaplines(const PlayerVisuals::Snapshot& snapshot,
                              ImDrawList* dl) {
        if (!PlayerVisuals::bSnaplines) return;

        const ViewBasis vb = GetViewBasis();
        if (!vb.valid) return;
        const float width = static_cast<float>(vb.width);
        const float height = static_cast<float>(vb.height);
        Vector localFeet = snapshot.localPos;
        localFeet.z += 3.0f;
        float localX = 0.0f, localY = 0.0f;
        if (!ArrowWorldToScreen(localFeet, localX, localY)) return;
        if (localX < 0.0f || localX > width ||
            localY < 0.0f || localY > height) return;
        const ImVec2 origin(localX, localY);

        const float thickness = (std::max)(0.5f,
            (std::min)(4.0f, PlayerVisuals::flSnaplineThickness));
        const float opacity = (std::max)(0.05f,
            (std::min)(1.0f, PlayerVisuals::flSnaplineOpacity));

        auto targetPoint = [&](const Vector& world, ImVec2& out) {
            float x = 0.0f, y = 0.0f;
            const bool projected = ArrowWorldToScreen(world, x, y);
            if (projected && x >= 0.0f && x <= width &&
                y >= 0.0f && y <= height) {
                out = ImVec2(x, y);
                return;
            }

            float dx = 0.0f, dy = 0.0f;
            if (projected) {
                
                
                dx = x - width * 0.5f;
                dy = y - height * 0.5f;
            } else {
                
                
                
                const float relX = world.x - localFeet.x;
                const float relY = world.y - localFeet.y;
                dx = relX * vb.right.x + relY * vb.right.y;
                float fwdX = vb.fwd.x;
                float fwdY = vb.fwd.y;
                const float fwdLength = sqrtf(fwdX * fwdX + fwdY * fwdY);
                if (fwdLength > 0.001f) {
                    fwdX /= fwdLength;
                    fwdY /= fwdLength;
                }
                
                dy = -(relX * fwdX + relY * fwdY);
            }
            float length = sqrtf(dx * dx + dy * dy);
            if (length < 0.001f) {
                dx = 0.0f;
                dy = 1.0f;
                length = 1.0f;
            }
            dx /= length;
            dy /= length;

            constexpr float EDGE_MARGIN = 3.0f;
            const float halfW = width * 0.5f - EDGE_MARGIN;
            const float halfH = height * 0.5f - EDGE_MARGIN;
            const float sx = fabsf(dx) > 0.001f ? halfW / fabsf(dx) : 1.0e6f;
            const float sy = fabsf(dy) > 0.001f ? halfH / fabsf(dy) : 1.0e6f;
            const float edge = (std::min)(sx, sy);
            out = ImVec2(width * 0.5f + dx * edge,
                         height * 0.5f + dy * edge);
        };

        for (int i = 0; i < snapshot.playerCount; ++i) {
            const PlayerVisuals::Player& player = snapshot.players[i];
            if (player.local) continue;

            const bool teammate = player.team == snapshot.localTeam;
            if (PlayerVisuals::iSnaplineFilter == 1 && !teammate) continue;
            if (PlayerVisuals::iSnaplineFilter == 2 && teammate) continue;

            Vector feet = player.pos;
            feet.z += 3.0f;
            ImVec2 target;
            targetPoint(feet, target);

            const int alpha = static_cast<int>(255.0f * opacity);
            const ImU32 color = PlayerCustomColor(teammate
                ? PlayerVisuals::flSnaplineTeammateColor
                : PlayerVisuals::flSnaplineOpponentColor, alpha);

            dl->AddLine(origin, target, IM_COL32(3, 5, 7,
                        (std::min)(210, alpha)), thickness + 2.0f);
            dl->AddLine(origin, target, color, thickness);
        }
    }

    static bool PlayerVisualFilterAllows(int filter, bool teammate) {
        if (filter == 1) return teammate;
        if (filter == 2) return !teammate;
        return true;
    }

    static void DrawSkeletonEsp(const PlayerVisuals::Snapshot& snapshot,
                                ImDrawList* dl) {
        if (!PlayerVisuals::bSkeleton) return;
        const float opacity = (std::max)(0.05f,
            (std::min)(1.0f, PlayerVisuals::flSkeletonOpacity));
        const int alpha = static_cast<int>(opacity * 255.0f);
        const float thickness = (std::max)(0.5f,
            (std::min)(4.0f, PlayerVisuals::flSkeletonThickness));

        for (int i = 0; i < snapshot.playerCount; ++i) {
            const PlayerVisuals::Player& player = snapshot.players[i];
            if (player.local) continue;
            const bool teammate = player.team == snapshot.localTeam;
            if (!PlayerVisualFilterAllows(PlayerVisuals::iSkeletonFilter,
                                          teammate))
                continue;
            Chams::SkeletonPose pose = {};
            if (!Chams::GetSkeletonPose(player.entIdx, pose)) continue;
            const ImU32 color = PlayerCustomColor(
                teammate ? PlayerVisuals::flSkeletonTeammateColor
                         : PlayerVisuals::flSkeletonOpponentColor, alpha);
            const ImU32 shadow = IM_COL32(2, 4, 6, (std::min)(220, alpha));
            for (int segment = 0; segment < pose.segmentCount; ++segment) {
                float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
                if (!ArrowWorldToScreen(pose.segments[segment].parent, x0, y0) ||
                    !ArrowWorldToScreen(pose.segments[segment].child, x1, y1))
                    continue;
                dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), shadow,
                            thickness + 2.0f);
                dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), color, thickness);
            }
            float hx = 0.0f, hy = 0.0f;
            if (ArrowWorldToScreen(pose.head, hx, hy)) {
                dl->AddCircleFilled(ImVec2(hx, hy), 3.2f, shadow, 14);
                dl->AddCircle(ImVec2(hx, hy), 3.2f, color, 14, thickness);
            }
        }
    }

    static void DrawLookLasers(const PlayerVisuals::Snapshot& snapshot,
                               ImDrawList* dl) {
        if (!PlayerVisuals::bLookLaser) return;
        const float opacity = (std::max)(0.05f,
            (std::min)(1.0f, PlayerVisuals::flLookLaserOpacity));
        const int alpha = static_cast<int>(opacity * 255.0f);
        const float thickness = (std::max)(0.5f,
            (std::min)(5.0f, PlayerVisuals::flLookLaserThickness));
        const float length = (std::max)(100.0f,
            (std::min)(3000.0f, PlayerVisuals::flLookLaserLength));

        for (int i = 0; i < snapshot.playerCount; ++i) {
            const PlayerVisuals::Player& player = snapshot.players[i];
            if (player.local) continue;
            const bool teammate = player.team == snapshot.localTeam;
            if (PlayerVisuals::bLookLaserNearbyOnly) {
                const float radius = (std::max)(150.0f, (std::min)(
                    3000.0f, PlayerVisuals::flLookLaserNearbyRadius));
                if (PlayerDistance2D(snapshot.localPos, player.pos) > radius)
                    continue;
            } else if (!PlayerVisualFilterAllows(
                           PlayerVisuals::iLookLaserFilter, teammate)) {
                continue;
            }

            Vector origin = player.pos;
            origin.z += 78.0f;
            const float pitch = player.pitch * 3.14159265f / 180.0f;
            const float yaw = player.yaw * 3.14159265f / 180.0f;
            const float cp = cosf(pitch);
            const Vector direction = {
                cp * cosf(yaw), cp * sinf(yaw), -sinf(pitch)
            };
            const ImU32 color = PlayerCustomColor(
                PlayerVisuals::flLookLaserColor, alpha);

            constexpr int SEGMENTS = 28;
            bool previousValid = false;
            ImVec2 previous = {};
            for (int segment = 0; segment <= SEGMENTS; ++segment) {
                const float t = static_cast<float>(segment) /
                                static_cast<float>(SEGMENTS);
                const Vector point = {
                    origin.x + direction.x * length * t,
                    origin.y + direction.y * length * t,
                    origin.z + direction.z * length * t
                };
                float x = 0.0f, y = 0.0f;
                const bool valid = ArrowWorldToScreen(point, x, y);
                if (valid && previousValid) {
                    const ImVec2 current(x, y);
                    dl->AddLine(previous, current, color, thickness);
                }
                previous = ImVec2(x, y);
                previousValid = valid;
            }
        }
    }

    static void DrawControlRing(const PlayerVisuals::Snapshot& snapshot,
                                const PlayerVisuals::Player& player, ImDrawList* dl,
                                const Vector& center, float radius, int segments,
                                float alphaScale, float widthScale, bool soft) {
        float cameraX = View::g_setup.origin.x - center.x;
        float cameraY = View::g_setup.origin.y - center.y;
        const float cameraLength = sqrtf(cameraX * cameraX + cameraY * cameraY);
        if (cameraLength > 1.0f) {
            cameraX /= cameraLength;
            cameraY /= cameraLength;
        }

        for (int i = 0; i < segments; ++i) {
            const float a0 = (float)i / (float)segments * 6.2831853f;
            const float a1 = (float)(i + 1) / (float)segments * 6.2831853f;
            const float am = (a0 + a1) * 0.5f;
            const float facing = cameraLength > 1.0f
                ? cosf(am) * cameraX + sinf(am) * cameraY : 1.0f;
            float depthCue = (facing + 0.34f) / 0.82f;
            depthCue = (std::max)(0.0f, (std::min)(1.0f, depthCue));
            depthCue = depthCue * depthCue * (3.0f - 2.0f * depthCue);

            const Vector p0 = { center.x + cosf(a0) * radius,
                                center.y + sinf(a0) * radius, center.z };
            const Vector p1 = { center.x + cosf(a1) * radius,
                                center.y + sinf(a1) * radius, center.z };
            float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
            if (!ArrowWorldToScreen(p0, x0, y0) || !ArrowWorldToScreen(p1, x1, y1))
                continue;

            const int coreAlpha = (int)((20.0f + 215.0f * depthCue) * alphaScale);
            const int shadowAlpha = (int)((16.0f + 130.0f * depthCue) * alphaScale);
            const ImVec2 s0(x0, y0), s1(x1, y1);
            if (soft && depthCue > 0.08f) {
                const int glowAlpha = (int)(52.0f * depthCue * alphaScale);
                dl->AddLine(s0, s1, IM_COL32(5, 7, 9, shadowAlpha),
                            (1.0f + 3.6f * depthCue) * widthScale);
                dl->AddLine(s0, s1,
                            ControlZoneColor(snapshot, player, glowAlpha),
                            (1.0f + 2.2f * depthCue) * widthScale);
            } else if (depthCue > 0.12f) {
                dl->AddLine(s0, s1, IM_COL32(5, 7, 9, shadowAlpha),
                            (1.35f + 0.85f * depthCue) * widthScale);
            }
            dl->AddLine(s0, s1,
                        ControlZoneColor(snapshot, player, coreAlpha),
                        (0.75f + 0.85f * depthCue) * widthScale);
        }
    }

    static void DrawPlayerControlZone(const PlayerVisuals::Snapshot& snapshot,
                                      const PlayerVisuals::Player& player,
                                      ImDrawList* dl, float radius) {
        // ModelRenderInfo::origin is already interpolated by the engine for
        // this exact rendered frame. Do not smooth it again: that adds a
        // visible one-tick delay. Off-screen players use the safe tick sample.
        Vector center = player.pos;
        Vector renderOrigin = {};
        if (PlayerVisuals::GetRenderOrigin(player.entIdx, renderOrigin))
            center = renderOrigin;
        center.z += 0.6f;
        const float emphasis = player.possession ? 1.0f : 0.62f;
        const int style = PlayerVisuals::iControlZoneStyle == 0 ? 0 : 1;

        switch (style) {
        case 1: { 
            DrawControlRing(snapshot, player, dl, center, radius, 48,
                            emphasis, 0.92f, false);
            const float pulse = fmodf((float)GetTickCount64() * 0.00125f +
                                      (float)(player.entIdx & 7) * 0.09f, 1.0f);
            const float pulseAlpha = emphasis * (1.0f - pulse) * 0.58f;
            DrawControlRing(snapshot, player, dl, center, radius + 3.0f + 11.0f * pulse,
                            40, pulseAlpha, 0.86f, true);
            break;
        }
        default: 
            DrawControlRing(snapshot, player, dl, center, radius, 64,
                            emphasis, 1.0f, true);
            break;
        }
    }

    static void DrawControlZone(const PlayerVisuals::Snapshot& snapshot, ImDrawList* dl) {
        if (!PlayerVisuals::bControlZone) return;
        const float radius = (std::max)(10.0f,
            (std::min)(150.0f, snapshot.standingReach));
        
        
        for (int i = 0; i < snapshot.playerCount; ++i) {
            const PlayerVisuals::Player& player = snapshot.players[i];
            if (!PlayerVisuals::bControlZoneAlways && !player.possession) continue;
            DrawPlayerControlZone(snapshot, player, dl, radius);
        }
    }

    static void DrawNameplateText(ImDrawList* dl, ImFont* font, float fontSize,
                                  const ImVec2& pos, ImU32 color, const char* text) {
        const int textAlpha = (int)((color >> IM_COL32_A_SHIFT) & 0xFFu);
        const ImU32 shadow = IM_COL32(3, 5, 7, (std::min)(230, textAlpha));
        if (PlayerVisuals::bNameplateShadow) {
            dl->AddText(font, fontSize, ImVec2(pos.x - 1.0f, pos.y), shadow, text);
            dl->AddText(font, fontSize, ImVec2(pos.x + 1.0f, pos.y), shadow, text);
            dl->AddText(font, fontSize, ImVec2(pos.x, pos.y - 1.0f), shadow, text);
            dl->AddText(font, fontSize, ImVec2(pos.x, pos.y + 1.0f), shadow, text);
        }
        dl->AddText(font, fontSize, pos, color, text);
    }

    static void DrawCustomNameplates(const PlayerVisuals::Snapshot& snapshot,
                                     ImDrawList* dl) {
        if (!PlayerVisuals::bNameplates) return;
        const float maxDistance = (std::max)(400.0f,
            (std::min)(6000.0f, PlayerVisuals::flNameplateMaxDistance));
        for (int i = 0; i < snapshot.playerCount; ++i) {
            const PlayerVisuals::Player& player = snapshot.players[i];
            if (player.local && !PlayerVisuals::bNameplateShowLocal) continue;
            
            // producer retries GetPlayerInfo and publishes the label once the
            // engine has supplied it.
            if (!player.name[0]) continue;
            const bool teammate = player.team == snapshot.localTeam;
            if (PlayerVisuals::iNameplateFilter == 1 && !teammate) continue;
            if (PlayerVisuals::iNameplateFilter == 2 && teammate) continue;

            const float distance = PlayerDistance2D(snapshot.localPos, player.pos);
            if (distance > maxDistance) continue;
            Vector head = player.pos;
            head.z += (std::max)(60.0f,
                (std::min)(140.0f, PlayerVisuals::flNameplateHeight));
            float x = 0.0f, y = 0.0f;
            if (!ArrowWorldToScreen(head, x, y)) continue;

            char label[80] = {};
            if (PlayerVisuals::bNameplateDistance)
                snprintf(label, sizeof(label), "%s  %.0fu", player.name, distance);
            else
                snprintf(label, sizeof(label), "%s", player.name);

            ImFont* font = PlayerVisuals::iNameplateFont == 1 ? g_fontHeader
                         : (PlayerVisuals::iNameplateFont == 2 ? ImGui::GetFont()
                                                               : g_fontText);
            if (!font) font = ImGui::GetFont();
            const float scale = (std::max)(0.65f,
                (std::min)(1.80f, PlayerVisuals::flNameplateScale));
            const float fontSize = font->LegacySize * scale;
            const ImVec2 size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label);
            const float opacity = (std::max)(0.05f,
                (std::min)(1.0f, PlayerVisuals::flNameplateOpacity));
            const float fade = PlayerVisuals::bNameplateFade
                ? (std::max)(0.22f, 1.0f - distance / (maxDistance * 1.14f)) : 1.0f;
            const int alpha = (int)(255.0f * opacity * fade);
            const float padX = PlayerVisuals::iNameplateStyle == 0 ? 0.0f : 8.0f * scale;
            const float padY = PlayerVisuals::iNameplateStyle == 0 ? 0.0f : 4.0f * scale;
            const ImVec2 pos(x - size.x * 0.5f, y - size.y);
            const ImVec2 boxMin(pos.x - padX, pos.y - padY);
            const ImVec2 boxMax(pos.x + size.x + padX, pos.y + size.y + padY);

            ImU32 accent = PlayerVisuals::bNameplateUseTeamColors
                ? PlayerTeamColor(snapshot, player.team, alpha)
                : PlayerCustomColor(teammate ? PlayerVisuals::flNameplateTeammateColor
                                             : PlayerVisuals::flNameplateOpponentColor,
                                    alpha);
            if (PlayerVisuals::iNameplateStyle != 0) {
                const int backgroundAlpha = (int)(alpha * (std::max)(0.0f,
                    (std::min)(1.0f, PlayerVisuals::flNameplateBackgroundOpacity)));
                const float rounding = PlayerVisuals::iNameplateStyle == 2
                    ? (boxMax.y - boxMin.y) * 0.5f : 3.0f * scale;
                dl->AddRectFilled(boxMin, boxMax,
                    PlayerCustomColor(PlayerVisuals::flNameplateBackgroundColor,
                                      backgroundAlpha), rounding);
                if (PlayerVisuals::bNameplateBorder)
                    dl->AddRect(boxMin, boxMax,
                        PlayerCustomColor(PlayerVisuals::flNameplateBorderColor, alpha),
                        rounding, 0, 1.0f);
            }

            DrawNameplateText(dl, font, fontSize, pos,
                PlayerCustomColor(PlayerVisuals::flNameplateTextColor, alpha), label);

            if (PlayerVisuals::bNameplateTeamLine) {
                const float lineHalf = PlayerVisuals::iNameplateStyle == 0
                    ? (std::min)(22.0f * scale, (std::max)(8.0f, size.x * 0.28f))
                    : (boxMax.x - boxMin.x) * 0.5f;
                const float lineY = PlayerVisuals::iNameplateStyle == 0
                    ? y + 3.0f : boxMax.y;
                dl->AddLine(ImVec2(x - lineHalf, lineY),
                            ImVec2(x + lineHalf, lineY), accent,
                            PlayerVisuals::iNameplateStyle == 0 ? 2.0f : 2.5f);
            }
            if (PlayerVisuals::bNameplatePossession && player.possession) {
                const float markerX = boxMin.x - 6.0f * scale;
                const float markerY = (boxMin.y + boxMax.y) * 0.5f;
                dl->AddCircleFilled(ImVec2(markerX, markerY), 3.0f * scale, accent, 14);
                dl->AddCircle(ImVec2(markerX, markerY), 3.0f * scale,
                              IM_COL32(4, 6, 8, alpha), 14, 1.0f);
            }
        }
    }

    static void DrawFreeTeammate(const PlayerVisuals::Snapshot& snapshot, ImDrawList* dl) {
        if (!PlayerVisuals::bFreeTeammate || snapshot.freeEntIdx < 0) return;
        Vector marker = snapshot.freePos;
        marker.z += 108.0f;
        float x = 0.0f, y = 0.0f;
        if (!ArrowWorldToScreen(marker, x, y)) return;

        const float time = (float)(GetTickCount64() % 1000000ULL) * 0.001f;
        y += sinf(time * 3.6f) * 2.0f;
        const ImU32 color = IM_COL32(142, 226, 82, 250);
        const ImU32 shadow = IM_COL32(4, 7, 6, 230);
        const ImVec2 left(x - 8.0f, y - 11.0f);
        const ImVec2 right(x + 8.0f, y - 11.0f);
        const ImVec2 tip(x, y);
        dl->AddTriangleFilled(left, right, tip, color);
        dl->AddTriangle(left, right, tip, shadow, 1.5f);

        const char* label = "OPEN";
        const ImVec2 size = ImGui::CalcTextSize(label);
        ImFont* font = g_fontText ? g_fontText : ImGui::GetFont();
        DrawNameplateText(dl, font, font->LegacySize,
                          ImVec2(x - size.x * 0.5f, y - size.y - 16.0f), color, label);
    }

    static void DrawPlayerVisuals() {
        if (!View::g_valid.load(std::memory_order_acquire)) return;
        PlayerVisuals::Snapshot snapshot = {};
        if (!PlayerVisuals::GetSnapshot(snapshot)) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        DrawSnaplines(snapshot, dl);
        DrawSkeletonEsp(snapshot, dl);
        DrawLookLasers(snapshot, dl);
        DrawControlZone(snapshot, dl);
        DrawCustomNameplates(snapshot, dl);
        DrawFreeTeammate(snapshot, dl);
    }

    static void DrawOffsideIndicators() {
        if (!OffsideLine::bEnabled ||
            !View::g_valid.load(std::memory_order_acquire)) return;
        OffsideLine::IndicatorSnapshot snapshot = {};
        if (!OffsideLine::GetIndicatorSnapshot(snapshot)) return;

        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const float time = static_cast<float>(GetTickCount64() % 1000000ULL) * 0.001f;
        const ImU32 shadow = IM_COL32(5, 7, 9, 225);

        auto markerLabel = [&](const OffsideLine::Marker& marker, const char* text,
                               ImU32 color, bool compact) -> bool {
            if (!marker.valid) return false;
            Vector head = marker.pos;
            head.z += compact ? 82.0f : 92.0f;
             float x = 0.0f, y = 0.0f;
             if (!ArrowWorldToScreen(head, x, y)) return false;
             const float bob = compact ? 0.0f : sinf(time * 4.2f) * 2.0f;
             // Keep offside labels in their own screen-space lane above player
             // nameplates and other head-attached indicators. Scaling the gap
             // with the configured nameplate size prevents overlap even when a
             // large panel/pill style is selected.
             const float nameplateScale = (std::max)(0.65f,
                 (std::min)(1.80f, PlayerVisuals::flNameplateScale));
             const float labelLaneOffset = compact
                 ? 14.0f + 12.0f * nameplateScale
                 : 22.0f + 18.0f * nameplateScale;
             y += bob - labelLaneOffset;
             const float width = compact ? 7.0f : 10.0f;
            const float height = compact ? 9.0f : 12.0f;
            const ImVec2 tip(x, y + 2.0f);
            const ImVec2 left(x - width, y - height);
            const ImVec2 right(x + width, y - height);
            dl->AddTriangleFilled(left, right, tip, color);
            dl->AddTriangle(left, right, tip, shadow, 1.5f);

            if (text && text[0]) {
                const ImVec2 textSize = ImGui::CalcTextSize(text);
                const ImVec2 p0(x - textSize.x * 0.5f - 7.0f,
                                y - height - textSize.y - 8.0f);
                const ImVec2 p1(p0.x + textSize.x + 14.0f,
                                p0.y + textSize.y + 6.0f);
                dl->AddRectFilled(p0, p1, IM_COL32(12, 14, 17, compact ? 185 : 220), 5.0f);
                dl->AddRect(p0, p1, color, 5.0f, 0, 1.0f);
                dl->AddText(ImVec2(p0.x + 7.0f, p0.y + 3.0f), color, text);
            }
            return true;
        };

        if (snapshot.attackState == 2 && snapshot.local.valid) {
            char text[48] = {};
            snprintf(text, sizeof(text), "OFFSIDE  +%.0fu",
                     (std::max)(0.0f, snapshot.local.amount));
            markerLabel(snapshot.local, text, IM_COL32(245, 72, 76, 250), false);
        }

        if (snapshot.defensiveAnchor.valid) {
            char text[48] = "LINE";
            ImU32 color = IM_COL32(83, 205, 236, 240);
            if (snapshot.localBreaksLine) {
                snprintf(text, sizeof(text), "PUSH UP  %.0fu", snapshot.localCorrection);
                color = IM_COL32(245, 92, 70, 250);
            }
            const bool onScreen = markerLabel(snapshot.defensiveAnchor, text, color, false);
            if (!onScreen) {
                const ViewBasis vb = GetViewBasis();
                if (vb.valid) {
                    const Vector target = snapshot.defensiveAnchor.pos;
                    const Vector d = { target.x - vb.origin.x, target.y - vb.origin.y,
                                       target.z - vb.origin.z };
                    float dx = d.x * vb.right.x + d.y * vb.right.y + d.z * vb.right.z;
                    float dy = -(d.x * vb.up.x + d.y * vb.up.y + d.z * vb.up.z);
                    const float depth = d.x * vb.fwd.x + d.y * vb.fwd.y + d.z * vb.fwd.z;
                    if (depth < 0.0f) { dx = -dx; dy = -dy; }
                    float length = sqrtf(dx * dx + dy * dy);
                    if (length > 0.001f) {
                        dx /= length; dy /= length;
                        const float halfW = vb.width * 0.5f - 46.0f;
                        const float halfH = vb.height * 0.5f - 46.0f;
                        const float sx = fabsf(dx) > 0.001f ? halfW / fabsf(dx) : 1e6f;
                        const float sy = fabsf(dy) > 0.001f ? halfH / fabsf(dy) : 1e6f;
                        const float edge = (std::min)(sx, sy);
                        const ImVec2 tip(vb.width * 0.5f + dx * edge,
                                         vb.height * 0.5f + dy * edge);
                        const ImVec2 side(-dy, dx);
                        const ImVec2 base(tip.x - dx * 17.0f, tip.y - dy * 17.0f);
                        dl->AddTriangleFilled(tip,
                            ImVec2(base.x + side.x * 8.0f, base.y + side.y * 8.0f),
                            ImVec2(base.x - side.x * 8.0f, base.y - side.y * 8.0f), color);
                        dl->AddText(ImVec2(tip.x - 18.0f, tip.y + 8.0f), color, "LINE");
                    }
                }
            }
        }

        for (int i = 0; i < snapshot.opponentCount; ++i)
            markerLabel(snapshot.opponents[i], "OFF", IM_COL32(235, 92, 96, 205), true);
    }

    
    
    static void DrawAerial() {
        if (!Aerial::bEnabled || !Aerial::g_valid) return;
        if (!View::g_valid.load(std::memory_order_acquire)) return;

        const ViewBasis vb = GetViewBasis();
        if (!vb.valid) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const float tsec = (float)GetTickCount() * 0.001f;
        const float pulse = 0.5f + 0.5f * sinf(tsec * 4.2f);
        auto colorChannel = [](float v) {
            if (!_finite(v)) return 0;
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            return (int)(v * 255.0f + 0.5f);
        };
        const int cr = colorChannel(Aerial::flIndicatorColor[0]);
        const int cg = colorChannel(Aerial::flIndicatorColor[1]);
        const int cb = colorChannel(Aerial::flIndicatorColor[2]);
        const ImU32 col = IM_COL32(cr, cg, cb, 245);
        const ImU32 soft = IM_COL32(cr, cg, cb, 48);
        const ImU32 dim = IM_COL32(cr, cg, cb, 135);
        const ImU32 shadow = IM_COL32(4, 7, 9, 220);

        char label[64] = {};
        if (Aerial::g_opponentArrival >= 0.0f) {
            const float margin = Aerial::g_opponentArrival - Aerial::g_yourArrival;
            snprintf(label, sizeof(label), "AERIAL %.1fs  %c%.1fs",
                     Aerial::g_timeToContest, margin >= 0.0f ? '+' : '-', fabsf(margin));
        } else {
            snprintf(label, sizeof(label), "AERIAL %.1fs  OPEN", Aerial::g_timeToContest);
        }
        if (Aerial::g_autoJumpTriggered)
            strcat_s(label, sizeof(label), "  JUMP");
        else if (Aerial::bAutoJump && Aerial::g_autoJumpReady)
            strcat_s(label, sizeof(label), "  AUTO");

        float cx = 0.0f, cy = 0.0f;
        const bool projected = ArrowWorldToScreen(Aerial::g_contestPos, cx, cy);
        const bool onScreen = projected && cx >= 24.0f && cy >= 24.0f &&
                              cx <= (float)vb.width - 24.0f &&
                              cy <= (float)vb.height - 24.0f;

        if (!onScreen) {
            const Vector d = { Aerial::g_contestPos.x - vb.origin.x,
                               Aerial::g_contestPos.y - vb.origin.y,
                               Aerial::g_contestPos.z - vb.origin.z };
            float dx = d.x * vb.right.x + d.y * vb.right.y + d.z * vb.right.z;
            float dy = -(d.x * vb.up.x + d.y * vb.up.y + d.z * vb.up.z);
            const float depth = d.x * vb.fwd.x + d.y * vb.fwd.y + d.z * vb.fwd.z;
            if (depth < 0.0f) { dx = -dx; dy = -dy; }
            float len = sqrtf(dx * dx + dy * dy);
            if (len < 0.001f) { dx = 0.0f; dy = -1.0f; len = 1.0f; }
            dx /= len; dy /= len;
            const float halfW = (float)vb.width * 0.5f - 48.0f;
            const float halfH = (float)vb.height * 0.5f - 48.0f;
            const float sx = fabsf(dx) > 0.001f ? halfW / fabsf(dx) : 1e6f;
            const float sy = fabsf(dy) > 0.001f ? halfH / fabsf(dy) : 1e6f;
            const float edge = sx < sy ? sx : sy;
            const ImVec2 tip((float)vb.width * 0.5f + dx * edge,
                             (float)vb.height * 0.5f + dy * edge);
            const ImVec2 side(-dy, dx);
            const ImVec2 base(tip.x - dx * 18.0f, tip.y - dy * 18.0f);
            dl->AddTriangleFilled(tip,
                ImVec2(base.x + side.x * 9.0f, base.y + side.y * 9.0f),
                ImVec2(base.x - side.x * 9.0f, base.y - side.y * 9.0f), col);
            if (Aerial::bShowText) {
                const ImVec2 ts = ImGui::CalcTextSize(label);
                const ImVec2 tp(tip.x - ts.x * 0.5f, tip.y + 12.0f);
                dl->AddText(ImVec2(tp.x + 1.0f, tp.y + 1.0f), shadow, label);
                dl->AddText(tp, col, label);
            }
            return;
        }

        
        
        float remaining = Aerial::g_timeToContest;
        if (!_finite(remaining) || remaining < 0.0f) remaining = 0.0f;
        float proximity = remaining / 2.5f;
        if (proximity > 1.0f) proximity = 1.0f;
        const float targetRadius = 31.0f + proximity * 68.0f;
        static float sClosingRadius = targetRadius;
        if (!_finite(sClosingRadius) || fabsf(sClosingRadius - targetRadius) > 48.0f) {
            sClosingRadius = targetRadius;
        } else {
            float dt = ImGui::GetIO().DeltaTime;
            if (dt < 0.0f) dt = 0.0f;
            if (dt > 0.05f) dt = 0.05f;
            const float follow = 1.0f - expf(-10.0f * dt);
            sClosingRadius += (targetRadius - sClosingRadius) * follow;
        }

        Draw3DDisc(Aerial::g_contestPos, 28.0f, soft, dl);
        Draw3DRing(Aerial::g_contestPos, 27.0f, col, dl, 2.5f);
        Draw3DRing(Aerial::g_contestPos, sClosingRadius + pulse * 2.5f,
                   dim, dl, 1.4f + pulse * 1.1f);
        Draw3DRing(Aerial::g_contestPos, 9.0f,
                   IM_COL32(245, 247, 248, 220), dl, 1.5f);

        if (Aerial::bShowText) {
            const ImVec2 ts = ImGui::CalcTextSize(label);
            const ImVec2 tp(cx - ts.x * 0.5f, cy - 31.0f);
            dl->AddText(ImVec2(tp.x + 1.0f, tp.y + 1.0f), shadow, label);
            dl->AddText(tp, col, label);
        }
    }

    
    
    static void DrawNetHud() {
        if (!Net::bShowHud) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImVec2 ds = ImGui::GetIO().DisplaySize;
        const float w = 150.0f, h = 60.0f;
        const float x = ds.x - w - 14.0f, y = 14.0f;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(11, 12, 12, 225), 6.0f);
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + 3), MENU_ACCENT, 6.0f, ImDrawFlags_RoundCornersTop);
        if (g_fontText) ImGui::PushFont(g_fontText);

        
        
        
        const Net::TimingSnapshot timing = Net::GetTiming();
        const float ping = timing.valid ? timing.roundTrip * 1000.0f : -1.0f;
        char buf[64];
        if (ping < 0.0f) {
            dl->AddText(ImVec2(x + 10, y + 20), IM_COL32(150, 150, 150, 255), "network: disconnected");
        } else {
            const ImU32 pc = ping < 60.0f ? IM_COL32(60, 220, 90, 255)
                            : (ping < 120.0f ? IM_COL32(230, 200, 40, 255) : IM_COL32(230, 60, 40, 255));
            snprintf(buf, sizeof(buf), "Ping   %.0f ms", ping);
            dl->AddText(ImVec2(x + 10, y + 8), pc, buf);
            const float loss = timing.lossIncoming * 100.0f;
            const float choke = timing.chokeIncoming * 100.0f;
            snprintf(buf, sizeof(buf), "Loss   %.0f %%", loss);
            dl->AddText(ImVec2(x + 10, y + 25), IM_COL32(205, 207, 211, 255), buf);
            snprintf(buf, sizeof(buf), "Choke  %.0f %%", choke);
            dl->AddText(ImVec2(x + 10, y + 42), IM_COL32(205, 207, 211, 255), buf);
        }
        if (g_fontText) ImGui::PopFont();
    }

    static void DrawRadar() {
        if (!Radar::bEnabled) return;
        Radar::Snapshot snapshot = {};
        if (!Radar::GetSnapshot(snapshot)) return;

        const float xMin = min(min(snapshot.home.cornerLeft.x, snapshot.home.cornerRight.x),
                               min(snapshot.away.cornerLeft.x, snapshot.away.cornerRight.x));
        const float xMax = max(max(snapshot.home.cornerLeft.x, snapshot.home.cornerRight.x),
                               max(snapshot.away.cornerLeft.x, snapshot.away.cornerRight.x));
        const float yMin = min(min(snapshot.home.cornerLeft.y, snapshot.home.cornerRight.y),
                               min(snapshot.away.cornerLeft.y, snapshot.away.cornerRight.y));
        const float yMax = max(max(snapshot.home.cornerLeft.y, snapshot.home.cornerRight.y),
                               max(snapshot.away.cornerLeft.y, snapshot.away.cornerRight.y));
        const float worldWidth = xMax - xMin;
        const float worldLength = yMax - yMin;
        if (worldWidth < 100.0f || worldLength < 100.0f) return;

        
        
        const float viewWidth = worldWidth;
        const float viewLength = worldLength;
        const float viewXMin = xMin;
        const float viewYMin = yMin;

        float longSide = Radar::flWidth;
        if (longSide < 220.0f) longSide = 220.0f;
        if (longSide > 560.0f) longSide = 560.0f;
        float aspect = worldWidth / worldLength;
        if (aspect < 0.42f) aspect = 0.42f;
        if (aspect > 0.72f) aspect = 0.72f;
        const float fieldWidth = longSide * aspect;
        const float fieldHeight = longSide;
        
        const float pad = 0.0f;
        const float panelWidth = fieldWidth + pad * 2.0f;
        const float panelHeight = fieldHeight + pad * 2.0f;
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        if (display.x < 320.0f || display.y < 200.0f) return;
        const float margin = 18.0f;
        auto presetPosition = [&]() {
            switch (Radar::iPosition) {
            case 0: return ImVec2(margin, 118.0f);
            case 2: return ImVec2(margin, display.y - panelHeight - margin);
            case 3: return ImVec2(display.x - panelWidth - margin,
                                  display.y - panelHeight - margin);
            default: return ImVec2(display.x - panelWidth - margin, 118.0f);
            }
        };
        const float maxPanelX = max(0.0f, display.x - panelWidth);
        const float maxPanelY = max(0.0f, display.y - panelHeight);
        const bool hasAnchor = Radar::flAnchorX >= 0.0f && Radar::flAnchorX <= 1.0f &&
                               Radar::flAnchorY >= 0.0f && Radar::flAnchorY <= 1.0f;
        const bool hasLegacyPosition = Radar::flPosX >= 0.0f && Radar::flPosY >= 0.0f;
        const bool hasCustomPosition = hasAnchor || hasLegacyPosition;
        ImVec2 panelPos = hasAnchor
            ? ImVec2(Radar::flAnchorX * maxPanelX, Radar::flAnchorY * maxPanelY)
            : (hasLegacyPosition ? ImVec2(Radar::flPosX, Radar::flPosY) : presetPosition());
        auto clampPanelPosition = [&]() {
            if (panelPos.x < 0.0f) panelPos.x = 0.0f;
            if (panelPos.y < 0.0f) panelPos.y = 0.0f;
            if (panelPos.x > maxPanelX) panelPos.x = maxPanelX;
            if (panelPos.y > maxPanelY) panelPos.y = maxPanelY;
        };
        clampPanelPosition();
        if (hasCustomPosition) {
            Radar::flPosX = panelPos.x;
            Radar::flPosY = panelPos.y;
            // One-time migration from old absolute coordinates, then anchors
            // remain stable across Alt-Tab/resolution and panel-size changes.
            Radar::flAnchorX = maxPanelX > 1.0f ? panelPos.x / maxPanelX : 0.0f;
            Radar::flAnchorY = maxPanelY > 1.0f ? panelPos.y / maxPanelY : 0.0f;
        }

        
        // open. Movement is applied to persistent coordinates on the next
        
        if (g_menuVisible) {
            ImGui::SetNextWindowPos(panelPos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(panelWidth, panelHeight), ImGuiCond_Always);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::Begin("##radar_drag_surface", nullptr,
                         ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
            ImGui::InvisibleButton("##radar_drag", ImVec2(panelWidth, panelHeight));
            static ImVec2 dragOffset = {};
            if (ImGui::IsItemActivated())
                dragOffset = ImVec2(ImGui::GetIO().MousePos.x - panelPos.x,
                                    ImGui::GetIO().MousePos.y - panelPos.y);
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                panelPos.x = ImGui::GetIO().MousePos.x - dragOffset.x;
                panelPos.y = ImGui::GetIO().MousePos.y - dragOffset.y;
                clampPanelPosition();
                Radar::flPosX = panelPos.x;
                Radar::flPosY = panelPos.y;
                Radar::flAnchorX = maxPanelX > 1.0f ? panelPos.x / maxPanelX : 0.0f;
                Radar::flAnchorY = maxPanelY > 1.0f ? panelPos.y / maxPanelY : 0.0f;
            }
            ImGui::End();
            ImGui::PopStyleVar();
        }

        float opacity = Radar::flOpacity;
        if (opacity < 0.05f) opacity = 0.05f;
        if (opacity > 1.0f) opacity = 1.0f;
        const int alpha = (int)(opacity * 255.0f);
        const int markerAlpha = 240;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const ImVec2 fieldMin(panelPos.x + pad, panelPos.y + pad);
        const ImVec2 fieldMax(fieldMin.x + fieldWidth, fieldMin.y + fieldHeight);

        dl->AddRectFilled(fieldMin, fieldMax,
                          IM_COL32(9, 24, 17, (int)(alpha * 0.92f)));

        const float ownGoalY = snapshot.localTeam == 2 ? snapshot.home.goalCenter.y
                                                       : snapshot.away.goalCenter.y;
        const float otherGoalY = snapshot.localTeam == 2 ? snapshot.away.goalCenter.y
                                                         : snapshot.home.goalCenter.y;
        const bool flipLength = ownGoalY > otherGoalY;
        auto mapPoint = [&](const Vector& world) {
            float u = (world.y - viewYMin) / viewLength;
            float v = (world.x - viewXMin) / viewWidth;
            // Switching ends is a 180-degree perspective change, not a mirror:
            // both longitudinal and lateral axes must rotate together.
            if (flipLength) { u = 1.0f - u; v = 1.0f - v; }
            return ImVec2(fieldMin.x + v * fieldWidth,
                          fieldMax.y - u * fieldHeight);
        };

        // Background opacity intentionally does not affect field markings.
        const ImU32 lineColor = IM_COL32(228, 235, 229, 182);
        dl->PushClipRect(fieldMin, fieldMax, true);
        const float fieldCenterX = (xMin + xMax) * 0.5f;
        const float fieldCenterY = (yMin + yMax) * 0.5f;
        const ImVec2 halfA = mapPoint(Vector{ xMin, fieldCenterY, 0.0f });
        const ImVec2 halfB = mapPoint(Vector{ xMax, fieldCenterY, 0.0f });
        dl->AddLine(halfA, halfB, lineColor, 1.2f);
        const ImVec2 center = mapPoint(Vector{ fieldCenterX, fieldCenterY, 0.0f });
        const float lateralScale = fieldWidth / viewWidth;
        const float lengthScale = fieldHeight / viewLength;
        const float centerRadius = min(lateralScale, lengthScale) *
                                   min(worldWidth, worldLength) * 0.16f;
        dl->AddCircle(center, centerRadius, lineColor, 40, 1.2f);
        dl->AddCircleFilled(center, 2.0f, lineColor, 12);

        auto drawPenaltyArea = [&](const Radar::TeamArea& area) {
            ImVec2 a = mapPoint(area.penMin);
            ImVec2 b = mapPoint(area.penMax);
            const ImVec2 mn(min(a.x, b.x), min(a.y, b.y));
            const ImVec2 mx(max(a.x, b.x), max(a.y, b.y));
            dl->AddRect(mn, mx, lineColor, 0.0f, 0, 1.2f);
        };
        drawPenaltyArea(snapshot.home);
        drawPenaltyArea(snapshot.away);

        dl->AddRect(ImVec2(center.x - fieldWidth * 0.12f, fieldMin.y),
                    ImVec2(center.x + fieldWidth * 0.12f, fieldMin.y + 5.0f), lineColor);
        dl->AddRect(ImVec2(center.x - fieldWidth * 0.12f, fieldMax.y - 5.0f),
                    ImVec2(center.x + fieldWidth * 0.12f, fieldMax.y), lineColor);
        dl->AddCircleFilled(ImVec2(center.x, fieldMin.y + fieldHeight * 0.12f),
                            1.5f, lineColor, 10);
        dl->AddCircleFilled(ImVec2(center.x, fieldMax.y - fieldHeight * 0.12f),
                            1.5f, lineColor, 10);

        auto inRadar = [&](const Vector& world) {
            const float u = (world.y - viewYMin) / viewLength;
            const float v = (world.x - viewXMin) / viewWidth;
            return u >= -0.06f && u <= 1.06f && v >= -0.06f && v <= 1.06f;
        };
        float playerScale = Radar::flPlayerMarkerSize;
        if (!_finite(playerScale) || playerScale < 0.55f) playerScale = 0.55f;
        if (playerScale > 2.5f) playerScale = 2.5f;
        for (int i = 0; i < snapshot.playerCount; ++i) {
            const Radar::Player& player = snapshot.players[i];
            if (!inRadar(player.pos)) continue;
            const bool own = player.team == snapshot.localTeam;
            if (own && !player.local && !Radar::bShowTeammates) continue;
            if (!own && !Radar::bShowOpponents) continue;
            const ImVec2 p = mapPoint(player.pos);
            const Radar::TeamArea& teamArea = player.team == 2 ? snapshot.home : snapshot.away;
            const ImU32 teamColor = IM_COL32(teamArea.colorR, teamArea.colorG,
                                             teamArea.colorB, markerAlpha);
            const float luminance = 0.299f * teamArea.colorR + 0.587f * teamArea.colorG +
                                    0.114f * teamArea.colorB;
            const ImU32 outlineColor = luminance > 145.0f
                ? IM_COL32(10, 12, 12, markerAlpha)
                : IM_COL32(245, 247, 245, markerAlpha);

            const float half = 3.3f * playerScale;
            const ImVec2 markerMin(p.x - half, p.y - half);
            const ImVec2 markerMax(p.x + half, p.y + half);
            dl->AddRectFilled(ImVec2(markerMin.x - 1.0f, markerMin.y - 1.0f),
                              ImVec2(markerMax.x + 1.0f, markerMax.y + 1.0f),
                              IM_COL32(2, 4, 4, 205));
            dl->AddRectFilled(markerMin, markerMax, teamColor);
            dl->AddRect(markerMin, markerMax, outlineColor, 0.0f, 0, 1.0f);
            if (player.local) {
                dl->AddRect(ImVec2(markerMin.x - 2.0f, markerMin.y - 2.0f),
                            ImVec2(markerMax.x + 2.0f, markerMax.y + 2.0f),
                            IM_COL32(248, 250, 248, 245), 0.0f, 0, 1.5f);
            }
        }

        if (Radar::bShowBall && snapshot.ballValid && inRadar(snapshot.ball)) {
            const ImVec2 ball = mapPoint(snapshot.ball);
            auto ballChannel = [](float value) {
                int channel = (int)(value * 255.0f + 0.5f);
                return channel < 0 ? 0 : (channel > 255 ? 255 : channel);
            };
            const ImU32 ballColor = IM_COL32(ballChannel(Radar::flBallColor[0]),
                                             ballChannel(Radar::flBallColor[1]),
                                             ballChannel(Radar::flBallColor[2]), markerAlpha);
            float ballScale = Radar::flBallMarkerSize;
            if (!_finite(ballScale) || ballScale < 0.55f) ballScale = 0.55f;
            if (ballScale > 2.5f) ballScale = 2.5f;
            dl->AddCircleFilled(ball, 3.3f * ballScale, IM_COL32(1, 3, 3, 220), 14);
            dl->AddCircleFilled(ball, 2.35f * ballScale, ballColor, 14);
        }
        dl->PopClipRect();
    }

    
    
    static void DrawEventFeed() {
        if (!GameEvents::bShowFeed || GameEvents::g_count <= 0) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const DWORD now = GetTickCount();
        const float LIFE = 6000.0f;
        const float ENTER_TIME = 220.0f;
        const float EXIT_TIME = 650.0f;
        const float TOAST_H = 36.0f;
        const float TOAST_GAP = 6.0f;
        if (g_fontText) ImGui::PushFont(g_fontText);

        const ImVec2 displaySize = ImGui::GetIO().DisplaySize;
        const float baseX = 14.0f;
        float y = displaySize.y - 14.0f - TOAST_H;

        auto saturate = [](float value) {
            if (value < 0.0f) return 0.0f;
            if (value > 1.0f) return 1.0f;
            return value;
        };

        
        for (int i = 0; i < GameEvents::g_count; ++i) {
            const int idx = (GameEvents::g_head - 1 - i + GameEvents::MAX * 2) % GameEvents::MAX;
            const GameEvents::Ev& e = GameEvents::g_recent[idx];
            const float age = (float)(now - e.time);
            if (age > LIFE) continue;

            const float enter = saturate(age / ENTER_TIME);
            const float leave = saturate((LIFE - age) / EXIT_TIME);
            const float alpha = enter * leave;
            const float easedEnter = 1.0f - (1.0f - enter) * (1.0f - enter);
            const int A = (int)(alpha * 255.0f);

            const bool goal = (strstr(e.text, "GOL") != nullptr);
            const bool kickoff = (strstr(e.text, "Kickoff") != nullptr);
            const bool red = (strstr(e.text, "ROJA") != nullptr || strstr(e.text, "roja") != nullptr);
            const bool yellow = !red && strstr(e.text, "AMARILLA") != nullptr;

            int cr = 155, cg = 212, cb = 90;
            if (goal) {
                cr = 155; cg = 212; cb = 90;
            } else if (red) {
                cr = 235; cg = 74; cb = 86;
            } else if (yellow) {
                cr = 240; cg = 194; cb = 72;
            } else if (kickoff) {
                cr = 86; cg = 166; cb = 238;
            }

            const float textW = ImGui::CalcTextSize(e.text).x;
            float toastW = textW + 54.0f;
            if (toastW < 180.0f) toastW = 180.0f;
            if (toastW > 360.0f) toastW = 360.0f;

            const float x = baseX - (1.0f - easedEnter) * 34.0f;
            const ImVec2 p0(x, y);
            const ImVec2 p1(x + toastW, y + TOAST_H);
            const ImU32 accent = IM_COL32(cr, cg, cb, A);

            dl->AddRectFilled(p0, p1, IM_COL32(10, 12, 14, (int)(alpha * 236.0f)), 7.0f);
            dl->AddRect(p0, p1, IM_COL32(74, 78, 82, (int)(alpha * 105.0f)), 7.0f,
                        ImDrawFlags_RoundCornersAll, 1.0f);
            dl->AddRectFilled(p0, ImVec2(x + 34.0f, p1.y), IM_COL32(19, 22, 25, (int)(alpha * 245.0f)),
                              7.0f, ImDrawFlags_RoundCornersLeft);
            dl->AddRectFilled(ImVec2(x + 33.0f, y + 5.0f), ImVec2(x + 34.0f, p1.y - 5.0f), accent);

            const ImVec2 iconCenter(x + 17.0f, y + TOAST_H * 0.5f);
            if (g_texBall) {
                const float halfIcon = 9.5f;
                dl->AddImage(ImTextureRef((ImTextureID)(uintptr_t)g_texBall),
                             ImVec2(iconCenter.x - halfIcon, iconCenter.y - halfIcon),
                             ImVec2(iconCenter.x + halfIcon, iconCenter.y + halfIcon),
                             ImVec2(0, 0), ImVec2(1, 1), accent);
            } else {
                dl->AddCircle(iconCenter, 8.0f, accent, 18, 1.5f);
                dl->AddCircleFilled(iconCenter, 2.4f, accent, 12);
                for (int spoke = 0; spoke < 5; ++spoke) {
                    const float a = -1.5707963f + spoke * 1.2566371f;
                    dl->AddLine(ImVec2(iconCenter.x + cosf(a) * 2.4f,
                                       iconCenter.y + sinf(a) * 2.4f),
                                ImVec2(iconCenter.x + cosf(a) * 7.0f,
                                       iconCenter.y + sinf(a) * 7.0f), accent, 1.0f);
                }
            }

            const ImVec2 textSize = ImGui::CalcTextSize(e.text);
            dl->AddText(ImVec2(x + 44.0f, y + (TOAST_H - textSize.y) * 0.5f - 1.0f),
                        IM_COL32(232, 234, 237, A), e.text);

            const float remaining = saturate((LIFE - age) / LIFE);
            dl->AddRectFilled(ImVec2(x + 7.0f, p1.y - 2.0f),
                              ImVec2(x + 7.0f + (toastW - 14.0f) * remaining, p1.y - 1.0f), accent);

            y -= TOAST_H + TOAST_GAP;
        }
        if (g_fontText) ImGui::PopFont();
    }

    
    static const char* VkName(int vk, char* buf, int bufsz) {
        if (vk == 0) return "None";
        switch (vk) {
            case VK_LBUTTON:  return "Mouse1";
            case VK_RBUTTON:  return "Mouse2";
            case VK_MBUTTON:  return "Mouse3";
            case VK_XBUTTON1: return "Mouse4";
            case VK_XBUTTON2: return "Mouse5";
        }
        UINT sc = MapVirtualKeyA((UINT)vk, MAPVK_VK_TO_VSC);
        if (sc && GetKeyNameTextA((LONG)(sc << 16), buf, bufsz) > 0 && buf[0])
            return buf;
        snprintf(buf, bufsz, "0x%02X", vk);
        return buf;
    }

    
    
    
    static void KeyBindWidget(const char* label, int* keyVar) {
        static int* capturing = nullptr;
        static bool waitRelease = false;
        char kn[64];
        const bool isCapturing = capturing == keyVar;
        const char* keyText = isCapturing ? "Press a key..." : VkName(*keyVar, kn, sizeof(kn));
        const char* visibleEnd = strstr(label, "##");
        if (!visibleEnd) visibleEnd = label + strlen(label);

        ImGui::PushID(keyVar);
        const ImVec2 p0 = ImGui::GetCursorScreenPos();
        const float availW = ImGui::GetContentRegionAvail().x;
        const float h = 32.0f;
        const bool clicked = ImGui::InvisibleButton("##keybind", ImVec2(availW, h));
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, ImVec2(p0.x + availW, p0.y + h),
                          hovered ? IM_COL32(28, 30, 33, 255) : IM_COL32(23, 24, 27, 255), 5.0f);
        const float textY = p0.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(p0.x + 10.0f, textY), IM_COL32(155, 158, 163, 255),
                    label, visibleEnd);
        const ImVec2 kt = ImGui::CalcTextSize(keyText);
        const float badgeW = kt.x + 18.0f;
        const ImVec2 b0(p0.x + availW - badgeW - 6.0f, p0.y + 5.0f);
        const ImVec2 b1(p0.x + availW - 6.0f, p0.y + h - 5.0f);
        dl->AddRectFilled(b0, b1, isCapturing ? IM_COL32(39, 51, 27, 255)
                                               : IM_COL32(37, 39, 43, 255), 4.0f);
        dl->AddText(ImVec2(b0.x + 9.0f, textY), isCapturing ? MENU_ACCENT
                                                            : IM_COL32(195, 198, 202, 255), keyText);
        ImGui::PopID();

        if (clicked) { capturing = keyVar; waitRelease = true; }
        if (capturing == keyVar) {
            if (waitRelease) {
                if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) waitRelease = false;
            } else {
                for (int vk = 1; vk < 256; ++vk) {
                    if (vk == VK_LBUTTON) continue;   
                    if (GetAsyncKeyState(vk) & 0x8000) {
                        *keyVar = (vk == VK_ESCAPE) ? 0 : vk;
                        capturing = nullptr;
                        break;
                    }
                }
            }
        }
    }

    static bool KeyHeld(int key) { return key && (GetAsyncKeyState(key) & 0x8000); }

    // Visible in the gameplay capture; the same session id is used by the CSV.
    
    
    
    
    static void DrawBindsWindow() {
        if (!BindsHud::bShow) return;

        struct BindRow {
            const char* label;
            int key;
            bool active;
        };
        BindRow rows[12] = {};
        int rowCount = 0;
        auto addRow = [&](const char* label, int key, bool active) {
            if (key > 0 && key < 256 && rowCount < (int)(sizeof(rows) / sizeof(rows[0])))
                rows[rowCount++] = { label, key, active };
        };
        addRow("Auto Keeper", AutoGK::iToggleKey, AutoGK::bEnabled);
        addRow("GK Hold", AutoGK::iHoldKey, KeyHeld(AutoGK::iHoldKey));
        addRow("Aim Shot", AimShot::iToggleKey, AimShot::bEnabled);
        addRow("Pass Assist", AutoPass::iAssistKey, AutoPass::IsAssistActive());
        addRow("Quick Pass", AutoPass::iQuickPassKey, KeyHeld(AutoPass::iQuickPassKey));
        addRow("Prediction", BallESP::iPredictionToggleKey, BallESP::bPrediction);
        addRow("Auto Defense", AutoDefense::iToggleKey, AutoDefense::bEnabled);
        addRow("Defense Hold", AutoDefense::iHoldKey, KeyHeld(AutoDefense::iHoldKey));
        addRow("Auto Tackle", AutoTackle::iToggleKey, AutoTackle::bEnabled);
        if (Aerial::bHoldMode)
            addRow("Auto Jump Hold", Aerial::iHoldKey, Aerial::IsAutoJumpActive());
        else
            addRow("Auto Jump", Aerial::iToggleKey, Aerial::bAutoJump);
        addRow("180 Turn", Flick::iKey, KeyHeld(Flick::iKey));
        if (rowCount == 0) return;

        const float BW = 208.0f, TITLEH = 26.0f, ROWH = 20.0f;
        const float BH = TITLEH + 8.0f + rowCount * ROWH + 6.0f;

        ImGui::SetNextWindowSize(ImVec2(BW, BH), ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(UiState::flBindsX, UiState::flBindsY), ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##binds", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground);
        if (g_fontText) ImGui::PushFont(g_fontText);

        const ImVec2 wp = ImGui::GetWindowPos();
        ImGui::SetCursorPos(ImVec2(0, 0));
        ImGui::InvisibleButton("##binds_drag", ImVec2(BW, TITLEH));
        if (g_menuVisible && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            UiState::flBindsX += delta.x;
            UiState::flBindsY += delta.y;
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            if (UiState::flBindsX < 0.0f) UiState::flBindsX = 0.0f;
            if (UiState::flBindsY < 0.0f) UiState::flBindsY = 0.0f;
            if (UiState::flBindsX > display.x - BW) UiState::flBindsX = max(0.0f, display.x - BW);
            if (UiState::flBindsY > display.y - BH) UiState::flBindsY = max(0.0f, display.y - BH);
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 BLK = IM_COL32(11, 12, 12, 235);
        
        dl->AddRectFilled(wp, ImVec2(wp.x + BW, wp.y + BH), BLK, 6.0f);
        
        {
            const float ly = wp.y + TITLEH;
            const float xm = wp.x + BW * 0.5f;
            const ImU32 c0 = AccentColor(1.0f, 0), cM = AccentColor(1.0f, 70);
            dl->AddRectFilledMultiColor(ImVec2(wp.x + 8, ly), ImVec2(xm, ly + 1.0f), c0, cM, cM, c0);
            dl->AddRectFilledMultiColor(ImVec2(xm, ly), ImVec2(wp.x + BW - 8, ly + 1.0f), cM, c0, c0, cM);
        }

        ImGui::SetCursorPos(ImVec2(12, 5));
        ImGui::TextColored(ACC, "binds");

        float ry = TITLEH + 8.0f;
        auto row = [&](const char* label, int key, bool active) {
            char kn[64];
            ImGui::SetCursorPos(ImVec2(14, ry));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            dl->AddCircleFilled(ImVec2(p.x + 3.0f, p.y + ImGui::GetTextLineHeight() * 0.5f), 3.0f,
                                active ? MENU_ACCENT : IM_COL32(66, 68, 72, 255));
            ImGui::SetCursorPosX(28.0f);
            ImGui::TextColored(active ? ImVec4(0.90f, 0.91f, 0.93f, 1.0f) : ImVec4(0.70f, 0.72f, 0.74f, 1.0f),
                               "%-13s", label);
            ImGui::SameLine(0, 4);
            ImGui::TextColored(active ? ACC : ImVec4(0.38f, 0.39f, 0.42f, 1.0f), "%s", VkName(key, kn, sizeof(kn)));
            ry += ROWH;
        };
        for (int i = 0; i < rowCount; ++i)
            row(rows[i].label, rows[i].key, rows[i].active);

        if (g_fontText) ImGui::PopFont();
        ImGui::End();
        ImGui::PopStyleVar();
    }

    
    
    static const float MENU_W = 780.0f, MENU_H = 500.0f;
    static const float MENU_TOP = 60.0f, MENU_SIDE = 66.0f;

    static int g_menuTab = 0;

    static void AddCrispImage(ImDrawList* dl, IDirect3DTexture9* texture,
                              const ImVec2& min, const ImVec2& max, ImU32 color) {
        if (!dl || !texture) return;
        ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
        if (platform.DrawCallback_SetSamplerNearest)
            dl->AddCallback(platform.DrawCallback_SetSamplerNearest, nullptr);
        dl->AddImage(ImTextureRef((ImTextureID)(uintptr_t)texture), min, max,
                     ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), color);
        if (platform.DrawCallback_SetSamplerLinear)
            dl->AddCallback(platform.DrawCallback_SetSamplerLinear, nullptr);
    }

    
    
    
    static bool CustomTab(const char* id, const char* glyph, bool selected,
                          IDirect3DTexture9* iconTexture = nullptr) {
        ImGui::PushID(id);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 size(40, 40);
        const bool pressed = ImGui::InvisibleButton("##t", size);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 mx(pos.x + size.x, pos.y + size.y);
        if (selected) {
            dl->AddRectFilled(pos, mx, IM_COL32(35, 37, 41, 255), 7.0f);
            dl->AddRectFilled(ImVec2(pos.x - 8.0f, pos.y + 9.0f),
                              ImVec2(pos.x - 5.0f, pos.y + size.y - 9.0f), MENU_ACCENT, 2.0f);
        } else if (hovered) {
            dl->AddRectFilled(pos, mx, IM_COL32(27, 29, 32, 255), 7.0f);
        }
        const ImU32 col = selected ? MENU_ACCENT : (hovered ? IM_COL32(185, 190, 194, 255)
                                                            : IM_COL32(83, 86, 93, 255));
        if (iconTexture) {
            const bool keeper = strcmp(id, "Auto Keeper") == 0;
            const float iconW = keeper ? 22.0f : 24.0f;
            const float iconH = keeper ? 26.0f : 24.0f;
            const ImVec2 iconMin(floorf(pos.x + (size.x - iconW) * 0.5f + 0.5f),
                                 floorf(pos.y + (size.y - iconH) * 0.5f + 0.5f));
            AddCrispImage(dl, iconTexture, iconMin,
                          ImVec2(iconMin.x + iconW, iconMin.y + iconH), col);
        } else {
            if (g_fontIcons) ImGui::PushFont(g_fontIcons);
            const ImVec2 ts = ImGui::CalcTextSize(glyph);
            dl->AddText(ImVec2(pos.x + (size.x - ts.x) * 0.5f, pos.y + (size.y - ts.y) * 0.5f), col, glyph);
            if (g_fontIcons) ImGui::PopFont();
        }
        ImGui::PopID();
        return pressed;
    }

    
    
    static bool VisualCategoryButton(const char* label, bool selected, float width) {
        ImGui::PushID(label);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 size(width, 34.0f);
        const bool pressed = ImGui::InvisibleButton("##visual_category", size);
        const bool hovered = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 mx(pos.x + size.x, pos.y + size.y);

        const ImU32 bg = selected ? IM_COL32(35, 37, 41, 255)
                                  : (hovered ? IM_COL32(27, 29, 32, 255)
                                             : IM_COL32(20, 21, 24, 220));
        dl->AddRectFilled(pos, mx, bg, 6.0f);
        dl->AddRect(pos, mx, selected ? AccentColor(0.50f, 255) : MENU_BORDER,
                    6.0f, 0, 1.0f);
        if (selected) {
            dl->AddRectFilled(ImVec2(pos.x + 8.0f, mx.y - 3.0f),
                              ImVec2(mx.x - 8.0f, mx.y - 1.0f), MENU_ACCENT, 2.0f);
        }

        const ImVec2 ts = ImGui::CalcTextSize(label);
        const ImU32 textCol = selected ? IM_COL32(232, 234, 237, 255)
                                       : (hovered ? IM_COL32(190, 194, 198, 255)
                                                  : IM_COL32(118, 121, 127, 255));
        dl->AddText(ImVec2(pos.x + (size.x - ts.x) * 0.5f,
                           pos.y + (size.y - ts.y) * 0.5f - 1.0f), textCol, label);
        ImGui::PopID();
        return pressed;
    }

    
    
    
    static void SectionTitle(const char* t) {
        ImGui::Dummy(ImVec2(0, 5));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float availW = ImGui::GetContentRegionAvail().x;
        const float oldX = ImGui::GetCursorPosX();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(p.x, p.y + 2.0f), ImVec2(p.x + 3.0f, p.y + 18.0f), MENU_ACCENT, 2.0f);
        ImGui::SetCursorPosX(oldX + 11.0f);
        if (g_fontHeader) ImGui::PushFont(g_fontHeader);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.91f, 0.93f, 1.0f));
        ImGui::TextUnformatted(t);
        ImGui::PopStyleColor();
        if (g_fontHeader) ImGui::PopFont();
        const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
        const float y  = mx.y + 7.0f;
        const float x1 = p.x;
        const float x2 = p.x + availW;
        dl->AddLine(ImVec2(x1, y), ImVec2(x2, y), MENU_BORDER, 1.0f);
        dl->AddLine(ImVec2(x1, y), ImVec2(x1 + 42.0f, y), AccentColor(1.0f, 80), 1.0f);
        ImGui::Dummy(ImVec2(0, 8));
    }

    
    
    
    static const char* LabelEnd(const char* label) {
        const char* e = strstr(label, "##");
        return e ? e : label + strlen(label);
    }

    
    static bool Toggle(const char* label, bool* v) {
        ImGui::PushID(label);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float h = 30.0f, box = 18.0f;
        const float availW = ImGui::GetContentRegionAvail().x;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();

        const bool pressed = ImGui::InvisibleButton("##tg", ImVec2(availW, h));
        if (pressed) *v = !*v;
        const bool hov = ImGui::IsItemHovered();

        dl->AddRectFilled(p0, ImVec2(p0.x + availW, p0.y + h),
                          hov ? IM_COL32(28, 30, 33, 255) : IM_COL32(23, 24, 27, 255), 5.0f);
        const float ty = p0.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(p0.x + 10.0f, ty), *v ? IM_COL32(226, 228, 230, 255)
                                                 : IM_COL32(145, 148, 153, 255), label, LabelEnd(label));

        const ImVec2 b0(p0.x + availW - box - 7.0f, p0.y + (h - box) * 0.5f);
        const ImVec2 b1(b0.x + box, b0.y + box);
        dl->AddRectFilled(b0, b1, *v ? AccentColor(0.24f, 255) : IM_COL32(47, 50, 55, 255), 4.0f);
        dl->AddRect(b0, b1, *v ? MENU_ACCENT : IM_COL32(60, 63, 68, 255), 4.0f, 0, 1.0f);
        if (*v) {
            dl->AddLine(ImVec2(b0.x + 4.0f, b0.y + 9.0f), ImVec2(b0.x + 7.5f, b0.y + 12.5f), MENU_ACCENT, 2.0f);
            dl->AddLine(ImVec2(b0.x + 7.5f, b0.y + 12.5f), ImVec2(b0.x + 14.0f, b0.y + 5.5f), MENU_ACCENT, 2.0f);
        }

        ImGui::PopID();
        return pressed;
    }

    
    
    static bool SliderStyled(const char* label, float* v, float vmin, float vmax, const char* fmt) {
        ImGui::PushID(label);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float availW = ImGui::GetContentRegionAvail().x;
        const float lineH = ImGui::GetTextLineHeight();
        const float trackH = 4.0f, knobR = 5.0f;
        const float widgetH = 49.0f;
        const ImVec2 p0 = ImGui::GetCursorScreenPos();

        bool pressed = ImGui::InvisibleButton("##sld", ImVec2(availW, widgetH));
        const bool active = ImGui::IsItemActive();

        const float ty = p0.y + 38.0f;
        const float tx0 = p0.x + 10.0f, tx1 = p0.x + availW - 10.0f;
        float frac = (vmax > vmin) ? (*v - vmin) / (vmax - vmin) : 0.0f;
        frac = frac < 0 ? 0 : (frac > 1 ? 1 : frac);

        if (active) {
            float nf = (ImGui::GetIO().MousePos.x - tx0) / (tx1 - tx0);
            nf = nf < 0 ? 0 : (nf > 1 ? 1 : nf);
            *v = vmin + nf * (vmax - vmin);
            frac = nf;
            pressed = true;
        }
        const float kx = tx0 + frac * (tx1 - tx0);

        dl->AddRectFilled(p0, ImVec2(p0.x + availW, p0.y + widgetH),
                          active ? IM_COL32(27, 29, 31, 255) : IM_COL32(23, 24, 27, 255), 5.0f);
        dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 7.0f), IM_COL32(183, 186, 190, 255), label, LabelEnd(label));
        char val[64]; snprintf(val, sizeof(val), fmt, *v);
        const float vw = ImGui::CalcTextSize(val).x;
        dl->AddText(ImVec2(p0.x + availW - vw - 10.0f, p0.y + 7.0f), MENU_ACCENT, val);

        dl->AddRectFilled(ImVec2(tx0, ty - trackH * 0.5f), ImVec2(tx1, ty + trackH * 0.5f),
                          IM_COL32(48, 50, 54, 255), trackH * 0.5f);
        dl->AddRectFilled(ImVec2(tx0, ty - trackH * 0.5f), ImVec2(kx, ty + trackH * 0.5f),
                          MENU_ACCENT, trackH * 0.5f);
        dl->AddCircleFilled(ImVec2(kx, ty), knobR + 2.0f, IM_COL32(20, 21, 23, 255));
        dl->AddCircleFilled(ImVec2(kx, ty), knobR, MENU_ACCENT);

        ImGui::PopID();
        return pressed;
    }

    
    static bool ComboStyled(const char* label, int* v, const char* items) {
        ImGui::PushID(label);
        ImGui::TextUnformatted(label, LabelEnd(label));
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10, 6));
        const bool ch = ImGui::Combo("##c", v, items);
        ImGui::PopStyleVar(2);
        ImGui::PopID();
        return ch;
    }

    
    static void TabAim() {
        ImGui::Columns(2, "##aim_columns", false);
        SectionTitle("General");
        Toggle("Enabled##aim", &AimShot::bEnabled);
        KeyBindWidget("Toggle key##aim", &AimShot::iToggleKey);
        ComboStyled("Version##aim", &AimShot::iControlMode,
                    "AIM V1\0AIM V2\0");
        if (AimShot::iControlMode == 1) {
            SectionTitle("AIM V2 - Assist");
            Toggle("Silent camera##aim_v2", &AimShot::bSilent);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Corrects only the outgoing shot command; your camera remains unchanged.");
            if (!AimShot::bSilent) {
                SliderStyled("Correction FOV##aim_v2", &AimShot::flAssistFov,
                             1.0f, 30.0f, "%.1f deg");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Maximum pitch/yaw correction on the user's release tick.");
            } else {
                ImGui::TextDisabled("Full correction on release");
            }
            ComboStyled("Shot profile##aim_v2", &AimShot::iAssistProfile,
                        "Safe\0Balanced\0Aggressive\0");
            if (AimShot::iAssistProfile == 2) {
                SliderStyled("Corner height##aim_aggressive", &AimShot::flAggressiveCornerHeight,
                             58.0f, 82.0f, "%.0f%%");
                SliderStyled("Corner horizontal##aim_aggressive", &AimShot::flAggressiveCornerHorizontal,
                             75.0f, 99.5f, "%.1f%%");
            }
            ComboStyled("Smoothing##aim_v2", &AimShot::iAssistSmoothType,
                        "Exponential\0Constant speed\0Ease out\0Soft settle\0");
        } else {
            SectionTitle("AIM V1 - Automatic");
            Toggle("Auto fire##aim_v1", &AimShot::bAutoFire);
            if (AimShot::bAutoFire)
                Toggle("Smart power##aim_v1", &AimShot::bSmartPower);
            ComboStyled("Shot profile##aim_v1", &AimShot::iProfile,
                        "Safe\0Balanced\0Aggressive\0");
            if (AimShot::iProfile == 2) {
                SliderStyled("Corner height##aim_aggressive", &AimShot::flAggressiveCornerHeight,
                             58.0f, 82.0f, "%.0f%%");
                SliderStyled("Corner horizontal##aim_aggressive", &AimShot::flAggressiveCornerHorizontal,
                             75.0f, 99.5f, "%.1f%%");
            }
            ComboStyled("Smoothing##aim_v1", &AimShot::iSmoothType,
                        "Exponential\0Constant speed\0Ease out\0Final snap\0");
            if (AimShot::iSmoothType != 3)
                SliderStyled("Smoothing amount##aim_v1", &AimShot::flSmooth,
                             0.0f, 1.0f, "%.2f");
        }
        Toggle("Network compensation", &AimShot::bNetworkCompensation);
        Toggle("Detect curve from A/D", &AimShot::bCurveDetect);
        Toggle("Learn from clean shots", &AimShot::bAutoCalibrate);
        ImGui::TextDisabled("Calibration: %d shots", AimShot::GetCalibrationSampleCount());
        if (ImGui::Button("Reset calibration##aim"))
            AimShot::ResetCalibration();

        ImGui::NextColumn();
        SectionTitle(AimShot::iControlMode == 1 ? "AIM V2 target" : "AIM V1 target");
        if (AimShot::iControlMode == 1) {
            ImGui::TextWrapped("You aim, charge and release. AIM V2 begins after 52% charge, then follows fine camera adjustments with a damped correction.");
            ImGui::TextDisabled("It never fires or changes power; release only completes a bounded remaining error.");
        } else {
            ComboStyled("Selection##aim", &AimShot::iAimMode,
                        "Automatic\0Choose zone\0");

            const float pickerW = ImGui::GetContentRegionAvail().x;
            const ImVec2 pickerSize(pickerW, 126.0f);
            const ImVec2 pickerPos = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##aim_goal_picker", pickerSize);
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const ImVec2 box1(pickerPos.x + pickerSize.x, pickerPos.y + pickerSize.y);
            dl->AddRectFilled(pickerPos, box1, IM_COL32(25, 27, 30, 255), 6.0f);

            const ImVec2 goal0(pickerPos.x + 13.0f, pickerPos.y + 12.0f);
            const ImVec2 goal1(box1.x - 13.0f, box1.y - 14.0f);
            const ImU32 line = IM_COL32(125, 130, 136, 220);
            dl->AddRect(goal0, goal1, line, 2.0f, 0, 1.5f);
            for (int i = 1; i < 3; ++i) {
                const float x = goal0.x + (goal1.x - goal0.x) * (float)i / 3.0f;
                const float y = goal0.y + (goal1.y - goal0.y) * (float)i / 3.0f;
                dl->AddLine(ImVec2(x, goal0.y), ImVec2(x, goal1.y),
                            IM_COL32(73, 77, 82, 180), 1.0f);
                dl->AddLine(ImVec2(goal0.x, y), ImVec2(goal1.x, y),
                            IM_COL32(73, 77, 82, 180), 1.0f);
            }

            if (AimShot::iAimMode == 1 && ImGui::IsItemActive()) {
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                AimShot::flManualX = ImClamp(
                    ((mouse.x - goal0.x) / (goal1.x - goal0.x)) * 2.0f - 1.0f,
                    -1.0f, 1.0f);
                AimShot::flManualZ = ImClamp(
                    1.0f - (mouse.y - goal0.y) / (goal1.y - goal0.y),
                    0.0f, 1.0f);
            }

            if (AimShot::iAimMode == 1) {
                const ImVec2 point(
                    goal0.x + (AimShot::flManualX + 1.0f) * 0.5f * (goal1.x - goal0.x),
                    goal1.y - AimShot::flManualZ * (goal1.y - goal0.y));
                dl->AddCircleFilled(point, 7.0f, IM_COL32(18, 20, 22, 255), 20);
                dl->AddCircleFilled(point, 4.5f, MENU_ACCENT, 20);
            }
        }
        ImGui::Columns(1);
    }
    static void TabAutoPass() {
        ImGui::Columns(2, "##autopass_columns", false);
        SectionTitle("Operation");
        Toggle("Enabled##autopass", &AutoPass::bEnabled);
        Toggle("Quick pass", &AutoPass::bQuickPass);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("One tap: it charges and releases at the exact power.");

        SectionTitle("Keys");
        KeyBindWidget("Assist toggle##pass", &AutoPass::iAssistKey);
        KeyBindWidget("Quick pass##pass", &AutoPass::iQuickPassKey);

        ImGui::NextColumn();
        SectionTitle("Style");
        ComboStyled("Pass type##autopass", &AutoPass::iPassMode,
                    "Automatic\0Always to feet\0Always through ball\0");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Automatic picks a through ball only when the receiver\n"
                              "is actually making a run. Force it here when you want\n"
                              "the ball played into space regardless.");

        SliderStyled("Ambition", &AutoPass::flAmbition, 0.0f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Low: short, safe passes to feet.\n"
                              "High: looks further, more through balls into space,\n"
                              "accepts a tighter lane.");

        SliderStyled("Aim smoothing", &AutoPass::flSmooth, 0.0f, 0.95f, "%.2f");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("0: silent, the camera never moves.\n"
                              "Higher: the camera turns to the receiver while you\n"
                              "charge, so you see where the pass will go.");
        ImGui::TextDisabled("Receiver and reception are always automatic.");

        SectionTitle("Status");
        AutoPass::RenderSnapshot pass = {};
        if (AutoPass::GetRenderSnapshot(pass)) {
            const char* lane = pass.lane == AutoPass::LaneState::Blocked
                ? "blocked" : (pass.lane == AutoPass::LaneState::Pressured ? "pressured" : "clear");
            ImGui::TextColored(ACC, "Receiver: entity %d", pass.targetEntIdx);
            ImGui::Text("Lane: %s (risk %.0f%%)", lane, pass.risk * 100.0f);
            ImGui::Text("Charge: %.0f%% / %.0f%%", pass.currentCharge * 100.0f,
                        pass.targetCharge * 100.0f);
            ImGui::Text("Flight: %.2fs | receiver: %.0f u/s", pass.flightTime,
                        pass.receiverSpeed);
            const char* how = AutoPass::iPassMode == 0 ? "auto" : "forced";
            if (pass.passMode == AutoPass::Mode::Through)
                ImGui::TextColored(ACC, "Chose: through ball into space (%s)", how);
            else
                ImGui::Text("Chose: to %s (%s)", pass.headReception ? "head" : "feet", how);
            if (AutoPass::flSmooth > 0.001f)
                ImGui::TextDisabled("Camera eases onto the receiver while charging.");
            if (pass.motionVolatility > 0.60f)
                ImGui::TextColored(ImVec4(0.94f, 0.70f, 0.24f, 1.0f),
                                   "Unstable movement: reduced lead");
            if (!pass.ballReady && pass.charging)
                ImGui::TextDisabled("Waiting for the ball to enter range");
        } else {
            ImGui::TextDisabled("Enable the assist to find a receiver.");
        }
        ImGui::Columns(1);
    }

    static void VisualBall() {
        ImGui::Columns(2, "##visual_ball_columns", false);
        SectionTitle("Ball / Trail");
        Toggle("Trail", &BallESP::bTrail);
        // Legacy 3D and native/custom PCFs are intentionally retired. The
        // overlay is redrawn every frame and is the only renderer that can be
        // colored predictably.
        if (BallESP::bTrail) {
            float color[3] = { BallTrail::flColorR, BallTrail::flColorG, BallTrail::flColorB };
            if (ImGui::ColorEdit3("Trail color", color)) {
                BallTrail::flColorR = color[0]; BallTrail::flColorG = color[1]; BallTrail::flColorB = color[2];
            }
            SliderStyled("Base width", &BallTrail::flWidth, 1.0f, 20.0f, "%.1f");
            SliderStyled("Trail opacity", &BallTrail::flOpacity, 0.05f, 1.0f, "%.2f");
            SliderStyled("Length (sec)", &BallTrail::flLifeSec, 0.3f, 3.0f, "%.2f");
            Toggle("Fade tail", &BallTrail::bFade);
        }

        SectionTitle("Prediction");
        Toggle("Prediction", &BallESP::bPrediction);
        KeyBindWidget("Toggle key##prediction", &BallESP::iPredictionToggleKey);
        if (BallESP::bPrediction) {
            ComboStyled("Marker style", &BallESP::iPredStyle,
                        "Expanding wave\0Target\0Light beam\0Glow disc\0");
            ImGui::ColorEdit3("Marker color", BallESP::flPredColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            Toggle("Detect all balls##pred", &BallESP::bPredAllBalls);
            SliderStyled("Size", &BallESP::flPredMarkerSize, 0.2f, 10.0f, "%.1fx");
            SliderStyled("Lead time (s)", &BallESP::flPredCommitTime, 0.2f, 3.0f, "%.2f");
        }

        SectionTitle("Aerial Duel");
        Toggle("Enabled##aerial_visual", &Aerial::bEnabled);
        if (Aerial::bEnabled) {
            ImGui::ColorEdit3("Indicator color##aerial_visual", Aerial::flIndicatorColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            Toggle("Show text##aerial_visual", &Aerial::bShowText);
            Toggle("Detect all spawned balls##aerial_visual", &Aerial::bAllBalls);
            SliderStyled("Standing reach##aerial_visual", &Aerial::flModelHeight,
                         40.0f, 120.0f, "%.0f u");
            SliderStyled("Extra jump reach##aerial_visual", &Aerial::flJumpHeight,
                         0.0f, 120.0f, "%.0f u");
            ImGui::TextDisabled("Tracked: %d  Aerial: %d  Selected: #%d",
                                Aerial::g_trackedBallCount,
                                Aerial::g_candidateBallCount,
                                Aerial::g_selectedBallEntIdx);
        }

        ImGui::NextColumn();
        SectionTitle("Ball Glow");
        Toggle("Enabled##ball_glow", &BallGlow::bEnabled);
        if (BallGlow::bEnabled) {
            const BallGlow::Style visibleGlowStyles[] = {
                BallGlow::Style::Soft, BallGlow::Style::Pulse,
            };
            int glowStyle = BallGlow::style == BallGlow::Style::Pulse ? 1 : 0;
            if (ComboStyled("Style##ball_glow", &glowStyle,
                            "Soft\0Pulse\0"))
                BallGlow::style = visibleGlowStyles[glowStyle];

            float glowColor[3] = { BallGlow::flColorR, BallGlow::flColorG, BallGlow::flColorB };
            if (ImGui::ColorEdit3("Color##ball_glow", glowColor)) {
                BallGlow::flColorR = glowColor[0];
                BallGlow::flColorG = glowColor[1];
                BallGlow::flColorB = glowColor[2];
            }
            float glowColor2[3] = { BallGlow::flSecondaryR, BallGlow::flSecondaryG, BallGlow::flSecondaryB };
            if (ImGui::ColorEdit3("Secondary color##ball_glow", glowColor2)) {
                BallGlow::flSecondaryR = glowColor2[0];
                BallGlow::flSecondaryG = glowColor2[1];
                BallGlow::flSecondaryB = glowColor2[2];
            }
            SliderStyled("Size##ball_glow", &BallGlow::flSize, 8.0f, 80.0f, "%.1f");
            SliderStyled("Opacity##ball_glow", &BallGlow::flOpacity, 0.05f, 1.0f, "%.2f");
            SliderStyled("Intensity##ball_glow", &BallGlow::flIntensity, 0.25f, 3.0f, "%.2fx");
            SliderStyled("Speed##ball_glow", &BallGlow::flAnimSpeed, 0.0f, 3.0f, "%.2fx");
        }

        SectionTitle("Shot Prediction");
        Toggle("3D Rings marker##visual_aim", &AimShot::bShotMarker3D);
        Toggle("Progressive trajectory##visual_aim", &AimShot::bShotMarkerPath);
        if (AimShot::bShotMarker3D || AimShot::bShotMarkerPath) {
            ImGui::ColorEdit3("Marker color##visual_aim",
                              AimShot::flShotMarkerColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Marker opacity##visual_aim",
                         &AimShot::flShotMarkerOpacity, 0.05f, 1.0f, "%.2f");
            if (AimShot::bShotMarker3D)
                SliderStyled("Marker size##visual_aim",
                             &AimShot::flShotMarkerSize, 5.0f, 40.0f, "%.0f u");
        }

        ImGui::Columns(1);
    }

    static void VisualPlayer() {
        ImGui::Columns(2, "##visual_player_columns", false);
        SectionTitle("Offside Assist");
        Toggle("Enabled##offside", &OffsideLine::bEnabled);
        if (OffsideLine::bEnabled) {
            Toggle("Attack warning", &OffsideLine::bAttackAssist);
            Toggle("Defense assist", &OffsideLine::bDefenseAssist);
        }

        SectionTitle("Control Zone");
        Toggle("Show control zone##control_zone", &PlayerVisuals::bControlZone);
        if (PlayerVisuals::bControlZone) {
            ComboStyled("Style##control_zone", &PlayerVisuals::iControlZoneStyle,
                        "Perceptual\0Pulse\0");
            Toggle("Always show##control_zone_always",
                   &PlayerVisuals::bControlZoneAlways);
            Toggle("Team color##control_zone_team_color",
                   &PlayerVisuals::bControlZoneUseTeamColor);
            if (!PlayerVisuals::bControlZoneUseTeamColor)
                ImGui::ColorEdit3("Color##control_zone",
                                  PlayerVisuals::flControlZoneColor,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
        }

        SectionTitle("Open Teammate");
        Toggle("Mark best option##free_teammate", &PlayerVisuals::bFreeTeammate);

        SectionTitle("Snaplines");
        Toggle("Enabled##snaplines", &PlayerVisuals::bSnaplines);
        if (PlayerVisuals::bSnaplines) {
            ComboStyled("Show##snaplines", &PlayerVisuals::iSnaplineFilter,
                        "All\0Teammates\0Opponents\0");
            ImGui::ColorEdit3("Teammate color##snaplines",
                              PlayerVisuals::flSnaplineTeammateColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            ImGui::ColorEdit3("Opponent color##snaplines",
                              PlayerVisuals::flSnaplineOpponentColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Thickness##snaplines",
                         &PlayerVisuals::flSnaplineThickness,
                         0.5f, 4.0f, "%.1f px");
            SliderStyled("Opacity##snaplines", &PlayerVisuals::flSnaplineOpacity,
                         0.05f, 1.0f, "%.2f");
        }

        SectionTitle("Skeleton ESP");
        Toggle("Enabled##skeleton", &PlayerVisuals::bSkeleton);
        if (PlayerVisuals::bSkeleton) {
            ComboStyled("Show##skeleton", &PlayerVisuals::iSkeletonFilter,
                        "All\0Teammates\0Opponents\0");
            ImGui::ColorEdit3("Teammate color##skeleton",
                              PlayerVisuals::flSkeletonTeammateColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            ImGui::ColorEdit3("Opponent color##skeleton",
                              PlayerVisuals::flSkeletonOpponentColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Thickness##skeleton",
                         &PlayerVisuals::flSkeletonThickness,
                         0.5f, 4.0f, "%.1f px");
            SliderStyled("Opacity##skeleton", &PlayerVisuals::flSkeletonOpacity,
                         0.05f, 1.0f, "%.2f");
        }

        SectionTitle("Look Laser");
        Toggle("Enabled##look_laser", &PlayerVisuals::bLookLaser);
        if (PlayerVisuals::bLookLaser) {
            Toggle("Nearby players only##look_laser",
                   &PlayerVisuals::bLookLaserNearbyOnly);
            if (PlayerVisuals::bLookLaserNearbyOnly) {
                SliderStyled("Activation radius##look_laser",
                             &PlayerVisuals::flLookLaserNearbyRadius,
                             150.0f, 3000.0f, "%.0f u");
                ImGui::TextDisabled("Shows every player inside the radius");
            } else {
                ComboStyled("Show##look_laser", &PlayerVisuals::iLookLaserFilter,
                            "All\0Teammates\0Opponents\0");
            }
            ImGui::ColorEdit3("Color##look_laser",
                              PlayerVisuals::flLookLaserColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Length##look_laser", &PlayerVisuals::flLookLaserLength,
                         100.0f, 3000.0f, "%.0f u");
            SliderStyled("Thickness##look_laser",
                         &PlayerVisuals::flLookLaserThickness,
                         0.5f, 5.0f, "%.1f px");
            SliderStyled("Opacity##look_laser", &PlayerVisuals::flLookLaserOpacity,
                         0.05f, 1.0f, "%.2f");
        }

        ImGui::NextColumn();
        SectionTitle("Nameplates");
        Toggle("Enabled##nameplates", &PlayerVisuals::bNameplates);
        if (PlayerVisuals::bNameplates) {
            Toggle("Replace game names", &PlayerVisuals::bReplaceGameNames);
            ComboStyled("Show##nameplates", &PlayerVisuals::iNameplateFilter,
                        "All\0Teammates\0Opponents\0");
            Toggle("Include local player", &PlayerVisuals::bNameplateShowLocal);
            Toggle("Show distance##nameplates", &PlayerVisuals::bNameplateDistance);
            Toggle("Mark possession##nameplates", &PlayerVisuals::bNameplatePossession);
            ComboStyled("Style##nameplates", &PlayerVisuals::iNameplateStyle,
                        "Minimal\0Panel\0Pill\0");
            ComboStyled("Font##nameplates", &PlayerVisuals::iNameplateFont,
                        "Inter\0Lexend\0Game\0");
            Toggle("Real team colors##nameplates",
                   &PlayerVisuals::bNameplateUseTeamColors);
            if (!PlayerVisuals::bNameplateUseTeamColors) {
                ImGui::ColorEdit3("Teammate color##nameplates",
                                  PlayerVisuals::flNameplateTeammateColor,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
                ImGui::ColorEdit3("Opponent color##nameplates",
                                  PlayerVisuals::flNameplateOpponentColor,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            }
            ImGui::ColorEdit3("Text color##nameplates",
                              PlayerVisuals::flNameplateTextColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            if (PlayerVisuals::iNameplateStyle != 0) {
                ImGui::ColorEdit3("Background color##nameplates",
                                  PlayerVisuals::flNameplateBackgroundColor,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
                Toggle("Border##nameplates", &PlayerVisuals::bNameplateBorder);
                if (PlayerVisuals::bNameplateBorder)
                    ImGui::ColorEdit3("Border color##nameplates",
                                      PlayerVisuals::flNameplateBorderColor,
                                      ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
                SliderStyled("Background opacity##nameplates",
                             &PlayerVisuals::flNameplateBackgroundOpacity,
                             0.0f, 1.0f, "%.2f");
            }
            Toggle("Team line##nameplates", &PlayerVisuals::bNameplateTeamLine);
            Toggle("Text shadow##nameplates", &PlayerVisuals::bNameplateShadow);
            Toggle("Distance fade##nameplates", &PlayerVisuals::bNameplateFade);
            SliderStyled("Scale##nameplates", &PlayerVisuals::flNameplateScale,
                         0.65f, 1.80f, "%.2fx");
            SliderStyled("Height##nameplates", &PlayerVisuals::flNameplateHeight,
                         60.0f, 140.0f, "%.0f u");
            SliderStyled("Overall opacity##nameplates", &PlayerVisuals::flNameplateOpacity,
                         0.05f, 1.0f, "%.2f");
            SliderStyled("Maximum distance##nameplates",
                         &PlayerVisuals::flNameplateMaxDistance,
                         400.0f, 6000.0f, "%.0f u");
        }

        SectionTitle("Chams");
        Toggle("Enabled##chams", &Chams::bEnabled);
        int chamsStyle = Chams::style == Chams::Style::Hologram ? 1 : 0;
        if (ComboStyled("Style##chams", &chamsStyle, "Normal\0Hologram\0")) {
            Chams::style = chamsStyle == 1 ? Chams::Style::Hologram : Chams::Style::Classic;
            Chams::bRebuild = true;
        }
        Toggle("Home team (2)", &Chams::bHome);
        Toggle("Away team (3)", &Chams::bAway);
        Toggle("Visible through walls", &Chams::bThroughWalls);
        ImGui::ColorEdit3("Home team color", Chams::homeColor);
        if (ImGui::IsItemDeactivatedAfterEdit()) Chams::bRebuild = true;
        ImGui::ColorEdit3("Away team color", Chams::awayColor);
        if (ImGui::IsItemDeactivatedAfterEdit()) Chams::bRebuild = true;

        SectionTitle("Trail");
        Toggle("Enabled##player_trail", &Chams::bAfterimage);
        if (Chams::bAfterimage) {
            ImGui::ColorEdit3("Trail color##afterimage",
                              Chams::afterimageColor);
            if (ImGui::IsItemDeactivatedAfterEdit())
                Chams::bRebuild = true;
            if (Toggle("Visible through walls##afterimage",
                       &Chams::bAfterimageThroughWalls))
                Chams::bRebuild = true;
            SliderStyled("Echoes##afterimage", &Chams::flAfterimageCopies,
                         1.0f, 3.0f, "%.0f");
            SliderStyled("Duration##afterimage", &Chams::flAfterimageDuration,
                         0.12f, 0.80f, "%.2f s");
            SliderStyled("Opacity##afterimage", &Chams::flAfterimageOpacity,
                         0.05f, 0.65f, "%.2f");
            SliderStyled("Motion threshold##afterimage",
                         &Chams::flAfterimageMinSpeed,
                         0.0f, 300.0f, "%.0f u/s");
        }
        ImGui::Columns(1);
    }

    static void VisualWorld() {
        ImGui::Columns(2, "##visual_world_columns", false);
        SectionTitle("Grass");
        Toggle("Custom color##grass", &WorldVisuals::bGrassColor);
        if (WorldVisuals::bGrassColor) {
            ImGui::ColorEdit3("Color##grass", WorldVisuals::flGrassColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Intensity##grass", &WorldVisuals::flGrassStrength,
                         0.0f, 1.0f, "%.2f");
            SliderStyled("Brightness##grass", &WorldVisuals::flGrassBrightness,
                         0.35f, 1.75f, "%.2fx");
        }

        SectionTitle("Field Lines");
        Toggle("Custom color##field_lines", &WorldVisuals::bFieldLineColor);
        if (WorldVisuals::bFieldLineColor) {
            ImGui::ColorEdit3("Color##field_lines", WorldVisuals::flFieldLineColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Brightness##field_lines", &WorldVisuals::flFieldLineBrightness,
                         0.20f, 2.0f, "%.2fx");
        }

        SectionTitle("Skybox");
        Toggle("Custom##skybox", &WorldVisuals::bSkyboxOverride);
        if (WorldVisuals::bSkyboxOverride) {
            const int skyCount = WorldVisuals::GetSkyboxCount();
            if (skyCount > 0) {
                int selected = -1;
                std::vector<char> items;
                for (int i = 0; i < skyCount; ++i) {
                    const char* name = WorldVisuals::GetSkyboxName(i);
                    if (_stricmp(name, WorldVisuals::szSkyboxName) == 0) selected = i;
                    items.insert(items.end(), name, name + strlen(name) + 1);
                }
                items.push_back('\0');
                if (ComboStyled("Installed##skybox", &selected, items.data())) {
                    snprintf(WorldVisuals::szSkyboxName, sizeof(WorldVisuals::szSkyboxName),
                             "%s", WorldVisuals::GetSkyboxName(selected));
                }
            } else {
                ImGui::TextDisabled("No installed skyboxes found");
            }
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputText("##skybox_name", WorldVisuals::szSkyboxName,
                             sizeof(WorldVisuals::szSkyboxName));
            if (ImGui::Button("Refresh list##skybox", ImVec2(-1.0f, 0.0f)))
                WorldVisuals::RefreshSkyboxes();
            if (!WorldVisuals::HasSkyboxCvar())
                ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.35f, 1.0f), "sv_skyname unavailable");
        }

        ImGui::NextColumn();
        SectionTitle("Fog");
        Toggle("Custom control##fog", &WorldVisuals::bFogOverride);
        if (WorldVisuals::bFogOverride) {
            Toggle("Show fog##fog", &WorldVisuals::bFogEnabled);
            Toggle("Apply to sky##fog", &WorldVisuals::bFogSkybox);
            ImGui::ColorEdit3("Color##fog", WorldVisuals::flFogColor,
                              ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
            SliderStyled("Start##fog", &WorldVisuals::flFogStart, 0.0f, 10000.0f, "%.0f");
            SliderStyled("End##fog", &WorldVisuals::flFogEnd, 128.0f, 20000.0f, "%.0f");
            SliderStyled("Density##fog", &WorldVisuals::flFogDensity, 0.0f, 1.0f, "%.2f");
        }

        SectionTitle("Weather");
        Toggle("Native rain##rain", &WorldVisuals::bRain);
        if (WorldVisuals::bRain) {
            SliderStyled("Amount##rain", &WorldVisuals::flRainDensity, 0.05f, 1.50f, "%.2f");
            SliderStyled("Opacity##rain", &WorldVisuals::flRainOpacity, 0.05f, 1.0f, "%.2f");
            SliderStyled("Speed##rain", &WorldVisuals::flRainSpeed, 200.0f, 1600.0f, "%.0f");
            SliderStyled("Drop length##rain", &WorldVisuals::flRainLength, 0.02f, 0.35f, "%.2f");
            SliderStyled("Drop width##rain", &WorldVisuals::flRainWidth, 0.5f, 4.0f, "%.2f");
            SliderStyled("Radius##rain", &WorldVisuals::flRainRadius, 300.0f, 1600.0f, "%.0f");
            SliderStyled("Height##rain", &WorldVisuals::flRainHeight, 200.0f, 1200.0f, "%.0f");
            SliderStyled("Wind##rain", &WorldVisuals::flRainWind, 0.0f, 500.0f, "%.0f");
            SliderStyled("Wind direction##rain", &WorldVisuals::flRainWindDirection, 0.0f, 360.0f, "%.0f deg");
            const int rainStatus = WorldVisuals::GetNativeRainStatus();
            if (rainStatus == 2)
                ImGui::TextColored(ImVec4(0.61f, 0.83f, 0.35f, 1.0f), "Status: simulating %d drops",
                                   WorldVisuals::GetNativeRainParticleCount());
            else if (rainStatus == 1)
                ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.30f, 1.0f), "Status: creating entity...");
            else if (rainStatus == 3)
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "Status: failed to apply type");
        }

        SectionTitle("Camera");
        SliderStyled("Distance", &Camera::flCamDist, 0.f, 1000.f, "%.0f");
        SliderStyled("Height", &Camera::flCamHeight, -100.f, 300.f, "%.0f");
        SliderStyled("FOV", &Camera::flFov, 20.f, 140.f, "%.0f");
        ImGui::Columns(1);
    }

    static void VisualInterface() {
        ImGui::Columns(2, "##visual_interface_columns", false);
        SectionTitle("Radar");
        Toggle("Enabled##radar", &Radar::bEnabled);
        if (Radar::bEnabled) {
            if (ComboStyled("Base position##radar", &Radar::iPosition,
                            "Top left\0Top right\0Bottom left\0Bottom right\0")) {
                Radar::flPosX = -1.0f;
                Radar::flPosY = -1.0f;
                Radar::flAnchorX = -1.0f;
                Radar::flAnchorY = -1.0f;
            }
            SliderStyled("Radar size##radar", &Radar::flWidth, 220.0f, 560.0f, "%.0f");
            SliderStyled("Background##radar", &Radar::flOpacity, 0.05f, 1.0f, "%.2f");
            if (ImGui::Button("Reset position##radar", ImVec2(-1.0f, 0.0f))) {
                Radar::flPosX = -1.0f;
                Radar::flPosY = -1.0f;
                Radar::flAnchorX = -1.0f;
                Radar::flAnchorY = -1.0f;
            }
        }

        ImGui::NextColumn();
        SectionTitle("Radar Markers");
        if (Radar::bEnabled) {
            Toggle("Teammates##radar", &Radar::bShowTeammates);
            Toggle("Opponents##radar", &Radar::bShowOpponents);
            SliderStyled("Player size##radar", &Radar::flPlayerMarkerSize, 0.55f, 2.5f, "%.2fx");
            Toggle("Show ball##radar", &Radar::bShowBall);
            if (Radar::bShowBall) {
                ImGui::ColorEdit3("Ball color##radar", Radar::flBallColor,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);
                SliderStyled("Ball size##radar", &Radar::flBallMarkerSize, 0.55f, 2.5f, "%.2fx");
            }
        }

        SectionTitle("Theme");
        ImGui::ColorEdit3("Accent color", UiState::flAccent,
                          ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoAlpha);

        SectionTitle("HUD");
        Toggle("Hide HUD", &HudControl::bHideHud);
        if (HudControl::bHideHud) {
            Toggle("Hide scoreboard", &HudControl::bHideScorebar);
            Toggle("Hide names", &HudControl::bHideNames);
            Toggle("Hide chat", &HudControl::bHideChat);
            Toggle("Hide misc", &HudControl::bHideMisc);
        }
        ImGui::Columns(1);
    }

    static void TabVisual() {
        static int category = 0;
        static const char* labels[] = { "Ball", "Player", "World", "Interface" };
        const float gap = 6.0f;
        const float width = (ImGui::GetContentRegionAvail().x - gap * 3.0f) * 0.25f;
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, gap);
            if (VisualCategoryButton(labels[i], category == i, width)) category = i;
        }
        ImGui::Dummy(ImVec2(0.0f, 4.0f));

        switch (category) {
            case 0: VisualBall(); break;
            case 1: VisualPlayer(); break;
            case 2: VisualWorld(); break;
            default: VisualInterface(); break;
        }
    }
    static void TabGKOnly() {
        static int category = 0;
        static const char* labels[] = { "General", "Humanization" };
        const float gap = 6.0f;
        const float width = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        for (int i = 0; i < 2; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, gap);
            if (VisualCategoryButton(labels[i], category == i, width))
                category = i;
        }
        ImGui::Dummy(ImVec2(0.0f, 4.0f));

        if (category == 0) {
            SectionTitle("Auto Keeper");
            Toggle("Enabled", &AutoGK::bEnabled);

            int activation = AutoGK::bHoldMode ? 1 : 0;
            if (ComboStyled("Activation", &activation, "Toggle\0Hold key\0"))
                AutoGK::bHoldMode = activation == 1;

            int assistance = AutoGK::bAutoPosition ? 1 : 0;
            if (ComboStyled("Assistance", &assistance,
                            "Saves only\0Saves + positioning\0"))
                AutoGK::bAutoPosition = assistance == 1;

            Toggle("Sprint to reach", &AutoGK::bSprintReach);
            Toggle("Show recommended zone", &AutoGK::bShowZone);
            ComboStyled("Dive correction", &AutoGK::iSteeringMode,
                        "Classic (direct A/D)\0Stabilized\0");

            KeyBindWidget("Toggle key##gk", &AutoGK::iToggleKey);
            if (AutoGK::bHoldMode) {
                KeyBindWidget("Hold key##gk", &AutoGK::iHoldKey);
                if (AutoGK::iHoldKey == 0)
                    ImGui::TextColored(ImVec4(0.94f, 0.70f, 0.24f, 1.0f),
                                       "Bind a hold key: with none set, hold mode never activates.");
            }
        } else {
            SectionTitle("Humanization");
            Toggle("Enabled##gk_humanize", &AutoGK::bHumanize);
            SliderStyled("Dive frequency", &AutoGK::flDiveFrequency,
                         0.0f, 100.0f, "%.0f%%");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Chance that an otherwise catchable central shot\n"
                                  "is handled with a committed dive instead.");
            SliderStyled("Reaction variation", &AutoGK::flReactionVariationMs,
                         0.0f, 180.0f, "%.0f ms");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Maximum extra reaction delay. A stable random value\n"
                                  "between zero and this limit is chosen per shot.");
            Toggle("React to near misses", &AutoGK::bReactToNearMisses);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Commit to plausible shots that finish just wide or high,\n"
                                  "instead of identifying every miss perfectly.");
        }
    }
    static void TabAutoDefense() {
        SectionTitle("Auto Defense");
        Toggle("Enabled", &AutoDefense::bEnabled);

        int activation = AutoDefense::bHoldMode ? 1 : 0;
        if (ComboStyled("Activation", &activation, "Toggle\0Hold key\0"))
            AutoDefense::bHoldMode = activation == 1;

        SliderStyled("Aggressiveness", &AutoDefense::flAggressiveness, 0.0f, 1.0f, "%.2f");
        SliderStyled("Mark distance", &AutoDefense::flMarkTightness, 0.4f, 1.6f, "%.2fx");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Multiplier for the adaptive duel distance.\n"
                              "Lower = closer; higher = more reaction space.");

        ComboStyled("Camera", &AutoDefense::iCameraMode,
                    "Free camera\0Track threat\0");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Free camera never changes your view.\n"
                              "Track threat smoothly follows the ball during a duel.\n"
                              "World-space defensive movement is identical in both modes.");

        ImGui::TextColored(AutoDefense::g_opportunity ? ACC : ImVec4(0.6f, 0.62f, 0.65f, 1.0f),
                           "Status: %s | %s%s",
                           AutoDefense::g_active ? "armed" : "off",
                           AutoDefense::GetPhaseName(),
                           AutoDefense::g_opportunity ? " | OPPORTUNITY" : "");
        if (AutoDefense::g_active && AutoDefense::g_phase != AutoDefense::Phase::Idle)
            ImGui::TextDisabled("Move %.0f | Error %.0f%s%s",
                                AutoDefense::g_moveSpeed,
                                AutoDefense::g_targetError,
                                AutoDefense::g_retreating ? " | RETREAT" : "",
                                AutoDefense::g_manualBlend ? " | MANUAL+ASSIST" : "");

        KeyBindWidget("Toggle key##def", &AutoDefense::iToggleKey);
        if (AutoDefense::bHoldMode) {
            KeyBindWidget("Hold key##def", &AutoDefense::iHoldKey);
            if (AutoDefense::iHoldKey == 0)
                ImGui::TextColored(ImVec4(0.94f, 0.70f, 0.24f, 1.0f),
                                   "Bind a hold key: with none set, hold mode never activates.");
        }

        ImGui::Dummy(ImVec2(0, 6));
        SectionTitle("Auto Tackle");
        Toggle("Enabled##tackle", &AutoTackle::bEnabled);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Auto slide-tackle (ALT/+duck) an enemy pass that\n"
                              "crosses near your body. Fires timed to the ball.");
        SliderStyled("Intercept range", &AutoTackle::flRange, 40.0f, 140.0f, "%.0f");
        KeyBindWidget("Toggle key##tackle", &AutoTackle::iToggleKey);
        ImGui::TextColored(AutoTackle::g_firing ? ACC : ImVec4(0.6f, 0.62f, 0.65f, 1.0f),
                           "Status: %s%s",
                           AutoTackle::g_armed ? "armed" : "off",
                           AutoTackle::g_firing ? " | TACKLE" : "");
    }
    static void TabMovement() {
        SectionTitle("Movement");
        KeyBindWidget("180 turn##flick", &Flick::iKey);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Snaps your view 180 degrees and redirects movement\n"
                              "to match the new camera direction.");

        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::Columns(2, "##movement_aerial_columns", false);
        SectionTitle("Auto Jump");
        Toggle("Enabled##auto_jump", &Aerial::bAutoJump);

        int activation = Aerial::bHoldMode ? 1 : 0;
        if (ComboStyled("Activation##auto_jump", &activation, "Toggle\0Hold key\0"))
            Aerial::bHoldMode = activation == 1;

        if (Aerial::bHoldMode) {
            KeyBindWidget("Hold key##auto_jump", &Aerial::iHoldKey);
            if (Aerial::iHoldKey == 0)
                ImGui::TextColored(ImVec4(0.94f, 0.70f, 0.24f, 1.0f),
                                   "Bind a hold key to activate Auto Jump.");
        } else {
            KeyBindWidget("Toggle key##auto_jump", &Aerial::iToggleKey);
        }

        if (Aerial::bAutoJump) {
            Toggle("Dynamic timing##auto_jump", &Aerial::bDynamicJumpTiming);
            if (!Aerial::bDynamicJumpTiming) {
                SliderStyled("Manual delay##auto_jump", &Aerial::flAutoJumpTiming,
                             -0.12f, 0.30f, "%+.2f s");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Positive delays the jump; negative jumps earlier.");
            }
            SliderStyled("Auto jump range##auto_jump", &Aerial::flAutoJumpRange,
                         40.0f, 180.0f, "%.0f u");
        }

        ImGui::TextColored(Aerial::IsAutoJumpActive() ? ACC : ImVec4(0.6f, 0.62f, 0.65f, 1.0f),
                           "Status: %s", Aerial::IsAutoJumpActive() ? "active" : "off");

        ImGui::NextColumn();
        SectionTitle("Jump Diagnostics");
        const char* jumpState = Aerial::g_autoJumpTriggered ? "FIRED" :
            (!Aerial::g_valid ? "NO BALL" :
            (!Aerial::g_jumpRequired ? "LOW" :
            (Aerial::g_autoJumpReady ? "ARMED" : "POSITION")));
        ImGui::TextDisabled("Jump: %s  H %.0f  T %.2f/%.2f  D %.0f",
                            jumpState, Aerial::g_requiredJumpHeight,
                            Aerial::g_jumpServerRemaining,
                            Aerial::g_jumpLeadTime,
                            Aerial::g_jumpDistance);
        if (Aerial::bAutoJump && Aerial::bDynamicJumpTiming)
            ImGui::TextDisabled("Auto delay: %.3f  Fall: %.0f  Travel: %.0f",
                                Aerial::g_dynamicJumpDelay,
                                 Aerial::g_contactVerticalSpeed,
                                 Aerial::g_contactHorizontalSpeed);
        ImGui::Columns(1);
    }
    static void TabExperimental() {
        static int category = 0;
        ImGui::TextDisabled("Experimental features may change while they are being refined.");
        ImGui::Dummy(ImVec2(0.0f, 3.0f));

        static const char* labels[] = { "Auto Pass", "Auto Defense" };
        const float gap = 6.0f;
        const float width = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        for (int i = 0; i < 2; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, gap);
            if (VisualCategoryButton(labels[i], category == i, width)) category = i;
        }
        ImGui::Dummy(ImVec2(0.0f, 4.0f));

        if (category == 0) TabAutoPass();
        else TabAutoDefense();
    }
    static void TabConfig() {
        ImGui::Columns(2, "##config_columns", false);
        SectionTitle("Visibility");
        KeyBindWidget("Hide/show everything##visual_master", &VisualMaster::iToggleKey);
        ImGui::Dummy(ImVec2(0, 4));

        SectionTitle("Interface");
        Toggle("Menu sounds", &Sound::bEnabled);
        Toggle("Keybind window", &BindsHud::bShow);
        Toggle("Network HUD (ping/loss/choke)", &Net::bShowHud);
        Toggle("Event feed (goal/kickoff)", &GameEvents::bShowFeed);
        ImGui::Dummy(ImVec2(0, 4));

        
        ImGui::NextColumn();
        SectionTitle("Profiles");
        static Config::ProfileInfo s_profiles[Config::MAX_PROFILES] = {};
        static int s_profileCount = -1;
        static int s_selectedProfile = -1;
        static char s_newProfile[Config::MAX_PROFILE_NAME] = "";
        static char s_profileStatus[128] = "";

        auto refreshProfiles = [&]() {
            s_profileCount = Config::ListProfiles(s_profiles, Config::MAX_PROFILES);
            s_selectedProfile = -1;
            for (int i = 0; i < s_profileCount; ++i) {
                if (_stricmp(s_profiles[i].name, Config::GetActiveProfile()) == 0) {
                    s_selectedProfile = i;
                    break;
                }
            }
        };
        if (s_profileCount < 0) refreshProfiles();

        ImGui::TextDisabled("Active");
        ImGui::SameLine();
        ImGui::TextColored(ACC, "%s", Config::GetActiveProfile());
        ImGui::BeginChild("##config_profiles", ImVec2(0.0f, 132.0f), true);
        if (s_profileCount == 0) {
            ImGui::TextDisabled("No .ini profiles found");
        }
        for (int i = 0; i < s_profileCount; ++i) {
            const bool selected = i == s_selectedProfile;
            if (ImGui::Selectable(s_profiles[i].name, selected)) s_selectedProfile = i;
        }
        ImGui::EndChild();

        const float actionW = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button("Load", ImVec2(actionW, 0.0f))) {
            if (s_selectedProfile >= 0 &&
                Config::LoadProfile(s_profiles[s_selectedProfile].name)) {
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Loaded: %s",
                         Config::GetActiveProfile());
            } else {
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Select a valid profile");
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Overwrite", ImVec2(actionW, 0.0f))) {
            if (s_selectedProfile >= 0 &&
                Config::SaveProfile(s_profiles[s_selectedProfile].name)) {
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Saved: %s",
                         Config::GetActiveProfile());
                refreshProfiles();
            } else {
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Select a valid profile");
            }
        }

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##new_profile", "Profile name", s_newProfile,
                                 sizeof(s_newProfile));
        if (ImGui::Button("Save as new", ImVec2(-1.0f, 0.0f))) {
            if (Config::SaveProfile(s_newProfile)) {
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Created: %s",
                         Config::GetActiveProfile());
                s_newProfile[0] = '\0';
                refreshProfiles();
            } else {
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Invalid name or save error");
            }
        }

        if (ImGui::Button("Refresh", ImVec2(actionW, 0.0f))) {
            refreshProfiles();
            snprintf(s_profileStatus, sizeof(s_profileStatus), "%d profile(s)", s_profileCount);
        }
        ImGui::SameLine();
        if (ImGui::Button("Open folder", ImVec2(actionW, 0.0f))) {
            Config::EnsureDirectory();
            const HINSTANCE opened = ShellExecuteA(nullptr, "open", Config::GetDirectory(),
                                                   nullptr, nullptr, SW_SHOWNORMAL);
            if ((INT_PTR)opened <= 32)
                snprintf(s_profileStatus, sizeof(s_profileStatus), "Could not open folder");
        }
        if (s_profileStatus[0]) ImGui::TextDisabled("%s", s_profileStatus);
        ImGui::Columns(1);
    }

    static void DrawMenu() {
        
        
        struct TabDef { const char* glyph; const char* name; void (*fn)(); };
        static const TabDef tabs[] = {
            { "A", "Aim Shot",     TabAim          },
            { "D", "Movement",     TabMovement     },
            { "B", "Visuals",      TabVisual       },
            { "C", "Auto Keeper",  TabGKOnly       },
            { "V", "Experimental", TabExperimental },
            { "F", "Settings",     TabConfig       },
        };
        const char* LOGO_GLYPH = "H";   
        const int nTabs = (int)(sizeof(tabs) / sizeof(tabs[0]));

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(MENU_W, MENU_H), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSizeConstraints(ImVec2(720.0f, 460.0f), ImVec2(1000.0f, 720.0f));
        if (UiState::bApplyMenuPosition) {
            if (UiState::flMenuX >= 0.0f && UiState::flMenuY >= 0.0f)
                ImGui::SetNextWindowPos(ImVec2(UiState::flMenuX, UiState::flMenuY), ImGuiCond_Always);
            UiState::bApplyMenuPosition = false;
        }
        ImGui::Begin("###iosoccer", nullptr,
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoTitleBar);

        const ImVec2 wp = ImGui::GetWindowPos();
        UiState::flMenuX = wp.x;
        UiState::flMenuY = wp.y;
        const ImVec2 ws = ImGui::GetWindowSize();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        if (g_fontText) ImGui::PushFont(g_fontText);   

        
        
        
        const float GAP = 5.0f, OUTER_RND = 12.0f, INNER_RND = 11.0f;
        const float bodyTop = wp.y + MENU_TOP + GAP;
        const ImVec2 outerMax(wp.x + ws.x, wp.y + ws.y);
        dl->AddRectFilled(wp, outerMax, MENU_BG_MAIN, OUTER_RND, ImDrawFlags_RoundCornersAll);
        dl->AddRectFilled(ImVec2(wp.x + 1.0f, wp.y + 1.0f),
                          ImVec2(outerMax.x - 1.0f, wp.y + MENU_TOP), MENU_BG_DARK, INNER_RND,
                          ImDrawFlags_RoundCornersTop);
        dl->AddRectFilled(ImVec2(wp.x + 1.0f, bodyTop),
                          ImVec2(wp.x + MENU_SIDE, outerMax.y - 1.0f), MENU_BG_DARK, INNER_RND,
                          ImDrawFlags_RoundCornersBottomLeft);
        dl->AddRectFilled(ImVec2(wp.x + MENU_SIDE + GAP, bodyTop),
                          ImVec2(outerMax.x - 1.0f, outerMax.y - 1.0f), MENU_BG_PANEL, INNER_RND,
                          ImDrawFlags_RoundCornersBottomRight);
        dl->AddRect(ImVec2(wp.x + 0.5f, wp.y + 0.5f),
                    ImVec2(outerMax.x - 0.5f, outerMax.y - 0.5f), MENU_BORDER,
                    OUTER_RND, ImDrawFlags_RoundCornersAll, 1.0f);

        
        dl->AddRectFilled(ImVec2(wp.x + 14, wp.y + 10), ImVec2(wp.x + 54, wp.y + 50),
                          IM_COL32(24, 26, 29, 255), 8.0f);
        if (g_texLambda) {
            const ImVec2 logoMin(floorf(wp.x + 20.0f + 0.5f),
                                 floorf(wp.y + 15.0f + 0.5f));
            AddCrispImage(dl, g_texLambda, logoMin,
                          ImVec2(logoMin.x + 28.0f, logoMin.y + 29.0f), MENU_ACCENT);
        } else if (g_fontIcons) {
            ImGui::PushFont(g_fontIcons);
            const ImVec2 logoSize = ImGui::CalcTextSize(LOGO_GLYPH);
            dl->AddText(ImVec2(wp.x + 34 - logoSize.x * 0.5f, wp.y + 30 - logoSize.y * 0.5f),
                        MENU_ACCENT, LOGO_GLYPH);
            ImGui::PopFont();
        }
        if (g_fontHeader) ImGui::PushFont(g_fontHeader);
        dl->AddText(ImVec2(wp.x + 66, wp.y + 11), IM_COL32(232, 234, 236, 255), "ios_hook");
        if (g_fontHeader) ImGui::PopFont();
        dl->AddText(ImVec2(wp.x + 67, wp.y + 34), IM_COL32(83, 86, 93, 255), "internal toolkit");

        const char* buildText = "STABLE";
        const ImVec2 bt = ImGui::CalcTextSize(buildText);
        const ImVec2 pill0(wp.x + ws.x - bt.x - 33.0f, wp.y + 18.0f);
        const ImVec2 pill1(wp.x + ws.x - 14.0f, wp.y + 42.0f);
        dl->AddRectFilled(pill0, pill1, AccentColor(0.18f, 255), 5.0f);
        dl->AddRect(pill0, pill1, AccentColor(0.55f, 255), 5.0f, 0, 1.0f);
        dl->AddText(ImVec2(pill0.x + 9.0f, pill0.y + 4.0f), MENU_ACCENT, buildText);

        
        for (int i = 0; i < nTabs; ++i) {
            const float tabY = (i == nTabs - 1) ? (ws.y - 54.0f)
                                                 : ((MENU_TOP + GAP) + 16.0f + i * 50.0f);
            ImGui::SetCursorPos(ImVec2((MENU_SIDE - 40) * 0.5f, tabY));
            IDirect3DTexture9* tabTexture = nullptr;
            if (strcmp(tabs[i].name, "Auto Keeper") == 0)
                tabTexture = g_texGkGlove;
            else if (strcmp(tabs[i].name, "Experimental") == 0)
                tabTexture = g_texExperimental;
            if (CustomTab(tabs[i].name, tabs[i].glyph, g_menuTab == i, tabTexture)) g_menuTab = i;
        }

        
        ImGui::SetCursorPos(ImVec2(MENU_SIDE + GAP + 18, MENU_TOP + GAP + 14));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##content", ImVec2(ws.x - (MENU_SIDE + GAP) - 34, ws.y - (MENU_TOP + GAP) - 28), false);
        if (g_fontHeader) ImGui::PushFont(g_fontHeader);
        ImGui::TextUnformatted(tabs[g_menuTab].name);
        if (g_fontHeader) ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, 4));
        
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 7));
        tabs[g_menuTab].fn();
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::PopStyleColor();

        if (g_fontText) ImGui::PopFont();

        ImGui::End();
        ImGui::PopStyleVar();
    }

    static void ToggleKey() {
        static bool prev = false;
        bool cur = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
        if (!VisualMaster::bVisible) {
            g_menuVisible = false;
            prev = cur;
            return;
        }
        if (cur && !prev) {
            g_menuVisible = !g_menuVisible;
            if (g_menuVisible) {
                GetCursorPos(&g_frozenPos);   
                ResetVirtualMouse();
            }
            // Ownership is synchronized in the main render pass below. Closing
            
        }
        prev = cur;
    }

    
    
    
    static void MenuSounds() {
        static ImGuiID prevHover = 0;
        static bool    pressedWidget = false;
        static DWORD   lastRollover = 0;
        const DWORD    now = GetTickCount();
        const ImGuiID  hov = ImGui::GetHoveredID();
        
        
        if (hov != 0 && hov != prevHover && (now - lastRollover) >= 90) {
            Sound::Play(Sound::Rollover);
            lastRollover = now;
        }
        prevHover = hov;
        if (ImGui::IsMouseClicked(0) && hov != 0) { Sound::Play(Sound::Click); pressedWidget = true; }
        if (ImGui::IsMouseReleased(0)) {
            if (pressedWidget) Sound::Play(Sound::ClickRelease);
            pressedWidget = false;
        }
    }

    
    
    
    
    
    static HRESULT __stdcall hkReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* params) {
        static std::atomic<bool> reportedEntry{ false };
        if (!reportedEntry.exchange(true, std::memory_order_relaxed))
            Log::WriteRawLiteral("[iosoccer][RAW] D3D9 Reset entry\n");
        g_inScene.fetch_add(1, std::memory_order_acquire);
        if (!g_runtimeReady.load(std::memory_order_acquire)) {
            const HRESULT hr = g_oReset ? g_oReset(dev, params) : D3DERR_INVALIDCALL;
            g_inScene.fetch_sub(1, std::memory_order_release);
            return hr;
        }
        if (g_imguiInit) {
            ReleaseUiTextures();
            ImGui_ImplDX9_InvalidateDeviceObjects();
        }
        const HRESULT hr = g_oReset ? g_oReset(dev, params) : D3DERR_INVALIDCALL;
        if (g_imguiInit && SUCCEEDED(hr)) {
            ImGui_ImplDX9_CreateDeviceObjects();
            LoadUiTextures(dev);
        }
        g_inScene.fetch_sub(1, std::memory_order_release);
        return hr;
    }

    
    
    static HRESULT __stdcall hkEndScene(IDirect3DDevice9* dev) {
        static std::atomic<bool> reportedEntry{ false };
        if (!reportedEntry.exchange(true, std::memory_order_relaxed))
            Log::WriteRawLiteral("[iosoccer][RAW] D3D9 EndScene entry\n");
        g_inScene.fetch_add(1, std::memory_order_acquire);
        if (!g_runtimeReady.load(std::memory_order_acquire)) {
            static std::atomic<bool> reportedGate{ false };
            if (!reportedGate.exchange(true, std::memory_order_relaxed))
                Log::WriteRawLiteral("[iosoccer][RAW] EndScene gated: runtime not ready\n");
            const HRESULT hr = g_oEndScene ? g_oEndScene(dev) : D3D_OK;
            g_inScene.fetch_sub(1, std::memory_order_release);
            return hr;
        }

        static std::atomic<bool> reportedRuntimeFrame{ false };
        const bool traceFirstFrame =
            !reportedRuntimeFrame.exchange(true, std::memory_order_relaxed);
        if (traceFirstFrame)
            Log::WriteRawLiteral("[iosoccer][RAW] EndScene runtime frame begin\n");
        
        
        
        
        if (!g_unloading.load(std::memory_order_acquire)) {
            if (!g_imguiInit && !g_imguiFailed) {
                if (traceFirstFrame)
                    Log::WriteRawLiteral("[iosoccer][RAW] EndScene before InitImGui\n");
                if (!InitImGui(dev)) {
                    g_imguiFailed = true;
                    Log::WriteRawLiteral("[iosoccer][RAW] ImGui initialization disabled\n");
                }
                if (traceFirstFrame)
                    Log::WriteRawLiteral("[iosoccer][RAW] EndScene after InitImGui\n");
            }
            if (!g_imguiInit) {
                const HRESULT hr = g_oEndScene ? g_oEndScene(dev) : D3D_OK;
                g_inScene.fetch_sub(1, std::memory_order_release);
                return hr;
            }
            ApplyMenuTheme();
            ToggleKey();

            
            
            
            
            
            bool isMainPass = true;
            {
                IDirect3DSurface9* rt = nullptr;
                IDirect3DSurface9* bb = nullptr;
                if (dev->GetRenderTarget(0, &rt) == D3D_OK && rt &&
                    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb) == D3D_OK && bb) {
                    isMainPass = (rt == bb);
                }
                if (rt) rt->Release();
                if (bb) bb->Release();
            }

            
            // call EndScene several times for auxiliary render targets; doing
            // resource scans/updates before this gate multiplied their cost.
            if (isMainPass) {
                if (traceFirstFrame)
                    Log::WriteRawLiteral("[iosoccer][RAW] EndScene before visual updates\n");
                Chams::Update();
                WorldVisuals::Update();
                if (traceFirstFrame)
                    Log::WriteRawLiteral("[iosoccer][RAW] EndScene after visual updates\n");
            }

            // The ImGui frame now always runs (needed so the player-arrows
            
            // only the software cursor is conditional, via MouseDrawCursor,
            // instead of skipping NewFrame/Render entirely like before.
            // MMAP WORKAROUND: without font rasterization, ImGui::NewFrame/
            // Render crash because the font atlas is empty. Gate the entire
            // pass behind kEnableFontRasterization until the root cause is
            // fixed (see PrepareUiRuntime comments).
            if (isMainPass && kEnableFontRasterization) {
            if (traceFirstFrame)
                Log::WriteRawLiteral("[iosoccer][RAW] EndScene main pass begin\n");
            ImGui_ImplDX9_NewFrame();
            ImGui_ImplWin32_NewFrame();
            g_windowFocused = g_hwnd && GetForegroundWindow() == g_hwnd;
            ImGuiIO& io = ImGui::GetIO();
            const bool usableFrame = g_windowFocused && g_hwnd && !IsIconic(g_hwnd) &&
                                     io.DisplaySize.x >= 320.0f && io.DisplaySize.y >= 200.0f;
            const bool ownsCursor = MenuOwnsCursor() && usableFrame;
            io.MouseDrawCursor = ownsCursor;
            UpdateOverlayCursorOwnership(ownsCursor);
            if (ownsCursor) {
                SetOsCursor(nullptr);
                ClampVirtualMouse();
                // Queue one authoritative position after the Win32 backend.
                
                io.AddMousePosEvent((float)g_virtualMouse.x, (float)g_virtualMouse.y);
            }
            ImGui::NewFrame();

            if (usableFrame) {
                if (VisualMaster::bVisible) {
                    DrawBallTrailOverlay();
                    DrawGKZone();
                    DrawPredictionZone();
                    DrawAimShotMarker3D();
                    DrawOffsideIndicators();
                    DrawPlayerVisuals();
                    DrawAerial();
                    DrawAutoPassOverlay();
                    DrawAutoGKMarker();
                    DrawRadar();
                    DrawNetHud();
                    DrawEventFeed();
                    DrawBindsWindow();
                }
                if (VisualMaster::bVisible && g_menuVisible) {
                    ImGui::GetBackgroundDrawList()->AddRectFilled(
                        ImVec2(0, 0), io.DisplaySize, IM_COL32(5, 7, 9, 132));
                }
                if (VisualMaster::bVisible && g_menuVisible) {
                    DrawMenu();
                    MenuSounds();
                }
            }

            ImGui::EndFrame();
            if (usableFrame) {
                ImGui::Render();
                ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
            }
            if (traceFirstFrame)
                Log::WriteRawLiteral("[iosoccer][RAW] EndScene main pass complete\n");
            } // if (isMainPass)
        }
        HRESULT hr = g_oEndScene ? g_oEndScene(dev) : D3D_OK;
        if (traceFirstFrame)
            Log::WriteRawLiteral("[iosoccer][RAW] EndScene runtime frame complete\n");
        g_inScene.fetch_sub(1, std::memory_order_release);
        return hr;
    }

    bool Initialize() {
        g_runtimeReady.store(false, std::memory_order_release);
        g_unloading.store(false, std::memory_order_release);
        g_imguiFailed = false;
        g_uiTexturesDisabled = false;
        HMODULE sapi = GetModuleHandleA("shaderapidx9.dll");
        if (!sapi) { LOG_ERROR("D3D9: shaderapidx9.dll not loaded\n"); ready = false; return false; }

        auto pDevice = reinterpret_cast<IDirect3DDevice9**>((std::uintptr_t)sapi + DEVICE_GLOBAL_RVA);
        IDirect3DDevice9* dev = *pDevice;
        if (!dev) { LOG_ERROR("D3D9: device null\n"); ready = false; return false; }

        auto vtable = *reinterpret_cast<uintptr_t**>(dev);
        if (!g_deviceHook.CreateFromVTable(vtable)) { ready = false; return false; }
        g_oEndScene = g_deviceHook.Hook<EndSceneFn>(kEndSceneIndex, hkEndScene);
        if (!g_oEndScene) { LOG_ERROR("D3D9: hook EndScene failed\n"); ready = false; return false; }

        
        if (!g_resetHook.CreateFromVTable(vtable)) {
            LOG_WARN("D3D9: Reset hook setup failed (Reset unpatched)\n");
        } else {
            g_oReset = g_resetHook.Hook<ResetFn>(kResetIndex, hkReset);
            if (!g_oReset) LOG_WARN("D3D9: hook Reset failed (device resets may misbehave)\n");
        }

        LOG_INFO("D3D9: EndScene hook installed (dev=%p vtable=%p)\n", (void*)dev, (void*)vtable);
        ready = true;
        return true;
    }

    bool PrepareUiRuntime() {
        if (g_uiPrepared && ImGui::GetCurrentContext())
            return true;

        // ImGui defaults to malloc/free. The statically linked CRT has no
        
        // so all ImGui allocations use the process heap instead.
        ImGui::SetAllocatorFunctions(
            ImGuiProcessHeapAlloc, ImGuiProcessHeapFree, nullptr);

        Log::WriteRawLiteral("[iosoccer][RAW] UI prepare: create context\n");
        if (!SafeCreateImGuiContext())
            return false;

        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigWindowsMoveFromTitleBarOnly = false;
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        io.MouseDrawCursor = true;
        ImGui::StyleColorsDark();
        ApplyMenuTheme();

        Log::WriteRawLiteral("[iosoccer][RAW] UI prepare: add direct TTF font\n");
        if (kEnableFontRasterization) {
            
            
            
            
            const char* directFontStage = "before config";
            g_fontExceptionCode = 0;
            g_fontExceptionAddress = nullptr;
            __try {
                Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: construct config\n");
                ImFontConfig cfg;
                directFontStage = "config constructor";
                Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: config ready\n");
                cfg.FontDataOwnedByAtlas = false;
                cfg.SizePixels = 16.0f;
                directFontStage = "AddFontFromMemoryTTF";
                Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: call AddFontFromMemoryTTF\n");
                g_fontText = io.Fonts->AddFontFromMemoryTTF(
                    (void*)LexendDeca, (int)sizeof(LexendDeca), 16.0f, &cfg);
                directFontStage = "after AddFontFromMemoryTTF";
                Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: AddFontFromMemoryTTF returned\n");
            } __except (CaptureFontException(GetExceptionInformation())) {
                Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: exception\n");
                LogCapturedFontException(directFontStage);
                g_fontText = nullptr;
            }
            if (!g_fontText) {
                Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: failed\n");
                return false;
            }
            Log::WriteRawLiteral("[iosoccer][RAW] direct Lexend TTF: added\n");
            g_fontHeader = g_fontText;
            g_fontIcons = nullptr;

            
            // A/B/D/F cover Aim, Visuals, Movement and Settings; Keeper and
            // Experimental use their dedicated PNG resources.
            __try {
                Log::WriteRawLiteral("[iosoccer][RAW] UI prepare: try icon font\n");
                ImFontConfig cfg;
                cfg.FontDataOwnedByAtlas = false;
                cfg.SizePixels = 22.0f;
                ImFont* f = io.Fonts->AddFontFromMemoryTTF(
                    (void*)Icons, (int)sizeof(Icons), 22.0f, &cfg,
                    io.Fonts->GetGlyphRangesCyrillic());
                if (f) {
                    g_fontIcons = f;
                    Log::WriteRawLiteral("[iosoccer][RAW] icon font: added\n");
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Log::WriteRawLiteral("[iosoccer][RAW] icon font: SEH - using text fallback\n");
            }

            Log::WriteRawLiteral("[iosoccer][RAW] UI prepare: build font\n");
            if (!SafeBuildFontAtlas(io.Fonts))
                return false;
        } else {
            g_fontText   = nullptr;
            g_fontHeader = nullptr;
            g_fontIcons  = nullptr;
            Log::WriteRawLiteral("[iosoccer][RAW] UI prepare: font raster skipped (kEnableFontRasterization=false)\n");
        }

        g_uiPrepared = true;
        Log::WriteRawLiteral("[iosoccer][RAW] UI prepare: complete\n");
        return true;
    }

    void Shutdown() {
        g_runtimeReady.store(false, std::memory_order_release);
        g_unloading.store(true, std::memory_order_release);
        g_deviceHook.Unhook();
        g_resetHook.Unhook();
        for (int i = 0; i < 400 && g_inScene.load(std::memory_order_acquire) > 0; ++i) Sleep(5);

        if (g_imguiInit) {
            ReleaseOverlayCursor();
            RemoveInputHooks();
            if (g_hwnd && g_oWndProc)
                SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_oWndProc);
            ReleaseUiTextures();
            ImGui_ImplDX9_Shutdown();
            ImGui_ImplWin32_Shutdown();
            g_imguiInit = false;
        }
        if (ImGui::GetCurrentContext()) {
            ImGui::DestroyContext();
        }
        g_uiPrepared = false;
        ready = false;
    }

    void Render()     {}
    void SetRuntimeReady(bool value) {
        g_runtimeReady.store(value, std::memory_order_release);
    }
    void SetVisible(bool v) { g_menuVisible = v; }
}
