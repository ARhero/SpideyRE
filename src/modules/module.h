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
}
