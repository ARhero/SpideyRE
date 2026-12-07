#pragma once

// Each feature lives in its own module with Install()/Uninstall().
// Install() returns false (and logs why) if the module could not hook safely.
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
}
