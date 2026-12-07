// Widescreen pre-game menu (part of the Display module).
//
// The shell (Shell_DoShell 0x4A1A80, the whole front-end loop) lays everything out in a 512x240
// virtual space that PCPanel/PCGfx scale to the full screen, so on a wide mode all text and pictures
// are stretched. Every 2D/3D primitive ends in DXPOLY_DrawPoly (0x503100) as pre-transformed vertices
// (FVF 0x144: x, y, z, rhw, diffuse, u, v), so while the shell runs we move each vertex into a centred
// 4:3 area. The shell's own background (Shell_DrawBackground 0x48DA90, texture "menubg") is drawn
// full width instead, or replaced by a widescreen picture from a BMP file drawn behind everything
// right after DXPOLY_BeginScene (0x5027B0) clears the frame. Menu boxes and title bars that run to the
// screen edge in 4:3 are widened in their draw functions, so they still reach it. Mouse hit tests stay in the game's own
// space; the cursor is drawn through the same remap, so it lines up with the menu.

#include <windows.h>
#include <ddraw.h>
#include <d3d.h>
#include <intrin.h>

#include <MinHook.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace widemenu {
namespace {

constexpr uintptr_t kShellDoShell = 0x004A1A80;     // void __cdecl Shell_DoShell(const u32*, u32*)
constexpr uintptr_t kDrawPoly = 0x00503100;         // void __cdecl DXPOLY_DrawPoly(Poly*, int, int, float)
constexpr uintptr_t kBeginScene = 0x005027B0;       // void __cdecl DXPOLY_BeginScene(void)
constexpr uintptr_t kDrawBackground = 0x0048DA90;   // void __cdecl Shell_DrawBackground(void)
constexpr uintptr_t kDrawHighlight = 0x0047A590;  // void __cdecl PShell_DrawHighlight(x, y, w, h)
constexpr uintptr_t kDrawMenuBox = 0x0047A700;    // void __cdecl PShell_DrawMenuBox(x, y, w, h, fill, style, a7, a8)
constexpr uintptr_t kSetTexture = 0x00502F30;       // void __cdecl DXPOLY_SetTexture(IDirectDrawSurface7*)
constexpr uintptr_t kSetBlendMode = 0x00502D60;     // void __cdecl DXPOLY_SetBlendMode(u32)
constexpr uintptr_t kDevice = 0x006B791C;           // IDirect3DDevice7*
constexpr uintptr_t kSoftwareRenderer = 0x006B78F8; // non-zero: software rasteriser (no D3D)
constexpr uintptr_t kInScene = 0x006BBAA4;          // u8, set by DXPOLY_BeginScene
constexpr uintptr_t kDxResX = 0x006B78E4;
constexpr uintptr_t kDxResY = 0x006B78E8;

const uint8_t kDoShellPrologue[] = {0x83, 0xEC, 0x0C, 0x8B, 0x44, 0x24, 0x10, 0x53, 0x55, 0x56};
const uint8_t kDrawPolyPrologue[] = {0xA0, 0xA4, 0xBA, 0x6B, 0x00, 0x83, 0xEC, 0x1C, 0x84, 0xC0};
const uint8_t kBeginScenePrologue[] = {0xA0, 0xA4, 0xBA, 0x6B, 0x00, 0x81, 0xEC, 0x8C, 0x00, 0x00, 0x00};
const uint8_t kDrawBackgroundPrologue[] = {0xA1, 0x80, 0x77, 0x6A, 0x00, 0x85, 0xC0, 0x75, 0x12};
const uint8_t kDrawHighlightPrologue[] = {0x53, 0x55, 0x56, 0x57, 0x68, 0x6E, 0x5F, 0x0B, 0xE9};
const uint8_t kDrawMenuBoxPrologue[] = {0x51, 0x33, 0xC0, 0x55, 0x66, 0xA1, 0xA6, 0xD5, 0x60, 0x00};

// {15E65EC0-3B9C-11D2-B92F-00609797EA5B}
const GUID kIID_IDirectDraw7 = {0x15e65ec0, 0x3b9c, 0x11d2, {0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b}};

struct Vertex {
    float x, y, z, rhw;
    DWORD color;
    float u, v;
};
struct Poly {
    void* next;
    IDirectDrawSurface7* texture;
    uint16_t blend, flags;
    int32_t count;
    Vertex v[1];
};

struct Settings {
    bool layout = true;
    std::string background;  // full path, empty = keep the game's background (full width)
    bool log = true;
} S;

using VoidFn = void(__cdecl*)();
using DoShellFn = void(__cdecl*)(const uint32_t*, uint32_t*);
using DrawPolyFn = void(__cdecl*)(Poly*, int, int, float);
using SetTextureFn = void(__cdecl*)(IDirectDrawSurface7*);
using SetBlendFn = void(__cdecl*)(uint32_t);
DoShellFn g_origDoShell = nullptr;
DrawPolyFn g_origDrawPoly = nullptr;
VoidFn g_origBeginScene = nullptr;
VoidFn g_origDrawBackground = nullptr;
using HighlightFn = void(__cdecl*)(int, int, int, int);
using MenuBoxFn = void(__cdecl*)(int, int, int, int, int, int, int, int);
HighlightFn g_origDrawHighlight = nullptr;
MenuBoxFn g_origDrawMenuBox = nullptr;

volatile LONG g_inShell = 0;
bool g_inBackground = false;

// Background picture (loaded once from the BMP), and its texture on the current device.
int g_imgW = 0, g_imgH = 0;
std::vector<uint32_t> g_img;  // 0x00RRGGBB, top-down
IDirectDrawSurface7* g_tex = nullptr;
IDirect3DDevice7* g_texDevice = nullptr;
int g_texW = 0, g_texH = 0;
bool g_texFailed = false;
bool g_loggedRemap = false;

bool LoadBmp(const std::string& path) {
    HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        LOG("WideMenu: background %s not found; using the game's background", path.c_str());
        return false;
    }
    std::vector<uint8_t> data(GetFileSize(f, nullptr));
    DWORD got = 0;
    ReadFile(f, data.data(), static_cast<DWORD>(data.size()), &got, nullptr);
    CloseHandle(f);
    if (got < 54 || data[0] != 'B' || data[1] != 'M') return false;
    auto rd32 = [&](size_t o) { return *reinterpret_cast<const int32_t*>(&data[o]); };
    const int32_t off = rd32(10), w = rd32(18), hRaw = rd32(22);
    const uint16_t bpp = *reinterpret_cast<const uint16_t*>(&data[28]);
    const int32_t h = hRaw < 0 ? -hRaw : hRaw;
    if ((bpp != 24 && bpp != 32) || w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        LOG("WideMenu: %s: unsupported BMP (%dx%d, %u bpp); needs 24 or 32 bpp", path.c_str(), w, h, bpp);
        return false;
    }
    const size_t stride = ((static_cast<size_t>(w) * bpp / 8) + 3) & ~size_t(3);
    if (off + stride * h > data.size()) return false;
    g_img.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = &data[off + stride * (hRaw < 0 ? y : h - 1 - y)];
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = row + x * (bpp / 8);
            g_img[static_cast<size_t>(y) * w + x] = (p[2] << 16) | (p[1] << 8) | p[0];
        }
    }
    g_imgW = w;
    g_imgH = h;
    LOG("WideMenu: loaded background %s (%dx%d)", path.c_str(), w, h);
    return true;
}

