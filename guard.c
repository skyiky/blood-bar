// Watches the bar from a second copy of this program, and keeps the log. What to do about a crash is
// decided in `guard.blood`.
#include "native.h"
#include <dbghelp.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GUARD_ARG L" --guard "
#define AGAIN_ARG L" --again "
#define LOG_MOST (256 << 10)
#define LOG_KEPT (LOG_MOST / 2)
#define CHECK_MS 5000
#define HUNG_CHECKS 6 // without an answer in a row

static bool g_logging; // only the real bar and its guard write to the log

static bool data_file(const wchar_t *name, wchar_t out[TEXT_CAP]) {
    DWORD n = ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\BloodBar", out, TEXT_CAP);
    if (!n || n > TEXT_CAP - 32) return false;
    CreateDirectoryW(out, NULL);
    return !wcscat_s(out, TEXT_CAP, name);
}

void bar_log(const uint8_t *text, size_t n) {
    wchar_t path[TEXT_CAP];
    char line[TEXT_CAP];
    SYSTEMTIME t;
    if (!g_logging || !data_file(L"\\log.txt", path)) return;
    GetLocalTime(&t);
    int len = snprintf(line, sizeof line, "%04u-%02u-%02u %02u:%02u:%02u  %.*s\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, (int)(n < 900 ? n : 900), (const char *)text);
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD done;
    if (len > 0) WriteFile(f, line, (DWORD)len, &done, NULL);
    CloseHandle(f);
}

// Keeps the newest half of a log that got long.
static void trim_log(const wchar_t *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size;
    if (f == INVALID_HANDLE_VALUE) return;
    char *text = GetFileSizeEx(f, &size) && size.QuadPart > LOG_MOST ? malloc(LOG_KEPT) : NULL;
    DWORD n = 0;
    if (text && SetFilePointer(f, -LOG_KEPT, NULL, FILE_END) != INVALID_SET_FILE_POINTER && ReadFile(f, text, LOG_KEPT, &n, NULL) && n) {
        const char *line = memchr(text, '\n', n), *from = line ? line + 1 : text;
        SetFilePointer(f, 0, NULL, FILE_BEGIN);
        WriteFile(f, from, n - (DWORD)(from - text), &n, NULL);
        SetEndOfFile(f);
    }
    free(text);
    CloseHandle(f);
}

// The guard gets this process's handle, so it learns how the bar ended even if that's right away.
static void start_guard(uint32_t again) {
    wchar_t exe[TEXT_CAP], cmd[TEXT_CAP + 64];
    HANDLE self;
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, 0, TRUE, DUPLICATE_SAME_ACCESS)) return;
    GetModuleFileNameW(NULL, exe, TEXT_CAP);
    swprintf_s(cmd, TEXT_CAP + 64, L"\"%s\"" GUARD_ARG L"%llu %u", exe, (unsigned long long)(uintptr_t)self, again);
    if (CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    CloseHandle(self);
}

// Call once in the real bar. Starts the guard and the log, which also gets what Blood prints when it
// crashes. Returns how many times in a row the bar was started again after a crash.
uint32_t bar_begin(void) {
    const wchar_t *arg = wcsstr(GetCommandLineW(), AGAIN_ARG);
    uint32_t again = arg ? wcstoul(arg + wcslen(AGAIN_ARG), NULL, 10) : 0;
    wchar_t path[TEXT_CAP];
    start_guard(again);
    g_logging = true;
    if (!data_file(L"\\log.txt", path)) return again;
    trim_log(path);
    // A program without a console has nowhere to print to. Programs started by the bar don't get this handle.
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) SetStdHandle(STD_ERROR_HANDLE, f);
    return again;
}

// When this program was built, and Windows' build number.
uint64_t bar_versions(uint8_t *out, size_t cap) {
    wchar_t exe[TEXT_CAP], windows[32] = L"?", text[128];
    WIN32_FILE_ATTRIBUTE_DATA info = {0};
    SYSTEMTIME utc = {0}, t = {0};
    DWORD n = sizeof windows;
    GetModuleFileNameW(NULL, exe, TEXT_CAP);
    GetFileAttributesExW(exe, GetFileExInfoStandard, &info);
    FileTimeToSystemTime(&info.ftLastWriteTime, &utc);
    SystemTimeToTzSpecificLocalTime(NULL, &utc, &t);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber", RRF_RT_REG_SZ, NULL, windows, &n);
    swprintf_s(text, 128, L"built %04u-%02u-%02u %02u:%02u, Windows %s", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, windows);
    return narrow(text, out, cap);
}

