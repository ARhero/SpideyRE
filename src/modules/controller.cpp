// Controller module: XInput (Xbox / Steam Input) controller support with rumble.
//
// How the game reads a pad (retail v1.0):
//   Pad_Update (0x505720) -> PCINPUT_GetMappedStates (0x50A190) -> DXINPUT_PollController (0x501E50)
//   DXINPUT_PollController(int* x, int* y, int* pov) reads one DirectInput joystick (buffered) and
//   writes X/Y (+-1000), POV (hundredths of a degree, -1 = centred) and the button-state array
//   0x6B7A34[32] (0xFF just pressed, 0x7F held, 0x80 just released, 0 up).
//   Menus (PCSHELL_CheckTriggers 0x50C180) read the same globals/array directly.
//   Game actions are bound to DirectInput button indices in the table at 0x568408
//   ({u32 action, u32 button}..., 0x4000 = unbound, 0x8000 terminates).
//
// What this module does while an XInput pad is connected and the game window is active:
//   - replaces DXINPUT_PollController: left stick -> X/Y, D-pad -> POV, and for each game action
//     the XInput buttons bound to it in the ini press the DirectInput button index the game's own
//     table uses for that action. The game's table and saved settings are never modified.
//   - rumble: Pad_ActuatorOn (0x4794D0) gives motor (0 small / 1 big), strength and duration;
//     we drive XInput motors and suppress the game's fixed-strength DirectInput sine effect
//     (start 0x505970 / stop 0x505990).
// With no XInput pad connected, everything falls through to the original DirectInput code.

#include <windows.h>
#include <intrin.h>
#include <xinput.h>

#include <MinHook.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "game.h"
#include "log.h"
#include "modules/module.h"

