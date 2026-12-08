// Controller picture screen. Options -> joystick configuration normally lists actions and lets you
// rebind DirectInput buttons. With an XInput or directly-read PlayStation pad the mapping comes from
// SpideyMod.ini instead, so this screen shows a drawing of that pad (Xbox or PlayStation layout)
// with a line from each button to what it does. Back (Esc, B / Circle) or confirm returns.
//
// The picture is drawn once per visit with GDI+ into a 1024x768 (4:3) ARGB image, uploaded as a
// texture and drawn in the centred 4:3 area each frame; the widescreen menu background (widemenu)
// is drawn behind it by the BeginScene hook as on every other menu.
//
// Frame loop: the same calls, in the same order, as the game's own menu screens (Shell_LoadGame
// 0x49F2F0), with our quad in place of the game's drawing.

#include <windows.h>
#include <ddraw.h>
#include <d3d.h>

#include <algorithm>
using std::max;
using std::min;
#include <gdiplus.h>

#include <MinHook.h>

#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "game.h"
#include "log.h"
#include "modules/module.h"

#pragma comment(lib, "gdiplus.lib")

namespace padscreen {
namespace {

// ---------------------------------------------------------------- game
constexpr uintptr_t kConfigScreen = 0x0050CE70;  // void __cdecl(char keyboard): keyboard / joystick config
const uint8_t kConfigScreenPrologue[] = {0x6A, 0xFF, 0x68, 0xA6, 0xAC, 0x53, 0x00, 0x64, 0xA1, 0x00, 0x00, 0x00, 0x00};

constexpr uintptr_t kFrameA = 0x00430880;      // per-frame setup calls, in the menus' order
constexpr uintptr_t kFrameB = 0x00430630;
constexpr uintptr_t kFrameC = 0x004553E0;
constexpr uintptr_t kBeginFrame = 0x00505E00;  // (1, -1): opens the scene (BeginScene), sets kInScene
constexpr uintptr_t kEndFrame = 0x00506160;    // (1): closes the scene (EndScene, present), clears kInScene
constexpr uintptr_t kPadUpdate = 0x00505720;
constexpr uintptr_t kAfterPad = 0x0048EA90;
constexpr uintptr_t kCheckTriggers = 0x0050C180;  // char __cdecl(u32 mask, int, int)
constexpr uintptr_t kPlaySound = 0x00471C50;      // (id, 0x2000, 0)
constexpr uintptr_t kVsync = 0x004E5D60;          // (frames)
constexpr uintptr_t kPresent = 0x00430680;
constexpr uintptr_t kPumpMessages = 0x00515480;  // Windows message pump
constexpr uintptr_t kSoundUpdate = 0x00479470;    // (&0x661100)
constexpr uintptr_t kSoundState = 0x00661100;
constexpr uintptr_t kInScene = 0x00AC08C4;        // u8, a scene is open (set by 0x505E00, cleared by 0x506160)
constexpr uintptr_t kQuit = 0x0054D38C;           // u32, set when the game is closing
constexpr uintptr_t kFrameCounter = 0x006B4CA0;
constexpr uintptr_t kBackPressed = 0x00661121;    // u8, cleared by menus on back
constexpr uintptr_t kSetTexture = 0x00502F30;
constexpr uintptr_t kSetBlendMode = 0x00502D60;   // 1 = alpha blend (SRCALPHA / INVSRCALPHA)
constexpr uintptr_t kDevice = 0x006B791C;
constexpr uintptr_t kSoftwareRenderer = 0x006B78F8;
constexpr uintptr_t kDxResX = 0x006B78E4;
constexpr uintptr_t kDxResY = 0x006B78E8;
// Shell 2D drawing, all in the 512x240 virtual space (queued, drawn at the end of the frame).
constexpr uintptr_t kDrawBackground = 0x0048DA90;  // Shell_DrawBackground: menubg, full screen
constexpr uintptr_t kTitleBar = 0x0048D9C0;     // Shell_DrawTitleBar(x, y, text, 1, 0, 0x96, -0x15, 0x1d)
constexpr uintptr_t kEase = 0x0047A570;         // int (current, target): the title's slide-in
constexpr uintptr_t kFontReset = 0x0047A370;    // menu font sp_fnt00.fnt, size 0x100
constexpr uintptr_t kTextSize = 0x00458620;     // (u16) text scale = size/0x200 (font +0x34 = size << 3)
constexpr uintptr_t kTextAlign = 0x00458610;    // (u8) 0 centre, 1 left, 2 right
constexpr uintptr_t kTextColour = 0x00458640;   // (r, g, b, 0); 0x80 = full
constexpr uintptr_t kTextShadow = 0x00458670;   // (r, g, b)
constexpr uintptr_t kTextWidth = 0x004586C0;    // int (const char*), virtual px
constexpr uintptr_t kDrawText = 0x00458700;     // (x, y, const char*, 0, 0x1000)
constexpr uintptr_t kMenuBox = 0x0047A700;      // PShell_DrawMenuBox(x, y, w, h, fill, style, 0, 0)
constexpr uint32_t kTrigSelect = 0x10010;
constexpr uint32_t kTrigBack = 0x20220;

using VoidFn = void(__cdecl*)();
using IntFn = void(__cdecl*)(int);
using Int2Fn = void(__cdecl*)(int, int);
using Int3Fn = void(__cdecl*)(int, int, int);
using TrigFn = char(__cdecl*)(uint32_t, int, int);
using PtrFn = void(__cdecl*)(void*);
using ConfigFn = void(__cdecl*)(char);
using TitleFn = void(__cdecl*)(int, int, const char*, int, int, int, int, int);
using SizeFn = void(__cdecl*)(int);
using EaseFn = int(__cdecl*)(int, int);
using AlignFn = void(__cdecl*)(int);
using ColourFn = void(__cdecl*)(int, int, int, int);
using ShadowFn = void(__cdecl*)(int, int, int);
using WidthFn = int(__cdecl*)(const char*);
using TextFn = int(__cdecl*)(int, int, const char*, int, int);
using BoxFn = void(__cdecl*)(int, int, int, int, int, int, int, int);
ConfigFn g_origConfig = nullptr;

template <typename F>
F Fn(uintptr_t a) {
    return reinterpret_cast<F>(a);
}

constexpr int kW = 1024, kH = 768;  // picture size (4:3)
constexpr int kTexW = 1024, kTexH = 1024;
const GUID kIID_IDirectDraw7 = {0x15e65ec0, 0x3b9c, 0x11d2, {0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b}};

bool g_enabled = true;
ULONG_PTR g_gdiplus = 0;

// ---------------------------------------------------------------- drawing
using namespace Gdiplus;

// How a callout line leaves its element.
enum class Route {
    Side,        // straight to the label column on the element's side
    SideLevel,   // level first (to clear buttons just below), then to the column
    Top,         // straight up to a label above the pad (centre buttons with others beside them)
};

struct Element {
    int id;
    float x, y;  // centre
    float r;     // the line starts this far out from the centre (0: on it)
    Route route = Route::Side;
    float topX = 0;  // Route::Top: x of the vertical part (0: the element's own x)
};

Color Rgb(BYTE r, BYTE g, BYTE b, BYTE a = 255) { return Color(a, r, g, b); }

// Palette taken from the game's menu art (menubg): deep indigo with scanlines, the spider emblem
// in dark maroon with a red rim, and the glowing violet ring of the centre oval.
namespace pal {
const Color Ring() { return Rgb(124, 92, 255); }       // violet ring / lines
const Color RingGlow() { return Rgb(124, 92, 255, 60); }
const Color Lilac() { return Rgb(186, 172, 255); }     // secondary text, line dots
const Color Ink() { return Rgb(10, 4, 28, 235); }      // text outline
const Color Body() { return Rgb(84, 18, 22); }         // emblem maroon
const Color BodyDark() { return Rgb(34, 6, 10); }
const Color Rim() { return Rgb(176, 32, 42); }         // emblem red rim
const Color RimGlow() { return Rgb(200, 30, 40, 55); }
const Color Part() { return Rgb(58, 12, 16); }
const Color PartLight() { return Rgb(96, 24, 30); }
const Color PartEdge() { return Rgb(146, 30, 38); }
const Color Hole() { return Rgb(26, 5, 8); }
}  // namespace pal

void RoundRect(GraphicsPath& p, float x, float y, float w, float h, float r) {
    r = std::min(r, std::min(w, h) / 2);
    p.AddArc(x, y, 2 * r, 2 * r, 180, 90);
    p.AddArc(x + w - 2 * r, y, 2 * r, 2 * r, 270, 90);
    p.AddArc(x + w - 2 * r, y + h - 2 * r, 2 * r, 2 * r, 0, 90);
    p.AddArc(x, y + h - 2 * r, 2 * r, 2 * r, 90, 90);
    p.CloseFigure();
}

void FillRound(Graphics& g, const Brush& b, const Pen* pen, float x, float y, float w, float h, float r) {
    GraphicsPath p;
    RoundRect(p, x, y, w, h, r);
    g.FillPath(&b, &p);
    if (pen) g.DrawPath(pen, &p);
}

void Circle(Graphics& g, const Brush& b, const Pen* pen, float x, float y, float r) {
    g.FillEllipse(&b, x - r, y - r, 2 * r, 2 * r);
    if (pen) g.DrawEllipse(pen, x - r, y - r, 2 * r, 2 * r);
}

// Outlined text: fill plus a dark stroke so it reads over any background.
void Text(Graphics& g, const std::wstring& s, float x, float y, float size, int style, StringAlignment align,
          const Color& fill) {
    FontFamily family(L"Segoe UI");
    FontFamily fallback(L"Arial");
    const FontFamily* fam = family.IsAvailable() ? &family : &fallback;
    StringFormat fmt;
    fmt.SetAlignment(align);
    fmt.SetLineAlignment(StringAlignmentCenter);
    GraphicsPath path;
    path.AddString(s.c_str(), -1, fam, style, size, PointF(x, y), &fmt);
    Pen stroke(pal::Ink(), size * 0.18f);
    stroke.SetLineJoin(LineJoinRound);
    g.DrawPath(&stroke, &path);
    SolidBrush b(fill);
    g.FillPath(&b, &path);
}

void DrawStick(Graphics& g, float x, float y) {
    SolidBrush ring(pal::Hole());
    SolidBrush cap(pal::PartLight());
    Pen edge(pal::PartEdge(), 2.0f);
    Circle(g, ring, &edge, x, y, 34);
    Circle(g, cap, nullptr, x, y, 24);
    Pen groove(pal::Part(), 2.0f);
    g.DrawEllipse(&groove, x - 17, y - 17, 34.0f, 34.0f);
}

void DrawDPad(Graphics& g, float x, float y) {
    SolidBrush b(pal::Part());
    Pen edge(pal::PartEdge(), 2.0f);
    GraphicsPath p;
    RoundRect(p, x - 13, y - 40, 26, 80, 5);
    RoundRect(p, x - 40, y - 13, 80, 26, 5);
    p.SetFillMode(FillModeWinding);
    g.FillPath(&b, &p);
    // Outline the union: draw both, then cover the inner crossing.
    g.DrawPath(&edge, &p);
    g.FillRectangle(&b, x - 11.5f, y - 11.5f, 23.0f, 23.0f);
    SolidBrush arrow(pal::Lilac());
    PointF up[] = {PointF(x, y - 33), PointF(x - 6, y - 24), PointF(x + 6, y - 24)};
    PointF dn[] = {PointF(x, y + 33), PointF(x - 6, y + 24), PointF(x + 6, y + 24)};
    PointF lf[] = {PointF(x - 33, y), PointF(x - 24, y - 6), PointF(x - 24, y + 6)};
    PointF rt[] = {PointF(x + 33, y), PointF(x + 24, y - 6), PointF(x + 24, y + 6)};
    g.FillPolygon(&arrow, up, 3);
    g.FillPolygon(&arrow, dn, 3);
    g.FillPolygon(&arrow, lf, 3);
    g.FillPolygon(&arrow, rt, 3);
}

// Face button i (0 bottom, 1 right, 2 left, 3 top) at (x, y).
void DrawFace(Graphics& g, bool ps, int i, float x, float y) {
    SolidBrush body(pal::Hole());
    Pen edge(pal::PartEdge(), 2.0f);
    Circle(g, body, &edge, x, y, 19);
    if (!ps) {
        static const wchar_t* kLetters[] = {L"A", L"B", L"X", L"Y"};
        static const Color kCols[] = {Rgb(96, 200, 90), Rgb(232, 72, 72), Rgb(70, 140, 240), Rgb(240, 200, 60)};
        Text(g, kLetters[i], x, y + 1, 24, FontStyleBold, StringAlignmentCenter, kCols[i]);
        return;
    }
    // Cross (blue), Circle (red), Square (pink), Triangle (green), drawn as shapes.
    const float s = 8.5f;
    switch (i) {
    case 0: {
        Pen p(Rgb(126, 170, 255), 3.0f);
        g.DrawLine(&p, x - s, y - s, x + s, y + s);
        g.DrawLine(&p, x - s, y + s, x + s, y - s);
        break;
    }
    case 1: {
        Pen p(Rgb(255, 102, 102), 3.0f);
        g.DrawEllipse(&p, x - s, y - s, 2 * s, 2 * s);
        break;
    }
    case 2: {
        Pen p(Rgb(244, 150, 200), 3.0f);
        g.DrawRectangle(&p, x - s + 1, y - s + 1, 2 * s - 2, 2 * s - 2);
        break;
    }
    default: {
        Pen p(Rgb(80, 210, 170), 3.0f);
        PointF t[] = {PointF(x, y - s - 1), PointF(x + s + 1, y + s - 2), PointF(x - s - 1, y + s - 2)};
        g.DrawPolygon(&p, t, 3);
        break;
    }
    }
}

// Draws the pad and returns where each element's callout line should start.
std::vector<Element> DrawPad(Graphics& g, bool ps, float cx, float cy) {
    std::vector<Element> el;
    Pen edge(pal::Rim(), 3.0f);
    edge.SetLineJoin(LineJoinRound);
    Pen thin(pal::PartEdge(), 2.0f);
    SolidBrush trigger(pal::Part());
    SolidBrush bumper(pal::PartLight());

    // Triggers and bumpers sit behind the top edge.
    for (int side = -1; side <= 1; side += 2) {
        const float x = cx + side * 160.0f;
        FillRound(g, trigger, &thin, x - 42, cy - 196, 84, 46, 14);
        FillRound(g, bumper, &thin, x - 58, cy - 152, 116, 28, 12);
        // Their names, as printed on a real pad (the labels beside the pad say what they do).
        const bool l = side < 0;
        Text(g, ps ? (l ? L"L2" : L"R2") : (l ? L"LT" : L"RT"), x - side * 14.0f, cy - 175, 22, FontStyleBold, StringAlignmentCenter,
             pal::Lilac());
        Text(g, ps ? (l ? L"L1" : L"R1") : (l ? L"LB" : L"RB"), x - side * 30.0f, cy - 137, 17, FontStyleBold,
             StringAlignmentCenter, pal::Lilac());
    }
    el.push_back({6, cx - 186, cy - 176, 0});  // LT / L2 (outer half; the name is on the inner half)
    el.push_back({7, cx + 186, cy - 176, 0});  // RT / R2
    el.push_back({4, cx - 185, cy - 138, 0});  // LB / L1
    el.push_back({5, cx + 185, cy - 138, 0});  // RB / R1

    // Body: a smooth closed curve through the outline.
    const PointF outline[] = {
        PointF(cx - 150, cy - 128), PointF(cx, cy - 120),       PointF(cx + 150, cy - 128),
        PointF(cx + 218, cy - 98),  PointF(cx + 246, cy - 20),  PointF(cx + 258, cy + 84),
        PointF(cx + 236, cy + 166), PointF(cx + 188, cy + 180), PointF(cx + 142, cy + 136),
        PointF(cx + 92, cy + 92),   PointF(cx, cy + 86),        PointF(cx - 92, cy + 92),
        PointF(cx - 142, cy + 136), PointF(cx - 188, cy + 180), PointF(cx - 236, cy + 166),
        PointF(cx - 258, cy + 84),  PointF(cx - 246, cy - 20),  PointF(cx - 218, cy - 98)};
    GraphicsPath body;
    body.AddClosedCurve(outline, static_cast<int>(sizeof(outline) / sizeof(outline[0])), 0.45f);
    LinearGradientBrush shade(PointF(cx, cy - 130), PointF(cx, cy + 180), pal::Body(), pal::BodyDark());
    // A soft red halo round the body, like the emblem's rim on the menu art.
    Pen halo(pal::RimGlow(), 12.0f);
    halo.SetLineJoin(LineJoinRound);
    g.DrawPath(&halo, &body);
    g.FillPath(&shade, &body);
    g.DrawPath(&edge, &body);

    const float fx = cx + 125, fy = cy - 38;  // face buttons
    float lsx, lsy, dpx, dpy;
    if (ps) {
        dpx = cx - 125;
        dpy = cy - 38;
        lsx = cx - 68;
        lsy = cy + 48;
        // Touchpad and the small buttons beside it.
        SolidBrush pad(pal::Part());
        FillRound(g, pad, &thin, cx - 78, cy - 112, 156, 86, 12);
        SolidBrush smallBtn(pal::PartLight());
        FillRound(g, smallBtn, nullptr, cx - 112, cy - 112, 14, 26, 6);
        FillRound(g, smallBtn, nullptr, cx + 98, cy - 112, 14, 26, 6);
        // Share / Create (and touchpad click), Options: up past the bumpers' inner ends.
        el.push_back({8, cx - 105, cy - 99, 7, Route::Top, cx - 86});
        el.push_back({9, cx + 105, cy - 99, 7, Route::Top, cx + 86});
        SolidBrush logo(pal::PartLight());
        Circle(g, logo, nullptr, cx, cy + 10, 9);
    } else {
        lsx = cx - 125;
        lsy = cy - 38;
        dpx = cx - 68;
        dpy = cy + 48;
        SolidBrush smallBtn(pal::PartLight());
        Circle(g, smallBtn, &thin, cx - 46, cy - 46, 10);
        Circle(g, smallBtn, &thin, cx + 46, cy - 46, 10);
        el.push_back({8, cx - 46, cy - 46, 10, Route::Top});  // Back / View
        el.push_back({9, cx + 46, cy - 46, 10, Route::Top});  // Start / Menu
        SolidBrush logo(pal::PartLight());
        Circle(g, logo, &thin, cx, cy - 86, 17);
    }
    DrawDPad(g, dpx, dpy);
    DrawStick(g, lsx, lsy);
    DrawStick(g, cx + 68, cy + 48);
    el.push_back({controller::PadLayout::kDPad, dpx, dpy, 0});
    el.push_back({controller::PadLayout::kLeftStick, lsx, lsy, 34});
    el.push_back({10, lsx, lsy, 34});  // LS click
    el.push_back({controller::PadLayout::kRightStick, cx + 68, cy + 48, 34});
    el.push_back({11, cx + 68, cy + 48, 34});  // RS click

    const float off = 38;
    DrawFace(g, ps, 0, fx, fy + off);
    DrawFace(g, ps, 1, fx + off, fy);
    DrawFace(g, ps, 2, fx - off, fy);
    DrawFace(g, ps, 3, fx, fy - off);
    el.push_back({0, fx, fy + off, 19});
    el.push_back({1, fx + off, fy, 19});
    el.push_back({2, fx - off, fy, 19});
    el.push_back({3, fx, fy - off, 19});
    return el;
}

// ---------------------------------------------------------------- pad pictures
// Pictures of the pads (SpideyMod\pad_xbox.png, pad_playstation.png; paths in the ini). Optional:
// without them the pad above is drawn instead. Button positions below are measured on those exact
// pictures (in their pixels), so a different picture needs new numbers.
std::string g_artXbox = "SpideyMod\\pad_xbox.png";
std::string g_artPs = "SpideyMod\\pad_playstation.png";

struct ArtButton {
    int id;
    float x, y, r;  // centre and radius, picture pixels
    Route route = Route::Side;
    float topX = 0;
};
struct ArtSpec {
    float bodyL, bodyR, top;      // the pad's extent (left, right, top edge of the bumpers)
    float bumpX, bumpY, bumpW, bumpH;  // left bumper: centre and size (the right one mirrors it)
    std::vector<ArtButton> buttons;
};

const ArtSpec& Spec(bool ps) {
    using controller::PadLayout;
    static const ArtSpec kPs = {155, 1512, 60, 435, 84, 170, 46,
                                {{PadLayout::kDPad, 427, 295, 0},
                                 {PadLayout::kLeftStick, 623, 470, 84},
                                 {10, 623, 470, 84},
                                 {PadLayout::kRightStick, 1047, 470, 84},
                                 {11, 1047, 470, 84},
                                 {0, 1248, 393, 46},
                                 {1, 1343, 298, 46},
                                 {2, 1153, 298, 46},
                                 {3, 1248, 205, 46},
                                 {8, 533, 148, 26, Route::Top, 600},
                                 {9, 1137, 148, 26, Route::Top, 1070}}};
    static const ArtSpec kXbox = {140, 1530, 25, 482, 62, 220, 62,
                                  {{PadLayout::kDPad, 655, 495, 0},
                                   {PadLayout::kLeftStick, 470, 285, 100},
                                   {10, 470, 285, 100},
                                   {PadLayout::kRightStick, 1020, 490, 100},
                                   {11, 1020, 490, 100},
                                   {0, 1207, 375, 48},
                                   {1, 1298, 287, 48},
                                   {2, 1108, 285, 48},
                                   {3, 1203, 195, 48},
                                   {8, 723, 285, 38, Route::Top},
                                   {9, 948, 285, 38, Route::Top}}};
    return ps ? kPs : kXbox;
}

// Loads a pad picture as 32-bit ARGB. If its corners are opaque (a solid backdrop, like black),
// that backdrop is cut away by filling inward from the edges through similar colours.
std::unique_ptr<Bitmap> LoadArt(const std::string& path) {
    if (path.empty() || GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
    std::wstring w(path.begin(), path.end());
    Bitmap src(w.c_str());
    if (src.GetLastStatus() != Ok) return nullptr;
    const int W = static_cast<int>(src.GetWidth()), H = static_cast<int>(src.GetHeight());
    if (W < 16 || H < 16) return nullptr;
    auto out = std::make_unique<Bitmap>(W, H, PixelFormat32bppARGB);
    {
        Graphics g(out.get());
        g.Clear(Color(0, 0, 0, 0));
        g.DrawImage(&src, 0, 0, W, H);
    }
    BitmapData d{};
    Rect all(0, 0, W, H);
    if (out->LockBits(&all, ImageLockModeRead | ImageLockModeWrite, PixelFormat32bppARGB, &d) != Ok) return nullptr;
    auto px = [&](int x, int y) -> uint32_t& {
        return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(d.Scan0) + d.Stride * y)[x];
    };
    const uint32_t key = px(0, 0);
    if ((key >> 24) == 0xFF) {
        auto like = [&](uint32_t c, int tol) {
            for (int s = 0; s < 24; s += 8)
                if (std::abs(int((c >> s) & 0xFF) - int((key >> s) & 0xFF)) > tol) return false;
            return true;
        };
        std::vector<uint8_t> seen(static_cast<size_t>(W) * H, 0);
        std::vector<int> stack;
        for (int x = 0; x < W; ++x) { stack.push_back(x); stack.push_back((H - 1) * W + x); }
        for (int y = 0; y < H; ++y) { stack.push_back(y * W); stack.push_back(y * W + W - 1); }
        while (!stack.empty()) {
            const int i = stack.back();
            stack.pop_back();
            if (seen[i]) continue;
            seen[i] = 1;
            const int x = i % W, y = i / W;
            uint32_t& c = px(x, y);
            if (!like(c, 14)) continue;
            c = 0;
            if (x > 0) stack.push_back(i - 1);
            if (x + 1 < W) stack.push_back(i + 1);
            if (y > 0) stack.push_back(i - W);
            if (y + 1 < H) stack.push_back(i + W);
        }
        // Soften the cut: edge pixels next to the removed backdrop get partial alpha by how close
        // they are to it.
        for (int y = 1; y + 1 < H; ++y)
            for (int x = 1; x + 1 < W; ++x) {
                uint32_t& c = px(x, y);
                if ((c >> 24) == 0) continue;
                if ((px(x - 1, y) >> 24) && (px(x + 1, y) >> 24) && (px(x, y - 1) >> 24) && (px(x, y + 1) >> 24)) continue;
                if (like(c, 30)) c = (c & 0x00FFFFFF) | 0x80000000;
            }
        // A dark outline round what is left, like the Xbox picture's own: it also fills the thin
        // gaps the cut opened between the body and the bumpers, which looked detached without it.
        // Distance to the pad by a two-pass chamfer transform (3 per step, 4 per diagonal).
        constexpr int kOutline = 7;  // picture pixels (about 2.5 px on screen)
        constexpr int kFar = 1 << 20;
        std::vector<int> dist(static_cast<size_t>(W) * H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) dist[y * W + x] = (px(x, y) >> 24) >= 0x80 ? 0 : kFar;
        auto relax = [&](int i, int j, int w) {
            if (dist[j] + w < dist[i]) dist[i] = dist[j] + w;
        };
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const int i = y * W + x;
                if (x > 0) relax(i, i - 1, 3);
                if (y > 0) {
                    relax(i, i - W, 3);
                    if (x > 0) relax(i, i - W - 1, 4);
                    if (x + 1 < W) relax(i, i - W + 1, 4);
                }
            }
        for (int y = H - 1; y >= 0; --y)
            for (int x = W - 1; x >= 0; --x) {
                const int i = y * W + x;
                if (x + 1 < W) relax(i, i + 1, 3);
                if (y + 1 < H) {
                    relax(i, i + W, 3);
                    if (x + 1 < W) relax(i, i + W + 1, 4);
                    if (x > 0) relax(i, i + W - 1, 4);
                }
            }
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const int dd = dist[y * W + x];
                if (dd == 0 || dd > (kOutline + 1) * 3) continue;
                // Full strength out to kOutline, fading over the last pixel.
                const float a = std::clamp((kOutline + 1) - dd / 3.0f, 0.0f, 1.0f);
                uint32_t& c = px(x, y);
                const uint32_t outA = static_cast<uint32_t>(a * 255.0f + 0.5f);
                if (outA > (c >> 24)) c = (outA << 24) | 0x000A0A0C;
            }
    }
    out->UnlockBits(&d);
    return out;
}

