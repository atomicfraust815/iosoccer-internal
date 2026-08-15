#pragma once
#include <cstdint>
#include <cstddef>

// ==========================================================================
// iosoccer-internal — SDK interfaces & structures (Source SDK 2013)
//

//   IClientEntity : IClientUnknown, IClientRenderable, IClientNetworkable, ...
// This creates 4 vtable pointers per object at offsets 0, 8, 16, 24.
// Our code accesses subobjects by offset (e.g. IClientRenderable at +8),
// NOT through IClientEntity's flattened vtable.
// ==========================================================================

typedef void* (*CreateInterfaceFn)(const char* pName, int* pReturnCode);

// ---------------------------------------------------------------------------
// Math types
// ---------------------------------------------------------------------------
struct Vector  { float x, y, z; };
struct QAngle  { float x, y, z; };

// ---------------------------------------------------------------------------
// CViewSetup — camera view parameters.
// Layout is THIS binary's (not the public SDK's), calibrated 2026-07-01 from a
// raw dump of the setup passed to OverrideView (idx27). Verified field offsets:
//   +16 width, +20 unscaledWidth, +24 height, +32 unscaledHeight,
//   +56 fov, +60 fovViewmodel, +64 origin(3), +76 angles(3),
//   +88 zNear, +92 zFar, +108 m_flAspectRatio.
// (x/y and the ortho block live in +0..+52; only the fields we use are named.)
// ---------------------------------------------------------------------------
struct CViewSetup {
    int   x;                //  0
    int   m_nUnscaledX;     //  4
    int   y;                //  8
    int   m_nUnscaledY;     // 12
    int   width;            // 16
    int   m_nUnscaledWidth; // 20
    int   height;           // 24
    int   _pad_h;           // 28
    int   m_nUnscaledHeight;// 32
    bool  m_bOrtho;         // 36
    char  _p0[3];
    float m_OrthoLeft;      // 40
    float m_OrthoTop;       // 44
    float m_OrthoRight;     // 48
    float m_OrthoBottom;    // 52
    float fov;              // 56
    float fovViewmodel;     // 60
    Vector origin;          // 64
    QAngle angles;          // 76
    float zNear;            // 88
    float zFar;             // 92
    float zNearViewmodel;   // 96
    float zFarViewmodel;    // 100
    int   _pad_sub;         // 104
    float m_flAspectRatio;  // 108
};

// ---------------------------------------------------------------------------
// CUserCmd — per-tick user command (CreateMove)
// ---------------------------------------------------------------------------
struct CUserCmd {
    void* vmt;
    int command_number, tick_count;
    QAngle viewangles, camviewangles;
    float forwardmove, sidemove, upmove;
    int buttons; char impulse;
    int weaponselect, weaponsubtype, random_seed;
    short mousedx, mousedy;
    bool hasbeenpredicted;
    char pad[0x10];
};

// ---------------------------------------------------------------------------
// ConVar — member layout confirmed via SDK tier1/convar.h + IDA
// Camera::Apply() writes m_fValue(84) and m_nValue(88).
// ---------------------------------------------------------------------------
class ConVar {
public:
    void*        vtable_Primary;       //  0  ConCommandBase
    ConVar*      m_pNext;              //  8
    bool         m_bRegistered;        // 16
    char         _pad0[7];
    const char*  m_pszName;            // 24
    const char*  m_pszHelpString;      // 32
    int          m_nFlags;             // 40
    int          _pad1;
    void*        vtable_IConVar;       // 48  IConVar (multi-inheritance 2nd vtable)
    ConVar*      m_pParent;            // 56
    const char*  m_pszDefaultValue;    // 64
    char*        m_pszString;          // 72
    int          m_StringLength;       // 80
    float        m_fValue;             // 84
    int          m_nValue;             // 88

    // Proper setters, going through the IConVar sub-vtable (the interface
    // whose pointer lives at vtable_IConVar, offset 48) instead of writing
    // m_fValue/m_nValue directly. Calling through it runs the engine's
    // normal set path (change callback, FCVAR_NOTIFY, etc.) instead of
    // silently poking memory, which is what made the raw-write approach
    // easy to flag as cheating.
    //
    // IMPORTANT: this binary's IConVar vtable order is NOT the public
    // tier1/iconvar.h order (SetValue(const char*), SetValue(float),
    // SetValue(int), GetName, IsFlagSet). Confirmed via IDA 2026-07-01 by
    // tracing each thunk (IConVar slot -> forwards through m_pParent's
    