namespace controller {
namespace {

// ---------------------------------------------------------------- game addresses
constexpr uintptr_t kPollController = 0x00501E50;   // int __cdecl(int* x, int* y, int* pov)
constexpr uintptr_t kPadActuatorOn = 0x004794D0;    // void __cdecl(u8 port, u16 durVblanks, u8 motor, u8 strength)
constexpr uintptr_t kFFStart = 0x00505970;          // int __cdecl(...) starts DI sine effect (2000, 5.0f)
constexpr uintptr_t kFFStop = 0x00505990;           // int __cdecl(...) stops DI effect
constexpr uintptr_t kButtonStates = 0x006B7A34;     // u8[32]
constexpr uintptr_t kControllerMap = 0x00568408;    // {u32 action, u32 button}[], 0x8000-terminated
constexpr uintptr_t kAppActive = 0x006B78F0;        // u32, set from WM_ACTIVATE in SpideyWndProc
constexpr uintptr_t kIsKeyPressed = 0x0050A650;     // u32 __cdecl(u32 dikKey, int justPressed)
constexpr uintptr_t kKeyCaptureBegin = 0x0050D2F0;  // keyboard Controller Config screen: polls every key
constexpr uintptr_t kKeyCaptureEnd = 0x0050D880;
constexpr uintptr_t kMechList = 0x006A9038;         // CPlayer* (Spider-Man)
constexpr uintptr_t kBaddyList = 0x0056E990;        // CBaddy* list head, linked through CItem::mNextItem
constexpr size_t kOffNextItem = 0x20;               // CItem::mNextItem
constexpr size_t kOffHealth = 0xE2;                 // CBody::mHealth (i16)
constexpr size_t kOffMaxHealth = 0xEF0;             // CPlayer::mMaxHealth (i32)
constexpr uintptr_t kDrawCursor = 0x0050C470;      // void __cdecl(): draws lti\cursor.bmp at the menu mouse spot
constexpr uintptr_t kMouseOn = 0x0050A990;         // u32 __cdecl(): menu cursor flag 0xAC0A0C (cursor draws only)
constexpr uintptr_t kCursorX = 0x00AC0900;         // menu mouse position (int), moved by 0x50A8A0
constexpr uintptr_t kCursorY = 0x00AC0904;
constexpr uintptr_t kJoyButtonCount = 0x006B7A58;  // u32, set by the DI joystick enum at startup; Options shows
                                                   // "joystick configuration" only when non-zero (0x502210)
constexpr uintptr_t kKeyStates = 0x006B792C;       // u8[256] by DIK: 0xFF pressed this poll, 0x7F held, 0x80 released
constexpr uintptr_t kKeyName = 0x00501550;        // void __cdecl(u32 dik, char* out): copies the key's name
constexpr uintptr_t kKeyboardMap = 0x00568398;     // {u32 action, u32 dik}[], 0x8000-terminated
constexpr uintptr_t kHintKeyRet1 = 0x004E0F88;     // hint text rewrite (0x4E0210): "%s" names, 12-byte buffers
constexpr uintptr_t kHintKeyRet2 = 0x004E0F9D;
constexpr uint32_t kDikEscape = 0x01;
constexpr uint32_t kDikReturn = 0x1C;
constexpr uint32_t kUnbound = 0x4000;
constexpr uint32_t kTableEnd = 0x8000;
constexpr int kNumButtons = 32;

const uint8_t kPollPrologue[] = {0x81, 0xEC, 0x44, 0x01, 0x00, 0x00, 0x56, 0x57};
const uint8_t kActuatorPrologue[] = {0x8B, 0x4C, 0x24, 0x04, 0x8B, 0x44, 0x24, 0x08};
const uint8_t kFFStartPrologue[] = {0x68, 0x00, 0x00, 0xA0, 0x40, 0x68, 0xD0, 0x07, 0x00, 0x00};
const uint8_t kFFStopPrologue[] = {0xE8, 0x1B, 0x51, 0x00, 0x00, 0x33, 0xC0, 0xC3};
const uint8_t kIsKeyPressedPrologue[] = {0x8B, 0x44, 0x24, 0x08, 0x85, 0xC0, 0x74, 0x17};
const uint8_t kDrawCursorPrologue[] = {0xF6, 0x05, 0x8C, 0x98, 0xE0, 0x02, 0x10};  // test byte [0x2E0988C],0x10
const uint8_t kMouseOnPrologue[] = {0xA1, 0x0C, 0x0A, 0xAC, 0x00, 0x25, 0xFF, 0x00, 0x00, 0x00, 0xC3};  // mov eax,[0xAC0A0C]; and eax,0xFF; ret
const uint8_t kKeyNamePrologue[] = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x25, 0xFF, 0x00, 0x00, 0x00};

// ---------------------------------------------------------------- XInput (loaded at runtime)
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using XInputSetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
XInputGetStateFn pGetState = nullptr;
XInputSetStateFn pSetState = nullptr;

bool LoadXInput() {
    const char* dlls[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
    for (const char* name : dlls) {
        HMODULE h = LoadLibraryA(name);
        if (!h) continue;
        pGetState = reinterpret_cast<XInputGetStateFn>(GetProcAddress(h, "XInputGetState"));
        pSetState = reinterpret_cast<XInputSetStateFn>(GetProcAddress(h, "XInputSetState"));
        if (pGetState && pSetState) {
            LOG("Controller: using %s", name);
            return true;
        }
        FreeLibrary(h);
    }
    LOG("Controller: no XInput DLL found");
    return false;
}

// ---------------------------------------------------------------- mapping
enum PadButton : int {
    PB_A, PB_B, PB_X, PB_Y, PB_LB, PB_RB, PB_LT, PB_RT, PB_BACK, PB_START, PB_LS, PB_RS,
    PB_DUP, PB_DDOWN, PB_DLEFT, PB_DRIGHT, PB_COUNT
};
const char* kPadButtonNames[PB_COUNT] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start",
                                         "LS", "RS", "DPadUp", "DPadDown", "DPadLeft", "DPadRight"};

struct ActionDef {
    const char* iniKey;
    uint32_t bit;
    const char* defaultButtons;
};
// Bits from the game's action table (0x568690) and Pad_Update (0x505720).
const ActionDef kActions[] = {
    {"Jump", 0x0010, "A"},      {"Kick", 0x0020, "B"},     {"Punch", 0x0040, "X"},
    {"Web", 0x0080, "Y"},       {"Aim", 0x0100, "LT"},     {"Zipline", 0x0200, "RB"},
    {"Swing", 0x0400, "RT"},    {"Start", 0x1000, "Start"}, {"Select", 0x2000, "none"},
};
constexpr int kNumActions = sizeof(kActions) / sizeof(kActions[0]);

struct Binding {
    uint32_t actionBit;
    const char* name;
    uint32_t padMask;  // bit i set = PadButton i triggers this action
};
std::vector<Binding> g_bindings;
std::string g_iniPath;

// ---------------------------------------------------------------- settings
struct Settings {
    int index = -1;              // -1 = first connected pad
    float stickDeadzone = 0.25f;
    bool stick8Way = true;
    float triggerThreshold = 0.30f;
    bool leftStick = true;
    bool dpad = true;
    bool rumble = true;
    float rumbleStrength = 1.0f;
    float smallMotorStrength = 0.5f;
    bool logInput = false;
    bool hitRumble = true;         // our own rumble when Spider-Man lands a hit or gets hurt
    float hitRumbleStrength = 1.0f;
    uint32_t menuConfirmMask = 0;  // pad buttons that also count as the Enter key (intros, title, menus)
    uint32_t menuBackMask = 0;     // pad buttons that also count as the Esc key
    bool hideMenuCursor = true;    // hide the menu mouse cursor after pad input until the mouse moves
    bool hintButtonNames = true;   // in-game hints name pad buttons instead of keyboard keys
    int buttonStyle = 0;           // hint button names: 0 auto-detect, 1 Xbox, 2 PlayStation
    bool playStationPads = true;   // read DualShock 4 / DualSense directly when there's no XInput pad
    int menuRepeatDelay = 400;     // ms a direction is held before menus start repeating it (0 = never)
    int menuRepeatRate = 120;      // ms between repeats after that
} S;

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

uint32_t ParseButtons(const std::string& value, const char* actionName) {
    uint32_t mask = 0;
    size_t start = 0;
    while (start <= value.size()) {
        size_t comma = value.find(',', start);
        std::string tok = Trim(value.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (!tok.empty() && _stricmp(tok.c_str(), "none") != 0) {
            bool found = false;
            for (int i = 0; i < PB_COUNT; ++i) {
                if (_stricmp(tok.c_str(), kPadButtonNames[i]) == 0) {
                    mask |= 1u << i;
                    found = true;
                }
            }
            if (!found) LOG("Controller: [ControllerMapping] %s: unknown button '%s' ignored", actionName, tok.c_str());
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return mask;
}

float ReadFloat(const char* sec, const char* key, float def, const char* ini) {
    char buf[64];
    char defBuf[32];
    std::snprintf(defBuf, sizeof(defBuf), "%g", def);
    GetPrivateProfileStringA(sec, key, defBuf, buf, sizeof(buf), ini);
    return static_cast<float>(std::atof(buf));
}

void LoadSettings(const std::string& iniPath) {
    const char* ini = iniPath.c_str();
    char buf[256];
    S.index = static_cast<int>(GetPrivateProfileIntA("Controller", "ControllerIndex", -1, ini));
    if (S.index < -1 || S.index > 3) S.index = -1;
    S.stickDeadzone = ReadFloat("Controller", "StickDeadzone", S.stickDeadzone, ini);
    GetPrivateProfileStringA("Controller", "StickMode", "8way", buf, sizeof(buf), ini);
    S.stick8Way = _stricmp(Trim(buf).c_str(), "raw") != 0;
    S.triggerThreshold = ReadFloat("Controller", "TriggerThreshold", S.triggerThreshold, ini);
    S.menuRepeatDelay = static_cast<int>(GetPrivateProfileIntA("Controller", "MenuRepeatDelay", S.menuRepeatDelay, ini));
    S.menuRepeatRate = static_cast<int>(GetPrivateProfileIntA("Controller", "MenuRepeatRate", S.menuRepeatRate, ini));
    if (S.menuRepeatDelay < 0) S.menuRepeatDelay = 0;
    if (S.menuRepeatRate < 30) S.menuRepeatRate = 30;
    S.leftStick = GetPrivateProfileIntA("Controller", "LeftStickMovesSpidey", 1, ini) != 0;
    S.dpad = GetPrivateProfileIntA("Controller", "DPadMovesSpidey", 1, ini) != 0;
    S.rumble = GetPrivateProfileIntA("Controller", "Rumble", 1, ini) != 0;
    S.rumbleStrength = GetPrivateProfileIntA("Controller", "RumbleStrength", 100, ini) / 100.0f;
    S.smallMotorStrength = GetPrivateProfileIntA("Controller", "SmallMotorStrength", 50, ini) / 100.0f;
    S.logInput = GetPrivateProfileIntA("Controller", "LogInput", 0, ini) != 0;
    S.hitRumble = GetPrivateProfileIntA("Controller", "HitRumble", 1, ini) != 0;
    S.hitRumbleStrength = GetPrivateProfileIntA("Controller", "HitRumbleStrength", 100, ini) / 100.0f;
    GetPrivateProfileStringA("Controller", "MenuConfirm", "A,Start", buf, sizeof(buf), ini);
    S.menuConfirmMask = ParseButtons(buf, "MenuConfirm");
    GetPrivateProfileStringA("Controller", "MenuBack", "Back", buf, sizeof(buf), ini);
    S.menuBackMask = ParseButtons(buf, "MenuBack");
    S.hideMenuCursor = GetPrivateProfileIntA("Controller", "HideMenuCursor", 1, ini) != 0;
    S.hintButtonNames = GetPrivateProfileIntA("Controller", "HintButtonNames", 1, ini) != 0;
    S.playStationPads = GetPrivateProfileIntA("Controller", "PlayStationPads", 1, ini) != 0;
    GetPrivateProfileStringA("Controller", "ButtonStyle", "auto", buf, sizeof(buf), ini);
    {
        const std::string style = Trim(buf);
        if (_stricmp(style.c_str(), "xbox") == 0) S.buttonStyle = 1;
        else if (_stricmp(style.c_str(), "playstation") == 0) S.buttonStyle = 2;
        else S.buttonStyle = 0;
    }

    g_bindings.clear();
    for (const ActionDef& a : kActions) {
        GetPrivateProfileStringA("ControllerMapping", a.iniKey, a.defaultButtons, buf, sizeof(buf), ini);
        g_bindings.push_back({a.bit, a.iniKey, ParseButtons(buf, a.iniKey)});
    }
}

// ---------------------------------------------------------------- game table lookup
uint32_t GameButtonForAction(uint32_t action) {
    auto entry = reinterpret_cast<const uint32_t*>(kControllerMap);
    for (int i = 0; i < 32 && entry[0] != kTableEnd; ++i, entry += 2) {
        if (entry[0] == action) return entry[1];
    }
    return kUnbound;
}

// ---------------------------------------------------------------- pad state
int g_slot = -1;             // connected XInput slot, -1 none
DWORD g_lastScan = 0;
WORD g_lastLeft = 0, g_lastRight = 0;  // rumble last sent to the pad
uint32_t g_prevPadMask = 0;
bool g_prevVirtual[kNumButtons] = {};
uint32_t g_warnedUnbound = 0;
bool g_wasActive = false;
// Keyboard-style state (0xFF just pressed, 0x7F held, 0x80 just released, 0 up) of the pad's
// Enter / Esc stand-ins, updated every controller poll.
uint8_t g_enterState = 0, g_escState = 0;
// Right stick, -1..1 (up = +y), published for the camera module.
float g_rightX = 0.0f, g_rightY = 0.0f;
bool g_rightValid = false;
// Menu cursor: hidden once the pad is used, shown again as soon as the mouse moves it.
// Which device you used last: drives the menu cursor and whether hints name pad buttons or keys.
bool g_padInputLast = false;
int g_lastCursorX = 0, g_lastCursorY = 0;
int g_lastResX = 0, g_lastResY = 0;  // screen mode when the cursor position was last seen
bool g_sonyPad = false;  // a PlayStation controller is connected (checked when the pad connects)
bool DetectSonyPad();

void SetPadInputLast(bool pad) {
    if (pad != g_padInputLast && S.logInput) LOG("Controller: now using %s", pad ? "the pad" : "keyboard/mouse");
    g_padInputLast = pad;
}

uint8_t NextKeyState(uint8_t prev, bool down) {
    const bool was = (prev & 0x7F) != 0;
    return down ? (was ? 0x7F : 0xFF) : (was ? 0x80 : 0x00);
}

constexpr int kSonySlot = 4;  // g_slot value for a PlayStation pad read through sonypad (not XInput)

bool PollSlot(int slot, XINPUT_STATE& st) {
    if (slot == kSonySlot) return sonypad::Poll(st);
    if (!pGetState) return false;
    std::memset(&st, 0, sizeof(st));
    return pGetState(static_cast<DWORD>(slot), &st) == ERROR_SUCCESS;
}

// Finds/keeps the pad to read. Scanning empty XInput slots is slow, so rescan at most once a second.
// An XInput pad and a directly-read DualShock 4 / DualSense can both be connected: XInput is used
// first, and after that whichever one you press takes over, so both stay usable.
int g_xSlot = -1;  // XInput slot that last answered, -1 none

// Something on the pad is pressed or pushed past the deadzone.
bool PadBusy(const XINPUT_STATE& st) {
    const XINPUT_GAMEPAD& g = st.Gamepad;
    const BYTE trig = static_cast<BYTE>(S.triggerThreshold * 255.0f);
    const float dz = S.stickDeadzone * 32767.0f;
    auto stick = [dz](SHORT x, SHORT y) { return std::sqrt(float(x) * x + float(y) * y) > dz; };
    return g.wButtons != 0 || g.bLeftTrigger > trig || g.bRightTrigger > trig || stick(g.sThumbLX, g.sThumbLY) ||
           stick(g.sThumbRX, g.sThumbRY);
}

void StopRumbleOn(int slot) {
    XINPUT_VIBRATION off{};
    if (slot == kSonySlot) sonypad::SetRumble(0, 0);
    else if (slot >= 0 && pSetState) pSetState(static_cast<DWORD>(slot), &off);
}

bool AcquirePad(XINPUT_STATE& st) {
    XINPUT_STATE x{}, s{};
    bool haveX = g_xSlot >= 0 && PollSlot(g_xSlot, x);
    if (!haveX && g_xSlot >= 0) {
        LOG("Controller: XInput pad %d disconnected", g_xSlot);
        g_xSlot = -1;
    }
    if (!haveX && pGetState) {
        const DWORD now = GetTickCount();
        if (g_lastScan == 0 || now - g_lastScan >= 1000) {
            g_lastScan = now;
            for (int i = 0; i < 4; ++i) {
                if (S.index >= 0 && i != S.index) continue;
                if (PollSlot(i, x)) {
                    g_xSlot = i;
                    haveX = true;
                    LOG("Controller: XInput pad connected in slot %d", i);
                    break;
                }
            }
        }
    }
    const bool haveS = S.playStationPads && sonypad::Poll(s);
    if (g_slot == kSonySlot && !haveS) LOG("Controller: %s disconnected", sonypad::Name());

    const int before = g_slot;
    int slot = -1;
    if (haveX && haveS) {
        slot = before == kSonySlot ? kSonySlot : g_xSlot;
        if (slot == kSonySlot && PadBusy(x) && !PadBusy(s)) slot = g_xSlot;
        else if (slot != kSonySlot && PadBusy(s) && !PadBusy(x)) slot = kSonySlot;
    } else if (haveX) {
        slot = g_xSlot;
    } else if (haveS) {
        slot = kSonySlot;
    }
    if (slot != before) {
        StopRumbleOn(before);
        g_lastLeft = g_lastRight = 0;
        g_slot = slot;
        if (slot == kSonySlot) LOG("Controller: using %s directly", sonypad::Name());
        else if (slot >= 0) LOG("Controller: using XInput pad %d", slot);
        // What kind of pad is in use: the directly-read one is a PlayStation pad. An XInput pad is
        // one only if a Sony device is connected that we are not reading ourselves, i.e. it is
        // behind Steam Input / DS4Windows.
        if (slot >= 0 && S.buttonStyle == 0) g_sonyPad = slot == kSonySlot || (!haveS && DetectSonyPad());
    }
    if (slot < 0) return false;
    st = slot == kSonySlot ? s : x;
    return true;
}

uint32_t PadMask(const XINPUT_STATE& st) {
    const WORD b = st.Gamepad.wButtons;
    const BYTE trig = static_cast<BYTE>(S.triggerThreshold * 255.0f);
    uint32_t m = 0;
    if (b & XINPUT_GAMEPAD_A) m |= 1u << PB_A;
    if (b & XINPUT_GAMEPAD_B) m |= 1u << PB_B;
    if (b & XINPUT_GAMEPAD_X) m |= 1u << PB_X;
    if (b & XINPUT_GAMEPAD_Y) m |= 1u << PB_Y;
    if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) m |= 1u << PB_LB;
    if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) m |= 1u << PB_RB;
    if (st.Gamepad.bLeftTrigger > trig) m |= 1u << PB_LT;
    if (st.Gamepad.bRightTrigger > trig) m |= 1u << PB_RT;
    if (b & XINPUT_GAMEPAD_BACK) m |= 1u << PB_BACK;
    if (b & XINPUT_GAMEPAD_START) m |= 1u << PB_START;
    if (b & XINPUT_GAMEPAD_LEFT_THUMB) m |= 1u << PB_LS;
    if (b & XINPUT_GAMEPAD_RIGHT_THUMB) m |= 1u << PB_RS;
    if (b & XINPUT_GAMEPAD_DPAD_UP) m |= 1u << PB_DUP;
    if (b & XINPUT_GAMEPAD_DPAD_DOWN) m |= 1u << PB_DDOWN;
    if (b & XINPUT_GAMEPAD_DPAD_LEFT) m |= 1u << PB_DLEFT;
    if (b & XINPUT_GAMEPAD_DPAD_RIGHT) m |= 1u << PB_DRIGHT;
    return m;
}

// Left stick -> game axes (+-1000, DirectInput convention: Y down = positive).
void StickToAxes(SHORT sx, SHORT sy, int& outX, int& outY) {
    outX = 0;
    outY = 0;
    const float fx = sx / 32767.0f;
    const float fy = -sy / 32767.0f;  // XInput up = +, DirectInput up = -
    const float mag = std::sqrt(fx * fx + fy * fy);
    if (mag < S.stickDeadzone) return;
    if (S.stick8Way) {
        // Snap to one of 8 directions so diagonals get equal 45-degree sectors.
        const float angle = std::atan2(fy, fx);  // 0 = right, +pi/2 = down
        int oct = static_cast<int>(std::lround(angle / (3.14159265f / 4.0f)));  // -4..4
        oct = (oct + 8) % 8;
        static const int dx[8] = {1, 1, 0, -1, -1, -1, 0, 1};
        static const int dy[8] = {0, 1, 1, 1, 0, -1, -1, -1};
        outX = dx[oct] * 1000;
        outY = dy[oct] * 1000;
    } else {
        // Rescale so the deadzone edge maps to 0 and full deflection to 1000.
        const float scale = (std::fmin(mag, 1.0f) - S.stickDeadzone) / (1.0f - S.stickDeadzone) / mag;
        outX = static_cast<int>(fx * scale * 1000.0f);
        outY = static_cast<int>(fy * scale * 1000.0f);
    }
}

int DPadToPov(uint32_t mask) {
    const bool u = mask & (1u << PB_DUP), d = mask & (1u << PB_DDOWN);
    const bool l = mask & (1u << PB_DLEFT), r = mask & (1u << PB_DRIGHT);
    if (u && r) return 4500;
    if (r && d) return 13500;
    if (d && l) return 22500;
    if (l && u) return 31500;
    if (u) return 0;
    if (r) return 9000;
    if (d) return 18000;
    if (l) return 27000;
    return -1;
}

// Writes one button-state byte with the game's buffered semantics.
void SetButtonState(uint8_t* states, int idx, bool down) {
    const bool was = g_prevVirtual[idx];
    states[idx] = down ? (was ? 0x7F : 0xFF) : (was ? 0x80 : 0x00);
    g_prevVirtual[idx] = down;
}

void ReleaseAllButtons() {
    auto states = reinterpret_cast<uint8_t*>(kButtonStates);
    for (int i = 0; i < kNumButtons; ++i) {
        if (g_prevVirtual[i]) states[i] = 0x80;
        g_prevVirtual[i] = false;
    }
    g_prevPadMask = 0;
    g_enterState = 0;
    g_escState = 0;
    g_rightValid = false;
}

// ---------------------------------------------------------------- name entry
// Shell_InputName (0x48DC10, the save-name / cheat-entry screen) only takes letters from the keyboard:
// every frame it asks PCINPUT_IsKeyPressed(key, 1) about all 256 keys and keeps those whose name in the
// game's key-name table is one letter or digit, BACK or SPACE. While it runs, the D-pad types by
// answering that scan with one key per frame:
//   Up / Down  change the last letter (A-Z, 0-9, space); on an empty name, type A / Z
//   Right      add a letter (A)
//   Left       delete the last letter
// A finishes and B cancels, as before.
constexpr uintptr_t kInputNameBegin = 0x0048DC10;
constexpr uintptr_t kInputNameEnd = 0x0048E520;
constexpr uintptr_t kKeyNames = 0x00562FF4;  // const char*[256]: DirectInput key code -> key name
const char kNameChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ";
constexpr int kNumNameChars = sizeof(kNameChars) - 1;
uint8_t g_charKey[128] = {};  // character -> key code (0 = none)
uint8_t g_backKey = 0;
bool g_keyNamesRead = false;
DWORD g_nameScanTick = 0;  // last time Shell_InputName scanned the keys
uint8_t g_injectKey = 0;   // key reported as just pressed to this frame's scan
uint8_t g_nameQueue[4] = {};
int g_nameQueued = 0;
char g_typedLast = 0;      // last letter we typed (used when the name buffer is not known)
DWORD g_repeatAt = 0;

void ReadKeyNames() {
    if (g_keyNamesRead) return;
    g_keyNamesRead = true;
    auto names = reinterpret_cast<const char* const*>(kKeyNames);
    for (int i = 1; i < 256; ++i) {
        const char* n = names[i];
        if (!n || IsBadStringPtrA(n, 16)) continue;
        if (n[0] && !n[1] && std::strchr(kNameChars, n[0]) && !g_charKey[static_cast<uint8_t>(n[0])])
            g_charKey[static_cast<uint8_t>(n[0])] = static_cast<uint8_t>(i);
        else if (!std::strcmp(n, "BACK")) g_backKey = static_cast<uint8_t>(i);
        else if (!std::strcmp(n, "SPACE")) g_charKey[' '] = static_cast<uint8_t>(i);
    }
    int found = 0;
    for (int i = 0; i < kNumNameChars; ++i) found += g_charKey[static_cast<uint8_t>(kNameChars[i])] != 0;
    LOG("Controller: name entry: %d of %d letters and %s found in the game's key names", found, kNumNameChars,
        g_backKey ? "BACK" : "no BACK");
}

bool NameEntryActive() { return g_nameScanTick && GetTickCount() - g_nameScanTick < 250; }

void QueueNameKey(uint8_t key) {
    if (key && g_nameQueued < static_cast<int>(sizeof(g_nameQueue))) g_nameQueue[g_nameQueued++] = key;
}

// Once per controller poll, before Shell_InputName scans the keys for this frame.
void UpdateNameEntry(uint32_t mask, uint32_t prevMask) {
    g_injectKey = 0;
    if (!NameEntryActive()) {
        g_nameQueued = 0;
        g_typedLast = 0;
        return;
    }
    ReadKeyNames();
    if (g_nameQueued) {  // one key per frame
        g_injectKey = g_nameQueue[0];
        std::memmove(g_nameQueue, g_nameQueue + 1, --g_nameQueued);
        return;
    }
    const DWORD now = GetTickCount();
    const uint32_t up = 1u << PB_DUP, down = 1u << PB_DDOWN, left = 1u << PB_DLEFT, right = 1u << PB_DRIGHT;
    const uint32_t pressed = mask & ~prevMask;
    int dir = 0;
    if (pressed & (up | down)) {
        dir = (pressed & up) ? 1 : -1;
        g_repeatAt = now + 400;
    } else if ((mask & (up | down)) && static_cast<LONG>(now - g_repeatAt) >= 0) {
        dir = (mask & up) ? 1 : -1;
        g_repeatAt = now + 110;
    }
    // The name as the game holds it: up to 8 characters, '.' where empty.
    int len = 0;
    char last = g_typedLast;
    if (const char* name = widemenu::NameBuffer()) {
        while (len < 8 && name[len] && name[len] != '.') ++len;
        last = len ? name[len - 1] : 0;
    }
    auto type = [](char c) {
        QueueNameKey(g_charKey[static_cast<uint8_t>(c)]);
        g_typedLast = c;
    };
    if (dir) {
        if (!last) {
            type(dir > 0 ? 'A' : 'Z');
        } else {
            const char* at = std::strchr(kNameChars, last);
            const int idx = at ? static_cast<int>(at - kNameChars) : 0;
            QueueNameKey(g_backKey);
            type(kNameChars[(idx + dir + kNumNameChars) % kNumNameChars]);
        }
    } else if (pressed & right) {
        if (len < 8) type('A');
    } else if (pressed & left) {
        QueueNameKey(g_backKey);
        g_typedLast = 0;
    }
    if (g_nameQueued) {  // start right away
        g_injectKey = g_nameQueue[0];
        std::memmove(g_nameQueue, g_nameQueue + 1, --g_nameQueued);
    }
}

// ---------------------------------------------------------------- rumble
struct Motor {
    float level = 0.0f;
    DWORD until = 0;  // GetTickCount deadline, 0 = off
};
Motor g_motors[2];  // 0 = small (high-frequency, right), 1 = big (low-frequency, left)

void ApplyRumble(bool force = false) {
    if (g_slot < 0 || (!pSetState && g_slot != kSonySlot)) return;
    const DWORD now = GetTickCount();
    float big = 0, small = 0;
    const bool active = game::Ref<uint32_t>(kAppActive) != 0;
    for (int m = 0; m < 2; ++m) {
        if (g_motors[m].until && static_cast<LONG>(now - g_motors[m].until) >= 0) g_motors[m] = Motor{};
    }
    if (S.rumble && active) {
        big = g_motors[1].level;
        small = g_motors[0].level;
    }
    XINPUT_VIBRATION v;
    v.wLeftMotorSpeed = static_cast<WORD>(std::fmin(big * S.rumbleStrength, 1.0f) * 65535.0f);
    v.wRightMotorSpeed = static_cast<WORD>(std::fmin(small * S.rumbleStrength, 1.0f) * 65535.0f);
    if (force || v.wLeftMotorSpeed != g_lastLeft || v.wRightMotorSpeed != g_lastRight) {
        if (g_slot == kSonySlot) sonypad::SetRumble(v.wLeftMotorSpeed, v.wRightMotorSpeed);
        else pSetState(static_cast<DWORD>(g_slot), &v);
        g_lastLeft = v.wLeftMotorSpeed;
        g_lastRight = v.wRightMotorSpeed;
    }
}

// Starts (or extends) a pulse on one motor without cutting a stronger/longer one short.
void Pulse(int motor, float level, DWORD ms) {
    const DWORD now = GetTickCount();
    Motor& m = g_motors[motor];
    const bool running = m.until && static_cast<LONG>(m.until - now) > 0;
    if (!running || level > m.level) m.level = level;
    const DWORD until = now + ms;
    if (!running || static_cast<LONG>(until - m.until) > 0) m.until = until;
}

// ---------------------------------------------------------------- hit rumble
// The game itself only vibrates for a few boss attacks and web/landing events. Hits are detected by
// watching health: Spider-Man's (MechList) and every enemy's in BaddyList, sampled once per poll on
// the game thread, so the lists can't change underneath us.
uintptr_t g_player = 0;
int g_playerHealth = 0;
struct BaddyHealth {
    uintptr_t obj;
    int16_t health;
};
std::vector<BaddyHealth> g_baddies, g_baddiesNext;

void CheckHits() {
    if (!S.rumble || !S.hitRumble || g_slot < 0) return;

    const uintptr_t player = game::Ref<uintptr_t>(kMechList);
    if (player) {
        const int h = game::Ref<int16_t>(player + kOffHealth);
        if (player == g_player && h < g_playerHealth && g_playerHealth > 0) {
            int maxH = game::Ref<int32_t>(player + kOffMaxHealth);
            if (maxH <= 0) maxH = 1000;
            const float frac = std::fmin(static_cast<float>(g_playerHealth - h) / maxH, 1.0f);
            const float level = std::fmin(0.55f + frac * 3.0f, 1.0f) * S.hitRumbleStrength;
            Pulse(1, level, 220 + static_cast<DWORD>(frac * 600.0f));
            Pulse(0, 0.6f * S.hitRumbleStrength, 120);
            if (S.logInput) LOG("Controller: hit rumble: Spider-Man hurt %d -> %d (max %d)", g_playerHealth, h, maxH);
        }
        g_player = player;
        g_playerHealth = h;
    } else {
        g_player = 0;
    }

    g_baddiesNext.clear();
    bool landed = false;
    uintptr_t b = game::Ref<uintptr_t>(kBaddyList);
    for (int n = 0; b && n < 512; ++n, b = game::Ref<uintptr_t>(b + kOffNextItem)) {
        const int16_t h = game::Ref<int16_t>(b + kOffHealth);
        for (const BaddyHealth& old : g_baddies) {
            if (old.obj == b) {
                if (h < old.health && old.health > 0) landed = true;
                break;
            }
        }
        g_baddiesNext.push_back({b, h});
    }
    g_baddies.swap(g_baddiesNext);
    if (landed) {
        Pulse(0, 0.75f * S.hitRumbleStrength, 110);
        Pulse(1, 0.30f * S.hitRumbleStrength, 90);
        if (S.logInput) LOG("Controller: hit rumble: enemy hit");
    }
}

void StopRumble() {
    g_motors[0] = Motor{};
    g_motors[1] = Motor{};
    ApplyRumble(true);
}

// ---------------------------------------------------------------- hooks
using PollFn = int(__cdecl*)(int*, int*, int*);
using ActuatorFn = void(__cdecl*)(uint8_t, uint16_t, uint8_t, uint8_t);
using FFFn = int(__cdecl*)(int, void*);
PollFn g_origPoll = nullptr;
ActuatorFn g_origActuator = nullptr;
FFFn g_origFFStart = nullptr;
FFFn g_origFFStop = nullptr;

// Last stick / D-pad values handed to the game (kUnset: hand over the next ones whatever they are).
constexpr int kUnset = 0x7FFFFFFF;
int g_sentX = kUnset, g_sentY = kUnset, g_sentPov = kUnset;
// Held-direction auto-repeat for menus: the direction held (D-pad hat, else stick quadrant bits),
// and when it next repeats.
int g_holdDir = -1;
DWORD g_nextRepeat = 0;
constexpr uintptr_t kStickFreeze = 0x00AC0A18;  // u8: stick directions ignored until centred (menu latch)

int __cdecl Hook_PollController(int* x, int* y, int* pov) {
    XINPUT_STATE st{};
    const bool active = game::Ref<uint32_t>(kAppActive) != 0;
    const bool havePad = (pGetState || S.playStationPads) && AcquirePad(st);
    if (!havePad) {
        if (g_wasActive) {
            ReleaseAllButtons();
            g_wasActive = false;
        }
        return g_origPoll(x, y, pov);  // no XInput pad: original DirectInput path
    }
    if (!g_wasActive) {
        SetPadInputLast(true);  // pad just connected: assume it's what you'll use
        g_sentX = g_sentY = g_sentPov = kUnset;
    }
    g_wasActive = true;
    // A key pressed this poll (DXINPUT_PollKeyboard marks it 0xFF) switches hints/cursor to keyboard.
    {
        auto keys = reinterpret_cast<const uint8_t*>(kKeyStates);
        for (int i = 0; i < 256; ++i) {
            if (keys[i] == 0xFF) {
                SetPadInputLast(false);
                break;
            }
        }
    }
    // A pad plugged in after launch was never seen by the game's DirectInput joystick enum, so the
    // Options menu hides "joystick configuration". Report buttons so it shows (the DI poll still bails
    // out on its null device if it ever runs).
    if (game::Ref<uint32_t>(kJoyButtonCount) == 0) {
        game::Ref<uint32_t>(kJoyButtonCount) = 16;
        LOG("Controller: pad connected after launch; enabling the joystick configuration menu");
    }
    g_rightX = st.Gamepad.sThumbRX / 32767.0f;
    g_rightY = st.Gamepad.sThumbRY / 32767.0f;
    g_rightValid = true;

    const uint32_t mask = active ? PadMask(st) : 0;
    int ax = 0, ay = 0;
    if (active && S.leftStick) StickToAxes(st.Gamepad.sThumbLX, st.Gamepad.sThumbLY, ax, ay);
    // Like DirectInput's buffered events, write the stick and D-pad only when they change. Menus
    // take one step per press by "latching" (0x50A9B0: hat = -1, freeze the stick until centred);
    // writing the held D-pad back every poll undid that, so a normal press stepped two or three
    // times.
    const int newPov = (active && S.dpad) ? DPadToPov(mask) : -1;
    if (ax != g_sentX) *x = g_sentX = ax;
    if (ay != g_sentY) *y = g_sentY = ay;
    if (newPov != g_sentPov) *pov = g_sentPov = newPov;
    // Auto-repeat: while one direction stays held, undo the menus' latch after MenuRepeatDelay and
    // then every MenuRepeatRate, so it counts as a fresh press. In play nothing latches, so this
    // changes nothing there.
    {
        int dir = newPov;
        if (dir == -1) {
            int bits = 0;
            if (ax < -250) bits |= 4;
            if (ax > 250) bits |= 8;
            if (ay < -250) bits |= 1;
            if (ay > 250) bits |= 2;
            dir = bits ? 100000 + bits : -1;
        }
        const DWORD now = GetTickCount();
        if (dir != g_holdDir) {
            g_holdDir = dir;
            g_nextRepeat = now + static_cast<DWORD>(S.menuRepeatDelay);
        } else if (dir != -1 && S.menuRepeatDelay > 0 && static_cast<int>(now - g_nextRepeat) >= 0) {
            g_nextRepeat = now + static_cast<DWORD>(S.menuRepeatRate);
            if (newPov != -1) *pov = newPov;
            else game::Ref<uint8_t>(kStickFreeze) = 0;
        }
    }

    // Which DirectInput button indices should be down this poll.
    bool want[kNumButtons] = {};
    for (const Binding& b : g_bindings) {
        if (!(b.padMask & mask)) continue;
        const uint32_t btn = GameButtonForAction(b.actionBit);
        if (btn < kNumButtons) {
            want[btn] = true;
        } else if (!(g_warnedUnbound & b.actionBit)) {
            g_warnedUnbound |= b.actionBit;
            LOG("Controller: action %s has no controller button in the game's table; "
                "bind it once in the game's Controller Config screen", b.name);
        }
    }
    auto states = reinterpret_cast<uint8_t*>(kButtonStates);
    for (int i = 0; i < kNumButtons; ++i) SetButtonState(states, i, want[i]);

    if (S.logInput && mask != g_prevPadMask) {
        LOG("Controller: buttons 0x%04X stick(%d,%d) pov %d", mask, ax, ay, newPov);
    }
    UpdateNameEntry(mask, g_prevPadMask);
    if ((mask & ~g_prevPadMask) != 0 || ax != 0 || ay != 0) SetPadInputLast(true);
    g_prevPadMask = mask;
    g_enterState = NextKeyState(g_enterState, (mask & S.menuConfirmMask) != 0);
    g_escState = NextKeyState(g_escState, (mask & S.menuBackMask) != 0);
    CheckHits();
    ApplyRumble();
    return 1;
}

void __cdecl Hook_PadActuatorOn(uint8_t port, uint16_t dur, uint8_t motor, uint8_t strength) {
    g_origActuator(port, dur, motor, strength);
    if (port != 0 || g_slot < 0 || motor > 1) return;
    float level;
    if (motor == 0) {
        level = strength <= 1 ? S.smallMotorStrength : strength / 255.0f;
    } else {
        level = strength / 255.0f;
    }
    // The game stops vibration at Vblanks + 10 + duration (60 Hz vblanks); mirror that in real time.
    g_motors[motor].level = level;
    g_motors[motor].until = GetTickCount() + (static_cast<DWORD>(dur) + 10u) * 1000u / 60u;
    if (S.logInput) LOG("Controller: rumble motor %u strength %u for %u vblanks", motor, strength, dur);
    ApplyRumble();
}

// PCINPUT_IsKeyPressed: intro movies (0x470750), the title screen and most menus test the Enter/Esc
// keys through here. While an XInput pad is active, its MenuConfirm/MenuBack buttons answer too.
using IsKeyFn = uint32_t(__cdecl*)(uint32_t, int);
IsKeyFn g_origIsKey = nullptr;

uint32_t __cdecl Hook_IsKeyPressed(uint32_t key, int justPressed) {
    const uint32_t r = g_origIsKey(key, justPressed);
    const auto from = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (from >= kInputNameBegin && from < kInputNameEnd && justPressed) {
        g_nameScanTick = GetTickCount();
        if (g_slot >= 0 && g_injectKey && key == g_injectKey) {
            if (S.logInput) LOG("Controller: name entry types key 0x%02X", key);
            return 1;
        }
    }
    if (g_slot < 0 || r != 0) return r;
    uint8_t st;
    if (key == kDikReturn) st = g_enterState;
    else if (key == kDikEscape) st = g_escState;
    else return r;
    // The keyboard Controller Config screen scans every key to rebind it; don't feed it pad buttons.
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (caller >= kKeyCaptureBegin && caller < kKeyCaptureEnd) return r;
    const uint32_t hit = justPressed ? (st == 0xFF ? 1u : 0u) : static_cast<uint32_t>(st & 0x7F);
    if (hit && justPressed && S.logInput)
        LOG("Controller: pad stands in for %s (caller 0x%08X)", key == kDikReturn ? "Enter" : "Esc",
            static_cast<unsigned>(caller));
    return hit;
}

// Menu frames draw the mouse cursor sprite here. Skip it while the pad was the last input; any
// mouse movement (the cursor position changes) brings it back.
using DrawCursorFn = void(__cdecl*)();
DrawCursorFn g_origDrawCursor = nullptr;

// True while the cursor should stay hidden: the pad was the last input and the mouse has not
// moved since.
bool CursorHidden() {
    const int cx = game::Ref<int>(kCursorX), cy = game::Ref<int>(kCursorY);
    // A mode switch (display options, entering the menus) re-centres the cursor: not a mouse move.
    const int rx = game::Ref<int32_t>(0x006B78E4), ry = game::Ref<int32_t>(0x006B78E8);
    if (rx != g_lastResX || ry != g_lastResY) {
        g_lastResX = rx;
        g_lastResY = ry;
        g_lastCursorX = cx;
        g_lastCursorY = cy;
    }
    if (cx != g_lastCursorX || cy != g_lastCursorY) {
        g_lastCursorX = cx;
        g_lastCursorY = cy;
        SetPadInputLast(false);
    }
    return g_slot >= 0 && g_padInputLast;
}

void __cdecl Hook_DrawCursor() {
    if (CursorHidden()) return;
    g_origDrawCursor();
}

// "Is the menu cursor on" (0x50A990, returns the flag byte 0xAC0A0C). Its only callers are cursor
// draws: 0x50C470 above, and the keyboard config (0x50CE70) and display options (0x50D9B0) screens,
// which draw the cursor themselves. Answer "off" while the pad is in use, so it hides there too.
using MouseOnFn = uint32_t(__cdecl*)();
MouseOnFn g_origMouseOn = nullptr;

uint32_t __cdecl Hook_MouseOn() {
    if (CursorHidden()) return 0;
    return g_origMouseOn();
}

// Hints in the levels are PlayStation texts ("?? to fire webs") that 0x4E0210 rewrites with the
// keyboard key bound to each action ("%s to fire webs"). With a pad connected, name its button instead.
using KeyNameFn = void(__cdecl*)(uint32_t, char*);
KeyNameFn g_origKeyName = nullptr;

const char* kShortPadNames[PB_COUNT] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back", "Start",
                                        "LS", "RS", "Up", "Down", "Left", "Right"};
const char* kPsPadNames[PB_COUNT] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2",
                                     "Share", "Options", "L3", "R3", "Up", "Down", "Left", "Right"};