// Draws the pad from its picture and returns the callout starts, or nothing without a picture.
std::vector<Element> DrawPadArt(Graphics& g, bool ps, float cx, float top) {
    std::vector<Element> el;
    std::unique_ptr<Bitmap> art = LoadArt(ps ? g_artPs : g_artXbox);
    if (!art) return el;
    const ArtSpec& sp = Spec(ps);
    const float imgCx = (sp.bodyL + sp.bodyR) * 0.5f;
    const float s = 500.0f / (sp.bodyR - sp.bodyL);
    const float ox = cx - imgCx * s, oy = top - sp.top * s;
    auto X = [&](float x) { return ox + x * s; };
    auto Y = [&](float y) { return oy + y * s; };

    // Triggers: not visible from the front, so a stand-in sits a little above each bumper to show
    // it is there and has a job. Shaped like a trigger seen from the front (a dome, straight on the
    // inner side, sweeping round on the outer side) and shaded like the pictures' own buttons:
    // dark outline, grey fading to deep grey, a light sheen along the top.
    const float bw = sp.bumpW * s, bh = sp.bumpH * s;
    const float th = 46, tw = 37;
    const float ty = Y(sp.bumpY) - bh * 0.5f - 6 - th;  // trigger top, 6 px above the bumper
    // Outline of the left trigger in a unit box (u right, v down); the right one is mirrored.
    static const float kShape[][2] = {{0.80f, 0.00f}, {0.95f, 0.08f}, {1.00f, 0.38f}, {0.99f, 0.76f},
                                      {0.88f, 0.98f}, {0.45f, 1.00f}, {0.06f, 0.95f}, {0.02f, 0.74f},
                                      {0.16f, 0.40f}, {0.46f, 0.11f}};
    constexpr int kShapeN = static_cast<int>(sizeof(kShape) / sizeof(kShape[0]));
    Pen border(Rgb(10, 10, 12), 1.8f);  // as thin as the pictures' own button lines once scaled
    border.SetLineJoin(LineJoinRound);
    Pen sheen(Rgb(128, 128, 138, 200), 2.0f);
    for (int side = -1; side <= 1; side += 2) {
        const float bx = side < 0 ? X(sp.bumpX) : X(2 * imgCx - sp.bumpX);
        const float x0 = bx - tw / 2;
        PointF pts[kShapeN];
        for (int i = 0; i < kShapeN; ++i) {
            const float u = side < 0 ? kShape[i][0] : 1 - kShape[i][0];
            pts[i] = PointF(x0 + u * tw, ty + kShape[i][1] * th);
        }
        GraphicsPath shape;
        shape.AddClosedCurve(pts, kShapeN, 0.5f);
        LinearGradientBrush fill(PointF(0, ty), PointF(0, ty + th), Rgb(84, 84, 94), Rgb(34, 34, 40));
        g.FillPath(&fill, &shape);
        // Sheen: the same outline, drawn just inside and only across the top third.
        {
            GraphicsPath inner;
            PointF in[kShapeN];
            const float icx = x0 + tw / 2, icy = ty + th * 0.55f;
            for (int i = 0; i < kShapeN; ++i)
                in[i] = PointF(icx + (pts[i].X - icx) * 0.84f, icy + (pts[i].Y - icy) * 0.86f);
            inner.AddClosedCurve(in, kShapeN, 0.5f);
            Region keep(RectF(x0 - 4, ty - 4, tw + 8, th * 0.36f));
            g.SetClip(&keep);
            g.DrawPath(&sheen, &inner);
            g.ResetClip();
        }
        g.DrawPath(&border, &shape);
        const bool l = side < 0;
        el.push_back({l ? 6 : 7, bx + side * tw * 0.12f, ty + th * 0.58f, 0});
        el.push_back({l ? 4 : 5, bx + side * bw * 0.28f, Y(sp.bumpY), 0});
    }

    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    const float W = static_cast<float>(art->GetWidth()), H = static_cast<float>(art->GetHeight());
    g.DrawImage(art.get(), RectF(X(0), Y(0), W * s, H * s));

    for (const ArtButton& b : sp.buttons)
        el.push_back({b.id, X(b.x), Y(b.y), b.r * s, b.route, b.topX != 0 ? X(b.topX) : 0});
    return el;
}

