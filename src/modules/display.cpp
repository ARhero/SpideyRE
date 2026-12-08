// Display module: high resolutions and widescreen (Hor+) field of view.
//
// Resolutions (retail v1.0): DXINIT enumerates display modes through enumerateModesCB (0x4FD770,
// HRESULT __stdcall(DDSURFACEDESC2*, DXVideoModeContext*)) and *drops* every mode that isn't one of
// its five built-in sizes (512x384, 640x480, 800x600, 1024x768, 1280x1024). The in-game resolution
// picker (DXINIT_GetNext/PrevResolution) only offers modes whose flag byte has bit 2 (or bit 1).
// Context layout: i32 count at +0, DDSURFACEDESC2 surfaces[64] at +4, u8 flags[64] at +0x1F04.
// This module lets every other 16/32-bit mode of at least 640x480 through with flags 1|4.
//
// Projection: M3d_RenderSetup (0x472DC0, cdecl(SCamera*, SViewport*, u32*)) derives everything from
// gViewport.Zoom (u16 at +0xC, 4096-based) and two pixel-aspect factors:
//   - GTE "H" (+0xE) = width*0x800/Zoom/PixelAspectY; GTE X row *= PixelAspectY, Y row *= PixelAspectX
//     (0x654F5C / 0x654F58; 0x1999 / 0x1000 for the PS1 512x240 space).
//   - object culling planes: horizontal half-angle tan = Zoom/4096, vertical = Zoom/4096 * aspY/aspX.
//   - Direct3D projection via D3DMatrix(0x476710, thiscall, 16 floats) with m00 = m11 = (w/2)*k/Zoom,
//     i.e. both scales from the viewport *width*: a 16:9 mode crops the vertical view (Vert-).
// Hor+ with f = (4/3)/A (A = displayed aspect): for the call, Zoom' = Zoom/f (wider horizontal culling
// and GTE view) and PixelAspectX' = 0x1000/f (keeps the vertical culling angle); then the D3D matrix
// is rebuilt from the unscaled m = m00/f: m11 = m*(h/w)*4/3, m00 = m*f. Zoom is restored afterwards.
// (Only correcting the D3D matrix made the floor wide but objects were still culled at 4:3.)

#include <windows.h>
#include <ddraw.h>
#include <intrin.h>