// XInput can't tell what the pad is: a DualSense/DualShock shows up as an Xbox pad through Steam
// Input or DS4Windows. Look for a Sony HID device (vendor 0x054C) among the connected inputs.
bool DetectSonyPad() {
    UINT count = 0;
    if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0 || count == 0) return false;
    std::vector<RAWINPUTDEVICELIST> list(count);
    count = GetRawInputDeviceList(list.data(), &count, sizeof(RAWINPUTDEVICELIST));
    if (count == static_cast<UINT>(-1)) return false;
    for (UINT i = 0; i < count; ++i) {
        if (list[i].dwType != RIM_TYPEHID) continue;
        RID_DEVICE_INFO info{};
        info.cbSize = sizeof(info);
        UINT size = sizeof(info);
        if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICEINFO, &info, &size) == static_cast<UINT>(-1))
            continue;
        // Gamepad / joystick usages on the generic desktop page only.
        const auto& hid = info.hid;
        if (hid.usUsagePage != 0x01 || (hid.usUsage != 0x04 && hid.usUsage != 0x05)) continue;
        if (hid.dwVendorId == 0x054C) {
            LOG("Controller: PlayStation controller found (product 0x%04X); hints use PlayStation names",
                static_cast<unsigned>(hid.dwProductId));
            return true;
        }
    }
    return false;
}