const wchar_t* ButtonName(bool ps, int id) {
    static const wchar_t* kXbox[] = {L"A", L"B", L"X", L"Y", L"LB", L"RB", L"LT", L"RT", L"View", L"Menu", L"LS", L"RS"};
    static const wchar_t* kPs[] = {L"Cross", L"Circle", L"Square", L"Triangle", L"L1", L"R1", L"L2", L"R2",
                                   L"Share", L"Options", L"L3", L"R3"};
    if (id >= 0 && id < 12) return ps ? kPs[id] : kXbox[id];
    if (id == controller::PadLayout::kDPad) return L"D-pad";
    if (id == controller::PadLayout::kLeftStick) return L"Left stick";
    if (id == controller::PadLayout::kRightStick) return L"Right stick";
    return L"";
}

// Spreads label rows so they keep the elements' order and never overlap.
void Spread(std::vector<float>& y, float gap, float top, float bottom) {
    for (size_t i = 1; i < y.size(); ++i) y[i] = std::max(y[i], y[i - 1] + gap);
    if (!y.empty() && y.back() > bottom) {
        y.back() = bottom;
        for (size_t i = y.size() - 1; i-- > 0;) y[i] = std::min(y[i], y[i + 1] - gap);
    }
    if (!y.empty() && y.front() < top) {
        const float shift = top - y.front();
        for (float& v : y) v += shift;
    }
}

