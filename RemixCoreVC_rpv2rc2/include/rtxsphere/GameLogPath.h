#include "LogSwitch.h"
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstring>
#include <cwchar>

// Paths are rooted at the game executable, even when an ASI loader changes CWD.
// Returned buffers are temporary: copy them if retaining a path across calls.
inline const char* GameLogPath(const char* filename) {
    static const struct Directory {
        char path[MAX_PATH]{};
        Directory() {
            DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
            if (!n || n >= MAX_PATH) { path[0] = 0; return; }
            char* slash = strrchr(path, '\\');
            if (!slash || strcpy_s(slash + 1, MAX_PATH - (slash + 1 - path), "logs")) { path[0] = 0; return; }
            if (!CreateDirectoryA(path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) path[0] = 0;
        }
    } directory;
    static thread_local char paths[8][MAX_PATH]{};
    static thread_local unsigned next = 0;
    char* out = paths[next++ % 8];
    out[0] = 0;
    if (directory.path[0] && !strcpy_s(out, MAX_PATH, directory.path) &&
        !strcat_s(out, MAX_PATH, "\\")) strcat_s(out, MAX_PATH, filename);
    return out;
}

inline const wchar_t* GameLogPathW(const wchar_t* filename) {
    static const struct Directory {
        wchar_t path[MAX_PATH]{};
        Directory() {
            DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
            if (!n || n >= MAX_PATH) { path[0] = 0; return; }
            wchar_t* slash = wcsrchr(path, L'\\');
            if (!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"logs")) { path[0] = 0; return; }
            if (!CreateDirectoryW(path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) path[0] = 0;
        }
    } directory;
    static thread_local wchar_t paths[8][MAX_PATH]{};
    static thread_local unsigned next = 0;
    wchar_t* out = paths[next++ % 8];
    out[0] = 0;
    if (directory.path[0] && !wcscpy_s(out, MAX_PATH, directory.path) &&
        !wcscat_s(out, MAX_PATH, L"\\")) wcscat_s(out, MAX_PATH, filename);
    return out;
}