const char** PadNames() {
    const bool ps = S.buttonStyle == 2 || (S.buttonStyle == 0 && g_sonyPad);
    return ps ? kPsPadNames : kShortPadNames;
}

bool PadNameForKey(uint32_t dik, char* out, size_t size) {
    auto entry = reinterpret_cast<const uint32_t*>(kKeyboardMap);
    uint32_t action = 0;
    for (int i = 0; i < 32 && entry[0] != kTableEnd; ++i, entry += 2) {
        if (entry[1] == dik) {
            action = entry[0];
            break;
        }
    }
    if (!action) return false;
    uint32_t mask = 0;
    for (const Binding& b : g_bindings)
        if (b.actionBit == action) mask |= b.padMask;
    if (action == 0x1) mask |= 1u << PB_DUP;  // directions: D-pad
    if (action == 0x2) mask |= 1u << PB_DDOWN;
    if (action == 0x4) mask |= 1u << PB_DLEFT;
    if (action == 0x8) mask |= 1u << PB_DRIGHT;
    if (!mask) return false;
    const char** names = PadNames();
    std::string name;
    for (int i = 0; i < PB_COUNT; ++i) {
        if (!(mask & (1u << i))) continue;
        std::string next = name.empty() ? names[i] : name + "/" + names[i];
        if (next.size() >= size) break;
        name = next;
    }
    if (name.empty()) return false;
    std::memcpy(out, name.c_str(), name.size() + 1);
    return true;
}