    // (checked what it compares/stores — m_nValue vs m_fValue vs an atof
    // parse of a char*):
    //   vt[0] -> primary+0x60 -> compares/stores m_nValue   => SetValue(int)
    //   vt[1] -> primary+0x80 -> compares/stores m_fValue   => SetValue(float)
    //   vt[2] -> primary+0x50 -> atof-parses the arg as a string
    //                                                        => SetValue(const char*)
    // Calling vt[2] with a raw int previously crashed the game (it dereferenced
    // 0/1 as a char* string pointer). GetName/IsFlagSet (slots 3/4, via
    // "thisptr-48" adjustor thunks straight to ConVar::m_pszName/m_nFlags) were
    // NOT affected and match the expected layout.
    void SetValue(float v) {
        void* thisPtr = reinterpret_cast<char*>(this) + offsetof(ConVar, vtable_IConVar);
        auto vt = *reinterpret_cast<void***>(thisPtr);
        using Fn = void(__fastcall*)(void*, float);
        reinterpret_cast<Fn>(vt[1])(thisPtr, v);
    }
    void SetValue(int v) {
        void* thisPtr = reinterpret_cast<char*>(this) + offsetof(ConVar, vtable_IConVar);
        auto vt = *reinterpret_cast<void***>(thisPtr);
        using Fn = void(__fastcall*)(void*, int);
        reinterpret_cast<Fn>(vt[0])(thisPtr, v);
    }
    void SetValue(const char* v) {
        void* thisPtr = reinterpret_cast<char*>(this) + offsetof(ConVar, vtable_IConVar);
        auto vt = *reinterpret_cast<void***>(thisPtr);
        using Fn = void(__fastcall*)(void*, const char*);
        reinterpret_cast<Fn>(vt[2])(thisPtr, v ? v : "");
    }

    // Min/max range fields, confirmed via IDA 2026-07-01 (traced the base
    // ConVar ctor that receives bHasMin/fMinValue/bHasMax/fMaxValue and
    // writes them at these exact byte offsets): bHasMin=92, fMinValue=96,
    // bHasMax=100, fMaxValue=104. Declared as explicit-offset accessors
    // (not struct members) to sidestep any bool/float padding ambiguity
    
    //
    // SetValue() (above) goes through the engine's own bounds check, so a
    
    // default, 175) will silently clamp no matter what we pass — that's a
    // genuine game-side restriction, not a bug in our SetValue plumbing.
    // These accessors let a caller (Camera, deliberately, once at cvar
    // resolve time) widen that ceiling to match our own UI slider ranges.
    bool  HasMinValue() const { return *reinterpret_cast<const bool*>(reinterpret_cast<const char*>(this) + 92); }
    bool  HasMaxValue() const { return *reinterpret_cast<const bool*>(reinterpret_cast<const char*>(this) + 100); }
    float GetMinValue() const { return *reinterpret_cast<const float*>(reinterpret_cast<const char*>(this) + 96); }
    float GetMaxValue() const { return *reinterpret_cast<const float*>(reinterpret_cast<const char*>(this) + 104); }
    void  SetMinValue(float v) { *reinterpret_cast<float*>(reinterpret_cast<char*>(this) + 96) = v; }
    void  SetMaxValue(float v) { *reinterpret_cast<float*>(reinterpret_cast<char*>(this) + 104) = v; }
};

// ---------------------------------------------------------------------------
// IClientEntity — flattened vtable (indices 0-7 only, for reference)
// This is the MAIN vtable (IClientUnknown + IClientEntity methods).
// IClientRenderable and IClientNetworkable are separate subobject vtables
// accessed via offset +8 and +16 respectively.
// ---------------------------------------------------------------------------
class IClientEntity {
public:
    virtual void _0() = 0;                     // 0: IClientUnknown
    virtual void _1() = 0;                     // 1
    virtual void _2() = 0;                     // 2
    virtual void _3() = 0;                     // 3
    virtual void _4() = 0;                     // 4
    virtual void _5() = 0;                     // 5
    virtual void _GetIClientUnknown() = 0;     // 6: → IClientRenderable::GetIClientUnknown
    virtual const Vector& _GetRenderOrigin() const = 0; // 7 (NOT used directly; IClientRenderable[1] at +8 is correct)
};

// ---------------------------------------------------------------------------
// IClientRenderable — accessed via (pEnt + 8)
// vtable[1] = GetRenderOrigin()  (confirmed SDK + IDA)
// ---------------------------------------------------------------------------
class IClientRenderable {
public:
    virtual void _0() = 0;
    virtual const Vector& GetRenderOrigin() = 0; // 1
};

