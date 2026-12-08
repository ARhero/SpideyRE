#include "menubg.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace menubg {
namespace {

struct Img {
    int w = 0, h = 0;
    std::vector<float> px;  // RGB floats, top row first
};

int Round(double v) { return static_cast<int>(std::floor(v + 0.5)); }

// Bilinear resize.
Img Resize(const Img& src, int w, int h) {
    Img out;
    out.w = w;
    out.h = h;
    out.px.resize(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y) {
        const float fy = std::min<float>(src.h - 1.0f, std::max(0.0f, (y + 0.5f) * src.h / h - 0.5f));
        const int y0 = static_cast<int>(std::floor(fy)), y1 = std::min(src.h - 1, y0 + 1);
        const float ay = fy - y0;
        for (int x = 0; x < w; ++x) {
            const float fx = std::min<float>(src.w - 1.0f, std::max(0.0f, (x + 0.5f) * src.w / w - 0.5f));
            const int x0 = static_cast<int>(std::floor(fx)), x1 = std::min(src.w - 1, x0 + 1);
            const float ax = fx - x0;
            for (int c = 0; c < 3; ++c) {
                auto p = [&](int xx, int yy) { return src.px[(static_cast<size_t>(yy) * src.w + xx) * 3 + c]; };
                out.px[(static_cast<size_t>(y) * w + x) * 3 + c] =
                    (p(x0, y0) * (1 - ax) + p(x1, y0) * ax) * (1 - ay) + (p(x0, y1) * (1 - ax) + p(x1, y1) * ax) * ay;
            }
        }
    }
    return out;
}

}  // namespace