void __cdecl Hook_KeyName(uint32_t dik, char* out) {
    const auto from = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (g_slot >= 0 && g_padInputLast && (from == kHintKeyRet1 || from == kHintKeyRet2) && PadNameForKey(dik & 0xFF, out, 12)) {
        if (S.logInput) LOG("Controller: hint names pad button %s for key 0x%02X", out, dik & 0xFF);
        return;
    }
    g_origKeyName(dik, out);
}

int __cdecl Hook_FFStart(int a, void* b) {
    if (g_slot >= 0) return 0;  // XInput pad active: skip the DirectInput sine effect
    return g_origFFStart(a, b);
}

int __cdecl Hook_FFStop(int a, void* b) {
    if (g_slot >= 0) {
        StopRumble();
        return 0;
    }
    return g_origFFStop(a, b);
}

bool HookOne(uintptr_t addr, const uint8_t* prologue, size_t len, void* detour, void** orig, const char* name) {
    if (!game::CheckBytes(addr, prologue, len)) {
        LOG("Controller: %s prologue mismatch at 0x%08X; not hooking", name, static_cast<unsigned>(addr));
        return false;
    }
    auto target = reinterpret_cast<LPVOID>(addr);
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG("Controller: hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    return true;
}

}  // namespace

bool PadActive() { return g_slot >= 0; }

