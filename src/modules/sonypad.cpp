// PlayStation controllers without Steam Input / DS4Windows: reads a DualShock 4 or DualSense
// straight from its HID input reports and presents it as an XINPUT_STATE, so the controller
// module treats it like any XInput pad. Rumble goes back out as the pad's own output report (USB
// only; Bluetooth output needs a CRC'd report and is left alone).
//
// A reader thread owns the device: it finds one (Sony vendor 0x054C, known product IDs) once a
// second, then blocks in ReadFile and keeps the latest decoded state. The game thread only copies
// that state and, for rumble, writes on a second handle.

#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <xinput.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"
#include "modules/module.h"

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace sonypad {
namespace {

constexpr USHORT kSony = 0x054C;

enum class Kind { None, DS4, DualSense };

Kind KindOf(USHORT pid) {
    switch (pid) {
    case 0x05C4:  // DualShock 4 (first model)
    case 0x09CC:  // DualShock 4 (second model)
    case 0x0BA0:  // DualShock 4 USB wireless adapter
        return Kind::DS4;
    case 0x0CE6:  // DualSense
    case 0x0DF2:  // DualSense Edge
        return Kind::DualSense;
    default:
        return Kind::None;
    }
}

CRITICAL_SECTION g_lock;
XINPUT_GAMEPAD g_state{};      // latest decoded report (under g_lock)
DWORD g_packet = 0;
std::atomic<bool> g_connected{false};
std::atomic<int> g_connection{0};  // bumped on every connect, so the write handle is reopened
int g_writeConnection = -1;
std::atomic<bool> g_stop{false};
HANDLE g_thread = nullptr;
HANDLE g_writeHandle = INVALID_HANDLE_VALUE;  // game thread only
Kind g_kind = Kind::None;
bool g_usb = false;
USHORT g_outLen = 0;
char g_name[64] = "";

SHORT Axis(uint8_t v, bool invert) {
    int s = (static_cast<int>(v) - 128) * 256;
    if (invert) s = -s;
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    return static_cast<SHORT>(s);
}

// Sticks are 4 bytes {lx, ly, rx, ry} (0..255, 128 centre, y down). The button bytes share one
// layout on both pads:
//   b0: low nibble hat (0 = up, clockwise, 8 = none), 0x10 Square, 0x20 Cross, 0x40 Circle, 0x80 Triangle
//   b1: 0x01 L1, 0x02 R1, 0x04 L2, 0x08 R2, 0x10 Share/Create, 0x20 Options, 0x40 L3, 0x80 R3
//   b2: 0x01 PS, 0x02 touchpad click
bool Parse(const uint8_t* r, DWORD n, XINPUT_GAMEPAD& g) {
    if (n < 10) return false;
    int sticks, b0, l2, r2;
    if (g_kind == Kind::DS4) {
        if (r[0] == 0x01) sticks = 1;                    // USB, or Bluetooth's basic report
        else if (r[0] == 0x11 && n >= 12) sticks = 3;    // Bluetooth full report
        else return false;
        b0 = sticks + 4;
        l2 = sticks + 7;
        r2 = sticks + 8;
    } else {
        if (r[0] == 0x01 && n >= 11 && g_usb) {         // USB
            sticks = 1;
            l2 = 5;
            r2 = 6;
            b0 = 8;
        } else if (r[0] == 0x31 && n >= 12) {            // Bluetooth full report
            sticks = 2;
            l2 = 6;
            r2 = 7;
            b0 = 9;
        } else if (r[0] == 0x01) {                       // Bluetooth basic report (DS4-like)
            sticks = 1;
            b0 = 5;
            l2 = 8;
            r2 = 9;
        } else {
            return false;
        }
    }
    if (b0 + 2 >= static_cast<int>(n)) return false;
    const uint8_t f = r[b0], s = r[b0 + 1], x = r[b0 + 2];
    WORD w = 0;
    switch (f & 0x0F) {
    case 0: w |= XINPUT_GAMEPAD_DPAD_UP; break;
    case 1: w |= XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_RIGHT; break;
    case 2: w |= XINPUT_GAMEPAD_DPAD_RIGHT; break;
    case 3: w |= XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_RIGHT; break;
    case 4: w |= XINPUT_GAMEPAD_DPAD_DOWN; break;
    case 5: w |= XINPUT_GAMEPAD_DPAD_DOWN | XINPUT_GAMEPAD_DPAD_LEFT; break;
    case 6: w |= XINPUT_GAMEPAD_DPAD_LEFT; break;
    case 7: w |= XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT; break;
    default: break;
    }
    if (f & 0x10) w |= XINPUT_GAMEPAD_X;  // Square
    if (f & 0x20) w |= XINPUT_GAMEPAD_A;  // Cross
    if (f & 0x40) w |= XINPUT_GAMEPAD_B;  // Circle
    if (f & 0x80) w |= XINPUT_GAMEPAD_Y;  // Triangle
    if (s & 0x01) w |= XINPUT_GAMEPAD_LEFT_SHOULDER;
    if (s & 0x02) w |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
    if (s & 0x10) w |= XINPUT_GAMEPAD_BACK;   // Share / Create
    if (s & 0x20) w |= XINPUT_GAMEPAD_START;  // Options
    if (s & 0x40) w |= XINPUT_GAMEPAD_LEFT_THUMB;
    if (s & 0x80) w |= XINPUT_GAMEPAD_RIGHT_THUMB;
    if (x & 0x02) w |= XINPUT_GAMEPAD_BACK;   // touchpad click also counts as Back
    g.wButtons = w;
    g.sThumbLX = Axis(r[sticks], false);
    g.sThumbLY = Axis(r[sticks + 1], true);
    g.sThumbRX = Axis(r[sticks + 2], false);
    g.sThumbRY = Axis(r[sticks + 3], true);
    g.bLeftTrigger = r[l2];
    g.bRightTrigger = r[r2];
    return true;
}

struct Found {
    std::string path;
    Kind kind = Kind::None;
    USHORT pid = 0;
};

bool FindPad(Found& out) {
    GUID hidGuid;
    HidD_GetHidGuid(&hidGuid);
    HDEVINFO set = SetupDiGetClassDevsA(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    SP_DEVICE_INTERFACE_DATA ifd{};
    ifd.cbSize = sizeof(ifd);
    for (DWORD i = 0; !found && SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, i, &ifd); ++i) {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, nullptr, 0, &need, nullptr);
        if (need == 0) continue;
        std::vector<uint8_t> buf(need);
        auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_A*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(set, &ifd, detail, need, nullptr, nullptr)) continue;
        HANDLE h = CreateFileA(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                               nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES a{};
        a.Size = sizeof(a);
        if (HidD_GetAttributes(h, &a) && a.VendorID == kSony && KindOf(a.ProductID) != Kind::None) {
            out.path = detail->DevicePath;
            out.kind = KindOf(a.ProductID);
            out.pid = a.ProductID;
            found = true;
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

DWORD WINAPI Reader(void*) {
    while (!g_stop) {
        Found f;
        if (!FindPad(f)) {
            Sleep(1000);
            continue;
        }
        HANDLE h = CreateFileA(f.path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileA(f.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            0, nullptr);
        }
        if (h == INVALID_HANDLE_VALUE) {
            LOG("SonyPad: can't open the controller (error %lu); is another program holding it exclusively?",
                GetLastError());
            Sleep(3000);
            continue;
        }
        USHORT inLen = 64, outLen = 0;
        PHIDP_PREPARSED_DATA pp = nullptr;
        if (HidD_GetPreparsedData(h, &pp)) {
            HIDP_CAPS caps{};
            if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
                inLen = caps.InputReportByteLength;
                outLen = caps.OutputReportByteLength;
            }
            HidD_FreePreparsedData(pp);
        }
        const bool ds4 = f.kind == Kind::DS4;
        // USB reports are 64 bytes; Bluetooth ones are longer (DS4 547, DualSense 78).
        const bool usb = inLen == 64;
        EnterCriticalSection(&g_lock);
        g_kind = f.kind;
        g_usb = usb;
        g_outLen = outLen;
        std::snprintf(g_name, sizeof(g_name), "%s (%s)", ds4 ? "DualShock 4" : "DualSense", usb ? "USB" : "Bluetooth");
        g_state = XINPUT_GAMEPAD{};
        LeaveCriticalSection(&g_lock);
        LOG("SonyPad: %s connected (product 0x%04X, input %u / output %u bytes)%s", g_name, f.pid, inLen, outLen,
            usb ? "" : "; rumble is USB-only");
        ++g_connection;
        g_connected = true;

        std::vector<uint8_t> buf(inLen > 0 ? inLen : 64);
        while (!g_stop) {
            DWORD n = 0;
            if (!ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr)) break;
            XINPUT_GAMEPAD g{};
            if (!Parse(buf.data(), n, g)) continue;
            EnterCriticalSection(&g_lock);
            g_state = g;
            ++g_packet;
            LeaveCriticalSection(&g_lock);
        }
        g_connected = false;
        CloseHandle(h);
        if (!g_stop) LOG("SonyPad: controller disconnected");
    }
    return 0;
}

}  // namespace

bool Start() {
    InitializeCriticalSection(&g_lock);
    g_thread = CreateThread(nullptr, 0, &Reader, nullptr, 0, nullptr);
    if (!g_thread) {
        LOG("SonyPad: could not start the reader thread");
        return false;
    }
    return true;
}

bool Poll(XINPUT_STATE& st) {
    if (!g_thread || !g_connected) return false;
    std::memset(&st, 0, sizeof(st));
    EnterCriticalSection(&g_lock);
    st.Gamepad = g_state;
    st.dwPacketNumber = g_packet;
    LeaveCriticalSection(&g_lock);
    return true;
}

const char* Name() { return g_name; }

void SetRumble(WORD bigMotor, WORD smallMotor) {
    if (!g_connected || !g_usb || g_outLen == 0) return;
    if (g_writeHandle != INVALID_HANDLE_VALUE && g_writeConnection != g_connection) {
        CloseHandle(g_writeHandle);
        g_writeHandle = INVALID_HANDLE_VALUE;
    }
    if (g_writeHandle == INVALID_HANDLE_VALUE) {
        // Open by finding the pad again; only on the first rumble after connecting.
        Found f;
        if (!FindPad(f)) return;
        g_writeConnection = g_connection;
        g_writeHandle = CreateFileA(f.path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_EXISTING, 0, nullptr);
        if (g_writeHandle == INVALID_HANDLE_VALUE) return;
    }
    std::vector<uint8_t> r(g_outLen, 0);
    const uint8_t hi = static_cast<uint8_t>(bigMotor >> 8), lo = static_cast<uint8_t>(smallMotor >> 8);
    if (g_kind == Kind::DS4) {
        r[0] = 0x05;
        r[1] = 0x01;  // rumble only, leave the light bar alone
        if (r.size() > 5) {
            r[4] = lo;  // right / small motor
            r[5] = hi;  // left / big motor
        }
    } else {
        r[0] = 0x02;
        r[1] = 0x03;  // compatible vibration + haptics select
        if (r.size() > 4) {
            r[3] = lo;
            r[4] = hi;
        }
    }
    DWORD written = 0;
    if (!WriteFile(g_writeHandle, r.data(), static_cast<DWORD>(r.size()), &written, nullptr)) {
        CloseHandle(g_writeHandle);
        g_writeHandle = INVALID_HANDLE_VALUE;
    }
}

void Stop() {
    if (g_connected) SetRumble(0, 0);
    g_stop = true;
    if (g_writeHandle != INVALID_HANDLE_VALUE) CloseHandle(g_writeHandle);
    g_writeHandle = INVALID_HANDLE_VALUE;
    // The reader may be blocked in ReadFile; the process is exiting, so don't wait on it.
}

}  // namespace sonypad
