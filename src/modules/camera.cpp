// Camera module: free orbit camera on the mouse and the controller's right stick.
//
// How the game's camera works (retail v1.0):
//   CCamera_AI (0x417CB0) runs once per logic frame. In normal play (camera mode +0x2A0 == 3) it computes
//   an elevation angle into the global 0x548858 (atan2 of the camera's Y distance and XZ distance, 4096 =
//   full turn) and calls CCamera::CM_Normal (0x418E00, thiscall). CM_Normal builds the desired camera
//   position from the focus point (+0x104, follows Spider-Man), the yaw angle at camera+0x236 and the
//   elevation, rotated into the frame given by +0x234/+0x238 (non-zero while wall-crawling). Then
//   CCamera_MoveToDesiredPos (0x416B10) moves the camera there with collision and lag.
//   When +0x234/+0x238 are non-zero, CM_Normal re-derives +0x236 from the result.
//
// What this module does, driven by the mouse (DirectInput deltas from DXINPUT_PollMouse 0x501CC0,
// already free of Windows pointer acceleration) and the right stick:
//   - yaw: while the player steers, the module owns the camera's yaw (+0x236 and the master copy
//     0x56F1AC) and holds off CCamera::SetCamAngle (0x4178E0), the game's auto-follow. Movement is
//     camera-relative, so an offset on top of auto-follow would make Spider-Man run in circles.
//   - pitch: an offset added to 0x548858 around each CM_Normal call, then the game's value is restored.
// Both act in the camera's own frame, so they follow the wall-crawling "up". After RecenterDelay
// seconds without input the pitch eases back and the game's auto-follow is allowed to steer again.

#include <windows.h>