bool GetPadLayout(PadLayout& out) {
    if (g_slot < 0) return false;
    out.playstation = S.buttonStyle == 2 || (S.buttonStyle == 0 && g_sonyPad);
    out.name = g_slot == kSonySlot ? sonypad::Name() : (out.playstation ? "PlayStation controller" : "Xbox controller");
    out.callouts.clear();
    struct Named { uint32_t bit; const char* text; };
    static const Named kNames[] = {{0x0010, "Jump"},     {0x0020, "Kick"},      {0x0040, "Punch"},
                                   {0x0080, "Web"},      {0x0100, "Target mode"}, {0x0200, "Zip line"},
                                   {0x0400, "Web swing"}, {0x1000, "Pause"},    {0x2000, "Select"}};
    std::string text[PB_COUNT];
    for (const Binding& b : g_bindings) {
        const char* name = b.name;
        for (const Named& n : kNames)
            if (n.bit == b.actionBit) name = n.text;
        for (int i = 0; i < PB_COUNT; ++i) {
            if (!(b.padMask & (1u << i))) continue;
            text[i] += (text[i].empty() ? "" : " / ") + std::string(name);
        }
    }
    for (int i = 0; i < PB_COUNT; ++i) {
        if (text[i].empty() && (S.menuBackMask & (1u << i))) text[i] = "Menu back";
        if (i >= PB_DUP) continue;  // the D-pad gets one callout below
        if (!text[i].empty()) out.callouts.push_back({i, text[i]});
    }
    std::string dpad;
    for (int i = PB_DUP; i <= PB_DRIGHT; ++i)
        if (!text[i].empty() && dpad.find(text[i]) == std::string::npos) dpad += (dpad.empty() ? "" : " / ") + text[i];
    if (S.dpad) dpad = dpad.empty() ? "Move" : "Move / " + dpad;
    if (!dpad.empty()) out.callouts.push_back({PadLayout::kDPad, dpad});
    if (S.leftStick) out.callouts.push_back({PadLayout::kLeftStick, "Move"});
    const char* ini = g_iniPath.c_str();
    if (GetPrivateProfileIntA("Camera", "Enabled", 1, ini) && GetPrivateProfileIntA("Camera", "RightStick", 1, ini))
        out.callouts.push_back({PadLayout::kRightStick, "Camera"});
    return true;
}

