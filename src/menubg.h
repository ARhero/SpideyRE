#pragma once
// Builds the widescreen menu background from the game's own 4:3 menu art (texture "menubg").
#include <cstdint>
#include <string>
#include <vector>

namespace menubg {

// rgb: w x h source pixels, 3 bytes each (R, G, B), top row first. The art is scaled to H high
// (4:3), then cut along a ring around the central emblem: the inside stays centred, the outside
// (side markings) moves out to the screen edges, and the gap is filled with each row's plain
// colour. out: W x H pixels as 0x00RRGGBB, top row first. W must be at least H * 4 / 3.
bool MakeWide(const std::vector<uint8_t>& rgb, int w, int h, int W, int H, std::vector<uint32_t>& out);

// Writes 0x00RRGGBB pixels (top row first) as a 24-bit BMP.
bool SaveBmp24(const std::string& path, const std::vector<uint32_t>& img, int w, int h);

}  // namespace menubg
