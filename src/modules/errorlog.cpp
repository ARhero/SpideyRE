// ErrorLog module: writes the game's own DirectDraw/Direct3D and DirectInput error reports and the
// window's focus changes into SpideyMod.log. Changes no game behaviour.
//
// The game checks most graphics/input calls with a helper that names the error code (0x4FC820 for
// DirectDraw/Direct3D, 0x4FC240 for DirectInput, both cdecl(HRESULT, const char* file, int line)) and,
// for a failure, then shuts down (0x5001B0) and exits. Its message goes to a debug channel nobody
// sees, so a closing game leaves no trace; this records it.
//
// It also logs access violations (the first few): where they happened and the return addresses
// found on the stack, as module+offset, so a crash can be traced to the game, a DLL or the mod.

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

// "module+0xOFFSET" for a code address, or "" when it is not inside a loaded module.
bool DescribeAddress(uintptr_t a, char* out, size_t n) {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(a), &mod) || !mod)
        return false;
    char path[MAX_PATH];
    if (!GetModuleFileNameA(mod, path, MAX_PATH)) return false;
    wsprintfA(out, "%s+0x%lX", FileName(path), static_cast<unsigned long>(a - reinterpret_cast<uintptr_t>(mod)));
    (void)n;
    return true;
}

LONG CALLBACK CrashHandler(EXCEPTION_POINTERS* ep) {
    static volatile LONG count = 0;
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    static thread_local bool busy = false;  // IsBadReadPtr below raises (and handles) its own faults
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || busy) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&count) > 5) return EXCEPTION_CONTINUE_SEARCH;
    struct Guard {
        Guard() { busy = true; }
        ~Guard() { busy = false; }
    } guard;
    const CONTEXT* c = ep->ContextRecord;
    char where[MAX_PATH + 32] = "?";
    DescribeAddress(c->Eip, where, sizeof(where));
    LOG("ErrorLog: access violation at %08lX (%s), %s address %08lX; EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX "
        "ESI=%08lX EDI=%08lX EBP=%08lX ESP=%08lX",
        static_cast<unsigned long>(c->Eip), where, er->ExceptionInformation[0] == 1 ? "writing" : "reading",
        static_cast<unsigned long>(er->ExceptionInformation[1]), c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi,
        c->Ebp, c->Esp);
    // Return addresses: stack words that point just after a CALL inside a loaded module.
    const auto* sp = reinterpret_cast<const uintptr_t*>(c->Esp);
    int found = 0;
    for (int i = 0; i < 1024 && found < 24; ++i) {
        if (IsBadReadPtr(sp + i, sizeof(uintptr_t))) break;
        const uintptr_t v = sp[i];
        if (v < 0x10000 || IsBadReadPtr(reinterpret_cast<const void*>(v - 6), 6)) continue;
        const auto* b = reinterpret_cast<const uint8_t*>(v);
        const bool afterCall = b[-5] == 0xE8 || b[-6] == 0xFF || b[-2] == 0xFF || b[-3] == 0xFF;
        if (!afterCall) continue;
        char desc[MAX_PATH + 32];
        if (!DescribeAddress(v, desc, sizeof(desc))) continue;
        LOG("ErrorLog:   [esp+%03X] %08lX %s", i * 4, static_cast<unsigned long>(v), desc);
        ++found;
    }
    return EXCEPTION_CONTINUE_SEARCH;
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
    AddVectoredExceptionHandler(0, &CrashHandler);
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