void ReleaseTexture() {
    if (g_tex) g_tex->Release();
    g_tex = nullptr;
    g_texDevice = nullptr;
}

// Bilinear sample of the loaded picture at (fx, fy) in pixels.
uint32_t Sample(float fx, float fy) {
    fx = fx < 0 ? 0 : (fx > g_imgW - 1 ? static_cast<float>(g_imgW - 1) : fx);
    fy = fy < 0 ? 0 : (fy > g_imgH - 1 ? static_cast<float>(g_imgH - 1) : fy);
    const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
    const int x1 = x0 + 1 < g_imgW ? x0 + 1 : x0, y1 = y0 + 1 < g_imgH ? y0 + 1 : y0;
    const float ax = fx - x0, ay = fy - y0;
    const uint32_t c00 = g_img[y0 * g_imgW + x0], c10 = g_img[y0 * g_imgW + x1];
    const uint32_t c01 = g_img[y1 * g_imgW + x0], c11 = g_img[y1 * g_imgW + x1];
    uint32_t out = 0xFF000000;
    for (int sh = 0; sh < 24; sh += 8) {
        const float a = ((c00 >> sh) & 0xFF) * (1 - ax) + ((c10 >> sh) & 0xFF) * ax;
        const float b = ((c01 >> sh) & 0xFF) * (1 - ax) + ((c11 >> sh) & 0xFF) * ax;
        out |= static_cast<uint32_t>(a * (1 - ay) + b * ay + 0.5f) << sh;
    }
    return out;
}

