// ErrorLog module: writes the game's own DirectDraw/Direct3D and DirectInput error reports and the
// window's focus changes into SpideyMod.log. Changes no game behaviour.
//
// The game checks most graphics/input calls with a helper that names the error code (0x4FC820 for
// DirectDraw/Direct3D, 0x4FC240 for DirectInput, both cdecl(HRESULT, const char* file, int line)) and,
// for a failure, then shuts down (0x5001B0) and exits. Its message goes to a debug channel nobody
// sees, so a closing game leaves no trace; this records it.

#include <windows.h>

#include <MinHook.h>

#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace errorlog {
namespace {

constexpr uintptr_t kDxError = 0x004FC820;     // void __cdecl DXERR_Report(HRESULT, const char*, int)
constexpr uintptr_t kInputError = 0x004FC240;  // void __cdecl DXINPUT_Report(HRESULT, const char*, int)
constexpr uintptr_t kWndProc = 0x005152B0;     // LRESULT CALLBACK SpideyWndProc(HWND, UINT, WPARAM, LPARAM)

const uint8_t kDxErrorPrologue[] = {0x8B, 0x4C, 0x24, 0x04, 0x81, 0xF9, 0x47, 0x02, 0x76, 0x88};
const uint8_t kInputErrorPrologue[] = {0x8B, 0x4C, 0x24, 0x04, 0x81, 0xF9, 0x06, 0x00, 0x07, 0x80};
const uint8_t kWndProcPrologue[] = {0x53, 0x8B, 0x5C, 0x24, 0x08, 0x56, 0x8B, 0x74, 0x24, 0x10};

using ReportFn = void(__cdecl*)(HRESULT, const char*, int);
using WndProcFn = LRESULT(CALLBACK*)(HWND, UINT, WPARAM, LPARAM);
ReportFn g_origDx = nullptr;
ReportFn g_origInput = nullptr;
WndProcFn g_origWndProc = nullptr;

const char* FileName(const char* path) {
    if (!path || IsBadStringPtrA(path, MAX_PATH)) return "?";
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

void __cdecl Hook_DxError(HRESULT hr, const char* file, int line) {
    LOG("ErrorLog: game reports graphics error 0x%08lX (%s line %d)%s", static_cast<unsigned long>(hr),
        FileName(file), line, FAILED(hr) ? "; the game exits on this" : "");
    g_origDx(hr, file, line);
}

void __cdecl Hook_InputError(HRESULT hr, const char* file, int line) {
    LOG("ErrorLog: game reports input error 0x%08lX (%s line %d)%s", static_cast<unsigned long>(hr),
        FileName(file), line, FAILED(hr) ? "; the game exits on this" : "");
    g_origInput(hr, file, line);
}

LRESULT CALLBACK Hook_WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ACTIVATE:
            LOG("ErrorLog: game window %s", LOWORD(wp) == WA_INACTIVE ? "lost focus" : "got focus");
            break;
        case WM_ACTIVATEAPP:
            LOG("ErrorLog: game %s", wp ? "activated" : "deactivated (switched away)");
            break;
        case WM_CLOSE:
            LOG("ErrorLog: game window asked to close (WM_CLOSE)");
            break;
        case WM_DESTROY:
            LOG("ErrorLog: game window destroyed");
            break;
        default:
            break;
    }
    return g_origWndProc(hwnd, msg, wp, lp);
}

bool HookOne(uintptr_t addr, const uint8_t* prologue, size_t len, void* detour, void** orig, const char* name) {
    if (!game::CheckBytes(addr, prologue, len)) {
        LOG("ErrorLog: %s prologue does not match; not hooking.", name);
        return false;
    }
    auto* target = reinterpret_cast<void*>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("ErrorLog: hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace

bool Install() {
    bool ok = HookOne(kDxError, kDxErrorPrologue, sizeof(kDxErrorPrologue), reinterpret_cast<void*>(&Hook_DxError),
                      reinterpret_cast<void**>(&g_origDx), "graphics error report");
    ok &= HookOne(kInputError, kInputErrorPrologue, sizeof(kInputErrorPrologue),
                  reinterpret_cast<void*>(&Hook_InputError), reinterpret_cast<void**>(&g_origInput),
                  "input error report");
    ok &= HookOne(kWndProc, kWndProcPrologue, sizeof(kWndProcPrologue), reinterpret_cast<void*>(&Hook_WndProc),
                  reinterpret_cast<void**>(&g_origWndProc), "window procedure");
    return ok;
}

}  // namespace errorlog
