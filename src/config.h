#pragma once

#include <string>

// All settings come from SpideyMod.ini next to the game exe.
// Each feature module has its own [Section] with an Enabled switch.
struct Config {
    // [General]
    bool logEnabled = true;

    // [HookTest]  first-build smoke test: hooks PCGfx_EndScene and logs frames
    bool hookTestEnabled = true;
    int hookTestLogFirstCalls = 5;      // log this many individual calls
    int hookTestSummaryEveryFrames = 600;  // then a timing summary every N frames (0 = off)

    // [Controller]  XInput pads; the module reads its own detailed settings from the ini
    bool controllerEnabled = true;

    // [Camera]  mouse / right-stick orbit camera; detailed settings read by the module
    bool cameraEnabled = true;

    // [Display]  extra resolutions + widescreen FOV; detailed settings read by the module
    bool displayEnabled = true;

    void Load(const std::string& iniPath);
};

extern Config g_config;