bool EnsureTexture(IDirect3DDevice7* dev) {
    if (g_img.empty() || g_texFailed || !dev) return false;
    if (g_tex && g_texDevice == dev) {
        if (g_tex->IsLost() == DDERR_SURFACELOST) ReleaseTexture();
        else return true;
    }
    ReleaseTexture();

    IDirect3D7* d3d = nullptr;
    IDirectDraw7* dd = nullptr;
    if (FAILED(dev->GetDirect3D(&d3d)) || !d3d) return false;
    const HRESULT qi = d3d->QueryInterface(kIID_IDirectDraw7, reinterpret_cast<void**>(&dd));
    d3d->Release();
    if (FAILED(qi) || !dd) return false;

    D3DDEVICEDESC7 caps{};
    dev->GetCaps(&caps);
    int maxW = caps.dwMaxTextureWidth ? static_cast<int>(caps.dwMaxTextureWidth) : 2048;
    int maxH = caps.dwMaxTextureHeight ? static_cast<int>(caps.dwMaxTextureHeight) : 2048;
    if (maxW > 4096) maxW = 4096;
    if (maxH > 4096) maxH = 4096;
    g_texW = 1;
    while (g_texW < g_imgW && g_texW < maxW) g_texW <<= 1;
    g_texH = 1;
    while (g_texH < g_imgH && g_texH < maxH) g_texH <<= 1;

    DDSURFACEDESC2 sd{};
    sd.dwSize = sizeof(sd);
    sd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    sd.dwWidth = g_texW;
    sd.dwHeight = g_texH;
    sd.ddsCaps.dwCaps = DDSCAPS_TEXTURE;
    sd.ddsCaps.dwCaps2 = DDSCAPS2_TEXTUREMANAGE;
    sd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    sd.ddpfPixelFormat.dwFlags = DDPF_RGB;
    sd.ddpfPixelFormat.dwRGBBitCount = 32;
    sd.ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    sd.ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    sd.ddpfPixelFormat.dwBBitMask = 0x000000FF;
    HRESULT hr = dd->CreateSurface(&sd, &g_tex, nullptr);
    dd->Release();
    if (FAILED(hr) || !g_tex) {
        LOG("WideMenu: could not create a %dx%d background texture (0x%08lX); using the game's background",
            g_texW, g_texH, hr);
        g_tex = nullptr;
        g_texFailed = true;
        return false;
    }
    DDSURFACEDESC2 ld{};
    ld.dwSize = sizeof(ld);
    if (FAILED(g_tex->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
        ReleaseTexture();
        g_texFailed = true;
        return false;
    }
    const float sx = static_cast<float>(g_imgW) / g_texW, sy = static_cast<float>(g_imgH) / g_texH;
    for (int y = 0; y < g_texH; ++y) {
        auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + ld.lPitch * y);
        for (int x = 0; x < g_texW; ++x) row[x] = Sample((x + 0.5f) * sx - 0.5f, (y + 0.5f) * sy - 0.5f);
    }
    g_tex->Unlock(nullptr);
    g_texDevice = dev;
    if (S.log) LOG("WideMenu: background texture %dx%d created", g_texW, g_texH);
    return true;
}

// 4:3 area in the middle of the screen: x' = ox + x * k.
bool Layout(float& k, float& ox) {
    const int w = game::Ref<int32_t>(kDxResX), h = game::Ref<int32_t>(kDxResY);
    if (w <= 0 || h <= 0) return false;
    const float area = h * 4.0f / 3.0f;
    if (area >= w - 1.0f) return false;  // 4:3 or narrower: nothing to do
    k = area / w;
    ox = (w - area) * 0.5f;
    return true;
}