// ---------------------------------------------------------------- in the guard

typedef struct { uint32_t code, seconds, again, hung, leaving; } Ended;

static bool is_hung(HANDLE bar, DWORD pid) {
    BOOL debugged = FALSE;
    if (CheckRemoteDebuggerPresent(bar, &debugged) && debugged) return false;
    for (HWND h = NULL; (h = FindWindowExW(NULL, h, L"BloodUiWindowClass", NULL));) {
        DWORD of = 0;
        GetWindowThreadProcessId(h, &of);
        if (of == pid) return IsHungAppWindow(h);
    }
    return false;
}

// Shows where the bar was stuck, for a debugger. The library is loaded only here, because Blood can't name
// functions in the log if the bar has it loaded already.
static void save_dump(HANDLE bar, DWORD pid) {
    typedef BOOL(WINAPI *WriteDump)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, void *, void *, void *);
    HMODULE lib = LoadLibraryExW(L"dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    WriteDump write_dump = lib ? (WriteDump)(void *)GetProcAddress(lib, "MiniDumpWriteDump") : NULL;
    wchar_t path[TEXT_CAP];
    if (!write_dump || !data_file(L"\\hang.dmp", path)) return;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    write_dump(bar, pid, f, MiniDumpWithThreadInfo, NULL, NULL, NULL);
    CloseHandle(f);
}

// Returns 0 right away in the real bar. In the guard it waits for the bar to end, and tells how it did.
uint32_t bar_guard_wait(Ended *out) {
    const wchar_t *arg = wcsstr(GetCommandLineW(), GUARD_ARG);
    if (!arg) return 0;
    g_logging = true;
    wchar_t *rest;
    HANDLE bar = (HANDLE)(uintptr_t)wcstoull(arg + wcslen(GUARD_ARG), &rest, 10);
    *out = (Ended){.again = wcstoul(rest, NULL, 10)};
    DWORD pid = GetProcessId(bar), code = 0;
    int checks = 0;
    while (WaitForSingleObject(bar, CHECK_MS) == WAIT_TIMEOUT) {
        checks = is_hung(bar, pid) ? checks + 1 : 0;
        if (checks < HUNG_CHECKS) continue;
        save_dump(bar, pid);
        TerminateProcess(bar, 1);
        WaitForSingleObject(bar, 10000);
        out->hung = 1;
        break;
    }
    FILETIME from = {0}, to = {0}, kernel, user;
    GetExitCodeProcess(bar, &code);
    GetProcessTimes(bar, &from, &to, &kernel, &user);
    ULONGLONG a = (ULONGLONG)from.dwHighDateTime << 32 | from.dwLowDateTime, b = (ULONGLONG)to.dwHighDateTime << 32 | to.dwLowDateTime;
    out->code = code;
    out->seconds = b > a ? (uint32_t)((b - a) / 10000000) : 0;
    out->leaving = GetSystemMetrics(SM_SHUTTINGDOWN) != 0;
    return 1;
}

// Brings back what the bar had hidden.
void bar_bring_back(void) {
    show_taskbar();
    put_quiet_back();
}

// Waits a little longer each time, in case Windows itself is busy starting.
void bar_start_again(uint32_t again) {
    wchar_t exe[TEXT_CAP], cmd[TEXT_CAP + 32];
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    Sleep(500u << again);
    GetModuleFileNameW(NULL, exe, TEXT_CAP);
    swprintf_s(cmd, TEXT_CAP + 32, L"\"%s\"" AGAIN_ARG L"%u", exe, again);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { bar_bring_back(); return; }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

// Asks whether to open the log.
void bar_give_up(const uint8_t *text, size_t n) {
    wchar_t message[TEXT_CAP], path[TEXT_CAP];
    wide(text, n, message);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (MessageBoxW(NULL, message, L"Blood Bar", MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST) == IDYES && data_file(L"\\log.txt", path))
        ShellExecuteW(NULL, NULL, path, NULL, NULL, SW_SHOWNORMAL);
}