bool MakeWide(const std::vector<uint8_t>& rgb, int w, int h, int W, int H, std::vector<uint32_t>& out) {
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * h * 3) return false;
    Img src;
    src.w = w;
    src.h = h;
    src.px.assign(rgb.begin(), rgb.begin() + static_cast<size_t>(w) * h * 3);
    const Img art = Resize(src, Round(H * 4.0 / 3.0), H);
    if (W < art.w) return false;
    const int extra = W - art.w, extraL = extra / 2, extraR = extra - extraL;
    const int aw = art.w, ah = art.h;
    auto at = [&](int x, int y, int c) { return art.px[(static_cast<size_t>(y) * aw + x) * 3 + c]; };

    // The emblem: the connected red region (and its glow, R > 0.55*B) grown from its body on the
    // centre column. The side markings have red outlines too but are not connected to it.
    std::vector<uint8_t> mask(static_cast<size_t>(aw) * ah, 0);
    const int cx = Round(aw / 2.0);
    int sy = -1;
    for (int y = 0; y < ah && sy < 0; ++y)
        if (at(cx, y, 0) > 0.55f * at(cx, y, 2) + 4) sy = y;
    if (sy >= 0) {
        std::vector<int> st{sy * aw + cx};
        mask[st[0]] = 1;
        while (!st.empty()) {
            const int i = st.back();
            st.pop_back();
            const int x = i % aw, y = i / aw;
            const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& d : nb) {
                const int nx = x + d[0], ny = y + d[1];
                if (nx < 0 || ny < 0 || nx >= aw || ny >= ah) continue;
                const int j = ny * aw + nx;
                if (!mask[j] && at(nx, ny, 0) > 0.55f * at(nx, ny, 2) + 4) {
                    mask[j] = 1;
                    st.push_back(j);
                }
            }
        }
    }
    std::vector<int> extL(ah, -1), extR(ah, -1);
    for (int y = 0; y < ah; ++y)
        for (int x = 0; x < aw; ++x)
            if (mask[static_cast<size_t>(y) * aw + x]) {
                if (extL[y] < 0) extL[y] = x;
                extR[y] = x;
            }
    // Per row, the emblem's extent over nearby rows plus a margin gives a ring around it.
    const int win = Round(ah * 0.03), margin = Round(aw * 0.012);
    std::vector<int> cutL(ah), cutR(ah);
    for (int y = 0; y < ah; ++y) {
        double l = 1e30, r = -1e30;
        for (int k = std::max(0, y - win); k <= std::min(ah - 1, y + win); ++k) {
            if (extL[k] >= 0) l = std::min<double>(l, extL[k]);
            if (extR[k] >= 0) r = std::max<double>(r, extR[k]);
        }
        if (l > 1e29) l = r = aw / 2.0;  // above/below the emblem the ring closes in the middle
        cutL[y] = std::max(1, Round(l - margin));
        cutR[y] = std::min(aw - 1, Round(r + margin));
    }
    // Smooth the ring so it is one curve, not a staircase.
    for (int pass = 0; pass < 3; ++pass)
        for (int y = 1; y < ah - 1; ++y) {
            cutL[y] = Round((cutL[y - 1] + 2.0 * cutL[y] + cutL[y + 1]) / 4);
            cutR[y] = Round((cutR[y - 1] + 2.0 * cutR[y] + cutR[y + 1]) / 4);
        }

    out.assign(static_cast<size_t>(W) * H, 0);
    for (int y = 0; y < H; ++y) {
        const int cl = cutL[y], cr = cutR[y];
        // The row's plain colour: mean of its plain (dark blue) pixels.
        double fill[3] = {0, 0, 0};
        int n = 0;
        for (int x = 0; x < aw; ++x) {
            const float r = at(x, y, 0), g = at(x, y, 1), b = at(x, y, 2);
            if (b >= 62 && r < 0.55f * b && g < 40) {
                ++n;
                fill[0] += r; fill[1] += g; fill[2] += b;
            }
        }
        for (int c = 0; c < 3; ++c) fill[c] = n ? fill[c] / n : at(cl, y, c);
        uint32_t* o = &out[static_cast<size_t>(y) * W];
        auto pack = [](double r, double g, double b) {
            auto c = [](double v) { return static_cast<uint32_t>(std::min(255, std::max(0, Round(v)))); };
            return (c(r) << 16) | (c(g) << 8) | c(b);
        };
        auto put = [&](int x) { *o++ = pack(at(x, y, 0), at(x, y, 1), at(x, y, 2)); };
        // Gap: from the colour at the outer side of the cut, through the plain colour, to the colour
        // at the inner side, so the glow around the emblem fades out without a seam.
        auto putFill = [&](int a, int b, double t) {
            double v[3];
            for (int c = 0; c < 3; ++c) {
                const double ea = at(a, y, c), eb = at(b, y, c);
                v[c] = t < 0.5 ? ea + (fill[c] - ea) * std::min(1.0, t * 4) : eb + (fill[c] - eb) * std::min(1.0, (1 - t) * 4);
            }
            *o++ = pack(v[0], v[1], v[2]);
        };
        for (int x = 0; x < cl; ++x) put(x);
        for (int i = 0; i < extraL; ++i) putFill(cl - 1, cl, (i + 0.5) / extraL);
        for (int x = cl; x < cr; ++x) put(x);
        for (int i = 0; i < extraR; ++i) putFill(cr - 1, cr, (i + 0.5) / extraR);
        for (int x = cr; x < aw; ++x) put(x);
    }
    return true;
}

bool SaveBmp24(const std::string& path, const std::vector<uint32_t>& img, int w, int h) {
    const size_t stride = (static_cast<size_t>(w) * 3 + 3) & ~size_t(3);
    std::vector<uint8_t> b(54 + stride * h, 0);
    auto w32 = [&](size_t o, uint32_t v) { std::memcpy(&b[o], &v, 4); };
    b[0] = 'B';
    b[1] = 'M';
    w32(2, static_cast<uint32_t>(b.size()));
    w32(10, 54);
    w32(14, 40);
    w32(18, static_cast<uint32_t>(w));
    w32(22, static_cast<uint32_t>(h));
    b[26] = 1;
    b[28] = 24;
    w32(34, static_cast<uint32_t>(stride * h));
    for (int y = 0; y < h; ++y) {
        uint8_t* row = &b[54 + stride * (h - 1 - y)];
        for (int x = 0; x < w; ++x) {
            const uint32_t c = img[static_cast<size_t>(y) * w + x];
            row[x * 3 + 0] = c & 0xFF;
            row[x * 3 + 1] = (c >> 8) & 0xFF;
            row[x * 3 + 2] = (c >> 16) & 0xFF;
        }
    }
    HANDLE f = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const BOOL ok = WriteFile(f, b.data(), static_cast<DWORD>(b.size()), &put, nullptr);
    CloseHandle(f);
    return ok && put == b.size();
}

}  // namespace menubg