// ---------------------------------------------------------------------------
// IClientNetworkable — accessed via (pEnt + 16)
// vtable[2] = GetClientClass()  (confirmed SDK + IDA)
// ---------------------------------------------------------------------------
class IClientNetworkable {
public:
    virtual void _0() = 0;
    virtual void _1() = 0;
    virtual void* GetClientClass() = 0;         // 2 → returns ClientClass* { networkName }
    virtual void _3() = 0;
    virtual void _4() = 0;
    virtual void _5() = 0;
    virtual void _6() = 0;
    virtual void _7() = 0;
    virtual bool IsDormant() = 0;               // 8
    virtual int entindex(void) const = 0;       // 9
};

// ---------------------------------------------------------------------------
// IClientEntityList
// ---------------------------------------------------------------------------
class IClientEntityList {
public:
    virtual void _0() = 0;
    virtual void _1() = 0;
    virtual void _2() = 0;
    virtual IClientEntity* GetClientEntity(int entnum) = 0;   // 3
    virtual IClientEntity* GetClientEntityFromHandle(void* hEnt) = 0; // 4
    virtual int NumberOfEntities(bool bIncludeNonNetworkable) = 0;   // 5
    virtual int GetHighestEntityIndex(void) = 0;                     // 6
};

// ---------------------------------------------------------------------------
// IClientMode — vtable indices verified with IDA
//   Hook: CreateMove at index 21 (vtable swap)
// ---------------------------------------------------------------------------
class IClientMode {
public:
    virtual ~IClientMode() {}                    // 0
    virtual void _0()=0; virtual void _1()=0;    // 1-2
    virtual void _2()=0; virtual void _3()=0;    // 3-4
    virtual void _4()=0; virtual void _5()=0;    // 5-6
    virtual void _6()=0; virtual void _7()=0;    // 7-8
    virtual void _8()=0; virtual void _9()=0;    // 9-10
    virtual void _a()=0; virtual void _b()=0;    // 11-12
    virtual void _c()=0; virtual void _d()=0;    // 13-14
    virtual void _e()=0; virtual void _f()=0;    // 15-16
    virtual void OverrideView(CViewSetup* pSetup) = 0; // 17 (index 16 after dtor)
    virtual void _11()=0; virtual void _12()=0;  // 18-19
    virtual void _13()=0; virtual void _14()=0;  // 20
    virtual bool CreateMove(float flInputSampleTime, CUserCmd* cmd) = 0; // 21
};

// ---------------------------------------------------------------------------
// ICvar — vtable index 12 = FindVar (confirmed via SDK icvar.h + IDA)
// ---------------------------------------------------------------------------
class ICvar {
public:
    virtual void Connect() = 0;                 // 0
    virtual void Disconnect() = 0;              // 1
    virtual void QueryInterface() = 0;          // 2
    virtual void Init() = 0;                    // 3
    virtual void Shutdown() = 0;                // 4
    virtual void AllocateDLLIdentifier() = 0;   // 5
    virtual void RegisterConCommand() = 0;      // 6
    virtual void UnregisterConCommand() = 0;    // 7
    virtual void UnregisterConCommands() = 0;   // 8
    virtual void GetCommandLineValue() = 0;     // 9
    virtual void FindCommandBase() = 0;         // 10
    virtual void FindCommandBaseConst() = 0;    // 11
    virtual ConVar* FindVar(const char* pVarName) = 0; // 12
};

// ---------------------------------------------------------------------------
// IVDebugOverlay — vtable indices confirmed via SDK + IDA
//
// IMPORTANT (fixed 2026-07-02): ScreenPosition is NOT at index 6/7 — an

// decompiling client.dll's own engine-text-overlay routine (sub_1801FC4C0,
// the internal fn that walks debug-overlay entries and draws their text),
// which calls `(*(vtable+72))(this, &pointStruct, &out)` when a per-entry
// flag is set and `(*(vtable+80))(this, x, y, &out)` otherwise — i.e.
// off72=idx9 is the (float,float,Vector&) overload and off80=idx10 is the
// (const Vector&, Vector&) overload. The engine's own code then does
// `if (!result) drawTextAt((int)out.x, (int)out.y)` — so the return value is
// 0 (falsy) when the point IS on-screen, nonzero (truthy) when it's NOT.
// Placeholder slots 6/7/8 are unknown/unused — never call them.
// ---------------------------------------------------------------------------
class IVDebugOverlay {
public:
    virtual void AddEntityTextOverlay(int ent_index, int line_offset, float duration,
        int r, int g, int b, int a, const char* format, ...) = 0;                  // 0
    virtual void AddBoxOverlay(const Vector& origin, const Vector& mins,
        const Vector& maxs, QAngle const& orientation,
        int r, int g, int b, int a, float duration) = 0;                           // 1
    virtual void AddTriangleOverlay(const Vector& p1, const Vector& p2,
        const Vector& p3, int r, int g, int b, int a, bool noDepthTest,
        float duration) = 0;                                                        // 2
    virtual void AddLineOverlay(const Vector& origin, const Vector& dest,
        int r, int g, int b, bool noDepthTest, float duration) = 0;                // 3
    virtual void AddTextOverlay(const Vector& origin, float duration,
        const char* format, ...) = 0;                                               // 4
    virtual void AddTextOverlayRGB(const Vector& origin, int r, int g, int b,
        float duration, const char* format, ...) = 0;                               // 5
    virtual void _6() = 0;                                                          // 6 (unknown, unused)
    virtual void _7() = 0;                                                          // 7 (unknown, unused)
    virtual void _8() = 0;                                                          // 8 (unknown, unused)
    // Returns falsy (0) when the projected point IS on-screen — check with
    // `if (!debugOverlay->ScreenPosition(...))`, matching the engine's own
    // usage. `screen`/`vecScreen` receive pixel x/y (z unused/undefined here).
    virtual bool ScreenPosition(float flXPos, float flYPos, Vector& vecScreen) = 0; // 9
    virtual bool ScreenPosition(const Vector& point, Vector& screen) = 0;           // 10
};

