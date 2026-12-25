// Other apps' tray icons, badges and progress bars.
//
// Apps send these to the first window they find under the taskbar's class name. A hidden window with
// that name stays in front of Explorer's, reads what arrives and passes all of it on, so the Windows
// taskbar keeps working. If the bar dies, its window goes too, and apps find Explorer's again.
//
// The message formats are undocumented but have been stable since Windows 7.
#include "native.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRAY_CLASS L"Shell_TrayWnd"
#define EXTRA_CLASS L"Shell_SecondaryTrayWnd" // Explorer's taskbars on the other screens
#define BAND_PROP L"TaskbandHWND"
#define MAX_ICONS 64
#define MAX_BUTTONS 128
#define TICK_MS 100
#define MAX_ASKS 16
#define MAX_OLD 64
#define GUARD_ARG L" --guard "

// Sent to the window named by BAND_PROP.
#define BAND_PROGRESS_VALUE (WM_USER + 64)
#define BAND_PROGRESS_STATE (WM_USER + 65)
#define BAND_BADGE (WM_USER + 79)
// Explorer sends this one to itself and never answers it.
#define TRAY_ASYNC (WM_USER + 372)

// WM_COPYDATA kinds sent to the taskbar.
#define COPY_EDGE 0
#define COPY_ICON 1
#define COPY_WHERE 3

typedef struct {
    uint32_t magic, op, size, hwnd, uid, flags, callback, icon;
    wchar_t tip[128];
    uint32_t state, state_mask;
    wchar_t info[256];
    uint32_t version;
    wchar_t info_title[64];
    uint32_t info_flags;
    GUID guid;
    uint32_t balloon_icon;
} IconMessage;

typedef struct { uint32_t magic, op, size, pad, hwnd, uid; GUID guid; } WhereMessage;

// An APPBARDATA, then the request and the shared memory that takes the answer.
typedef struct {
    uint32_t size, hwnd, callback, edge;
    RECT rc;
    int64_t param;
    uint32_t op, pad;
    uint64_t memory;
    uint32_t pid, pad2;
} EdgeMessage;

typedef struct {
    uint64_t key;
    HWND hwnd;
    uint32_t uid, callback, version, rev;
    GUID guid;
    bool has_guid, hidden, show_tip;
    wchar_t tip[128], exe[64];
    Pixels px;
    RECT at; // where the bar says it is
} Icon;

typedef struct { HWND hwnd; uint32_t state, value, rev; Pixels badge; } Button;

static SRWLOCK g_lock = SRWLOCK_INIT; // guards everything down to g_next
static Icon g_icons[MAX_ICONS];
static int g_icon_n;
static Button g_buttons[MAX_BUTTONS];
static int g_button_n;
static uint32_t g_next;

// Used only by the tray thread, apart from starting and stopping it.
static HWND g_front, g_band, g_real;
static HANDLE g_thread;
static UINT g_created, g_button_created;
static ULONGLONG g_announce_at, g_told_at;
static HWINEVENTHOOK g_watch;
static struct { HWND hwnd; ULONGLONG at; int left; } g_asks[MAX_ASKS]; // apps to ask for their icon again
static RECT g_bar; // where the bar is on the main screen
static volatile LONG g_hide; // keep the Windows taskbar hidden
static volatile bool g_aside; // the front window is letting the bar talk to Explorer

static HWND to_hwnd(uint32_t h) { return (HWND)(LONG_PTR)(int32_t)h; }

static bool same_pixels(Pixels a, Pixels b) {
    return a.px && b.px && a.w == b.w && a.h == b.h && !memcmp(a.px, b.px, (size_t)a.w * a.h * 4);
}

// Takes ownership of `next`. Many apps resend the same picture every second.
static void set_pixels(Pixels *old, uint32_t *rev, Pixels next) {
    if (same_pixels(*old, next)) { free(next.px); return; }
    free(old->px);
    *old = next;
    *rev = next.px ? ++g_next : 0;
}

// ---------------------------------------------------------------- tray icons

// The bar shows its own volume, network and battery.
static bool built_in(const GUID *g) {
    static const GUID kSystem = {0x7820ae73, 0x23e3, 0x4229, {0x82, 0xc1, 0xe4, 0x1c, 0xb6, 0x7d, 0x5b, 0x9c}};
    return !memcmp(&g->Data2, &kSystem.Data2, sizeof(GUID) - 4) && g->Data1 >= 0x7820ae73 && g->Data1 <= 0x7820ae75;
}

