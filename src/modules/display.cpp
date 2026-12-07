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

const uint8_t kEnumModesPrologue[] = {0x53, 0x8B, 0x5C, 0x24, 0x0C, 0x55, 0x56, 0x57};
const uint8_t kRenderSetupPrologue[] = {0xA1, 0xA4, 0xCF, 0x65, 0x00, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00};
const uint8_t kD3DMatrixPrologue[] = {0x8B, 0x54, 0x24, 0x08, 0x8B, 0xC1, 0x8B, 0x4C, 0x24, 0x04};

constexpr int kMaxModes = 64;
constexpr size_t kOffSurfaces = 4;
constexpr size_t kOffFlags = 0x1F04;

struct Settings {
    bool extraResolutions = true;
    bool widescreen = true;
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
    if (!S.widescreen || aspect <= 0.0f || !viewport || std::fabs(aspect - 4.0f / 3.0f) < 0.01f) {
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
    return ok;
}

void Uninstall() {}

}  // namespace display
