#include "config.h"

#include <windows.h>

Config g_config;

namespace {
bool ReadBool(const char* sec, const char* key, bool def, const char* ini) {
    return GetPrivateProfileIntA(sec, key, def ? 1 : 0, ini) != 0;
}
int ReadInt(const char* sec, const char* key, int def, const char* ini) {
    return static_cast<int>(GetPrivateProfileIntA(sec, key, def, ini));
}
}  // namespace

void Config::Load(const std::string& iniPath) {
    const char* ini = iniPath.c_str();
    logEnabled = ReadBool("General", "Log", logEnabled, ini);

    hookTestEnabled = ReadBool("HookTest", "Enabled", hookTestEnabled, ini);
    hookTestLogFirstCalls = ReadInt("HookTest", "LogFirstCalls", hookTestLogFirstCalls, ini);
    hookTestSummaryEveryFrames =
        ReadInt("HookTest", "SummaryEveryFrames", hookTestSummaryEveryFrames, ini);

    controllerEnabled = ReadBool("Controller", "Enabled", controllerEnabled, ini);
    cameraEnabled = ReadBool("Camera", "Enabled", cameraEnabled, ini);
    displayEnabled = ReadBool("Display", "Enabled", displayEnabled, ini);
}