// The labels, boxes and title are drawn by the game itself (menu font sp_fnt00.fnt and the blue
// menu-box band), in its 512x240 virtual space; the picture only has the pad and the lines.
struct GameText {
    float x, y;        // virtual px; y is where the middle of the text goes
    std::string text;
    int align;         // 0 centre, 1 left, 2 right (the game's own values)
    int colour;        // 0 menu item, 1 white
    bool boxed;        // own menu box sized to the text
    float avail = 0;   // widest it may be, virtual px (0: no limit); all limited labels share one size
    int size = 0;      // text size (0x100 = the menus' own); 0: the shared label size
};
struct GameBox {
    float x, y, w, h;  // virtual px
};
struct Overlay {
    std::vector<GameText> texts;
    std::vector<GameBox> boxes;
};
constexpr float kVX = 512.0f / kW, kVY = 240.0f / kH;  // picture px -> virtual px
// The menu font stands on its y: glyphs reach up about 15 virtual px at size 0x100 (0.5 scale).
constexpr float kGlyphHeight = 15.0f;

std::string Lower(const std::string& s) {
    std::string o = s;
    for (char& c : o) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return o;
}

bool Render(const controller::PadLayout& L, std::vector<uint32_t>& argb, Overlay& ov) {
    Bitmap bmp(kW, kH, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.Clear(Color(0, 0, 0, 0));
    ov = Overlay{};

    const float cx = kW / 2.0f, cy = 420;
    std::vector<Element> el = DrawPadArt(g, L.playstation, cx, cy - 152);
    if (el.empty()) el = DrawPad(g, L.playstation, cx, cy);

    struct Row {
        Element e;
        std::string label;
        float key = 0;
        std::vector<Element> more;  // other elements with the same label: one row, a line from each
    };
    std::vector<Row> left, right, top;
    const float colL = 236, colR = kW - 236.0f;
    for (const auto& c : L.callouts) {
        for (const Element& e : el) {
            if (e.id != c.element) continue;
            Row r{e, Lower(c.text)};
            if (e.route == Route::Top) {
                top.push_back(r);
            } else {
                // Order rows by where a line from the element would reach the column if it kept
                // sloping down a little: elements further from the column sort lower, so the
                // lines of a button cluster fan out without crossing.
                const bool l = e.x < cx;
                const float dist = l ? e.x - (colL + 26) : (colR - 26) - e.x;
                r.key = e.route == Route::SideLevel ? e.y : e.y + dist * 0.4f;
                (l ? left : right).push_back(r);
            }
            break;
        }
    }
    // Same label on the same side (such as "move" on the D-pad and the left stick): one row and
    // one box, placed at the average of the elements, with a line from each of them.
    auto merge = [](std::vector<Row>& rows) {
        std::vector<Row> out;
        for (Row& r : rows) {
            Row* same = nullptr;
            for (Row& o : out)
                if (o.label == r.label) same = &o;
            if (!same) {
                out.push_back(r);
                continue;
            }
            const float n = 1.0f + same->more.size();
            same->key = (same->key * n + r.key) / (n + 1);
            same->more.push_back(r.e);
        }
        rows.swap(out);
    };
    merge(left);
    merge(right);
    auto byKey = [](const Row& a, const Row& b) { return a.key < b.key; };
    std::sort(left.begin(), left.end(), byKey);
    std::sort(right.begin(), right.end(), byKey);

    Pen line(pal::Ring(), 2.5f);
    line.SetLineJoin(LineJoinRound);
    Pen lineGlow(pal::RingGlow(), 8.0f);
    lineGlow.SetLineJoin(LineJoinRound);
    SolidBrush dot(pal::Lilac());
    // Start point: on the element's rim, facing the first waypoint.
    auto rim = [](const Element& e, float tx, float ty) {
        const float dx = tx - e.x, dy = ty - e.y, d = std::sqrt(dx * dx + dy * dy);
        if (e.r <= 0 || d < 1) return PointF(e.x, e.y);
        return PointF(e.x + dx / d * e.r, e.y + dy / d * e.r);
    };
    for (int side = 0; side < 2; ++side) {
        std::vector<Row>& rows = side == 0 ? left : right;
        if (rows.empty()) continue;
        std::vector<float> ys;
        for (const Row& r : rows) {
            float y = r.e.y;
            for (const Element& m : r.more) y += m.y;
            ys.push_back(y / (1 + r.more.size()));
        }
        Spread(ys, 46, 196, 640);
        const float col = side == 0 ? colL : colR;
        for (size_t i = 0; i < rows.size(); ++i) {
            const Row& r = rows[i];
            const float elbow = side == 0 ? col + 26 : col - 26;
            std::vector<Element> from{r.e};
            from.insert(from.end(), r.more.begin(), r.more.end());
            for (const Element& e : from) {
                std::vector<PointF> pts;
                if (e.route == Route::SideLevel) {
                    pts.push_back(rim(e, elbow, e.y));
                    pts.push_back(PointF(elbow, e.y));
                } else {
                    pts.push_back(rim(e, elbow, ys[i]));
                }
                pts.push_back(PointF(elbow, ys[i]));
                pts.push_back(PointF(col, ys[i]));
                g.DrawLines(&lineGlow, pts.data(), static_cast<INT>(pts.size()));
                g.DrawLines(&line, pts.data(), static_cast<INT>(pts.size()));
                Circle(g, dot, nullptr, pts[0].X, pts[0].Y, 4.5f);
            }
            const float tx = side == 0 ? col * kVX - 10 : col * kVX + 10;
            ov.texts.push_back({tx, ys[i] * kVY, r.label, side == 0 ? 2 : 1, 0, false, side == 0 ? 96.0f : 94.0f});
        }
        // A band behind each run of neighbouring rows, ending where the lines meet it.
        const float bx = side == 0 ? 10.0f : col * kVX + 4, bw = side == 0 ? col * kVX - 4 - bx : 502.0f - bx;
        for (size_t i = 0; i < ys.size();) {
            size_t j = i;
            while (j + 1 < ys.size() && ys[j + 1] - ys[j] < 60) ++j;
            const float top0 = ys[i] * kVY - 9, bottom = ys[j] * kVY + 9;
            ov.boxes.push_back({bx, top0, bw, bottom - top0});
            i = j + 1;
        }
    }
    // Centre buttons: a line straight up, the label above it, leaning away from the centre.
    for (const Row& r : top) {
        const float lineTop = 214;
        const float vx = r.e.topX != 0 ? r.e.topX : r.e.x;
        std::vector<PointF> pts;
        if (vx != r.e.x) {
            const float jogY = r.e.y - 22;
            pts.push_back(rim(r.e, vx, jogY));
            pts.push_back(PointF(vx, jogY));
        } else {
            pts.push_back(rim(r.e, vx, lineTop));
        }
        pts.push_back(PointF(vx, lineTop));
        g.DrawLines(&lineGlow, pts.data(), static_cast<INT>(pts.size()));
        g.DrawLines(&line, pts.data(), static_cast<INT>(pts.size()));
        Circle(g, dot, nullptr, pts[0].X, pts[0].Y, 4.5f);
        const bool l = r.e.x < cx;
        const float tx = l ? vx * kVX + 6 : vx * kVX - 6;
        ov.texts.push_back({tx, lineTop * kVY - 12, r.label, l ? 2 : 1, 0, true, 100.0f});
    }

    const std::string back = L.playstation ? "circle" : "b";
    // The menu font has no brackets: "DualShock 4 (USB)" becomes "dualshock 4 usb".
    std::string name;
    for (char c : Lower(L.name))
        if (c != '(' && c != ')') name += c;
    ov.texts.push_back({256, 200, name, 0, 1, false, 0, 0xB0});
    ov.texts.push_back({256, 213, "change buttons in spideymod.ini", 0, 0, false, 0, 0xB0});
    ov.texts.push_back({256, 226, back + " or esc: back", 0, 0, false, 0, 0xB0});

    BitmapData d{};
    Rect all(0, 0, kW, kH);
    if (bmp.LockBits(&all, ImageLockModeRead, PixelFormat32bppARGB, &d) != Ok) return false;
    argb.resize(static_cast<size_t>(kW) * kH);
    for (int y = 0; y < kH; ++y)
        std::memcpy(&argb[static_cast<size_t>(y) * kW], static_cast<uint8_t*>(d.Scan0) + d.Stride * y, kW * 4);
    bmp.UnlockBits(&d);
    return true;
}

// ---------------------------------------------------------------- texture
IDirectDrawSurface7* MakeTexture(IDirect3DDevice7* dev, const std::vector<uint32_t>& argb) {
    IDirect3D7* d3d = nullptr;
    IDirectDraw7* dd = nullptr;
    if (FAILED(dev->GetDirect3D(&d3d)) || !d3d) return nullptr;
    const HRESULT qi = d3d->QueryInterface(kIID_IDirectDraw7, reinterpret_cast<void**>(&dd));
    d3d->Release();
    if (FAILED(qi) || !dd) return nullptr;
    DDSURFACEDESC2 sd{};
    sd.dwSize = sizeof(sd);
    sd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    sd.dwWidth = kTexW;
    sd.dwHeight = kTexH;
    sd.ddsCaps.dwCaps = DDSCAPS_TEXTURE;
    sd.ddsCaps.dwCaps2 = DDSCAPS2_TEXTUREMANAGE;
    sd.ddpfPixelFormat.dwSize = sizeof(DDPIXELFORMAT);
    sd.ddpfPixelFormat.dwFlags = DDPF_RGB | DDPF_ALPHAPIXELS;
    sd.ddpfPixelFormat.dwRGBBitCount = 32;
    sd.ddpfPixelFormat.dwRBitMask = 0x00FF0000;
    sd.ddpfPixelFormat.dwGBitMask = 0x0000FF00;
    sd.ddpfPixelFormat.dwBBitMask = 0x000000FF;
    sd.ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000;
    IDirectDrawSurface7* tex = nullptr;
    const HRESULT hr = dd->CreateSurface(&sd, &tex, nullptr);
    dd->Release();
    if (FAILED(hr) || !tex) {
        LOG("PadScreen: could not create the picture texture (0x%08lX)", hr);
        return nullptr;
    }
    DDSURFACEDESC2 ld{};
    ld.dwSize = sizeof(ld);
    if (FAILED(tex->Lock(nullptr, &ld, DDLOCK_WAIT | DDLOCK_WRITEONLY, nullptr))) {
        tex->Release();
        return nullptr;
    }
    for (int y = 0; y < kTexH; ++y) {
        auto* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(ld.lpSurface) + ld.lPitch * y);
        if (y < kH) std::memcpy(row, &argb[static_cast<size_t>(y) * kW], kW * 4);
        else std::memset(row, 0, kTexW * 4);
    }
    tex->Unlock(nullptr);
    return tex;
}