static int find_icon(HWND hwnd, uint32_t uid, const GUID *guid) {
    for (int i = 0; i < g_icon_n; i++) {
        Icon *t = &g_icons[i];
        if (guid && t->has_guid ? !memcmp(&t->guid, guid, sizeof *guid) : t->hwnd == hwnd && t->uid == uid) return i;
    }
    return -1;
}

static void remove_icon(int i) {
    free(g_icons[i].px.px);
    memmove(g_icons + i, g_icons + i + 1, (size_t)(--g_icon_n - i) * sizeof *g_icons);
}

// Keeps icons in the same order on every run: by program, then by the program's own number.
static int insert_icon(Icon t) {
    if (g_icon_n == MAX_ICONS) return -1;
    int i = 0;
    while (i < g_icon_n) {
        int c = _wcsicmp(g_icons[i].exe, t.exe);
        if (c > 0 || (c == 0 && g_icons[i].uid > t.uid)) break;
        i++;
    }
    memmove(g_icons + i + 1, g_icons + i, (size_t)(g_icon_n++ - i) * sizeof *g_icons);
    g_icons[i] = t;
    return i;
}

// Told that the taskbar is new, some apps remove their icon and add it again. If only the first half
// arrived, the other half went to Explorer, so they're asked once more.
static void expect_icon(HWND hwnd, uint32_t op) {
    int free_slot = -1;
    for (int i = 0; i < MAX_ASKS; i++) {
        if (g_asks[i].hwnd == hwnd) {
            if (op == NIM_DELETE) g_asks[i].at = GetTickCount64() + 700; else g_asks[i].hwnd = NULL;
            return;
        }
        if (!g_asks[i].hwnd) free_slot = i;
    }
    // Later on, an app that removes its icon means it.
    if (op != NIM_DELETE || free_slot < 0 || GetTickCount64() - g_told_at > 10000) return;
    g_asks[free_slot].hwnd = hwnd;
    g_asks[free_slot].at = GetTickCount64() + 700;
    g_asks[free_slot].left = 4;
}