// Save a texture the game uses as a 24-bit BMP (to make matching widescreen art). Once per texture.
std::string g_dumpDir;
IDirectDrawSurface7* g_dumped[8] = {};
void DumpTexture(IDirectDrawSurface7* t) {
    if (!t || g_dumpDir.empty()) return;
    int slot = -1;
    for (int i = 0; i < 8; ++i) {
        if (g_dumped[i] == t) return;
        if (!g_dumped[i] && slot < 0) slot = i;
    }
    if (slot < 0) return;
    g_dumped[slot] = t;
    DDSURFACEDESC2 d{};
    d.dwSize = sizeof(d);
    if (FAILED(t->Lock(nullptr, &d, DDLOCK_WAIT | DDLOCK_READONLY, nullptr))) {
        LOG("WideMenu: could not lock background texture %d for dumping", slot);
        return;
    }
    const int w = d.dwWidth, h = d.dwHeight, bpp = d.ddpfPixelFormat.dwRGBBitCount;
    const DWORD rm = d.ddpfPixelFormat.dwRBitMask, gm = d.ddpfPixelFormat.dwGBitMask, bm = d.ddpfPixelFormat.dwBBitMask;
    auto chan = [](DWORD v, DWORD m) -> uint8_t {
        if (!m) return 0;
        unsigned long sh = 0;
        _BitScanForward(&sh, m);
        const DWORD maxv = m >> sh;
        return static_cast<uint8_t>(((v & m) >> sh) * 255 / maxv);
    };
    const size_t stride = (static_cast<size_t>(w) * 3 + 3) & ~size_t(3);
    std::vector<uint8_t> out(54 + stride * h);
    auto w32 = [&](size_t o, uint32_t v) { std::memcpy(&out[o], &v, 4); };
    out[0] = 'B'; out[1] = 'M';
    w32(2, static_cast<uint32_t>(out.size())); w32(10, 54); w32(14, 40); w32(18, w); w32(22, h);
    out[26] = 1; out[28] = 24; w32(34, static_cast<uint32_t>(stride * h));
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(d.lpSurface) + d.lPitch * y;
        uint8_t* o = &out[54 + stride * (h - 1 - y)];
        for (int x = 0; x < w; ++x) {
            DWORD v = 0;
            if (bpp == 16) v = reinterpret_cast<const uint16_t*>(row)[x];
            else if (bpp == 32) v = reinterpret_cast<const uint32_t*>(row)[x];
            o[x * 3 + 0] = chan(v, bm); o[x * 3 + 1] = chan(v, gm); o[x * 3 + 2] = chan(v, rm);
        }
    }
    t->Unlock(nullptr);
    char name[MAX_PATH];
    wsprintfA(name, "%smenubg_dump_%d.bmp", g_dumpDir.c_str(), slot);
    HANDLE f = CreateFileA(name, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD put;
        WriteFile(f, out.data(), static_cast<DWORD>(out.size()), &put, nullptr);
        CloseHandle(f);
        LOG("WideMenu: dumped background texture %dx%d (%d bpp, R %08lX G %08lX B %08lX) to %s", w, h, bpp, rm, gm, bm, name);
    }
}

void ResetClasses();

void __cdecl Hook_DoShell(const uint32_t* a, uint32_t* b) {
    InterlockedIncrement(&g_inShell);
    ResetClasses();
    if (S.log) LOG("WideMenu: entering the front end");
    g_origDoShell(a, b);
    InterlockedDecrement(&g_inShell);
    if (S.log) LOG("WideMenu: leaving the front end");
}

void __cdecl Hook_DrawBackground() {
    g_inBackground = true;
    g_origDrawBackground();
    g_inBackground = false;
}

// How far past the 512-wide virtual screen the real screen edge lies, in virtual units, once the
// 4:3 area is centred (0 when there is nothing to do).
int EdgeExtension() {
    float k, ox;
    if (!g_inShell || !Layout(k, ox)) return 0;
    const float w = static_cast<float>(game::Ref<int32_t>(kDxResX));
    return static_cast<int>(std::ceil(ox * 512.0f / (k * w))) + 1;
}

