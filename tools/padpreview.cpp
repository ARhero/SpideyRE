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

int main(int argc, char** argv) {
    using namespace Gdiplus;
    const std::string dir = argc > 1 ? argv[1] : ".";
    // Optional second argument: an image to put behind the picture, such as the menu art.
    const std::string backdrop = argc > 2 ? argv[2] : "";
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
        if (!padscreen::Render(L, argb)) return 2;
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
        const std::string path = dir + (ps ? "\\pad_playstation.png" : "\\pad_xbox.png");
        std::wstring w(path.begin(), path.end());
        out.Save(w.c_str(), &png, nullptr);
        std::printf("wrote %s\n", path.c_str());
    }
    GdiplusShutdown(token);
    return 0;
}