void DrawPicture(IDirectDrawSurface7* tex) {
    auto* dev = game::Ref<IDirect3DDevice7*>(kDevice);
    if (!dev || !tex) return;
    const float w = static_cast<float>(game::Ref<int32_t>(kDxResX));
    const float h = static_cast<float>(game::Ref<int32_t>(kDxResY));
    // Largest 4:3 rectangle, centred.
    float qw = h * 4.0f / 3.0f, qh = h;
    if (qw > w) {
        qw = w;
        qh = w * 3.0f / 4.0f;
    }
    const float x0 = (w - qw) * 0.5f - 0.5f, y0 = (h - qh) * 0.5f - 0.5f;
    const float v1 = static_cast<float>(kH) / kTexH;
    Fn<IntFn>(kSetBlendMode)(1);
    Fn<PtrFn>(kSetTexture)(tex);
    // Alpha from the picture only. Put the game's setting back afterwards: its translucent 2D
    // (the title bar strip, the title's afterimage) relies on alpha being modulated by the vertex
    // colour, and shows far too bright otherwise.
    DWORD alphaOp = 0, alphaArg1 = 0;
    dev->GetTextureStageState(0, D3DTSS_ALPHAOP, &alphaOp);
    dev->GetTextureStageState(0, D3DTSS_ALPHAARG1, &alphaArg1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    struct V {
        float x, y, z, rhw;
        DWORD c;
        float u, v;
    };
    const DWORD col = 0xFFFFFFFF;
    const float z = 0.0001f;
    V q[4] = {{x0, y0, z, 1, col, 0, 0},
              {x0 + qw, y0, z, 1, col, 1, 0},
              {x0 + qw, y0 + qh, z, 1, col, 1, v1},
              {x0, y0 + qh, z, 1, col, 0, v1}};
    // No depth test or write: the game's boxes and text are drawn after this, at the end of the frame.
    DWORD zEnable = 0, zWrite = 0;
    dev->GetRenderState(D3DRENDERSTATE_ZENABLE, &zEnable);
    dev->GetRenderState(D3DRENDERSTATE_ZWRITEENABLE, &zWrite);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, FALSE);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, FALSE);
    dev->DrawPrimitive(D3DPT_TRIANGLEFAN, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1, q, 4, 0);
    dev->SetRenderState(D3DRENDERSTATE_ZENABLE, zEnable);
    dev->SetRenderState(D3DRENDERSTATE_ZWRITEENABLE, zWrite);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, alphaOp);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, alphaArg1);
    Fn<PtrFn>(kSetTexture)(nullptr);
    Fn<IntFn>(kSetBlendMode)(0);
}