// Title bar highlight (Shell_DrawTitleBar): a strip from x to x + w (w may be negative). In 4:3 it runs
// in from the screen edge; widen it so it still does.
void __cdecl Hook_DrawHighlight(int x, int y, int w, int h) {
    if (const int e = EdgeExtension()) {
        int lo = w >= 0 ? x : x + w, hi = w >= 0 ? x + w : x;
        if (lo <= 0) lo -= e;
        if (hi >= 512) hi += e;
        if (w >= 0) { x = lo; w = hi - lo; } else { x = hi; w = lo - hi; }
    }
    g_origDrawHighlight(x, y, w, h);
}

// Menu box (the band behind option lists): end caps at x - 14 (or x - 6) and x + w + 4. A box whose caps
// touch the screen edges in 4:3 gets a longer middle so the caps sit at the real screen edges.
void __cdecl Hook_DrawMenuBox(int x, int y, int w, int h, int fill, int style, int a7, int a8) {
    if (const int e = EdgeExtension()) {
        const int left = x - (style ? 14 : 6), right = x + w + 6;
        if (left <= 2) { x -= e; w += e; }
        if (right >= 510) w += e;
    }
    g_origDrawMenuBox(x, y, w, h, fill, style, a7, a8);
}

// --------------------------------------------------------------------------------------------
// Full-screen pictures. The shell draws its spider-emblem background as a full-screen textured
// quad (512x512 via Shell_DrawBackground, or 512x256 on other screens); the title screen, comic
// gallery and level covers are full-screen pictures too. They are told apart by comparing an 8x6
// colour grid of the texture (normalised by its mean) with the menu background's.
const uint8_t kBgGrid[48][3] = {
    {16,6,62}, {21,8,64}, {27,10,61}, {28,10,56}, {27,10,59}, {28,10,58}, {20,8,67}, {16,6,62},
    {22,10,73}, {27,10,57}, {36,8,23}, {45,26,77}, {46,24,70}, {36,8,25}, {25,10,63}, {22,10,74},
    {18,7,64}, {34,8,32}, {40,12,29}, {46,41,131}, {47,42,132}, {41,11,25}, {33,8,38}, {18,7,64},
    {20,9,70}, {31,9,44}, {40,11,26}, {46,41,131}, {49,42,131}, {41,10,23}, {29,10,51}, {20,9,70},
    {20,9,69}, {26,9,55}, {36,8,25}, {46,21,56}, {48,21,53}, {35,8,27}, {25,9,60}, {20,9,70},
    {16,6,62}, {22,10,74}, {28,9,54}, {25,11,70}, {24,11,71}, {28,9,53}, {22,10,74}, {16,6,62}};

struct TexClass { IDirectDrawSurface7* tex; bool background; };
std::vector<TexClass> g_classes;
void ResetClasses() { g_classes.clear(); }

uint8_t Chan(DWORD v, DWORD m) {
    if (!m) return 0;
    unsigned long sh = 0;
    _BitScanForward(&sh, m);
    return static_cast<uint8_t>(((v & m) >> sh) * 255 / (m >> sh));
}