#include <MinHook.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace display {
namespace {

constexpr uintptr_t kEnumModesCB = 0x004FD770;
constexpr uintptr_t kRenderSetup = 0x00472DC0;    // void __cdecl M3d_RenderSetup(void*, u16*, void*)
constexpr uintptr_t kD3DMatrix = 0x00476710;      // D3DMATRIX* __thiscall(float x16)
constexpr uintptr_t kProjectionCallRet = 0x0047365F;  // return address of the call in M3d_RenderSetup
constexpr uintptr_t kPixelAspectX = 0x00654F58;   // i32, 0x1000 = 1.0 (vertical factor in practice)
constexpr size_t kViewportZoom = 6;               // SViewport: u16 index of Zoom (+0xC)
constexpr uintptr_t kDxResX = 0x006B78E4;
constexpr uintptr_t kDxResY = 0x006B78E8;
// Front end: WinMain (0x515980) loads the saved settings, then forces gDxRes/gGameRes to 640x480 and
// calls DXINIT_Init (0x4FDE90, cdecl(hwnd, hinst, int)). The saved resolution (0x2E096F8/0x2E0970C,
// read from the settings file) is only applied by DXINIT_SetDisplayOptions after the shell, when a
// level starts; returning to the shell later keeps it. MenuResolution applies it before DXINIT_Init.
constexpr uintptr_t kDxInit = 0x004FDE90;
constexpr uintptr_t kGameResX = 0x00568154;
constexpr uintptr_t kGameResY = 0x00568158;
constexpr uintptr_t kSavedResX = 0x02E096F8;
constexpr uintptr_t kSavedResY = 0x02E0970C;

const uint8_t kEnumModesPrologue[] = {0x53, 0x8B, 0x5C, 0x24, 0x0C, 0x55, 0x56, 0x57};
const uint8_t kRenderSetupPrologue[] = {0xA1, 0xA4, 0xCF, 0x65, 0x00, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00};
const uint8_t kDxInitPrologue[] = {0x53, 0x55, 0x8B, 0x6C, 0x24, 0x14, 0x56, 0x8B, 0x74, 0x24, 0x10};
constexpr uintptr_t kSavedBpp = 0x02E098E4;
// The shell itself (Shell_DoShell 0x4A1A80) switches to 640x480x16 on entry, then sets the mouse
// bounds (0,0,608,448) and position (304,224) with immediates. The shell draws in a 512x240 virtual
// space scaled to gDxRes, so it works at any resolution.
constexpr uintptr_t kSetDisplayOptions = 0x00500250;  // cdecl(w, h, bpp, ?, ?)
constexpr uintptr_t kShellSetDisplayRet = 0x004A1AB6;
// The display options screen (0x50D9B0) calls DXINIT_SetDisplayOptions on select (A / Enter) and on
// back, but with the current mode and only the new brightness: a resolution or colour depth picked
// there was saved and used only from the next level on. With MenuResolution these calls get the
// picked mode, so select applies it at once (and so does leaving the screen).
constexpr uintptr_t kOptionsSelectRet = 0x0050DCFD;
constexpr uintptr_t kOptionsBackRet = 0x0050DF07;
constexpr uintptr_t kSetMouseBounds = 0x0050A6B0;  // cdecl(minX, minY, maxX, maxY)
constexpr uintptr_t kSetMousePos = 0x0050A700;     // cdecl(x, y)
// Screen size item: "next size" (0x500E20) is taken whenever left/right is held and left is not,
// without the latching CheckTriggers(right) the other items use. Keyboard keys only count on the
// frame they go down, but a pad direction counts while held, so holding right stepped every frame.
// After that call, latch the pad (0x50A9B0) as CheckTriggers would.
constexpr uintptr_t kNextMode = 0x00500E20;        // char cdecl(int* w, int* h, int bpp, int, int)
constexpr uintptr_t kNextModeSizeRet = 0x0050DE8D;  // the screen size item's call
constexpr uintptr_t kPadLatch = 0x0050A9B0;
const uint8_t kNextModePrologue[] = {0x83, 0xEC, 0x0C, 0x53, 0x55, 0x56, 0x57};
using NextModeFn = char(__cdecl*)(int*, int*, int, int, int);
NextModeFn g_origNextMode = nullptr;
char __cdecl Hook_NextMode(int* w, int* h, int bpp, int a, int b) {
    const char r = g_origNextMode(w, h, bpp, a, b);
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == kNextModeSizeRet) reinterpret_cast<void(__cdecl*)()>(kPadLatch)();
    return r;
}
constexpr uintptr_t kShellMouseMaxY = 0x004A1AB7;  // push imm32 operands
constexpr uintptr_t kShellMouseMaxX = 0x004A1ABC;
constexpr uintptr_t kShellMousePosY = 0x004A1ACA;
constexpr uintptr_t kShellMousePosX = 0x004A1ACF;
const uint8_t kSetDisplayOptionsPrologue[] = {0x8B, 0x0D, 0xE4, 0x78, 0x6B, 0x00, 0xA1, 0x60, 0x2D, 0x56, 0x00};
const uint8_t kD3DMatrixPrologue[] = {0x8B, 0x54, 0x24, 0x08, 0x8B, 0xC1, 0x8B, 0x4C, 0x24, 0x04};

constexpr int kMaxModes = 64;
constexpr size_t kOffSurfaces = 4;
constexpr size_t kOffFlags = 0x1F04;

struct Settings {
    bool extraResolutions = true;
    bool widescreen = true;
    bool menuResolution = true;
    float aspect = 0.0f;  // 0 = auto (the game's current resolution)
    int minWidth = 640;
    bool log = true;
} S;

float ParseAspect(const char* s) {
    if (_stricmp(s, "auto") == 0 || !*s) return 0.0f;
    const char* sep = std::strpbrk(s, ":x/");
    if (sep) {
        const float a = static_cast<float>(std::atof(s)), b = static_cast<float>(std::atof(sep + 1));
        return (a > 0 && b > 0) ? a / b : 0.0f;
    }
    return static_cast<float>(std::atof(s));
}

void LoadSettings(const std::string& iniPath) {
    const char* ini = iniPath.c_str();
    char buf[64];
    S.extraResolutions = GetPrivateProfileIntA("Display", "ExtraResolutions", 1, ini) != 0;
    S.widescreen = GetPrivateProfileIntA("Display", "WidescreenFOV", 1, ini) != 0;
    GetPrivateProfileStringA("Display", "AspectRatio", "auto", buf, sizeof(buf), ini);
    S.aspect = ParseAspect(buf);
    S.menuResolution = GetPrivateProfileIntA("Display", "MenuResolution", 1, ini) != 0;
    S.minWidth = static_cast<int>(GetPrivateProfileIntA("Display", "MinWidth", 640, ini));
    S.log = GetPrivateProfileIntA("Display", "Log", 1, ini) != 0;
}

