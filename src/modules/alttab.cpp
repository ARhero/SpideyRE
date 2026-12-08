// AltTab module: keeps the game running after Alt+Tab instead of closing it.
//
// When the game loses focus, DirectDraw marks its surfaces as lost. The game never restores them:
// the next frame's IDirect3DDevice7::BeginScene (DXPOLY_BeginScene, DXPoly.cpp line 785) returns
// DDERR_SURFACELOST, and the game treats every failed graphics call as fatal (report, shut down, exit).
// This module checks the primary surface and the back buffer before DXPOLY_BeginScene and DXPOLY_Flip
// and, if one is lost, calls IDirectDraw7::RestoreAllSurfaces (which also restores the z-buffer and
// textures) until it succeeds, keeping the window's messages moving while it waits. The intro and
// cutscene movie player (0x50B5A0, PCMovie.cpp) gets the same check before each frame.
//
// It also fixes input after a focus change. DXINPUT_PollKeyboard 0x501B80 and DXINPUT_PollMouse 0x501CC0
// re-acquire their DirectInput devices only on DIERR_INPUTLOST. If that Acquire fails because another
// window is in front (DIERR_OTHERAPPHASPRIO, e.g. while clicking Lossless Scaling's window), every later
// read returns DIERR_NOTACQUIRED, which they never handle, so keyboard and mouse stay dead for good.
// Once per frame, while the game's window is in front, this calls Acquire on both devices (a no-op when
// they are already acquired).

#include <windows.h>
#include <ddraw.h>

#include <MinHook.h>

#include <cstring>

#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace alttab {
namespace {

constexpr uintptr_t kBeginScene = 0x005027B0;  // void __cdecl DXPOLY_BeginScene(...)
constexpr uintptr_t kFlip = 0x00502990;        // void __cdecl DXPOLY_Flip(void)
constexpr uintptr_t kPrimary = 0x006B7904;     // IDirectDrawSurface7* primary surface
constexpr uintptr_t kBack = 0x006B7908;        // IDirectDrawSurface7* back buffer
constexpr uintptr_t kKeyboard = 0x006B7A5C;    // IDirectInputDevice8* keyboard
constexpr uintptr_t kMouse = 0x006B7A64;       // IDirectInputDevice8* mouse
constexpr uintptr_t kMovieFrame = 0x0050B5A0;    // bool __cdecl PCMovie frame (decode, Lock, Blt, Flip)
constexpr uintptr_t kMovieSurface = 0x00AC0A3C;  // IDirectDrawSurface7* movie surface (stale between movies)
constexpr uintptr_t kMovieBink = 0x00AC0BA4;     // HBINK of the playing movie, 0 when none

// MOV AL,[0x6BBAA4]; SUB ESP,0x8C
const uint8_t kBeginScenePrologue[] = {0xA0, 0xA4, 0xBA, 0x6B, 0x00, 0x81, 0xEC, 0x8C, 0x00, 0x00, 0x00};
// MOV EAX,[0x6B78F4]; SUB ESP,0x64; TEST EAX,EAX
const uint8_t kFlipPrologue[] = {0xA1, 0xF4, 0x78, 0x6B, 0x00, 0x83, 0xEC, 0x64, 0x85, 0xC0};
// MOV EAX,[0xAC0BA4]; SUB ESP,0xE0
const uint8_t kMovieFramePrologue[] = {0xA1, 0xA4, 0x0B, 0xAC, 0x00, 0x81, 0xEC, 0xE0, 0x00, 0x00, 0x00};

const GUID kIID_IDirectDraw7 = {0x15e65ec0, 0x3b9c, 0x11d2, {0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b}};

// DXPOLY_BeginScene takes its arguments on the stack (cdecl); pass them through untouched.
using BeginSceneFn = void(__cdecl*)(int, int, int, int);
using FlipFn = void(__cdecl*)();
using MovieFrameFn = bool(__cdecl*)();
MovieFrameFn g_origMovieFrame = nullptr;
BeginSceneFn g_origBeginScene = nullptr;
void (*g_afterBeginScene)() = nullptr;
bool g_beginSceneHooked = false;
FlipFn g_origFlip = nullptr;

bool IsLost(IDirectDrawSurface7* s) { return s && s->IsLost() == DDERR_SURFACELOST; }

// The movie surface is only checked while a movie plays: the game never clears the pointer when a
// movie ends, and after a display change (leaving the front end) it points at a freed surface.
bool g_inMovie = false;

bool AnyLost() {
    return IsLost(game::Ref<IDirectDrawSurface7*>(kPrimary)) || IsLost(game::Ref<IDirectDrawSurface7*>(kBack)) ||
           (g_inMovie && IsLost(game::Ref<IDirectDrawSurface7*>(kMovieSurface)));
}

bool GameInFront() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

IDirectDraw7* GetDirectDraw() {
    IDirectDrawSurface7* prim = game::Ref<IDirectDrawSurface7*>(kPrimary);
    if (!prim) return nullptr;
    IUnknown* unk = nullptr;
    if (FAILED(prim->GetDDInterface(reinterpret_cast<void**>(&unk))) || !unk) return nullptr;
    IDirectDraw7* dd = nullptr;
    const HRESULT hr = unk->QueryInterface(kIID_IDirectDraw7, reinterpret_cast<void**>(&dd));
    unk->Release();
    return SUCCEEDED(hr) ? dd : nullptr;
}

// Let the window process its messages (focus, paint) while waiting; hand WM_QUIT back to the game.
bool PumpMessages() {
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(msg.wParam));
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return true;
}