static void on_icon(const IconMessage *m, bool accepted) {
    HWND hwnd = to_hwnd(m->hwnd);
    if (hwnd && accepted) expect_icon(hwnd, m->op);
    const GUID *guid = m->flags & NIF_GUID ? &m->guid : NULL;
    if (guid && built_in(guid)) return;
    wchar_t path[TEXT_CAP] = L"";
    Pixels px = {0};
    bool draws = m->op == NIM_ADD || m->op == NIM_MODIFY;
    if (draws) exe_of(hwnd, path);
    if (draws && m->flags & NIF_ICON) px = icon_pixels((HICON)to_hwnd(m->icon));

    AcquireSRWLockExclusive(&g_lock);
    int i = find_icon(hwnd, m->uid, guid);
    // An app may be updating an icon it added before the bar started.
    if (i < 0 && draws && IsWindow(hwnd) && (m->op == NIM_ADD || accepted)) {
        Icon t = {.key = ++g_next, .hwnd = hwnd, .uid = m->uid, .show_tip = true};
        wchar_t *name = wcsrchr(path, L'\\');
        wcsncpy_s(t.exe, 64, name ? name + 1 : path, _TRUNCATE);
        i = insert_icon(t);
    }
    if (i < 0) {
        free(px.px);
    } else if (m->op == NIM_DELETE) {
        remove_icon(i);
    } else if (m->op == NIM_SETVERSION) {
        g_icons[i].version = m->version;
    } else if (draws) {
        Icon *t = &g_icons[i];
        if (hwnd) { t->hwnd = hwnd; t->uid = m->uid; }
        if (guid) { t->guid = *guid; t->has_guid = true; }
        // Some apps say which message format they use only here, and ignore clicks in the other one.
        if (m->version == 3 || m->version == 4) t->version = m->version;
        if (m->flags & NIF_MESSAGE) t->callback = m->callback;
        if (m->flags & NIF_TIP) { wcsncpy_s(t->tip, 128, m->tip, _TRUNCATE); t->show_tip = m->flags & NIF_SHOWTIP; }
        if (m->flags & NIF_STATE && m->state_mask & NIS_HIDDEN) t->hidden = m->state & NIS_HIDDEN;
        if (m->flags & NIF_ICON) set_pixels(&t->px, &t->rev, px);
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// Apps ask where their icon is, to open their panel next to it.
static bool on_where(const WhereMessage *m, LRESULT *r) {
    static const GUID kNone;
    bool known = false;
    AcquireSRWLockShared(&g_lock);
    int i = find_icon(to_hwnd(m->hwnd), m->uid, memcmp(&m->guid, &kNone, sizeof kNone) ? &m->guid : NULL);
    if (i >= 0 && !IsRectEmpty(&g_icons[i].at) && (m->op == 1 || m->op == 2)) {
        RECT at = g_icons[i].at;
        *r = m->op == 1 ? MAKELPARAM(at.left, at.top) : MAKELPARAM(at.right, at.bottom);
        known = true;
    }
    ReleaseSRWLockShared(&g_lock);
    return known;
}

// Apps also ask where the taskbar is, and whether it hides itself, to keep their panel off it.
static bool on_edge(const EdgeMessage *m, LRESULT *r) {
    *r = m->op == ABM_GETSTATE ? 0 : TRUE;
    if (m->op == ABM_GETSTATE) return true;
    if (m->op != ABM_GETTASKBARPOS) return false;
    EdgeMessage *out = SHLockShared((HANDLE)(uintptr_t)m->memory, m->pid);
    if (!out) return false;
    out->edge = ABE_TOP;
    out->rc = g_bar;
    SHUnlockShared(out);
    return true;
}

// ---------------------------------------------------------------- badges and progress
static Button *button(HWND h) {
    for (int i = 0; i < g_button_n; i++) if (g_buttons[i].hwnd == h) return &g_buttons[i];
    if (g_button_n == MAX_BUTTONS) return NULL;
    g_buttons[g_button_n] = (Button){.hwnd = h};
    return &g_buttons[g_button_n++];
}

static void on_band(UINT m, HWND h, LPARAM l) {
    if (m != BAND_BADGE && m != BAND_PROGRESS_STATE && m != BAND_PROGRESS_VALUE) return;
    Pixels px = m == BAND_BADGE && l ? icon_pixels((HICON)l) : (Pixels){0};
    AcquireSRWLockExclusive(&g_lock);
    Button *b = button(h);
    if (!b) {
        free(px.px);
    } else if (m == BAND_BADGE) {
        set_pixels(&b->badge, &b->rev, px);
    } else if (m == BAND_PROGRESS_STATE) {
        b->state = (uint32_t)l;
        if (!l) b->value = 0;
    } else {
        b->value = l < 0 ? 0 : l > 65535 ? 65535 : (uint32_t)l;
        // Documented: a value ends the "working, no idea how long" state.
        if (b->state == 0 || b->state == 1) b->state = 2;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// ---------------------------------------------------------------- the front window

// Only Explorer's own. Other taskbar tools use the same trick, and two that passed messages to each
// other would never stop.
static HWND find_real(void) {
    HWND h = NULL;
    wchar_t exe[TEXT_CAP];
    while ((h = FindWindowExW(NULL, h, TRAY_CLASS, NULL))) {
        const wchar_t *name = h != g_front && exe_of(h, exe) ? wcsrchr(exe, L'\\') : NULL;
        if (name && !_wcsicmp(name, L"\\explorer.exe")) return h;
    }
    return NULL;
}

static LRESULT pass_on(HWND to, UINT m, WPARAM w, LPARAM l) {
    if (!to) return 0;
    if (m != WM_COPYDATA && (m == TRAY_ASYNC || !InSendMessage())) { PostMessageW(to, m, w, l); return 0; }
    DWORD_PTR r = 0;
    SendMessageTimeoutW(to, m, w, l, SMTO_ABORTIFHUNG, 5000, &r);
    return (LRESULT)r;
}

static BOOL CALLBACK announce_to(HWND h, LPARAM l) {
    (void)l;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;
    SendNotifyMessageW(h, g_created, 0, 0);
    if (IsWindowVisible(h) && !GetWindow(h, GW_OWNER) && !(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        PostMessageW(h, g_button_created, 0, 0);
    return TRUE;
}

// Explorer sends these two after it restarts. Apps answer by looking the taskbar up again and
// resending their icons and badges. Windows looks it up only once per app otherwise.
static void announce(void) {
    g_told_at = GetTickCount64();
    EnumWindows(announce_to, 0);
}

static void keep_front(void) {
    const UINT keep = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    if (g_aside) return;
    // Behind everything as well as hidden, so it can't get in front of this window.
    if (g_hide && g_real && IsWindowVisible(g_real)) SetWindowPos(g_real, HWND_BOTTOM, 0, 0, 0, 0, keep | SWP_HIDEWINDOW | SWP_ASYNCWINDOWPOS);
    if (g_hide) for (HWND h = NULL; (h = FindWindowExW(NULL, h, EXTRA_CLASS, NULL));)
        if (IsWindowVisible(h)) SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, keep | SWP_HIDEWINDOW | SWP_ASYNCWINDOWPOS);
    if (FindWindowW(TRAY_CLASS, NULL) != g_front) SetWindowPos(g_front, HWND_TOPMOST, 0, 0, 0, 0, keep);
}

// Explorer showed or raised one of its windows. Waiting for the next tick would let its taskbar flash,
// and miss what apps send in the meantime.
static void CALLBACK on_explorer(HWINEVENTHOOK hook, DWORD event, HWND h, LONG object, LONG child, DWORD thread, DWORD time) {
    (void)hook, (void)h, (void)child, (void)thread, (void)time;
    if (event != EVENT_OBJECT_HIDE && object == OBJID_WINDOW) keep_front();
}

static void watch_explorer(void) {
    DWORD pid = 0;
    if (g_watch) UnhookWinEvent(g_watch);
    g_watch = NULL;
    if (g_real) GetWindowThreadProcessId(g_real, &pid);
    if (pid) g_watch = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_REORDER, NULL, on_explorer, pid, 0, WINEVENT_OUTOFCONTEXT);
}

static void on_tick(void) {
    static int n;
    keep_front();
    for (int i = 0; i < MAX_ASKS; i++) if (g_asks[i].hwnd && GetTickCount64() >= g_asks[i].at) {
        if (g_asks[i].left-- <= 0 || !IsWindow(g_asks[i].hwnd)) { g_asks[i].hwnd = NULL; continue; }
        g_asks[i].at = GetTickCount64() + 2000;
        PostMessageW(g_asks[i].hwnd, g_created, 0, 0);
    }
    if (g_announce_at && GetTickCount64() >= g_announce_at) { g_announce_at = 0; announce(); }
    if (++n % 10) return;
    HWND real = find_real();
    if (real && real != g_real) {
        // Explorer restarted. Its own announcement can reach apps while its window is in front.
        g_real = real;
        watch_explorer();
        g_announce_at = GetTickCount64() + 2000;
    }
    AcquireSRWLockExclusive(&g_lock);
    for (int i = g_icon_n; i-- > 0;) if (!IsWindow(g_icons[i].hwnd)) remove_icon(i);
    for (int i = g_button_n; i-- > 0;) if (!IsWindow(g_buttons[i].hwnd)) {
        free(g_buttons[i].badge.px);
        g_buttons[i] = g_buttons[--g_button_n];
    }
    ReleaseSRWLockExclusive(&g_lock);
}

static LRESULT CALLBACK front_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_TIMER) { on_tick(); return 0; }
    if (m == WM_CLOSE) { DestroyWindow(h); return 0; }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    // Signing out ends the bar without a chance to clean up later.
    if (m == WM_ENDSESSION) { if (w) bar_notes_stop(); return 0; }
    if (m == WM_COPYDATA && l) {
        const COPYDATASTRUCT *c = (const COPYDATASTRUCT *)l;
        LRESULT r = 0;
        if (c->dwData == COPY_EDGE && c->cbData >= sizeof(EdgeMessage) && on_edge(c->lpData, &r)) return r;
        if (c->dwData == COPY_WHERE && c->cbData >= sizeof(WhereMessage) && on_where(c->lpData, &r)) return r;
        r = pass_on(g_real, m, w, l);
        if (c->dwData == COPY_ICON && c->cbData >= sizeof(IconMessage)) {
            const IconMessage *i = c->lpData;
            on_icon(i, r != 0);
            // Explorer refuses an icon it already has, but the app was just asked to add it again.
            if (i->op == NIM_ADD) return TRUE;
        }
        return r;
    }
    if (m == WM_COMMAND || (m >= WM_USER && m < 0xC000)) return pass_on(g_real, m, w, l);
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK band_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m < WM_USER) return DefWindowProcW(h, m, w, l);
    on_band(m, (HWND)w, l); // first, because Explorer frees the badge
    return pass_on(g_real ? (HWND)GetPropW(g_real, BAND_PROP) : NULL, m, w, l);
}

static DWORD WINAPI tray_thread(void *arg) {
    (void)arg;
    HINSTANCE self = GetModuleHandleW(NULL);
    WNDCLASSW front = {.lpfnWndProc = front_proc, .hInstance = self, .lpszClassName = TRAY_CLASS};
    WNDCLASSW band = {.lpfnWndProc = band_proc, .hInstance = self, .lpszClassName = L"BloodBarTaskband"};
    RegisterClassW(&front);
    RegisterClassW(&band);
    g_created = RegisterWindowMessageW(L"TaskbarCreated");
    g_button_created = RegisterWindowMessageW(L"TaskbarButtonCreated");
    g_real = find_real();
    g_band = CreateWindowExW(0, band.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, self, NULL);
    // Some apps measure the taskbar's window to place their menu.
    g_front = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, TRAY_CLASS, L"", WS_POPUP, g_bar.left, g_bar.top,
                              g_bar.right - g_bar.left, g_bar.bottom - g_bar.top, NULL, NULL, self, NULL);
    if (!g_front || !g_band) return 1;
    ChangeWindowMessageFilterEx(g_front, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    for (UINT m = WM_USER + 50; m < WM_USER + 90; m++) ChangeWindowMessageFilterEx(g_band, m, MSGFLT_ALLOW, NULL);
    SetPropW(g_front, BAND_PROP, g_band);
    SetWindowPos(g_front, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetTimer(g_front, 1, TICK_MS, NULL);
    watch_explorer();
    keep_front();
    announce();
    // Explorer's taskbar can still get in front for a moment and take some of the answers.
    g_announce_at = GetTickCount64() + 2000;
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    if (g_watch) UnhookWinEvent(g_watch);
    DestroyWindow(g_band);
    // Points apps back at Explorer's taskbar.
    announce();
    return 0;
}

// ---------------------------------------------------------------- the Windows taskbar

static void show_taskbar(void) {
    const UINT how = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW;
    HWND real = find_real();
    if (real && !IsWindowVisible(real)) SetWindowPos(real, HWND_TOPMOST, 0, 0, 0, 0, how);
    for (HWND h = NULL; (h = FindWindowExW(NULL, h, EXTRA_CLASS, NULL));)
        if (!IsWindowVisible(h)) SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, how);
}

// Nothing else would bring the taskbar and Windows' pop-ups back if the bar were killed, so a second copy of this program
// waits for the first to end. Returns 1 in that copy, when it's done.
uint32_t bar_guard(void) {
    const wchar_t *arg = wcsstr(GetCommandLineW(), GUARD_ARG);
    if (!arg) return 0;
    HANDLE bar = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(arg + wcslen(GUARD_ARG), NULL, 10));
    if (bar) WaitForSingleObject(bar, INFINITE);
    show_taskbar();
    put_quiet_back();
    return 1;
}

