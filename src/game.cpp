#include "game.h"

#include <windows.h>
#include <cstring>

namespace game {

bool IsSupportedExe() {
    auto base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
    if (reinterpret_cast<uintptr_t>(base) != 0x400000) return false;
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp == kExpectedTimestamp;
}

bool CheckBytes(uintptr_t address, const uint8_t* expected, size_t size) {
    return std::memcmp(reinterpret_cast<const void*>(address), expected, size) == 0;
}

}  // namespace game