// The title, menu boxes and labels, with the game's own menu drawing.
void DrawOverlay(const Overlay& ov, int titleX) {
    Fn<TitleFn>(kTitleBar)(titleX, 0x19, "controller", 1, 0, 0x96, -0x15, 0x1d);
    Fn<VoidFn>(kFontReset)();
    // One size for all the labels: the menus' own, or smaller so the longest still fits.
    int labelSize = 0x100;
    Fn<SizeFn>(kTextSize)(0x100);
    for (const GameText& t : ov.texts) {
        if (t.avail <= 0) continue;
        const int w = Fn<WidthFn>(kTextWidth)(t.text.c_str());
        if (w > t.avail) labelSize = std::min(labelSize, int(0x100 * t.avail / w));
    }
    labelSize = std::max(labelSize, 0x90);
    for (const GameBox& b : ov.boxes)
        Fn<BoxFn>(kMenuBox)(int(b.x + 0.5f), int(b.y + 0.5f), int(b.w + 0.5f), int(b.h + 0.5f), 1, 0, 0, 0);
    for (const GameText& t : ov.texts) {
        const int size = t.size ? t.size : labelSize;
        const float h = kGlyphHeight * size / 0x100;
        Fn<SizeFn>(kTextSize)(size);
        if (t.boxed) {
            const int w = Fn<WidthFn>(kTextWidth)(t.text.c_str());
            const int x = t.align == 2 ? int(t.x) - w : t.align == 1 ? int(t.x) : int(t.x) - w / 2;
            Fn<BoxFn>(kMenuBox)(x - 2, int(t.y - h / 2 - 3), w + 4, int(h + 6), 1, 0, 0, 0);
        }
        Fn<AlignFn>(kTextAlign)(t.align);
        if (t.colour == 1) {
            Fn<ColourFn>(kTextColour)(0x80, 0x80, 0x80, 0);
            Fn<ShadowFn>(kTextShadow)(0x45, 0x3C, 0x6B);
        } else {
            Fn<ColourFn>(kTextColour)(0x45, 0x3C, 0x6B, 0);  // the menus' item colours
            Fn<ShadowFn>(kTextShadow)(0x28, 0x23, 0x3E);
        }
        Fn<TextFn>(kDrawText)(int(t.x + 0.5f), int(t.y + h / 2 + 0.5f), t.text.c_str(), 0, 0x1000);
    }
    Fn<AlignFn>(kTextAlign)(0);
    Fn<VoidFn>(kFontReset)();
}