// Returns 1 = menu background, 0 = other picture.
bool IsMenuBackground(const Poly* p) {
    for (const auto& c : g_classes)
        if (c.tex == p->texture) return c.background;
    float u0 = p->v[0].u, u1 = u0, v0 = p->v[0].v, v1 = v0;
    for (int i = 1; i < p->count; ++i) {
        u0 = p->v[i].u < u0 ? p->v[i].u : u0; u1 = p->v[i].u > u1 ? p->v[i].u : u1;
        v0 = p->v[i].v < v0 ? p->v[i].v : v0; v1 = p->v[i].v > v1 ? p->v[i].v : v1;
    }
    bool bg = false;
    float score = -1.0f;
    DDSURFACEDESC2 d{};
    d.dwSize = sizeof(d);
    if (SUCCEEDED(p->texture->Lock(nullptr, &d, DDLOCK_WAIT | DDLOCK_READONLY, nullptr))) {
        const int w = d.dwWidth, h = d.dwHeight, bpp = d.ddpfPixelFormat.dwRGBBitCount;
        const DWORD rm = d.ddpfPixelFormat.dwRBitMask, gm = d.ddpfPixelFormat.dwGBitMask, bm = d.ddpfPixelFormat.dwBBitMask;
        float grid[48][3] = {};
        for (int cy = 0; cy < 6; ++cy)
            for (int cx = 0; cx < 8; ++cx)
                for (int sy = 0; sy < 6; ++sy)
                    for (int sx = 0; sx < 6; ++sx) {
                        const float u = u0 + (cx + (sx + 0.5f) / 6) / 8 * (u1 - u0);
                        const float v = v0 + (cy + (sy + 0.5f) / 6) / 6 * (v1 - v0);
                        int tx = static_cast<int>(u * w), ty = static_cast<int>(v * h);
                        tx = tx < 0 ? 0 : (tx >= w ? w - 1 : tx);
                        ty = ty < 0 ? 0 : (ty >= h ? h - 1 : ty);
                        const uint8_t* row = static_cast<const uint8_t*>(d.lpSurface) + d.lPitch * ty;
                        const DWORD px = bpp == 16 ? reinterpret_cast<const uint16_t*>(row)[tx]
                                                   : (bpp == 32 ? reinterpret_cast<const uint32_t*>(row)[tx] : 0);
                        grid[cy * 8 + cx][0] += Chan(px, rm) / 36.0f;
                        grid[cy * 8 + cx][1] += Chan(px, gm) / 36.0f;
                        grid[cy * 8 + cx][2] += Chan(px, bm) / 36.0f;
                    }
        p->texture->Unlock(nullptr);
        float meanA[3] = {}, meanB[3] = {};
        for (int i = 0; i < 48; ++i)
            for (int c = 0; c < 3; ++c) { meanA[c] += grid[i][c] / 48; meanB[c] += kBgGrid[i][c] / 48.0f; }
        float sum = 0;
        for (int i = 0; i < 48; ++i)
            for (int c = 0; c < 3; ++c)
                sum += std::fabs(grid[i][c] / (meanA[c] + 1) - kBgGrid[i][c] / (meanB[c] + 1));
        score = sum / 144;
        bg = score < 0.30f;
    }
    if (g_classes.size() > 64) g_classes.clear();
    g_classes.push_back({p->texture, bg});
    if (S.log) {
        DDSURFACEDESC2 sd{};
        sd.dwSize = sizeof(sd);
        p->texture->GetSurfaceDesc(&sd);
        LOG("WideMenu: full-screen picture %lux%lu (uv %.2f..%.2f, %.2f..%.2f): difference %.2f -> %s", sd.dwWidth,
            sd.dwHeight, u0, u1, v0, v1, score, bg ? "menu background" : "picture, centred");
    }
    return bg;
}

// Copies of polys we add (dimmed fills behind centred pictures); live until DXPOLY_EndScene.
constexpr int kExtraPolys = 32;
alignas(16) uint8_t g_extra[kExtraPolys][0x200];
int g_extraUsed = 0;