#include <MinHook.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace camera {
namespace {

constexpr uintptr_t kCMNormal = 0x00418E00;      // void __thiscall CCamera::CM_Normal()
constexpr uintptr_t kPollMouse = 0x00501CC0;     // int __cdecl DXINPUT_PollMouse(int* dx, int* dy)
constexpr uintptr_t kElevation = 0x00548858;     // i32, 4096 = full turn
constexpr uintptr_t kAppActive = 0x006B78F0;     // u32
constexpr uintptr_t kSetCamAngle = 0x004178E0;   // void __thiscall CCamera::SetCamAngle(i16 yaw, u16 frames)
constexpr uintptr_t kMasterYaw = 0x0056F1AC;     // i32, copied into camera+0x236 by CCamera_AI
constexpr uintptr_t kYawInterpFrames = 0x0056F254;  // i32, frames left of a SetCamAngle swing
constexpr size_t kOffYaw = 0x236;                // CCamera: i16 yaw (0..4095)
constexpr size_t kOffTiltA = 0x234;              // CCamera: i16, non-zero on walls
constexpr size_t kOffTiltB = 0x238;              // CCamera: i16, non-zero on walls

const uint8_t kCMNormalPrologue[] = {0x83, 0xEC, 0x70, 0xA1, 0x58, 0x88, 0x54, 0x00};
const uint8_t kSetCamAnglePrologue[] = {0x8B, 0xD1, 0x56, 0x8B, 0x82, 0xA0, 0x02, 0x00, 0x00};
const uint8_t kPollMousePrologue[] = {0x81, 0xEC, 0x44, 0x01, 0x00, 0x00, 0x53, 0x56};

constexpr float kUnitsPerDegree = 4096.0f / 360.0f;

struct Settings {
    bool mouse = true;
    float mouseSensitivity = 0.15f;  // degrees per mouse count
    bool rightStick = true;
    float stickSpeedYaw = 200.0f;    // degrees per second at full deflection
    float stickSpeedPitch = 120.0f;
    float stickDeadzone = 0.20f;
    bool invertY = false;
    bool invertX = false;
    float smoothing = 0.5f;          // 0 = raw, 0.9 = very smooth
    float pitchUp = 60.0f;           // limits of the pitch offset, degrees
    float pitchDown = 35.0f;
    float recenterDelay = 3.0f;      // seconds without input before easing back (0 = never)
    float recenterTime = 1.0f;       // seconds the ease-back takes
    bool log = false;
} S;

float ReadFloat(const char* key, float def, const char* ini) {
    char buf[64], defBuf[32];
    std::snprintf(defBuf, sizeof(defBuf), "%g", def);
    GetPrivateProfileStringA("Camera", key, defBuf, buf, sizeof(buf), ini);
    return static_cast<float>(std::atof(buf));
}
bool ReadBool(const char* key, bool def, const char* ini) {
    return GetPrivateProfileIntA("Camera", key, def ? 1 : 0, ini) != 0;
}

void LoadSettings(const std::string& iniPath) {
    const char* ini = iniPath.c_str();
    S.mouse = ReadBool("Mouse", S.mouse, ini);
    S.mouseSensitivity = ReadFloat("MouseSensitivity", S.mouseSensitivity, ini);
    S.rightStick = ReadBool("RightStick", S.rightStick, ini);
    S.stickSpeedYaw = ReadFloat("StickSpeedX", S.stickSpeedYaw, ini);
    S.stickSpeedPitch = ReadFloat("StickSpeedY", S.stickSpeedPitch, ini);
    S.stickDeadzone = ReadFloat("StickDeadzone", S.stickDeadzone, ini);
    S.invertY = ReadBool("InvertY", S.invertY, ini);
    S.invertX = ReadBool("InvertX", S.invertX, ini);
    S.smoothing = std::fmin(std::fmax(ReadFloat("Smoothing", S.smoothing, ini), 0.0f), 0.95f);
    S.pitchUp = ReadFloat("PitchUpLimit", S.pitchUp, ini);
    S.pitchDown = ReadFloat("PitchDownLimit", S.pitchDown, ini);
    S.recenterDelay = ReadFloat("RecenterDelay", S.recenterDelay, ini);
    S.recenterTime = std::fmax(ReadFloat("RecenterTime", S.recenterTime, ini), 0.05f);
    S.log = ReadBool("Log", S.log, ini);
}

// ---------------------------------------------------------------- state
// Mouse counts collected since the last camera update (game thread only).
long g_mouseX = 0, g_mouseY = 0;
// Yaw: while the player steers (input within RecenterDelay) the module owns the camera's actual yaw
// (g_absYaw, 4096 units per turn) and holds off the game's auto-follow (SetCamAngle). Steering the
// yaw only as an offset on top of auto-follow made Spider-Man run in circles: the game moves him
// relative to the camera and then swings the camera behind his new heading, plus the offset again.
// Pitch stays an offset on the game's elevation, which has no such feedback.
bool g_manual = false;
float g_absYaw = 0.0f;
float g_pitch = 0.0f;                      // degrees, added to the game's elevation
float g_velYaw = 0.0f, g_velPitch = 0.0f;  // smoothed input, degrees per update
bool g_everInput = false;
LARGE_INTEGER g_freq{}, g_last{}, g_lastInput{};
bool g_haveLast = false;

float Seconds(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return static_cast<float>(b.QuadPart - a.QuadPart) / static_cast<float>(g_freq.QuadPart);
}

void Update() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = g_haveLast ? Seconds(g_last, now) : 0.0f;
    // A long gap means we were out of normal camera mode (menu, cutscene): drop stale motion and
    // give the camera back to the game.
    if (!g_haveLast || dt > 0.25f) {
        dt = 0.0f;
        g_mouseX = g_mouseY = 0;
        g_velYaw = g_velPitch = 0.0f;
        g_manual = false;
    }
    g_last = now;
    g_haveLast = true;

    const bool active = game::Ref<uint32_t>(kAppActive) != 0;
    float dYaw = 0.0f, dPitch = 0.0f;
    if (active && S.mouse) {
        dYaw += g_mouseX * S.mouseSensitivity;
        dPitch += g_mouseY * S.mouseSensitivity;
    }
    g_mouseX = g_mouseY = 0;