bool IsBuiltInMode(DWORD w, DWORD h) {
    static const DWORD modes[5][2] = {{512, 384}, {640, 480}, {800, 600}, {1024, 768}, {1280, 1024}};
    for (const auto& m : modes)
        if (m[0] == w && m[1] == h) return true;
    return false;
}

// Displayed aspect ratio, or 0 if unknown.
float DisplayAspect() {
    if (S.aspect > 0.0f) return S.aspect;
    const int w = game::Ref<int32_t>(kDxResX), h = game::Ref<int32_t>(kDxResY);
    return (w > 0 && h > 0) ? static_cast<float>(w) / h : 0.0f;
}

// ---------------------------------------------------------------- hooks
using EnumModesFn = HRESULT(WINAPI*)(LPDDSURFACEDESC2, void*);
using RenderSetupFn = void(__cdecl*)(void*, uint16_t*, void*);
using D3DMatrixFn = void*(__fastcall*)(void*, void*, float, float, float, float, float, float, float, float,
                                         float, float, float, float, float, float, float, float);
EnumModesFn g_origEnum = nullptr;
RenderSetupFn g_origRenderSetup = nullptr;
D3DMatrixFn g_origMatrix = nullptr;
using DxInitFn = int(__cdecl*)(void*, void*, int);
DxInitFn g_origDxInit = nullptr;
using SetDisplayOptionsFn = int(__cdecl*)(uint32_t, uint32_t, uint32_t, int32_t, int32_t);
SetDisplayOptionsFn g_origSetDisplayOptions = nullptr;

void PatchImm32(uintptr_t addr, int32_t value) {
    DWORD old;
    if (VirtualProtect(reinterpret_cast<void*>(addr), 4, PAGE_EXECUTE_READWRITE, &old)) {
        *reinterpret_cast<int32_t*>(addr) = value;
        VirtualProtect(reinterpret_cast<void*>(addr), 4, old, &old);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(addr), 4);
    }
}

int __cdecl Hook_SetDisplayOptions(uint32_t w, uint32_t h, uint32_t bpp, int32_t a, int32_t b) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const bool fromShell = ret == kShellSetDisplayRet;
    const bool fromOptions = ret == kOptionsSelectRet || ret == kOptionsBackRet;
    if ((fromShell || fromOptions) && S.menuResolution) {
        const int sw = game::Ref<int32_t>(kSavedResX), sh = game::Ref<int32_t>(kSavedResY);
        const int sb = game::Ref<int32_t>(kSavedBpp);
        if (sw >= 512 && sh >= 384 && sw <= 16384 && sh <= 16384) {
            w = sw;
            h = sh;
            if (sb == 16 || sb == 32) bpp = sb;
        }
    }
    if (S.log)
        LOG("Display: SetDisplayOptions(%u, %u, %u, %d, %d) from %p, current %dx%d", w, h, bpp, a, b, _ReturnAddress(),
        game::Ref<int32_t>(kDxResX), game::Ref<int32_t>(kDxResY));
    const int r = g_origSetDisplayOptions(w, h, bpp, a, b);
    if (fromShell && S.menuResolution) {
        // Mouse bounds/position the shell sets next, for the mode actually set.
        const int dw = game::Ref<int32_t>(kDxResX), dh = game::Ref<int32_t>(kDxResY);
        PatchImm32(kShellMouseMaxX, dw - 32);
        PatchImm32(kShellMouseMaxY, dh - 32);
        PatchImm32(kShellMousePosX, (dw - 32) / 2);
        PatchImm32(kShellMousePosY, (dh - 32) / 2);
    }
    if (fromOptions && S.menuResolution) {
        const int dw = game::Ref<int32_t>(kDxResX), dh = game::Ref<int32_t>(kDxResY);
        // The next shell entry sets the mouse for this mode too.
        PatchImm32(kShellMouseMaxX, dw - 32);
        PatchImm32(kShellMouseMaxY, dh - 32);
        PatchImm32(kShellMousePosX, (dw - 32) / 2);
        PatchImm32(kShellMousePosY, (dh - 32) / 2);
        // Back resets the menu mouse bounds itself right after; select does not, so do it here.
        if (ret == kOptionsSelectRet) {
            reinterpret_cast<void(__cdecl*)(int, int, int, int)>(kSetMouseBounds)(0, 0, dw - 32, dh - 32);
            reinterpret_cast<void(__cdecl*)(int, int)>(kSetMousePos)((dw - 32) / 2, (dh - 32) / 2);
        }
        LOG("Display: applied the display options at once: %dx%d, %d bit", dw, dh, game::Ref<int32_t>(0x006B78EC));
    }
    if (S.log)
        LOG("Display: SetDisplayOptions -> %d, now %dx%d (game %dx%d)", r, game::Ref<int32_t>(kDxResX),
        game::Ref<int32_t>(kDxResY), game::Ref<int32_t>(kGameResX), game::Ref<int32_t>(kGameResY));
    return r;
}