void __cdecl Hook_DrawPoly(Poly* p, int slot, int a, float z) {
    float k, ox;
    if (!p || p->count <= 0 || p->count > 16 || (!g_inShell && !g_inBackground) || !Layout(k, ox)) {
        g_origDrawPoly(p, slot, a, z);
        return;
    }
    const float w = static_cast<float>(game::Ref<int32_t>(kDxResX));
    const float h = static_cast<float>(game::Ref<int32_t>(kDxResY));
    float minX = p->v[0].x, maxX = minX, minY = p->v[0].y, maxY = minY;
    for (int i = 1; i < p->count; ++i) {
        minX = p->v[i].x < minX ? p->v[i].x : minX; maxX = p->v[i].x > maxX ? p->v[i].x : maxX;
        minY = p->v[i].y < minY ? p->v[i].y : minY; maxY = p->v[i].y > maxY ? p->v[i].y : maxY;
    }
    const bool fullScreen = minX <= 0.5f && maxX >= w - 0.5f && minY <= 0.5f && maxY >= h - 0.5f;

    if (fullScreen && !p->texture) {  // fades and flashes cover the whole screen
        g_origDrawPoly(p, slot, a, z);
        return;
    }
    if (fullScreen && (g_inBackground || IsMenuBackground(p))) {
        if (g_inBackground) DumpTexture(p->texture);
        if (g_tex) return;  // replaced by the widescreen picture drawn behind everything
        g_origDrawPoly(p, slot, a, z);  // the game's own background, full width
        return;
    }
    if (fullScreen) {
        // A picture (title screen, comic page, level cover): centred in 4:3 with a dimmed full-width
        // copy behind it filling the sides.
        Poly* copy = nullptr;
        const size_t size = 0x10 + sizeof(Vertex) * p->count;
        if (g_extraUsed < kExtraPolys && size <= sizeof(g_extra[0])) {
            copy = reinterpret_cast<Poly*>(g_extra[g_extraUsed++]);
            std::memcpy(copy, p, size);
            for (int i = 0; i < copy->count; ++i) {
                const DWORD c = copy->v[i].color;
                copy->v[i].color = (c & 0xFF000000) | ((((c >> 16) & 0xFF) * 2 / 5) << 16) |
                                   ((((c >> 8) & 0xFF) * 2 / 5) << 8) | ((c & 0xFF) * 2 / 5);
                copy->v[i].z = copy->v[i].z < 0.9998f ? copy->v[i].z + 0.0001f : copy->v[i].z;
            }
        }
        for (int i = 0; i < p->count; ++i) p->v[i].x = ox + p->v[i].x * k;
        // Immediate polys are drawn in call order; queued ones last-in first within a bucket.
        const bool immediate = slot < 0 && game::Ref<uint8_t>(0x006BBAA5) && p->blend == 0;
        if (copy && immediate) g_origDrawPoly(copy, slot, a, z);
        g_origDrawPoly(p, slot, a, z);
        if (copy && !immediate) g_origDrawPoly(copy, slot, a, z);
        return;
    }
    // Everything else into the centred 4:3 area. Boxes and title bars that reach the screen edge in 4:3
    // were already widened in virtual space (Hook_DrawMenuBox / Hook_DrawHighlight), so they reach it here.
    for (int i = 0; i < p->count; ++i) p->v[i].x = ox + p->v[i].x * k;
    if (S.log && !g_loggedRemap) {
        g_loggedRemap = true;
        LOG("WideMenu: menu drawn in a centred 4:3 area (x * %.3f + %.0f)", k, ox);
    }
    g_origDrawPoly(p, slot, a, z);
}

void __cdecl Hook_BeginScene() {
    g_origBeginScene();
    g_extraUsed = 0;
    if (g_img.empty() || !g_inShell || game::Ref<int32_t>(kSoftwareRenderer) != 0 || !game::Ref<uint8_t>(kInScene))
        return;
    auto* dev = game::Ref<IDirect3DDevice7*>(kDevice);
    if (!EnsureTexture(dev)) return;
    const float w = static_cast<float>(game::Ref<int32_t>(kDxResX));
    const float h = static_cast<float>(game::Ref<int32_t>(kDxResY));
    // Fill the screen keeping the picture's aspect (crop the overflow evenly).
    const float imgA = static_cast<float>(g_imgW) / g_imgH, scrA = w / h;
    // The whole picture is resampled into the texture, so it spans the full 0..1 range.
    float u0 = 0, u1 = 1, v0 = 0, v1 = 1;
    if (imgA > scrA) {
        const float keep = scrA / imgA, c = (1 - keep) * 0.5f * u1;
        u0 = c;
        u1 -= c;
    } else if (imgA < scrA) {
        const float keep = imgA / scrA, c = (1 - keep) * 0.5f * v1;
        v0 = c;
        v1 -= c;
    }
    reinterpret_cast<SetBlendFn>(kSetBlendMode)(0);
    reinterpret_cast<SetTextureFn>(kSetTexture)(g_tex);
    // Same brightness as the game's 2D art: PCPanel colour 128 through the brightness table (0xAC07BC).
    const DWORD lv = game::Ref<uint8_t>(0x00AC07BC + 0x80);
    const DWORD col = 0xFF000000 | (lv << 16) | (lv << 8) | lv;
    const float zf = 0.9999f;
    Vertex q[4] = {{-0.5f, -0.5f, zf, 1.0f, col, u0, v0},
                   {w - 0.5f, -0.5f, zf, 1.0f, col, u1, v0},
                   {w - 0.5f, h - 0.5f, zf, 1.0f, col, u1, v1},
                   {-0.5f, h - 0.5f, zf, 1.0f, col, u0, v1}};
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1, q, 4, 0);
}