    float sx = 0.0f, sy = 0.0f;
    if (active && S.rightStick && controller::GetRightStick(sx, sy)) {
        const float mag = std::sqrt(sx * sx + sy * sy);
        if (mag > S.stickDeadzone) {
            const float scale = (std::fmin(mag, 1.0f) - S.stickDeadzone) / (1.0f - S.stickDeadzone) / mag;
            // Square the response for finer control near the centre.
            const float rx = sx * scale, ry = sy * scale;
            const float curve = std::sqrt(rx * rx + ry * ry);
            dYaw += rx * curve * S.stickSpeedYaw * dt;
            dPitch += -ry * curve * S.stickSpeedPitch * dt;  // stick up = look up
        }
    }
    if (S.invertX) dYaw = -dYaw;
    if (S.invertY) dPitch = -dPitch;

    // Exponential smoothing of the per-update motion.
    const float k = 1.0f - S.smoothing;
    g_velYaw += (dYaw - g_velYaw) * k;
    g_velPitch += (dPitch - g_velPitch) * k;
    if (std::fabs(g_velYaw) < 1e-3f) g_velYaw = 0.0f;
    if (std::fabs(g_velPitch) < 1e-3f) g_velPitch = 0.0f;

    const bool input = std::fabs(dYaw) > 1e-4f || std::fabs(dPitch) > 1e-4f;
    if (input) {
        g_lastInput = now;
        g_everInput = true;
    }
    const bool steering = g_velYaw != 0.0f || g_velPitch != 0.0f;
    const bool idle = !input && !steering && Seconds(g_lastInput, now) > S.recenterDelay;
    // RecenterDelay=0: once the player has touched the camera, keep it until a menu/cutscene.
    if (input || steering) g_manual = true;
    else if (S.recenterDelay > 0.0f && idle) g_manual = false;

    g_pitch += g_velPitch;
    g_pitch = std::fmax(-S.pitchUp, std::fmin(S.pitchDown, g_pitch));

    // Ease the pitch back to the game's own angle after a while without input.
    if (S.recenterDelay > 0.0f && idle && dt > 0.0f) {
        const float f = std::fmin(dt / S.recenterTime * 3.0f, 1.0f);  // ~95% back after RecenterTime
        g_pitch -= g_pitch * f;
        if (std::fabs(g_pitch) < 0.05f) g_pitch = 0.0f;
    }
}

// ---------------------------------------------------------------- hooks
using CMNormalFn = void(__fastcall*)(void* self, void* edx);
using SetCamAngleFn = void(__fastcall*)(void* self, void* edx, int16_t yaw, uint16_t frames);
using PollMouseFn = int(__cdecl*)(int*, int*);
CMNormalFn g_origCMNormal = nullptr;
SetCamAngleFn g_origSetCamAngle = nullptr;
PollMouseFn g_origPollMouse = nullptr;
DWORD g_lastLog = 0;
bool g_wasManual = false;
unsigned g_blockedSetCamAngle = 0;