bool GetRightStick(float& x, float& y) {
    if (!g_rightValid || g_slot < 0) return false;
    x = g_rightX;
    y = g_rightY;
    return true;
}

bool Install(const std::string& iniPath) {
    g_iniPath = iniPath;
    LoadSettings(iniPath);
    for (const Binding& b : g_bindings) {
        std::string list;
        for (int i = 0; i < PB_COUNT; ++i)
            if (b.padMask & (1u << i)) list += std::string(list.empty() ? "" : ",") + kPadButtonNames[i];
        LOG("Controller: %-7s <- %s", b.name, list.empty() ? "(none)" : list.c_str());
    }
    LOG("Controller: hit rumble %s (%.0f%%)", S.hitRumble ? "on" : "off", S.hitRumbleStrength * 100.0f);
    LOG("Controller: menu Enter <- 0x%04X, menu Esc <- 0x%04X (pad button masks)", S.menuConfirmMask, S.menuBackMask);
    LOG("Controller: deadzone %.2f, stick %s, trigger threshold %.2f, rumble %s (%.0f%%, small motor %.0f%%)",
        S.stickDeadzone, S.stick8Way ? "8way" : "raw", S.triggerThreshold, S.rumble ? "on" : "off",
        S.rumbleStrength * 100.0f, S.smallMotorStrength * 100.0f);

    const bool xinput = LoadXInput();
    if (S.playStationPads) sonypad::Start();
    if (!xinput && !S.playStationPads) return false;
    if (!HookOne(kPollController, kPollPrologue, sizeof(kPollPrologue), reinterpret_cast<void*>(&Hook_PollController),
                 reinterpret_cast<void**>(&g_origPoll), "DXINPUT_PollController"))
        return false;
    // Rumble hooks are optional: input still works without them.
    bool ok = HookOne(kPadActuatorOn, kActuatorPrologue, sizeof(kActuatorPrologue),
                      reinterpret_cast<void*>(&Hook_PadActuatorOn), reinterpret_cast<void**>(&g_origActuator),
                      "Pad_ActuatorOn");
    ok &= HookOne(kFFStart, kFFStartPrologue, sizeof(kFFStartPrologue), reinterpret_cast<void*>(&Hook_FFStart),
                  reinterpret_cast<void**>(&g_origFFStart), "FF start");
    ok &= HookOne(kFFStop, kFFStopPrologue, sizeof(kFFStopPrologue), reinterpret_cast<void*>(&Hook_FFStop),
                  reinterpret_cast<void**>(&g_origFFStop), "FF stop");
    if (!HookOne(kIsKeyPressed, kIsKeyPressedPrologue, sizeof(kIsKeyPressedPrologue),
                 reinterpret_cast<void*>(&Hook_IsKeyPressed), reinterpret_cast<void**>(&g_origIsKey),
                 "PCINPUT_IsKeyPressed"))
        LOG("Controller: menu Enter/Esc stand-ins unavailable");
    if (S.hideMenuCursor) {
        g_lastCursorX = game::Ref<int>(kCursorX);
        g_lastCursorY = game::Ref<int>(kCursorY);
        if (!HookOne(kDrawCursor, kDrawCursorPrologue, sizeof(kDrawCursorPrologue),
                     reinterpret_cast<void*>(&Hook_DrawCursor), reinterpret_cast<void**>(&g_origDrawCursor),
                     "menu cursor draw"))
            LOG("Controller: menu cursor hiding unavailable");
        if (!HookOne(kMouseOn, kMouseOnPrologue, sizeof(kMouseOnPrologue), reinterpret_cast<void*>(&Hook_MouseOn),
                     reinterpret_cast<void**>(&g_origMouseOn), "menu cursor flag"))
            LOG("Controller: cursor hiding on the keyboard config and display options screens unavailable");
    }
    if (S.hintButtonNames &&
        !HookOne(kKeyName, kKeyNamePrologue, sizeof(kKeyNamePrologue), reinterpret_cast<void*>(&Hook_KeyName),
                 reinterpret_cast<void**>(&g_origKeyName), "key name"))
        LOG("Controller: pad button names in hints unavailable");
    if (!padscreen::Install(iniPath)) LOG("Controller: controller picture screen unavailable");
    LOG("Controller: hooks installed (rumble hooks %s)", ok ? "ok" : "partially failed");
    return true;
}

void Uninstall() {
    if (g_slot >= 0 && g_slot != kSonySlot && pSetState) {
        XINPUT_VIBRATION v{};
        pSetState(static_cast<DWORD>(g_slot), &v);
    }
    if (S.playStationPads) sonypad::Stop();
}

}  // namespace controller
