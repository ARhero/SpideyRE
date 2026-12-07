#pragma once

// Simple thread-safe line logger. Writes to SpideyMod.log next to the game exe.
namespace logx {
void Open(const char* path);
void Close();
void Write(const char* fmt, ...);
}

#define LOG(...) ::logx::Write(__VA_ARGS__)
