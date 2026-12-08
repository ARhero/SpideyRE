// Renders the controller picture screen (Xbox and PlayStation layouts, default mapping) to PNG files
// so the drawing can be checked without starting the game. Not part of the mod DLL.
//   padpreview.exe <output folder>
#include "../src/modules/padscreen.cpp"

namespace controller {
bool GetPadLayout(PadLayout&) { return false; }
}

namespace {
bool PngClsid(CLSID& id) {
    UINT n = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&n, &size);
    std::vector<uint8_t> buf(size);
    auto* enc = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    Gdiplus::GetImageEncoders(n, size, enc);
    for (UINT i = 0; i < n; ++i)
        if (wcscmp(enc[i].MimeType, L"image/png") == 0) {
            id = enc[i].Clsid;
            return true;
        }
    return false;
}
}  // namespace

using namespace Gdiplus;

// Stand-in for the game's menu drawing (its font and box band are not available here): boxes as
// translucent dark-blue bands, text in a plain font of about the game font's size.
void DrawOverlayStandIn(Graphics& g, const padscreen::Overlay& ov) {
    using padscreen::kVX;
    using padscreen::kVY;
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    FontFamily fam(L"Arial");
    Font font(&fam, 10.0f / kVY, FontStyleBold, UnitPixel);
    SolidBrush fill(Color(170, 25 * 2, 25 * 2, 80 * 2));
    Pen edge(Color(255, 120, 120, 220), 2.0f);
    auto box = [&](float x, float y, float w, float h) {
        g.FillRectangle(&fill, x / kVX, y / kVY, w / kVX, h / kVY);
        g.DrawRectangle(&edge, (x - 6) / kVX, y / kVY, (w + 10) / kVX, h / kVY);
    };
    for (const auto& b : ov.boxes) box(b.x, b.y, b.w, b.h);
    // Title bar, as the game draws it once slid in to x = 0xC8.
    box(0, 4, 0xC8 + 80, 0x1d);
    Font titleFont(&fam, 15.0f / kVY, FontStyleBold, UnitPixel);
    for (const auto& t : ov.texts) {
        std::wstring w(t.text.begin(), t.text.end());
        const float h = padscreen::kGlyphHeight * (t.size ? t.size : 0xC0) / 0x100;  // labels: a typical fitted size
        Font font(&fam, h / kVY, FontStyleBold, UnitPixel);
        RectF r;
        g.MeasureString(w.c_str(), -1, &font, PointF(0, 0), &r);
        const float wv = r.Width * kVX;
        if (t.boxed) box(t.align == 2 ? t.x - wv - 2 : t.x - 2, t.y - h / 2 - 3, wv + 4, h + 6);
        StringFormat f;
        f.SetAlignment(t.align == 0 ? StringAlignmentCenter : t.align == 1 ? StringAlignmentNear : StringAlignmentFar);
        f.SetLineAlignment(StringAlignmentCenter);
        SolidBrush b(t.colour == 1 ? Color(255, 255, 255, 255) : Color(255, 138, 120, 214));
        g.DrawString(w.c_str(), -1, &font, PointF(t.x / kVX, t.y / kVY), &f, &b);
    }
    std::wstring title = L"controller";
    StringFormat f;
    f.SetAlignment(StringAlignmentCenter);
    f.SetLineAlignment(StringAlignmentCenter);
    SolidBrush white(Color(255, 255, 255, 255));
    g.DrawString(title.c_str(), -1, &titleFont, PointF(0xC8 / kVX, (0x19 - 7) / kVY), &f, &white);
}

int main(int argc, char** argv) {
    using namespace Gdiplus;
    const std::string dir = argc > 1 ? argv[1] : ".";
    // Optional second argument: an image to put behind the picture, such as the menu art.
    const std::string backdrop = argc > 2 ? argv[2] : "";
    // Optional third argument: the folder with pad_xbox.png and pad_playstation.png (the pad pictures).
    if (argc > 3) {
        padscreen::g_artXbox = std::string(argv[3]) + "/pad_xbox.png";
        padscreen::g_artPs = std::string(argv[3]) + "/pad_playstation.png";
    }
    GdiplusStartupInput in;
    ULONG_PTR token;
    GdiplusStartup(&token, &in, nullptr);
    CLSID png;
    if (!PngClsid(png)) return 1;
    for (int ps = 0; ps < 2; ++ps) {
        controller::PadLayout L;
        L.playstation = ps != 0;
        L.name = ps ? "DualShock 4 (USB)" : "Xbox controller";
        L.callouts = {{0, "Jump"},  {1, "Kick"},      {2, "Punch"},       {3, "Web"},
                      {6, "Target mode"}, {5, "Zip line"}, {7, "Web swing"}, {9, "Pause"},
                      {8, "Menu back"},   {controller::PadLayout::kDPad, "Move"},
                      {controller::PadLayout::kLeftStick, "Move"}, {controller::PadLayout::kRightStick, "Camera"}};
        std::vector<uint32_t> argb;
        padscreen::Overlay ov;
        if (!padscreen::Render(L, argb, ov)) return 2;
        // Composite over the backdrop, or a dull red so the transparent parts are visible.
        Bitmap out(padscreen::kW, padscreen::kH, PixelFormat32bppARGB);
        Graphics g(&out);
        g.Clear(Color(255, 90, 40, 40));
        if (!backdrop.empty()) {
            std::wstring wb(backdrop.begin(), backdrop.end());
            Bitmap bg(wb.c_str());
            if (bg.GetLastStatus() == Ok) g.DrawImage(&bg, 0, 0, padscreen::kW, padscreen::kH);
        }
        Bitmap pic(padscreen::kW, padscreen::kH, padscreen::kW * 4, PixelFormat32bppARGB,
                   reinterpret_cast<BYTE*>(argb.data()));
        g.DrawImage(&pic, 0, 0);
        DrawOverlayStandIn(g, ov);
        const std::string path = dir + (ps ? "\\pad_playstation.png" : "\\pad_xbox.png");
        std::wstring w(path.begin(), path.end());
        out.Save(w.c_str(), &png, nullptr);
        std::printf("wrote %s\n", path.c_str());
    }
    GdiplusShutdown(token);
    return 0;
}