void RestoreIfLost(const char* where) {
    if (!AnyLost()) return;
    IDirectDraw7* dd = GetDirectDraw();
    if (!dd) {
        LOG("AltTab: surfaces lost before %s, but the DirectDraw object is not available", where);
        return;
    }
    LOG("AltTab: surfaces lost before %s; restoring", where);
    // Restoring fails (DDERR_NOEXCLUSIVEMODE) while another window is in front, so wait for the
    // player to come back; only attempts made while the game is in front count toward the limit.
    HRESULT hr = E_FAIL;
    for (int tries = 0; tries < 600;) {  // up to about 30 s of failed attempts with the game in front
        if (GameInFront()) {
            ++tries;
            hr = dd->RestoreAllSurfaces();
            if (SUCCEEDED(hr) && !AnyLost()) break;
        }
        if (!PumpMessages()) break;
        Sleep(50);
    }
    dd->Release();
    if (SUCCEEDED(hr) && !AnyLost())
        LOG("AltTab: surfaces restored");
    else
        LOG("AltTab: could not restore the surfaces (0x%08lX)", static_cast<unsigned long>(hr));
}

// Name of the process that owns the window in front ("" if unknown); cached per process id.
const char* ForegroundProcessName(DWORD pid) {
    static DWORD cachedPid = 0;
    static char cachedName[MAX_PATH] = "";
    if (pid == cachedPid) return cachedName;
    cachedPid = pid;
    cachedName[0] = 0;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        char path[MAX_PATH];
        DWORD len = MAX_PATH;
        if (QueryFullProcessImageNameA(h, 0, path, &len)) {
            const char* name = path;
            for (const char* c = path; *c; ++c)
                if (*c == '\\' || *c == '/') name = c + 1;
            lstrcpynA(cachedName, name, MAX_PATH);
        }
        CloseHandle(h);
    }
    return cachedName;
}

// The game should take input when its own window is in front, or Lossless Scaling's (its frame
// generation overlay can hold the focus while the game is on screen).
bool InputAllowed() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return true;
    const char* name = ForegroundProcessName(pid);
    char lower[MAX_PATH];
    lstrcpynA(lower, name, MAX_PATH);
    CharLowerA(lower);
    return strstr(lower, "losslessscaling") != nullptr;
}

// IDirectInputDevice8::Acquire / Unacquire are vtable slots 7 / 8 (+0x1C / +0x20).
using DevFn = HRESULT(__stdcall*)(void*);
HRESULT CallDevice(void* dev, int slot) { return (*reinterpret_cast<DevFn**>(dev))[slot](dev); }