int g_added = 0;
float g_loggedAspect = -1.0f;
float g_fApplied = 1.0f;  // horizontal factor applied to the current M3d_RenderSetup call

HRESULT WINAPI Hook_EnumModes(LPDDSURFACEDESC2 desc, void* context) {
    if (!desc || !context || IsBuiltInMode(desc->dwWidth, desc->dwHeight)) return g_origEnum(desc, context);
    auto ctx = reinterpret_cast<uint8_t*>(context);
    int& count = *reinterpret_cast<int*>(ctx);
    // Keep room for the built-in modes, which may come later in the driver's list.
    if (count >= kMaxModes - 6) return TRUE;
    if (desc->ddpfPixelFormat.dwRGBBitCount < 16) return TRUE;
    if (static_cast<int>(desc->dwWidth) < S.minWidth || desc->dwHeight < 480) return TRUE;
    std::memcpy(ctx + kOffSurfaces + count * sizeof(DDSURFACEDESC2), desc, sizeof(DDSURFACEDESC2));
    ctx[kOffFlags + count] |= 1 | 4;
    ++count;
    ++g_added;
    if (S.log)
        LOG("Display: added mode %lux%lu %lu-bit", desc->dwWidth, desc->dwHeight,
            desc->ddpfPixelFormat.dwRGBBitCount);
    return TRUE;
}

void __cdecl Hook_RenderSetup(void* a, uint16_t* viewport, void* c) {
    const float aspect = DisplayAspect();
    g_fApplied = 1.0f;
    // In the front end the menu is laid out in a 4:3 area (widemenu), so keep the original view.
    if (!S.widescreen || aspect <= 0.0f || !viewport || std::fabs(aspect - 4.0f / 3.0f) < 0.01f ||
        widemenu::InShell()) {
        game::Ref<int32_t>(kPixelAspectX) = 0x1000;
        g_origRenderSetup(a, viewport, c);
        return;
    }
    const float f = (4.0f / 3.0f) / aspect;
    const uint16_t zoom = viewport[kViewportZoom];
    const long wide = std::lround(zoom / f);
    if (zoom == 0 || wide < 1 || wide > 0xFFFF) {
        g_origRenderSetup(a, viewport, c);
        return;
    }
    viewport[kViewportZoom] = static_cast<uint16_t>(wide);
    g_fApplied = static_cast<float>(zoom) / static_cast<float>(wide);
    game::Ref<int32_t>(kPixelAspectX) = static_cast<int32_t>(std::lround(4096.0f / g_fApplied));
    g_origRenderSetup(a, viewport, c);
    viewport[kViewportZoom] = zoom;
    game::Ref<int32_t>(kPixelAspectX) = 0x1000;
    if (S.log && std::fabs(aspect - g_loggedAspect) > 0.001f) {
        g_loggedAspect = aspect;
        LOG("Display: %dx%d, aspect %.3f -> horizontal factor %.3f (zoom %u -> %ld)", game::Ref<int32_t>(kDxResX),
            game::Ref<int32_t>(kDxResY), aspect, g_fApplied, zoom, wide);
    }
}

