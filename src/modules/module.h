#pragma once

// Each feature lives in its own module with Install()/Uninstall().
// Install() returns false (and logs why) if the module could not hook safely.
// Logs the game's own graphics/input error reports and window focus changes (always on).
namespace errorlog {
bool Install();
}

// Restores lost DirectDraw surfaces so Alt+Tab does not close the game (always on).
namespace alttab {
bool Install();
// alttab owns the DXPOLY_BeginScene hook (MinHook allows one per function); modules that draw right
// after BeginScene register here. Returns false if that hook is not active.
bool SetAfterBeginScene(void (*fn)());
}

namespace hooktest {
bool Install();
void Uninstall();
}

#include <string>

namespace controller {
bool Install(const std::string& iniPath);
void Uninstall();
// Latest right-stick position (-1..1, up = +y) while an XInput pad is active; false otherwise.
bool GetRightStick(float& x, float& y);
}

// DualShock 4 / DualSense read straight from HID (used by controller when no XInput pad is found).
#include <xinput.h>
namespace sonypad {
bool Start();
void Stop();
bool Poll(XINPUT_STATE& st);
void SetRumble(WORD bigMotor, WORD smallMotor);
const char* Name();
}

namespace camera {
bool Install(const std::string& iniPath);
void Uninstall();
}

namespace display {
bool Install(const std::string& iniPath);
void Uninstall();
}

// Widescreen front end (installed by display).
namespace widemenu {
bool Install(const std::string& iniPath);
void Uninstall();
bool InShell();
// The name being typed while Shell_InputName runs (8 chars, '.' = empty), or nullptr.
char* NameBuffer();
}