void UpdateInput() {
    static int was = -1;
    const bool allowed = InputAllowed();
    if (allowed != (was == 1)) {
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        LOG("AltTab: window in front belongs to %s; game input %s",
            pid == GetCurrentProcessId() ? "the game" : ForegroundProcessName(pid), allowed ? "on" : "off");
    }
    for (uintptr_t slot : {kKeyboard, kMouse}) {
        void* dev = game::Ref<void*>(slot);
        if (!dev) continue;
        if (allowed) {
            if (CallDevice(dev, 7) == S_OK && was == 1)
                LOG("AltTab: re-acquired the %s", slot == kKeyboard ? "keyboard" : "mouse");
        } else if (was != 0) {
            CallDevice(dev, 8);
        }
    }
    was = allowed ? 1 : 0;
}

void __cdecl Hook_BeginScene(int a, int b, int c, int d) {
    RestoreIfLost("BeginScene");
    UpdateInput();
    g_origBeginScene(a, b, c, d);
    if (g_afterBeginScene) g_afterBeginScene();
}

void __cdecl Hook_Flip() {
    RestoreIfLost("Flip");
    g_origFlip();
}

// The intro/cutscene movie player locks its own surface every frame. On a lost surface it calls
// Restore once, which fails while the game is in the background, and treats that as fatal
// (PCMovie.cpp line 793). Restore everything first, so its Lock succeeds.
bool __cdecl Hook_MovieFrame() {
    g_inMovie = game::Ref<void*>(kMovieBink) != nullptr;  // the frame function itself only uses the surface then
    RestoreIfLost("a movie frame");
    g_inMovie = false;
    return g_origMovieFrame();
}