// ---------------------------------------------------------------- screen
void RunScreen(IDirectDrawSurface7* tex, const Overlay& ov) {
    bool done = false;
    int titleX = 0;  // the title slides in from the left, as on the keyboard screen
    while (!done) {
        Fn<VoidFn>(kFrameA)();
        Fn<VoidFn>(kFrameB)();
        Fn<VoidFn>(kFrameC)();
        const uint32_t frame = game::Ref<uint32_t>(kFrameCounter);
        // Open the scene if none is open, and close it below once drawn: one scene per presented
        // frame. (Reading the flag only before opening it left every other scene unclosed, so each
        // presented image held two passes: two titles and a doubled, too-bright title strip.)
        if (game::Ref<uint8_t>(kInScene) == 0) Fn<Int2Fn>(kBeginFrame)(1, -1);
        Fn<VoidFn>(kDrawBackground)();
        if (game::Ref<int32_t>(kSoftwareRenderer) == 0) DrawPicture(tex);
        DrawOverlay(ov, titleX);
        if (game::Ref<uint8_t>(kInScene) != 0) Fn<IntFn>(kEndFrame)(1);
        titleX = Fn<EaseFn>(kEase)(titleX, 0xC8);  // keyboard screen: 0x50D2F0
        Fn<VoidFn>(kPadUpdate)();
        if (game::Ref<uint32_t>(kQuit) != 0) return;
        Fn<VoidFn>(kAfterPad)();
        if (Fn<TrigFn>(kCheckTriggers)(kTrigBack, 1, 1) || Fn<TrigFn>(kCheckTriggers)(kTrigSelect, 1, 1)) {
            game::Ref<uint8_t>(kBackPressed) = 0;
            Fn<Int3Fn>(kPlaySound)(0x23, 0x2000, 0);
            done = true;
        }
        // Pace exactly like the game's own controls screen (0x50CE70): present, pump
        // messages, Sleep(10), then wait until two vblanks have passed since the frame
        // began. An uneven 1-or-2 vblank wait made the sliding title judder and double.
        Fn<VoidFn>(kPresent)();
        Fn<VoidFn>(kPumpMessages)();
        Sleep(10);
        Fn<IntFn>(kVsync)(static_cast<int>(frame - game::Ref<uint32_t>(kFrameCounter)) + 2);
    }
    Fn<VoidFn>(kPresent)();
    Fn<PtrFn>(kSoundUpdate)(reinterpret_cast<void*>(kSoundState));
}