// ---------------------------------------------------------------------------
// ISurface — vtable indices confirmed from client.dll disasm (sub_18004E200)
//   DrawSetColor(Color) at index 10  (call [rax+50h], 1 int param)
//   DrawFilledRect(...)  at index 12  (call [rax+60h], 4 int params)
//   DrawOutlinedRect     at index 13  (estimated, next after FilledRect)
// ---------------------------------------------------------------------------
class ISurface {
public:
    // IAppSystem
    virtual bool Connect(void* factory) = 0;                         // 0
    virtual void Disconnect() = 0;                                   // 1
    virtual void* QueryInterface(const char* pInterfaceName) = 0;    // 2
    virtual int Init() = 0;                                          // 3
    virtual void Shutdown() = 0;                                     // 4
    // ISurface
    virtual void RunFrame() = 0;                                     // 5
    virtual unsigned int GetEmbeddedPanel() = 0;                     // 6
    virtual void SetEmbeddedPanel(unsigned int panel) = 0;           // 7
    virtual void PushMakeCurrent(unsigned int panel, bool useInsets) = 0;  // 8
    virtual void PopMakeCurrent(unsigned int panel) = 0;             // 9
    virtual void DrawSetColor(int col) = 0;                          // 10 ← confirmed [rax+50h]
    virtual void DrawSetColorRGBA(int r, int g, int b, int a) = 0;   // 11 (estimated)
    virtual void DrawFilledRect(int x0, int y0, int x1, int y1) = 0; // 12 ← confirmed [rax+60h]
    virtual void DrawFilledRectArray(void* pRects, int numRects) = 0;// 13 (estimated)
    virtual void DrawOutlinedRect(int x0, int y0, int x1, int y1) = 0;// 14 (estimated)
};

// ---------------------------------------------------------------------------
// IMaterialSystem (VMaterialSystem082, materialsystem.dll) — opaque for now.
// Methods/vtable indices are added in the trail-draw stage once confirmed.
// Acquired here so we can validate it's reachable through DXVK before building
// the mesh renderer on top of it.
// ---------------------------------------------------------------------------
class IMaterialSystem;

// ---------------------------------------------------------------------------
// Interface globals
// ---------------------------------------------------------------------------
namespace Interfaces {
    extern IClientMode*        clientMode;
    extern void*               engineClient;
    extern ICvar*              cvar;
    extern IClientEntityList*  entityList;
    extern IVDebugOverlay*     debugOverlay;
    extern ISurface*           surface;
    extern IMaterialSystem*    materialSystem;
    int GetLocalPlayerIndex();
    IClientEntity* GetLocalPlayerEntity();
    bool Initialize();
    void Shutdown();
}

// ---------------------------------------------------------------------------
// Verified entity offsets (Source SDK 2013 / IOSoccer x64)
// ---------------------------------------------------------------------------
// IClientRenderable subobject:  (uintptr_t)entity + 8
// IClientNetworkable subobject: (uintptr_t)entity + 16
//
// CSDKPlayer anatomy (via DT_SDKPlayer → m_Shared[6736]):
//   STAMINA_OFFSET  = 6736 + 88  = 6824
//   SPRINTING_OFFSET = 6736 + 84 = 6820
//   m_pHoldingBall   at 7144 (Ball possession — future use)
//
// EstimateAbsVelocity: client.dll + 0xA6130
// clientMode:      client.dll + 0x6F4618 (g_pClientMode — hardcoded, needs pattern scan)