bool HookOne(uintptr_t addr, const uint8_t* prologue, size_t len, void* detour, void** orig, const char* name) {
    if (!game::CheckBytes(addr, prologue, len)) {
        LOG("AltTab: %s prologue does not match; not hooking.", name);
        return false;
    }
    auto* target = reinterpret_cast<void*>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("AltTab: hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    return true;
}

// --- Input cooperative level -------------------------------------------------------------------
// DXINPUT init asks for foreground access (keyboard 6 or 0x15, mouse 6 or 5), which fails whenever
// another window is in front. Make both background + non-exclusive (DISCL_BACKGROUND|DISCL_NONEXCLUSIVE
// = 0xA); UpdateInput() then acquires/unacquires them depending on which window is in front.
struct BytePatch {
    uintptr_t addr;
    uint8_t expect[6];
    uint8_t repl[6];
    size_t len;
    const char* name;
};
const BytePatch kCoopPatches[] = {
    // and eax,0xF; add eax,6  ->  mov eax,0xA; nop
    {0x005015E3, {0x83, 0xE0, 0x0F, 0x83, 0xC0, 0x06}, {0xB8, 0x0A, 0x00, 0x00, 0x00, 0x90}, 6, "keyboard"},
    // sbb eax,eax; add eax,6  ->  mov eax,0xA
    {0x00501761, {0x1B, 0xC0, 0x83, 0xC0, 0x06}, {0xB8, 0x0A, 0x00, 0x00, 0x00}, 5, "mouse"},
};

bool ApplyPatch(const BytePatch& bp) {
    if (!game::CheckBytes(bp.addr, bp.expect, bp.len)) {
        LOG("AltTab: %s cooperative-level code does not match; not patching.", bp.name);
        return false;
    }
    DWORD old;
    if (!VirtualProtect(reinterpret_cast<void*>(bp.addr), bp.len, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(reinterpret_cast<void*>(bp.addr), bp.repl, bp.len);
    VirtualProtect(reinterpret_cast<void*>(bp.addr), bp.len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(bp.addr), bp.len);
    return true;
}

// --- Managed textures ----------------------------------------------------------------------------
// The game creates its textures in video memory. After a surface loss RestoreAllSurfaces gives them
// back with undefined contents (garbage on screen), and the game never reloads them. Textures created
// with DDSCAPS2_TEXTUREMANAGE keep a system-memory copy and survive. So the game's IDirectDraw7 gets a
// CreateSurface wrapper that turns plain textures into managed ones.
using DDCreateExFn = HRESULT(WINAPI*)(GUID*, void**, REFIID, IUnknown*);
using CreateSurfaceFn = HRESULT(__stdcall*)(IDirectDraw7*, DDSURFACEDESC2*, IDirectDrawSurface7**, IUnknown*);
DDCreateExFn g_origDDCreateEx = nullptr;
CreateSurfaceFn g_origCreateSurface = nullptr;
int g_managedCount = 0;

HRESULT __stdcall Hook_CreateSurface(IDirectDraw7* dd, DDSURFACEDESC2* sd, IDirectDrawSurface7** out, IUnknown* outer) {
    if (sd && (sd->dwFlags & DDSD_CAPS) && (sd->ddsCaps.dwCaps & DDSCAPS_TEXTURE) &&
        !(sd->ddsCaps.dwCaps2 & (DDSCAPS2_TEXTUREMANAGE | DDSCAPS2_D3DTEXTUREMANAGE))) {
        DDSURFACEDESC2 managed = *sd;
        managed.ddsCaps.dwCaps &= ~(DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM | DDSCAPS_NONLOCALVIDMEM |
                                    DDSCAPS_SYSTEMMEMORY);
        managed.ddsCaps.dwCaps2 |= DDSCAPS2_TEXTUREMANAGE;
        const HRESULT hr = g_origCreateSurface(dd, &managed, out, outer);
        if (SUCCEEDED(hr)) {
            if (++g_managedCount == 1) LOG("AltTab: creating the game's textures as managed textures");
            return hr;
        }
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOG("AltTab: managed texture creation failed (0x%08lX); using the game's own settings",
                static_cast<unsigned long>(hr));
        }
    }
    return g_origCreateSurface(dd, sd, out, outer);
}

HRESULT WINAPI Hook_DDCreateEx(GUID* guid, void** dd, REFIID iid, IUnknown* outer) {
    const HRESULT hr = g_origDDCreateEx(guid, dd, iid, outer);
    if (SUCCEEDED(hr) && dd && *dd && IsEqualGUID(iid, kIID_IDirectDraw7)) {
        void** vtbl = *reinterpret_cast<void***>(*dd);
        void** slot = &vtbl[6];  // IDirectDraw7::CreateSurface
        if (*slot != reinterpret_cast<void*>(&Hook_CreateSurface)) {
            DWORD old;
            if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
                g_origCreateSurface = reinterpret_cast<CreateSurfaceFn>(*slot);
                *slot = reinterpret_cast<void*>(&Hook_CreateSurface);
                VirtualProtect(slot, sizeof(void*), old, &old);
                LOG("AltTab: watching texture creation");
            }
        }
    }
    return hr;
}

bool HookDirectDraw() {
    HMODULE ddraw = GetModuleHandleA("ddraw.dll");
    if (!ddraw) ddraw = LoadLibraryA("ddraw.dll");
    void* target = ddraw ? reinterpret_cast<void*>(GetProcAddress(ddraw, "DirectDrawCreateEx")) : nullptr;
    if (!target) {
        LOG("AltTab: DirectDrawCreateEx not found; textures stay unmanaged");
        return false;
    }
    MH_STATUS st = MH_CreateHook(target, reinterpret_cast<void*>(&Hook_DDCreateEx),
                                 reinterpret_cast<void**>(&g_origDDCreateEx));
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("AltTab: hooking DirectDrawCreateEx failed: %s", MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace

bool Install() {
    for (const BytePatch& bp : kCoopPatches) ApplyPatch(bp);
    HookDirectDraw();
    bool ok = HookOne(kBeginScene, kBeginScenePrologue, sizeof(kBeginScenePrologue),
                      reinterpret_cast<void*>(&Hook_BeginScene), reinterpret_cast<void**>(&g_origBeginScene),
                      "DXPOLY_BeginScene");
    g_beginSceneHooked = ok;
    ok &= HookOne(kFlip, kFlipPrologue, sizeof(kFlipPrologue), reinterpret_cast<void*>(&Hook_Flip),
                  reinterpret_cast<void**>(&g_origFlip), "DXPOLY_Flip");
    ok &= HookOne(kMovieFrame, kMovieFramePrologue, sizeof(kMovieFramePrologue),
                  reinterpret_cast<void*>(&Hook_MovieFrame), reinterpret_cast<void**>(&g_origMovieFrame),
                  "the movie frame function");
    return ok;
}

bool SetAfterBeginScene(void (*fn)()) {
    if (!g_beginSceneHooked) return false;
    g_afterBeginScene = fn;
    return true;
}

}  // namespace alttab