void start_guard(void) {
    static bool started;
    wchar_t exe[TEXT_CAP], cmd[TEXT_CAP + 32];
    if (started) return;
    started = true;
    GetModuleFileNameW(NULL, exe, TEXT_CAP);
    swprintf_s(cmd, TEXT_CAP + 32, L"\"%s\"" GUARD_ARG L"%lu", exe, GetCurrentProcessId());
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

void bar_hide_taskbar(uint32_t on) {
    if (InterlockedExchange(&g_hide, (LONG)on) == (LONG)on) return;
    if (on) start_guard(); else show_taskbar();
}

// ---------------------------------------------------------------- called from Blood

// On its own thread, so other apps never wait for the bar to draw.
void bar_tray_start(void) { g_thread = CreateThread(NULL, 0, tray_thread, NULL, 0, NULL); }

void bar_tray_stop(void) {
    if (!g_thread) return;
    if (g_front) PostMessageW(g_front, WM_CLOSE, 0, 0);
    WaitForSingleObject(g_thread, 3000);
    bar_hide_taskbar(0);
}

// Reserves screen space. Explorer ignores these requests when they come from this process through the
// front window, so it steps behind Explorer's for a moment.
uint64_t bar_app_bar(uint32_t msg, APPBARDATA *data) {
    g_aside = true;
    if (g_front) SetWindowPos(g_front, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    uint64_t r = SHAppBarMessage(msg, data);
    MONITORINFO info = {.cbSize = sizeof info};
    if (msg == ABM_SETPOS && GetMonitorInfoW(MonitorFromRect(&data->rc, MONITOR_DEFAULTTONEAREST), &info) && info.dwFlags & MONITORINFOF_PRIMARY) g_bar = data->rc;
    if (g_front)
        SetWindowPos(g_front, HWND_TOPMOST, g_bar.left, g_bar.top, g_bar.right - g_bar.left, g_bar.bottom - g_bar.top, SWP_NOACTIVATE);
    g_aside = false;
    return r;
}

// Writes a key and a picture number for each icon, in display order. Returns how many icons.
uint64_t bar_tray_list(uint64_t *out, size_t cap) {
    uint64_t n = 0;
    AcquireSRWLockShared(&g_lock);
    for (int i = 0; i < g_icon_n && n * 2 + 2 <= cap; i++) {
        if (g_icons[i].hidden || !g_icons[i].px.px) continue;
        out[n * 2] = g_icons[i].key;
        out[n * 2 + 1] = g_icons[i].rev;
        n++;
    }
    ReleaseSRWLockShared(&g_lock);
    return n;
}

static bool get_icon(uint64_t key, Icon *out) {
    bool ok = false;
    AcquireSRWLockShared(&g_lock);
    for (int i = 0; i < g_icon_n && !ok; i++) if (g_icons[i].key == key) { *out = g_icons[i]; ok = true; }
    ReleaseSRWLockShared(&g_lock);
    return ok; // the pixels aren't safe to read from the copy
}

// Empty when the app shows its own tooltip.
uint64_t bar_tray_tip(uint64_t key, uint8_t *out, size_t cap) {
    Icon t;
    return get_icon(key, &t) && (t.version < 4 || t.show_tip) ? narrow(t.tip, out, cap) : 0;
}

uint64_t bar_tray_window(uint64_t key) {
    Icon t;
    return get_icon(key, &t) ? (uint64_t)t.hwnd : 0;
}

uint32_t bar_tray_icon(uint64_t key, uint32_t size, uint8_t *out, size_t cap) {
    bool ok = false;
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < g_icon_n; i++) if (g_icons[i].key == key && g_icons[i].px.px && cap >= (size_t)size * size * 4) {
        fit(g_icons[i].px, (int)size, out);
        ok = true;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void bar_tray_place(uint64_t key, int32_t x, int32_t y, int32_t w, int32_t h) {
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < g_icon_n; i++) if (g_icons[i].key == key) g_icons[i].at = (RECT){x, y, x + w, y + h};
    ReleaseSRWLockExclusive(&g_lock);
}

static void tell(const Icon *t, UINT m) {
    POINT p;
    GetCursorPos(&p);
    if (!t->callback) return;
    if (t->version >= 4) SendNotifyMessageW(t->hwnd, t->callback, MAKEWPARAM(p.x, p.y), MAKELPARAM(m, t->uid));
    else SendNotifyMessageW(t->hwnd, t->callback, t->uid, m);
}

// The app that was last clicked, and its windows at that time. Used only by the bar's own thread.
static struct { DWORD pid; HWND old[MAX_OLD]; int n; } g_clicked;

typedef struct { HWND menu; bool native; } MenuSearch;

static bool is_shown(HWND h) {
    DWORD pid = 0, cloaked = 0;
    RECT r;
    GetWindowThreadProcessId(h, &pid);
    if (pid != g_clicked.pid || !IsWindowVisible(h) || !GetWindowRect(h, &r) || IsRectEmpty(&r)) return false;
    return FAILED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) || !cloaked;
}

static BOOL CALLBACK note_old(HWND h, LPARAM l) {
    (void)l;
    if (g_clicked.n < MAX_OLD && is_shown(h)) g_clicked.old[g_clicked.n++] = h;
    return TRUE;
}

// Many apps draw their own menu: a new window without a title or an edge to drag.
static BOOL CALLBACK find_menu(HWND h, LPARAM l) {
    MenuSearch *s = (MenuSearch *)l;
    wchar_t name[32] = L"";
    if (!is_shown(h)) return TRUE;
    GetClassNameW(h, name, 32);
    if (!wcscmp(name, L"#32768")) { *s = (MenuSearch){h, true}; return FALSE; }
    if (!wcscmp(name, L"tooltips_class32") || (GetWindowLongPtrW(h, GWL_STYLE) & (WS_DLGFRAME | WS_THICKFRAME))) return TRUE;
    for (int i = 0; i < g_clicked.n; i++) if (g_clicked.old[i] == h) return TRUE;
    if (!s->menu) s->menu = h;
    return TRUE;
}

static void before_click(HWND app) {
    g_clicked.pid = 0;
    g_clicked.n = 0;
    GetWindowThreadProcessId(app, &g_clicked.pid);
    EnumWindows(note_old, 0);
}

// Bit 0: the app that was last clicked has a menu open. Bit 1: the pointer is over one of its windows.
uint32_t bar_tray_menu(uint64_t list) {
    MenuSearch s = {0};
    if (!g_clicked.pid) return 0;
    // Some apps show the same window again for their next menu.
    for (int i = g_clicked.n; i-- > 0;) if (!is_shown(g_clicked.old[i])) g_clicked.old[i] = g_clicked.old[--g_clicked.n];
    EnumWindows(find_menu, (LPARAM)&s);
    if (!s.menu) return 0;
    // The list stays above other windows, but not above the menu.
    if (!s.native && !(GetWindowLongPtrW(s.menu, GWL_EXSTYLE) & WS_EX_TOPMOST) && GetWindowLongPtrW((HWND)list, GWL_EXSTYLE) & WS_EX_TOPMOST)
        SetWindowPos((HWND)list, s.menu, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    POINT p;
    DWORD pid = 0;
    GetCursorPos(&p);
    GetWindowThreadProcessId(WindowFromPoint(p), &pid);
    return pid == g_clicked.pid ? 3u : 1u;
}

// Button 0 is left, 1 right, 2 middle.
void bar_tray_click(uint64_t key, uint32_t which) {
    static uint64_t last_key;
    static uint32_t last_which;
    static ULONGLONG last_at;
    Icon t;
    if (which > 2 || !get_icon(key, &t)) return;
    ULONGLONG now = GetTickCount64();
    bool twice = key == last_key && which == last_which && now - last_at <= GetDoubleClickTime();
    last_key = twice ? 0 : key;
    last_which = which;
    last_at = now;
    before_click(t.hwnd);
    // The app needs this to bring its menu or window to the front.
    AllowSetForegroundWindow(g_clicked.pid);
    UINT down = WM_LBUTTONDOWN + which * 3;
    tell(&t, twice ? down + 2 : down);
    tell(&t, down + 1);
    if (t.version >= 3 && which == 0) tell(&t, NIN_SELECT);
    if (t.version >= 3 && which == 1) tell(&t, WM_CONTEXTMENU);
}

typedef struct { int32_t state, value, badge; } ButtonInfo;

// `state` is a TBPF_ flag, `value` runs to 65535, and `badge` is a picture number or 0.
void bar_button(uint64_t hwnd, ButtonInfo *out) {
    *out = (ButtonInfo){0};
    AcquireSRWLockShared(&g_lock);
    for (int i = 0; i < g_button_n; i++) if (g_buttons[i].hwnd == (HWND)hwnd)
        *out = (ButtonInfo){(int32_t)g_buttons[i].state, (int32_t)g_buttons[i].value, (int32_t)g_buttons[i].rev};
    ReleaseSRWLockShared(&g_lock);
}

uint32_t bar_badge(uint64_t hwnd, uint32_t size, uint8_t *out, size_t cap) {
    bool ok = false;
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < g_button_n; i++) if (g_buttons[i].hwnd == (HWND)hwnd && g_buttons[i].badge.px && cap >= (size_t)size * size * 4) {
        fit(g_buttons[i].badge, (int)size, out);
        ok = true;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}
