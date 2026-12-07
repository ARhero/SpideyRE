#include "log.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>

namespace logx {
namespace {
FILE* g_file = nullptr;
CRITICAL_SECTION g_lock;
bool g_lockInit = false;
}

void Open(const char* path) {
    if (!g_lockInit) {
        InitializeCriticalSection(&g_lock);
        g_lockInit = true;
    }
    g_file = std::fopen(path, "w");
}

void Close() {
    if (g_file) {
        std::fclose(g_file);
        g_file = nullptr;
    }
}

void Write(const char* fmt, ...) {
    if (!g_file) return;
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    SYSTEMTIME t;
    GetLocalTime(&t);
    EnterCriticalSection(&g_lock);
    std::fprintf(g_file, "[%02u:%02u:%02u.%03u] [T%05lu] %s\n", t.wHour, t.wMinute, t.wSecond,
                 t.wMilliseconds, GetCurrentThreadId(), msg);
    std::fflush(g_file);
    LeaveCriticalSection(&g_lock);
}
}  // namespace logx