void __cdecl Hook_Config(char keyboard) {
    controller::PadLayout layout;
    auto* dev = game::Ref<IDirect3DDevice7*>(kDevice);
    if (keyboard || !g_enabled || !dev || game::Ref<int32_t>(kSoftwareRenderer) != 0 ||
        !controller::GetPadLayout(layout)) {
        g_origConfig(keyboard);
        return;
    }
    if (!g_gdiplus) {
        GdiplusStartupInput in;
        if (GdiplusStartup(&g_gdiplus, &in, nullptr) != Ok) {
            g_gdiplus = 0;
            LOG("PadScreen: GDI+ unavailable; showing the game's screen");
            g_origConfig(keyboard);
            return;
        }
    }
    std::vector<uint32_t> argb;
    Overlay ov;
    IDirectDrawSurface7* tex = Render(layout, argb, ov) ? MakeTexture(dev, argb) : nullptr;
    if (!tex) {
        g_origConfig(keyboard);
        return;
    }
    LOG("PadScreen: showing the %s picture (%u callouts)", layout.playstation ? "PlayStation" : "Xbox",
        static_cast<unsigned>(layout.callouts.size()));
    RunScreen(tex, ov);
    tex->Release();
}

}  // namespace

bool Install(const std::string& iniPath) {
    g_enabled = GetPrivateProfileIntA("Controller", "ControllerPicture", 1, iniPath.c_str()) != 0;
    char buf[MAX_PATH];
    GetPrivateProfileStringA("Controller", "PadPictureXbox", g_artXbox.c_str(), buf, sizeof(buf), iniPath.c_str());
    g_artXbox = buf;
    GetPrivateProfileStringA("Controller", "PadPicturePlayStation", g_artPs.c_str(), buf, sizeof(buf), iniPath.c_str());
    g_artPs = buf;
    if (!g_enabled) return true;
    if (!game::CheckBytes(kConfigScreen, kConfigScreenPrologue, sizeof(kConfigScreenPrologue))) {
        LOG("PadScreen: config screen prologue mismatch; not hooking");
        return false;
    }
    auto* target = reinterpret_cast<LPVOID>(kConfigScreen);
    MH_STATUS st = MH_CreateHook(target, reinterpret_cast<LPVOID>(&Hook_Config), reinterpret_cast<LPVOID*>(&g_origConfig));
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("PadScreen: hooking the config screen failed: %s", MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace padscreen