bool HookOne(uintptr_t addr, const uint8_t* prologue, size_t len, void* detour, void** orig, const char* name) {
    if (!game::CheckBytes(addr, prologue, len)) {
        LOG("WideMenu: %s prologue does not match; not hooking.", name);
        return false;
    }
    auto* target = reinterpret_cast<void*>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("WideMenu: hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace

bool InShell() { return g_inShell != 0; }

bool Install(const std::string& iniPath) {
    const char* ini = iniPath.c_str();
    char buf[MAX_PATH];
    S.layout = GetPrivateProfileIntA("Display", "MenuLayout43", 1, ini) != 0;
    GetPrivateProfileStringA("Display", "MenuBackground", "SpideyMod\\menu_bg.bmp", buf, sizeof(buf), ini);
    S.background = buf;
    S.log = GetPrivateProfileIntA("Display", "Log", 1, ini) != 0;
    if (GetPrivateProfileIntA("Display", "DumpMenuBackground", 0, ini)) {
        const size_t slash = iniPath.find_last_of("\\/");
        g_dumpDir = (slash == std::string::npos ? std::string() : iniPath.substr(0, slash + 1)) + "SpideyMod\\";
        CreateDirectoryA(g_dumpDir.c_str(), nullptr);
    }
    if (!S.layout) return true;
    if (!S.background.empty() && S.background.find(':') == std::string::npos) {
        const size_t slash = iniPath.find_last_of("\\/");
        S.background = (slash == std::string::npos ? std::string() : iniPath.substr(0, slash + 1)) + S.background;
    }
    if (!S.background.empty()) LoadBmp(S.background);

    bool ok = true;
    ok &= HookOne(kShellDoShell, kDoShellPrologue, sizeof(kDoShellPrologue), reinterpret_cast<void*>(&Hook_DoShell),
                  reinterpret_cast<void**>(&g_origDoShell), "Shell_DoShell");
    ok &= HookOne(kDrawPoly, kDrawPolyPrologue, sizeof(kDrawPolyPrologue), reinterpret_cast<void*>(&Hook_DrawPoly),
                  reinterpret_cast<void**>(&g_origDrawPoly), "DXPOLY_DrawPoly");
    ok &= HookOne(kDrawBackground, kDrawBackgroundPrologue, sizeof(kDrawBackgroundPrologue),
                  reinterpret_cast<void*>(&Hook_DrawBackground), reinterpret_cast<void**>(&g_origDrawBackground),
                  "Shell_DrawBackground");
    ok &= HookOne(kDrawHighlight, kDrawHighlightPrologue, sizeof(kDrawHighlightPrologue),
                  reinterpret_cast<void*>(&Hook_DrawHighlight), reinterpret_cast<void**>(&g_origDrawHighlight),
                  "PShell_DrawHighlight");
    ok &= HookOne(kDrawMenuBox, kDrawMenuBoxPrologue, sizeof(kDrawMenuBoxPrologue),
                  reinterpret_cast<void*>(&Hook_DrawMenuBox), reinterpret_cast<void**>(&g_origDrawMenuBox),
                  "PShell_DrawMenuBox");
    ok &= HookOne(kBeginScene, kBeginScenePrologue, sizeof(kBeginScenePrologue),
                      reinterpret_cast<void*>(&Hook_BeginScene), reinterpret_cast<void**>(&g_origBeginScene),
                      "DXPOLY_BeginScene");
    LOG("WideMenu: 4:3 menu layout on, background %s", g_img.empty() ? "from the game (full width)" : "replaced");
    return ok;
}

void Uninstall() { ReleaseTexture(); }

}  // namespace widemenu