void* __fastcall Hook_D3DMatrix(void* self, void* edx, float m00, float m01, float m02, float m03, float m10,
                                float m11, float m12, float m13, float m20, float m21, float m22, float m23,
                                float m30, float m31, float m32, float m33) {
    // In the front end g_fApplied is 1: the 3D keeps the 4:3 shape and widemenu squeezes it into 4:3.
    if (S.widescreen && reinterpret_cast<uintptr_t>(_ReturnAddress()) == kProjectionCallRet) {
        const float aspect = DisplayAspect();
        // m20/m21 are the viewport centre (x + w/2, y + h/2); the game's viewport starts at 0,0.
        const float w = 2.0f * m20, h = 2.0f * m21;
        if (aspect > 0.0f && w > 0.0f && h > 0.0f && g_fApplied > 0.0f) {
            // The game set m00 = m11 from the widened zoom; undo that to get its normal scale.
            const float s = m00 / g_fApplied;
            m11 = s * (h / w) * (4.0f / 3.0f);
            m00 = s * g_fApplied;
        }
    }
    return g_origMatrix(self, edx, m00, m01, m02, m03, m10, m11, m12, m13, m20, m21, m22, m23, m30, m31, m32, m33);
}

int __cdecl Hook_DxInit(void* hwnd, void* hinst, int flags) {
    const int w = game::Ref<int32_t>(kSavedResX), h = game::Ref<int32_t>(kSavedResY);
    if (w >= 512 && h >= 384 && w <= 16384 && h <= 16384 &&
        (w != game::Ref<int32_t>(kDxResX) || h != game::Ref<int32_t>(kDxResY))) {
        game::Ref<int32_t>(kDxResX) = w;
        game::Ref<int32_t>(kDxResY) = h;
        game::Ref<int32_t>(kGameResX) = w;
        game::Ref<int32_t>(kGameResY) = h;
        if (S.log) LOG("Display: front end starts at the saved resolution %dx%d", w, h);
    }
    return g_origDxInit(hwnd, hinst, flags);
}

bool HookOne(uintptr_t addr, const uint8_t* prologue, size_t len, void* detour, void** orig, const char* name) {
    if (!game::CheckBytes(addr, prologue, len)) {
        LOG("Display: %s prologue mismatch at 0x%08X; not hooking", name, static_cast<unsigned>(addr));
        return false;
    }
    auto target = reinterpret_cast<LPVOID>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("Display: hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace

bool Install(const std::string& iniPath) {
    LoadSettings(iniPath);
    LOG("Display: extra resolutions %s (min width %d), widescreen FOV %s, aspect %s", S.extraResolutions ? "on" : "off",
        S.minWidth, S.widescreen ? "on" : "off", S.aspect > 0 ? "forced" : "auto");
    bool ok = true;
    if (S.extraResolutions)
        ok &= HookOne(kEnumModesCB, kEnumModesPrologue, sizeof(kEnumModesPrologue),
                      reinterpret_cast<void*>(&Hook_EnumModes), reinterpret_cast<void**>(&g_origEnum),
                      "enumerateModesCB");
    if (S.widescreen) {
        ok &= HookOne(kRenderSetup, kRenderSetupPrologue, sizeof(kRenderSetupPrologue),
                      reinterpret_cast<void*>(&Hook_RenderSetup), reinterpret_cast<void**>(&g_origRenderSetup),
                      "M3d_RenderSetup");
        ok &= HookOne(kD3DMatrix, kD3DMatrixPrologue, sizeof(kD3DMatrixPrologue),
                      reinterpret_cast<void*>(&Hook_D3DMatrix), reinterpret_cast<void**>(&g_origMatrix),
                      "D3D projection matrix");
    }
    if (S.menuResolution)
        ok &= HookOne(kDxInit, kDxInitPrologue, sizeof(kDxInitPrologue), reinterpret_cast<void*>(&Hook_DxInit),
                      reinterpret_cast<void**>(&g_origDxInit), "DXINIT_Init");
    if (S.log || S.menuResolution) {
        ok &= HookOne(kSetDisplayOptions, kSetDisplayOptionsPrologue, sizeof(kSetDisplayOptionsPrologue),
                      reinterpret_cast<void*>(&Hook_SetDisplayOptions),
                      reinterpret_cast<void**>(&g_origSetDisplayOptions), "DXINIT_SetDisplayOptions");
    }
    ok &= HookOne(kNextMode, kNextModePrologue, sizeof(kNextModePrologue), reinterpret_cast<void*>(&Hook_NextMode),
                  reinterpret_cast<void**>(&g_origNextMode), "display options next screen size");
    ok &= widemenu::Install(iniPath);
    return ok;
}

void Uninstall() { widemenu::Uninstall(); }

}  // namespace display