void __fastcall Hook_CMNormal(void* self, void* edx) {
    Update();
    const auto cam = reinterpret_cast<uintptr_t>(self);
    auto& yaw = *reinterpret_cast<int16_t*>(cam + kOffYaw);
    auto& elev = game::Ref<int32_t>(kElevation);
    const bool onWall = *reinterpret_cast<int16_t*>(cam + kOffTiltA) != 0 ||
                        *reinterpret_cast<int16_t*>(cam + kOffTiltB) != 0;

    if (g_manual) {
        // Take the yaw over from wherever the game's camera is right now, so nothing jumps.
        if (!g_wasManual) g_absYaw = static_cast<float>(yaw & 0xFFF);
        g_absYaw += g_velYaw * kUnitsPerDegree;
        g_absYaw = std::fmod(g_absYaw, 4096.0f);
        if (g_absYaw < 0.0f) g_absYaw += 4096.0f;
        const int16_t y = static_cast<int16_t>(static_cast<int>(g_absYaw) & 0xFFF);
        yaw = y;
        game::Ref<int32_t>(kMasterYaw) = y;    // CCamera_AI copies this into +0x236 every frame
        game::Ref<int32_t>(kYawInterpFrames) = 0;  // cancel a SetCamAngle swing in progress
    }
    g_wasManual = g_manual;

    const int pitchUnits = static_cast<int>(std::lround(g_pitch * kUnitsPerDegree));
    const int32_t gameElev = elev;
    elev = gameElev + pitchUnits;
    g_origCMNormal(self, edx);
    elev = gameElev;

    // On walls CM_Normal re-derives +0x236 from the resulting orientation; keep ours in step with it.
    if (g_manual && onWall) {
        g_absYaw = static_cast<float>(yaw & 0xFFF);
        game::Ref<int32_t>(kMasterYaw) = yaw & 0xFFF;
    }

    if (S.log) {
        DWORD t = GetTickCount();
        if (t - g_lastLog > 500) {
            g_lastLog = t;
            LOG("Camera: %s yaw %d pitch offset %.1f deg (elev %d%s, auto-follow calls held %u)",
                g_manual ? "player" : "game", yaw & 0xFFF, g_pitch, gameElev, onWall ? ", wall" : "",
                g_blockedSetCamAngle);
        }
    }
}

// CCamera::SetCamAngle: the game's auto-follow (SpideyAI0 swings the camera toward Spider-Man's heading)
// plus a few scripted calls. Held off while the player is steering the camera.
void __fastcall Hook_SetCamAngle(void* self, void* edx, int16_t yaw, uint16_t frames) {
    if (g_manual) {
        ++g_blockedSetCamAngle;
        return;
    }
    g_origSetCamAngle(self, edx, yaw, frames);
}

int __cdecl Hook_PollMouse(int* dx, int* dy) {
    const int r = g_origPollMouse(dx, dy);
    if (r && dx && dy) {
        g_mouseX += *dx;
        g_mouseY += *dy;
    }
    return r;
}

bool HookOne(uintptr_t addr, const uint8_t* prologue, size_t len, void* detour, void** orig, const char* name) {
    if (!game::CheckBytes(addr, prologue, len)) {
        LOG("Camera: %s prologue mismatch at 0x%08X; not hooking", name, static_cast<unsigned>(addr));
        return false;
    }
    auto target = reinterpret_cast<LPVOID>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("Camera: hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace

bool Install(const std::string& iniPath) {
    LoadSettings(iniPath);
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_lastInput);
    LOG("Camera: mouse %s (%.3f deg/count), right stick %s (%.0f/%.0f deg/s, deadzone %.2f), invertY %d, "
        "smoothing %.2f, pitch limits up %.0f down %.0f, recenter after %.1f s over %.1f s",
        S.mouse ? "on" : "off", S.mouseSensitivity, S.rightStick ? "on" : "off", S.stickSpeedYaw,
        S.stickSpeedPitch, S.stickDeadzone, S.invertY ? 1 : 0, S.smoothing, S.pitchUp, S.pitchDown,
        S.recenterDelay, S.recenterTime);
    if (!HookOne(kCMNormal, kCMNormalPrologue, sizeof(kCMNormalPrologue), reinterpret_cast<void*>(&Hook_CMNormal),
                 reinterpret_cast<void**>(&g_origCMNormal), "CCamera::CM_Normal"))
        return false;
    if (!HookOne(kSetCamAngle, kSetCamAnglePrologue, sizeof(kSetCamAnglePrologue),
                 reinterpret_cast<void*>(&Hook_SetCamAngle), reinterpret_cast<void**>(&g_origSetCamAngle),
                 "CCamera::SetCamAngle"))
        LOG("Camera: auto-follow can't be held off; turning while running may drift");
    if (S.mouse &&
        !HookOne(kPollMouse, kPollMousePrologue, sizeof(kPollMousePrologue), reinterpret_cast<void*>(&Hook_PollMouse),
                 reinterpret_cast<void**>(&g_origPollMouse), "DXINPUT_PollMouse"))
        LOG("Camera: mouse look unavailable");
    return true;
}

void Uninstall() {}

}  // namespace camera
