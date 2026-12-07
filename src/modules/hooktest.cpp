// HookTest module: smoke test for the hooking framework.
// Hooks PCGfx_EndScene (called after every rendered frame) and logs the first
// few calls plus a periodic timing summary. Changes no game behaviour.

#include <windows.h>

#include <MinHook.h>

#include "config.h"
#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace hooktest {
namespace {

using EndSceneFn = void(__cdecl*)(int);
EndSceneFn g_origEndScene = nullptr;

// First bytes of PCGfx_EndScene in the supported exe:
//   mov al, [0x00AC08C4] ; test al, al ; jz +0x38 ; mov eax, [esp+4]
const uint8_t kEndScenePrologue[] = {0xA0, 0xC4, 0x08, 0xAC, 0x00, 0x84, 0xC0,
                                     0x74, 0x38, 0x8B, 0x44, 0x24, 0x04};

LARGE_INTEGER g_freq{};
LARGE_INTEGER g_windowStart{};
LARGE_INTEGER g_lastFrame{};
uint32_t g_calls = 0;    // all calls
uint32_t g_frames = 0;   // calls that actually ended a scene
uint32_t g_windowFrames = 0;
uint32_t g_windowLogicTicks = 0;
uint32_t g_lastLogicCounter = 0;
double g_windowMaxMs = 0.0;

void __cdecl Hook_EndScene(int arg) {
    ++g_calls;
    const bool inScene = game::Ref<uint8_t>(game::addr::gInScene) != 0;
    g_origEndScene(arg);
    if (!inScene) return;

    ++g_frames;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const uint32_t logic = game::Ref<uint32_t>(game::addr::gFrameCounter);

    if (g_frames == 1) {
        g_windowStart = now;
    } else {
        const double ms = (now.QuadPart - g_lastFrame.QuadPart) * 1000.0 / g_freq.QuadPart;
        if (ms > g_windowMaxMs) g_windowMaxMs = ms;
    }
    if (static_cast<int>(g_frames) <= g_config.hookTestLogFirstCalls) {
        LOG("HookTest: PCGfx_EndScene frame #%u (call #%u, arg=%d, Vblanks=%u, logicFrame=%u)",
            g_frames, g_calls, arg, game::Ref<uint32_t>(game::addr::Vblanks), logic);
    }
    g_windowLogicTicks += (logic - g_lastLogicCounter);
    g_lastLogicCounter = logic;
    g_lastFrame = now;
    ++g_windowFrames;

    const int every = g_config.hookTestSummaryEveryFrames;
    if (every > 0 && g_windowFrames >= static_cast<uint32_t>(every)) {
        const double secs = (now.QuadPart - g_windowStart.QuadPart) / static_cast<double>(g_freq.QuadPart);
        LOG("HookTest: %u frames in %.2fs = %.2f fps (worst frame %.1f ms), logic ticks %u = %.2f/s",
            g_windowFrames, secs, g_windowFrames / secs, g_windowMaxMs, g_windowLogicTicks,
            g_windowLogicTicks / secs);
        g_windowFrames = 0;
        g_windowLogicTicks = 0;
        g_windowMaxMs = 0.0;
        g_windowStart = now;
    }
}

}  // namespace

bool Install() {
    QueryPerformanceFrequency(&g_freq);
    if (!game::CheckBytes(game::addr::PCGfx_EndScene, kEndScenePrologue, sizeof(kEndScenePrologue))) {
        LOG("HookTest: PCGfx_EndScene prologue does not match; not hooking.");
        return false;
    }
    auto target = reinterpret_cast<LPVOID>(game::addr::PCGfx_EndScene);
    MH_STATUS st = MH_CreateHook(target, reinterpret_cast<LPVOID>(&Hook_EndScene),
                                 reinterpret_cast<LPVOID*>(&g_origEndScene));
    if (st != MH_OK) {
        LOG("HookTest: MH_CreateHook failed: %s", MH_StatusToString(st));
        return false;
    }
    st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("HookTest: MH_EnableHook failed: %s", MH_StatusToString(st));
        return false;
    }
    LOG("HookTest: hooked PCGfx_EndScene at 0x%08X", static_cast<unsigned>(game::addr::PCGfx_EndScene));
    return true;
}

void Uninstall() {
    if (g_origEndScene) {
        MH_DisableHook(reinterpret_cast<LPVOID>(game::addr::PCGfx_EndScene));
        LOG("HookTest: total %u EndScene calls, %u rendered frames", g_calls, g_frames);
    }
}

}  // namespace hooktest
