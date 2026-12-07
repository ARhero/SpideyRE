// dinput8.dll proxy: forwards DirectInput8Create to the real system dinput8.dll.
// The game imports only DirectInput8Create from DINPUT8.dll.

#include <windows.h>
#include <unknwn.h>  // LPUNKNOWN (excluded by WIN32_LEAN_AND_MEAN)

#include <string>

#include "log.h"

namespace {
using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
HMODULE g_real = nullptr;
DirectInput8CreateFn g_realCreate = nullptr;

bool LoadReal() {
    if (g_realCreate) return true;
    char sysDir[MAX_PATH];
    UINT n = GetSystemDirectoryA(sysDir, MAX_PATH);  // SysWOW64 for a 32-bit process via WOW64 redirection
    if (n == 0 || n >= MAX_PATH) return false;
    std::string path = std::string(sysDir) + "\\dinput8.dll";
    g_real = LoadLibraryA(path.c_str());
    if (!g_real) {
        LOG("proxy: failed to load %s (error %lu)", path.c_str(), GetLastError());
        return false;
    }
    g_realCreate = reinterpret_cast<DirectInput8CreateFn>(GetProcAddress(g_real, "DirectInput8Create"));
    LOG("proxy: loaded real %s, DirectInput8Create=%p", path.c_str(), reinterpret_cast<void*>(g_realCreate));
    return g_realCreate != nullptr;
}
}  // namespace

extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut,
                                             LPUNKNOWN punkOuter) {
    if (!LoadReal()) return E_FAIL;
    HRESULT hr = g_realCreate(hinst, dwVersion, riidltf, ppvOut, punkOuter);
    LOG("proxy: DirectInput8Create(version=0x%04lX) -> 0x%08lX", dwVersion, static_cast<unsigned long>(hr));
    return hr;
}
