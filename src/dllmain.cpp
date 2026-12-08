// SpideyMod: hook DLL for Spider-Man (2000) PC, loaded as a dinput8.dll proxy.

#include <windows.h>

#include <MinHook.h>

#include <string>

#include "config.h"
#include "game.h"
#include "log.h"
#include "modules/module.h"

#ifndef SPIDEYMOD_VERSION
#define SPIDEYMOD_VERSION "0.5.0"
#endif

namespace {
bool g_mhInit = false;

std::string GameDir() {
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path, n);
    size_t slash = s.find_last_of("\\/");
    return slash == std::string::npos ? std::string(".") : s.substr(0, slash);
}

// The game opens data.pkr and media.pkr with fopen(..., "rb+"). On a read-only file (common after
// copying from a CD) that fails, the game keeps a null FILE* and crashes in PKR_ReadFile when it
// loads a level. Clear the read-only flag; if that is not allowed, say so in the log.
void FixReadOnlyArchives(const std::string& dir) {
    for (const char* name : {"data.pkr", "media.pkr"}) {
        const std::string path = dir + "\\" + name;
        const DWORD attr = GetFileAttributesA(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_READONLY)) continue;
        if (SetFileAttributesA(path.c_str(), attr & ~FILE_ATTRIBUTE_READONLY))
            LOG("%s was read-only; made it writable (the game crashes loading a level otherwise)", name);
        else
            LOG("WARNING: %s is read-only and could not be changed (error %lu). The game will crash when it "
                "loads a level: clear the Read-only box in the file's Properties.",
                name, GetLastError());
    }
}

void Startup() {
    const std::string dir = GameDir();
    g_config.Load(dir + "\\SpideyMod.ini");
    if (g_config.logEnabled) logx::Open((dir + "\\SpideyMod.log").c_str());
    LOG("SpideyMod %s loaded (built %s %s). Game dir: %s", SPIDEYMOD_VERSION, __DATE__, __TIME__, dir.c_str());
    FixReadOnlyArchives(dir);

    if (!game::IsSupportedExe()) {
        LOG("Unsupported SpideyPC.exe (expected base 0x400000 and timestamp 0x%08X). No hooks installed.",
            game::kExpectedTimestamp);
        return;
    }
    LOG("Exe check passed (retail v1.0 build).");

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK) {
        LOG("MH_Initialize failed: %s", MH_StatusToString(st));
        return;
    }
    g_mhInit = true;

    LOG("Module ErrorLog: %s", errorlog::Install() ? "installed" : "FAILED");
    LOG("Module AltTab: %s", alttab::Install() ? "installed" : "FAILED");

    if (g_config.hookTestEnabled) {
        LOG("Module HookTest: %s", hooktest::Install() ? "installed" : "FAILED");
    } else {
        LOG("Module HookTest: disabled in ini");
    }

    if (g_config.controllerEnabled) {
        LOG("Module Controller: %s", controller::Install(dir + "\\SpideyMod.ini") ? "installed" : "FAILED");
    } else {
        LOG("Module Controller: disabled in ini");
    }

    if (g_config.cameraEnabled) {
        LOG("Module Camera: %s", camera::Install(dir + "\\SpideyMod.ini") ? "installed" : "FAILED");
    } else {
        LOG("Module Camera: disabled in ini");
    }

    if (g_config.displayEnabled) {
        LOG("Module Display: %s", display::Install(dir + "\\SpideyMod.ini") ? "installed" : "FAILED");
    } else {
        LOG("Module Display: disabled in ini");
    }
}

void Shutdown() {
    if (g_mhInit) {
        display::Uninstall();
        camera::Uninstall();
        controller::Uninstall();
        hooktest::Uninstall();
        MH_Uninitialize();
    }
    LOG("SpideyMod unloading.");
    logx::Close();
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(module);
            Startup();
            break;
        case DLL_PROCESS_DETACH:
            // On process exit (reserved != nullptr) other threads are already gone; skip unhooking.
            if (reserved == nullptr) Shutdown();
            else {
                LOG("SpideyMod: process exiting.");
                logx::Close();
            }
            break;
    }
    return TRUE;
}
