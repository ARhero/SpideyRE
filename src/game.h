#pragma once

#include <cstdint>

// Addresses in SpideyPC.exe, retail v1.0 build (PE timestamp 0x3B7A3167, 2001-08-15).
// The exe has relocations stripped, so it always loads at 0x400000 and these are absolute.
// Names follow spidey-decomp (github.com/krystalgamer/spidey-decomp, tools/names.json).
namespace game {

constexpr uint32_t kExpectedTimestamp = 0x3B7A3167;

namespace addr {
// Functions
constexpr uintptr_t PCGfx_EndScene = 0x00506160;  // void __cdecl PCGfx_EndScene(int)
constexpr uintptr_t Logic = 0x00455400;           // void __cdecl Logic(void)

// Globals
constexpr uintptr_t gInScene = 0x00AC08C4;     // uint8: set by PCGfx_BeginScene, cleared by EndScene
constexpr uintptr_t Vblanks = 0x006B4CA0;      // volatile u32: emulated PS1 vblank counter (TimerCallback -> MyVSync)
constexpr uintptr_t gFrameCounter = 0x0060CFA8;  // u32: incremented once per Logic() tick
}  // namespace addr

// True if the running exe is the build these addresses were taken from.
bool IsSupportedExe();

// True if `size` bytes at `address` equal `expected` (guards each hook site).
bool CheckBytes(uintptr_t address, const uint8_t* expected, size_t size);

template <typename T>
inline T& Ref(uintptr_t a) {
    return *reinterpret_cast<T*>(a);
}

}  // namespace game
