// What the prompt and quick settings panels need from Windows: the list of apps, the Windows key,
// brightness, power and Wi-Fi.
#define COBJMACROS
#include "native.h"
#include <initguid.h>
#include <knownfolders.h>
#include <shlobj.h>
#include <shlguid.h>
#include <propkey.h>
#include <winioctl.h>
#include <ntddvdeo.h>
#include <powrprof.h>
#include <wlanapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- apps

typedef struct { wchar_t *id, *name, *exe; int uses; uint8_t *px; int side; } AppEntry; // the icon is a square
typedef struct { AppEntry *at; int n, cap; } AppList;
typedef struct { wchar_t id[TEXT_CAP]; int uses; } Use;

static SRWLOCK g_apps_lock = SRWLOCK_INIT; // guards the next two
static AppList g_apps;
static uint32_t g_apps_rev;
static volatile LONG g_apps_busy;

static void free_apps(AppList l) {
    for (int i = 0; i < l.n; i++) {
        CoTaskMemFree(l.at[i].id);
        CoTaskMemFree(l.at[i].name);
        CoTaskMemFree(l.at[i].exe);
        free(l.at[i].px);
    }
    free(l.at);
}

// How often each app was opened, from the counts Explorer keeps for its own Start menu. Undocumented,
// so without them the list is just alphabetical.
static Use *read_uses(int *count) {
    static const wchar_t kPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\UserAssist\\{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}\\Count";
    *count = 0;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPath, 0, KEY_READ, &k)) return NULL;
    DWORD n = 0;
    RegQueryInfoKeyW(k, NULL, NULL, NULL, NULL, NULL, NULL, &n, NULL, NULL, NULL, NULL);
    Use *uses = calloc(n ? n : 1, sizeof *uses);
    FILETIME t;
    GetSystemTimeAsFileTime(&t);
    ULONGLONG now = (ULONGLONG)t.dwHighDateTime << 32 | t.dwLowDateTime;
    for (DWORD i = 0; uses && i < n; i++) {
        BYTE data[128];
        DWORD name_n = TEXT_CAP, data_n = sizeof data;
        Use *u = &uses[*count];
        if (RegEnumValueW(k, i, u->id, &name_n, NULL, NULL, data, &data_n) || data_n < 68) continue;
        // The names are written in ROT13.
        for (wchar_t *c = u->id; *c; c++) {
            if (*c >= 'a' && *c <= 'z') *c = (wchar_t)('a' + (*c - 'a' + 13) % 26);
            else if (*c >= 'A' && *c <= 'Z') *c = (wchar_t)('A' + (*c - 'A' + 13) % 26);
        }
        uint32_t opened;
        ULONGLONG last;
        memcpy(&opened, data + 4, 4);
        memcpy(&last, data + 60, 8);
        ULONGLONG days = last && now > last ? (now - last) / 864000000000ull : 365;
        // An app's count fades by half every two weeks it isn't used.
        u->uses = (int)((opened > 100000 ? 100000 : opened) * 100ull >> (days / 14 > 31 ? 31 : days / 14));
        if (u->uses) (*count)++;
    }
    RegCloseKey(k);
    return uses;
}

static AppList read_apps(void) {
    AppList l = {0};
    int use_n;
    Use *uses = read_uses(&use_n);
    IShellItem *folder = NULL, *item = NULL;
    IEnumShellItems *e = NULL;
    if (SUCCEEDED(SHGetKnownFolderItem(&FOLDERID_AppsFolder, KF_FLAG_DEFAULT, NULL, &IID_IShellItem, (void **)&folder)) &&
        SUCCEEDED(IShellItem_BindToHandler(folder, NULL, &BHID_EnumItems, &IID_IEnumShellItems, (void **)&e))) {
        while (IEnumShellItems_Next(e, 1, &item, NULL) == S_OK) {
            AppEntry a = {0};
            IShellItem_GetDisplayName(item, SIGDN_PARENTRELATIVEPARSING, &a.id);
            IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &a.name);
            IShellItem2 *two = NULL;
            if (SUCCEEDED(IShellItem_QueryInterface(item, &IID_IShellItem2, (void **)&two))) {
                IShellItem2_GetString(two, &PKEY_Link_TargetParsingPath, &a.exe);
                IShellItem2_Release(two);
            }
            IShellItem_Release(item);
            if (l.n == l.cap) {
                AppEntry *more = realloc(l.at, (size_t)(l.cap = l.cap ? l.cap * 2 : 256) * sizeof *more);
                if (!more) break;
                l.at = more;
            }
            for (int i = 0; a.id && i < use_n; i++) if (!_wcsicmp(uses[i].id, a.id)) a.uses = uses[i].uses;
            l.at[l.n++] = a;
        }
    }
    if (e) IEnumShellItems_Release(e);
    if (folder) IShellItem_Release(folder);
    free(uses);
    return l;
}

// Lists the apps, then loads their icons one at a time. Only this thread changes the list.
static DWORD WINAPI apps_thread(void *arg) {
    int size = (int)(intptr_t)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    AppList next = read_apps(), old = g_apps;
    AcquireSRWLockExclusive(&g_apps_lock);
    for (int i = 0; i < next.n; i++) for (int k = 0; k < old.n; k++)
        if (old.at[k].px && old.at[k].side >= size && next.at[i].id && old.at[k].id && !wcscmp(next.at[i].id, old.at[k].id)) {
            next.at[i].px = old.at[k].px;
            next.at[i].side = old.at[k].side;
            old.at[k].px = NULL;
        }
    g_apps = next;
    g_apps_rev++;
    ReleaseSRWLockExclusive(&g_apps_lock);
    free_apps(old);
    for (int i = 0; i < next.n; i++) {
        if (next.at[i].px || !next.at[i].id) continue;
        wchar_t path[TEXT_CAP + 32];
        IShellItem *item = NULL;
        if (swprintf_s(path, TEXT_CAP + 32, L"shell:AppsFolder\\%s", next.at[i].id) < 0) continue;
        if (FAILED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item))) continue;
        Pixels p = item_pixels(item);
        IShellItem_Release(item);
        uint8_t *px = p.px ? malloc((size_t)size * size * 4) : NULL;
        if (px) {
            fit(p, size, px);
            AcquireSRWLockExclusive(&g_apps_lock);
            next.at[i].px = px;
            next.at[i].side = size;
            ReleaseSRWLockExclusive(&g_apps_lock);
        }
        free(p.px);
    }
    CoUninitialize();
    InterlockedExchange(&g_apps_busy, 0);
    return 0;
}

// Reads the apps again in the background. `size` is the largest icon that's needed, in pixels. They're kept
// twice as large, so smaller ones are sharp too.
void bar_apps_refresh(uint32_t size) {
    if (InterlockedExchange(&g_apps_busy, 1)) return;
    HANDLE t = CreateThread(NULL, 0, apps_thread, (void *)(intptr_t)(size * 2), 0, NULL);
    if (t) CloseHandle(t); else InterlockedExchange(&g_apps_busy, 0);
}

uint32_t bar_apps_rev(void) {
    AcquireSRWLockShared(&g_apps_lock);
    uint32_t r = g_apps_rev;
    ReleaseSRWLockShared(&g_apps_lock);
    return r;
}

// One "id<TAB>exe<TAB>uses<TAB>name" line each.
uint64_t bar_apps_list(uint8_t *out, size_t cap) {
    uint64_t n = 0;
    AcquireSRWLockShared(&g_apps_lock);
    for (int i = 0; i < g_apps.n; i++) {
        const AppEntry *a = &g_apps.at[i];
        const wchar_t *exe = a->exe ? a->exe : L"";
        if (!a->id || !a->name || n + 3 * (wcslen(a->id) + wcslen(exe) + wcslen(a->name)) + 32 > cap) continue;
        n += narrow(a->id, out + n, cap - n);
        out[n++] = '\t';
        n += narrow(exe, out + n, cap - n);
        n += (uint64_t)sprintf_s((char *)out + n, cap - n, "\t%d\t", a->uses);
        n += narrow(a->name, out + n, cap - n);
        out[n++] = '\n';
    }
    ReleaseSRWLockShared(&g_apps_lock);
    return n;
}

// Averages a square of straight-alpha RGBA down to another size.
static void shrink(const uint8_t *in, int from, int to, uint8_t *out) {
    const double step = (double)from / to;
    for (int dy = 0; dy < to; dy++) for (int dx = 0; dx < to; dx++) {
        double x0 = dx * step, y0 = dy * step, x1 = x0 + step, y1 = y0 + step, s[3] = {0}, a = 0;
        for (int y = (int)y0; y < y1 && y < from; y++) for (int x = (int)x0; x < x1 && x < from; x++) {
            const uint8_t *q = in + (y * from + x) * 4;
            double k = (fmin(x1, x + 1) - fmax(x0, x)) * (fmin(y1, y + 1) - fmax(y0, y)) * q[3];
            for (int c = 0; c < 3; c++) s[c] += q[c] * k;
            a += k;
        }
        uint8_t *o = out + (dy * to + dx) * 4;
        for (int c = 0; c < 3; c++) o[c] = a > 0 ? (uint8_t)fmin(255, s[c] / a + 0.5) : 0;
        o[3] = (uint8_t)fmin(255, a / (step * step) + 0.5);
    }
}

// Returns 0 until the icon is loaded.
uint32_t bar_apps_icon(const uint8_t *id, size_t id_n, uint32_t size, uint8_t *out, size_t cap) {
    wchar_t w[TEXT_CAP];
    wide(id, id_n, w);
    uint32_t ok = 0;
    AcquireSRWLockShared(&g_apps_lock);
    for (int i = 0; i < g_apps.n && !ok; i++) if (g_apps.at[i].px && !wcscmp(g_apps.at[i].id, w) && size && cap >= (size_t)size * size * 4) {
        shrink(g_apps.at[i].px, g_apps.at[i].side, (int)size, out);
        ok = 1;
    }
    ReleaseSRWLockShared(&g_apps_lock);
    return ok;
}

// ---------------------------------------------------------------- the Windows key

// Keys assigned to nothing. If another program has the first as a hotkey, the next will do.
static const WORD kMaskKeys[] = {0xE8, 0x97, 0x98, 0x9F};

static volatile LONG g_win_on;
static HANDLE g_win_thread;
static DWORD g_win_tid;

// Win plus a number, and what else is held. Windows has the same ones for its own taskbar.
static const UINT kHow[] = {0, MOD_SHIFT, MOD_CONTROL, MOD_ALT, MOD_CONTROL | MOD_SHIFT};
#define HOWS (int)(sizeof kHow / sizeof *kHow)
static WORD g_masks[HOWS]; // the key that's a hotkey along with each, or 0

// What was pressed, until the hotkey for it arrives. Only the keyboard thread uses it.
static struct { uint32_t what; DWORD at; } g_asked[8];
static int g_asked_n;

static void send_key(WORD vk, DWORD flags) {
    INPUT i = {.type = INPUT_KEYBOARD, .ki = {.wVk = vk, .dwFlags = flags}};
    SendInput(1, &i, sizeof i);
}

// A key pressed in between keeps Windows' Start closed. It's also a hotkey, because Windows only lets a
// program bring a window to the front in answer to one.
static void ask_with_hotkey(uint32_t what, WORD mask) {
    if (g_asked_n == 8) return;
    g_asked[g_asked_n].what = what;
    g_asked[g_asked_n++].at = GetTickCount();
    send_key(mask, 0);
    send_key(mask, KEYEVENTF_KEYUP);
}

// Passes on what was asked for, unless its hotkey never came and this one is for something later.
static void answer_hotkey(void) {
    for (int i = 0; i < g_asked_n; i++) if (GetTickCount() - g_asked[i].at < 1000) ask_bar(g_asked[i].what);
    g_asked_n = 0;
}

static bool is_down(int vk) { return GetAsyncKeyState(vk) & 0x8000; }

// Which of `kHow` is held along with the Windows key, or -1.
static int how_held(void) {
    if (!is_down(VK_LWIN) && !is_down(VK_RWIN)) return -1;
    UINT mods = (is_down(VK_SHIFT) ? MOD_SHIFT : 0) | (is_down(VK_CONTROL) ? MOD_CONTROL : 0) | (is_down(VK_MENU) ? MOD_ALT : 0);
    for (int i = 0; i < HOWS; i++) if (kHow[i] == mods && g_masks[i]) return i;
    return -1;
}

// Win plus a number is for the bar's apps, whose order Windows doesn't know. True if Windows shouldn't get the key.
static bool take_number(DWORD vk, bool down) {
    static uint32_t taken; // numbers whose release is still to come
    if (vk < '0' || vk > '9') return false;
    uint32_t n = vk == '0' ? 9 : vk - '1', bit = 1u << n;
    if (!down) {
        bool ours = taken & bit;
        taken &= ~bit;
        return ours;
    }
    int how = g_win_on ? how_held() : -1;
    if (how < 0) return false;
    // It repeats while it's held.
    if (!(taken & bit)) ask_with_hotkey(ASK_APP | (uint32_t)how << 8 | n, g_masks[how]);
    taken |= bit;
    return true;
}

// Pressing the Windows key alone opens the prompt instead of Start. Other shortcuts such as Win+E aren't
// touched, and neither are key presses made by programs, including the bar's own.
static LRESULT CALLBACK key_proc(int code, WPARAM w, LPARAM l) {
    static bool alone, held;
    static DWORD last;
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)l;
    if (code != HC_ACTION || k->flags & LLKHF_INJECTED) return CallNextHookEx(NULL, code, w, l);
    bool down = w == WM_KEYDOWN || w == WM_SYSKEYDOWN;
    if (k->vkCode != VK_LWIN && k->vkCode != VK_RWIN) {
        if (down) alone = false;
        if (take_number(k->vkCode, down)) return 1;
    } else if (down) {
        // The release is never seen if Win+L locked the screen, so an old press doesn't count as held.
        if (!held || k->time - last > 1500)
            alone = !((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_SHIFT) | GetAsyncKeyState(VK_MENU)) & 0x8000);
        held = true;
        last = k->time;
    } else {
        held = false;
        if (alone && g_masks[0] && g_win_on) {
            ask_with_hotkey(ASK_PROMPT, g_masks[0]);
            send_key((WORD)k->vkCode, KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY);
            return 1;
        }
    }
    return CallNextHookEx(NULL, code, w, l);
}

static DWORD WINAPI win_thread(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // every key press waits for the hook
    for (int i = 0; i < HOWS; i++)
        for (int k = 0; k < (int)(sizeof kMaskKeys / sizeof *kMaskKeys) && !g_masks[i]; k++)
            if (RegisterHotKey(NULL, 1 + i, MOD_WIN | MOD_NOREPEAT | kHow[i], kMaskKeys[k])) g_masks[i] = kMaskKeys[k];
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, key_proc, GetModuleHandleW(NULL), 0);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) if (m.message == WM_HOTKEY) answer_hotkey();
    if (hook) UnhookWindowsHookEx(hook);
    for (int i = 0; i < HOWS; i++) if (g_masks[i]) UnregisterHotKey(NULL, 1 + i);
    return 0;
}

void bar_win_key_mine(uint32_t on) {
    InterlockedExchange(&g_win_on, (LONG)on);
    if (on && !g_win_thread) g_win_thread = CreateThread(NULL, 0, win_thread, NULL, 0, &g_win_tid);
}

// ---------------------------------------------------------------- brightness and power

// Sets the built-in screen's brightness unless `level` is negative. Returns it, or -1 without one.
int32_t bar_brightness(int32_t level) {
    HANDLE h = CreateFileW(L"\\\\.\\LCD", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DISPLAY_BRIGHTNESS b = {0};
    DWORD n;
    int32_t r = -1;
    if (DeviceIoControl(h, IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS, NULL, 0, &b, sizeof b, &n, NULL) && n) {
        // Windows keeps one level for battery and one for mains.
        UCHAR *now = b.ucDisplayPolicy == DISPLAYPOLICY_AC ? &b.ucACBrightness : &b.ucDCBrightness;
        if (level >= 0) {
            *now = (UCHAR)(level > 100 ? 100 : level);
            DeviceIoControl(h, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, &b, sizeof b, NULL, 0, &n, NULL);
        }
        r = *now;
    }
    CloseHandle(h);
    return r;
}

static DWORD WINAPI power_thread(void *arg) {
    int what = (int)(intptr_t)arg;
    if (what == 0) { LockWorkStation(); return 0; }
    HANDLE t;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) {
        TOKEN_PRIVILEGES p = {.PrivilegeCount = 1, .Privileges[0].Attributes = SE_PRIVILEGE_ENABLED};
        LookupPrivilegeValueW(NULL, SE_SHUTDOWN_NAME, &p.Privileges[0].Luid);
        AdjustTokenPrivileges(t, FALSE, &p, 0, NULL, NULL);
        CloseHandle(t);
    }
    if (what == 1) {
        SYSTEM_POWER_CAPABILITIES c = {0};
        GetPwrCapabilities(&c);
        // PCs with Modern Standby sleep when their screen turns off.
        if (c.AoAc) DefWindowProcW(GetDesktopWindow(), WM_SYSCOMMAND, SC_MONITORPOWER, 2);
        else SetSuspendState(FALSE, FALSE, FALSE);
        return 0;
    }
    if (what == 4) { SetSuspendState(TRUE, FALSE, FALSE); return 0; }
    // Apps with unsaved work can still stop this.
    ExitWindowsEx(what == 2 ? EWX_REBOOT | EWX_RESTARTAPPS : EWX_POWEROFF | EWX_HYBRID_SHUTDOWN | EWX_RESTARTAPPS,
                  SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
    return 0;
}

// Whether hibernation is turned on.
uint32_t bar_hibernates(void) {
    SYSTEM_POWER_CAPABILITIES c = {0};
    return GetPwrCapabilities(&c) && c.SystemS4 && c.HiberFilePresent;
}

// 0 locks, 1 sleeps, 2 restarts, 3 shuts down, 4 hibernates.
void bar_power(uint32_t what) {
    HANDLE t = CreateThread(NULL, 0, power_thread, (void *)(intptr_t)what, 0, NULL);
    if (t) CloseHandle(t);
}

// ---------------------------------------------------------------- Wi-Fi

static SRWLOCK g_wlan_lock = SRWLOCK_INIT; // held around every Wi-Fi call
static HANDLE g_wlan;
static GUID g_card;
static SRWLOCK g_nets_lock = SRWLOCK_INIT; // guards the next two
static uint8_t g_nets[16384];
static uint64_t g_nets_n;
static volatile LONG g_nets_busy;
static SRWLOCK g_fail_lock = SRWLOCK_INIT; // guards the next one
static DOT11_SSID g_failed; // the network that last refused to connect

static void WINAPI on_wlan(WLAN_NOTIFICATION_DATA *d, void *ctx) {
    (void)ctx;
    if (d->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM || d->dwDataSize < sizeof(WLAN_CONNECTION_NOTIFICATION_DATA)) return;
    if (d->NotificationCode != wlan_notification_acm_connection_attempt_fail && d->NotificationCode != wlan_notification_acm_connection_complete) return;
    const WLAN_CONNECTION_NOTIFICATION_DATA *c = d->pData;
    AcquireSRWLockExclusive(&g_fail_lock);
    if (c->wlanReasonCode != WLAN_REASON_CODE_SUCCESS) g_failed = c->dot11Ssid;
    else g_failed.uSSIDLength = 0;
    ReleaseSRWLockExclusive(&g_fail_lock);
}

// Finds the Wi-Fi card, which can come and go.
static bool wifi_card(void) {
    DWORD v;
    if (!g_wlan) {
        if (WlanOpenHandle(2, NULL, &v, &g_wlan)) { g_wlan = NULL; return false; }
        WlanRegisterNotification(g_wlan, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, on_wlan, NULL, NULL, NULL);
    }
    WLAN_INTERFACE_INFO_LIST *l = NULL;
    if (WlanEnumInterfaces(g_wlan, NULL, &l)) {
        WlanCloseHandle(g_wlan, NULL); // the service restarted
        g_wlan = NULL;
        return false;
    }
    bool ok = l->dwNumberOfItems > 0;
    if (ok) g_card = l->InterfaceInfo[0].InterfaceGuid;
    WlanFreeMemory(l);
    return ok;
}

static bool wifi_on(void) {
    WLAN_RADIO_STATE *r = NULL;
    DWORD n;
    bool on = true;
    if (WlanQueryInterface(g_wlan, &g_card, wlan_intf_opcode_radio_state, NULL, &n, (void **)&r, NULL)) return true;
    for (DWORD i = 0; i < r->dwNumberOfPhys; i++)
        on = r->PhyRadioState[i].dot11SoftwareRadioState != dot11_radio_state_off && r->PhyRadioState[i].dot11HardwareRadioState != dot11_radio_state_off;
    WlanFreeMemory(r);
    return on;
}

static bool can_type_key(DOT11_AUTH_ALGORITHM a) {
    return a == DOT11_AUTH_ALGO_WPA_PSK || a == DOT11_AUTH_ALGO_RSNA_PSK || a == DOT11_AUTH_ALGO_WPA3_SAE;
}

static bool same_ssid(const DOT11_SSID *a, const uint8_t *b, size_t n) { return a->uSSIDLength == n && !memcmp(a->ucSSID, b, n); }

// The first line is the state: none, off, denied, idle, joining or on. Then one
// "signal<TAB>kind<TAB>saved<TAB>connected<TAB>failed<TAB>name" line per network, where kind is
// open, key or other. A network can be listed twice, once for its saved profile.
static uint64_t read_networks(uint8_t *out, size_t cap) {
    char *o = (char *)out;
    if (!wifi_card()) return (uint64_t)sprintf_s(o, cap, "none\n");
    if (!wifi_on()) return (uint64_t)sprintf_s(o, cap, "off\n");
    WLAN_AVAILABLE_NETWORK_LIST *l = NULL;
    DWORD e = WlanGetAvailableNetworkList(g_wlan, &g_card, 0, NULL, &l);
    // Windows treats nearby networks as location data.
    if (e) return (uint64_t)sprintf_s(o, cap, e == ERROR_ACCESS_DENIED ? "denied\n" : "idle\n");
    WLAN_INTERFACE_STATE *state = NULL;
    DWORD size;
    const char *now = "idle";
    if (!WlanQueryInterface(g_wlan, &g_card, wlan_intf_opcode_interface_state, NULL, &size, (void **)&state, NULL)) {
        if (*state == wlan_interface_state_connected) now = "on";
        else if (*state == wlan_interface_state_associating || *state == wlan_interface_state_authenticating || *state == wlan_interface_state_discovering) now = "joining";
        WlanFreeMemory(state);
    }
    AcquireSRWLockShared(&g_fail_lock);
    DOT11_SSID failed = g_failed;
    ReleaseSRWLockShared(&g_fail_lock);
    uint64_t n = (uint64_t)sprintf_s(o, cap, "%s\n", now);
    for (DWORD i = 0; i < l->dwNumberOfItems && n + 128 < cap; i++) {
        const WLAN_AVAILABLE_NETWORK *w = &l->Network[i];
        const DOT11_SSID *s = &w->dot11Ssid;
        bool plain = s->uSSIDLength > 0;
        for (ULONG c = 0; c < s->uSSIDLength; c++) if (s->ucSSID[c] < 32) plain = false;
        if (!plain) continue; // hidden, or can't be shown
        const char *kind = !w->bSecurityEnabled || w->dot11DefaultAuthAlgorithm == DOT11_AUTH_ALGO_OWE ? "open" : can_type_key(w->dot11DefaultAuthAlgorithm) ? "key" : "other";
        n += (uint64_t)sprintf_s(o + n, cap - n, "%lu\t%s\t%d\t%d\t%d\t%.*s\n", w->wlanSignalQuality, kind, (w->dwFlags & WLAN_AVAILABLE_NETWORK_HAS_PROFILE) != 0,
                                 (w->dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) != 0, same_ssid(&failed, s->ucSSID, s->uSSIDLength), (int)s->uSSIDLength, (const char *)s->ucSSID);
    }
    WlanFreeMemory(l);
    return n;
}

static DWORD WINAPI networks_thread(void *scan) {
    static uint8_t text[sizeof g_nets];
    AcquireSRWLockExclusive(&g_wlan_lock);
    if (scan && wifi_card()) WlanScan(g_wlan, &g_card, NULL, NULL, NULL);
    uint64_t n = read_networks(text, sizeof text);
    ReleaseSRWLockExclusive(&g_wlan_lock);
    AcquireSRWLockExclusive(&g_nets_lock);
    memcpy(g_nets, text, n);
    g_nets_n = n;
    ReleaseSRWLockExclusive(&g_nets_lock);
    InterlockedExchange(&g_nets_busy, 0);
    return 0;
}

// Returns the last list read, and starts reading the next one, because that takes a tenth of a second.
// `scan` also asks the card to look for networks, which takes a few seconds more.
uint64_t bar_wifi_list(uint32_t scan, uint8_t *out, size_t cap) {
    if (!InterlockedExchange(&g_nets_busy, 1)) {
        HANDLE t = CreateThread(NULL, 0, networks_thread, (void *)(intptr_t)scan, 0, NULL);
        if (t) CloseHandle(t); else InterlockedExchange(&g_nets_busy, 0);
    }
    AcquireSRWLockShared(&g_nets_lock);
    uint64_t n = g_nets_n <= cap ? g_nets_n : 0;
    memcpy(out, g_nets, n);
    ReleaseSRWLockShared(&g_nets_lock);
    return n;
}

static void set_radio(bool on) {
    WLAN_RADIO_STATE *r = NULL;
    DWORD n;
    if (!wifi_card() || WlanQueryInterface(g_wlan, &g_card, wlan_intf_opcode_radio_state, NULL, &n, (void **)&r, NULL)) return;
    for (DWORD i = 0; i < r->dwNumberOfPhys; i++) {
        WLAN_PHY_RADIO_STATE p = {.dwPhyIndex = r->PhyRadioState[i].dwPhyIndex, .dot11SoftwareRadioState = on ? dot11_radio_state_on : dot11_radio_state_off};
        WlanSetInterface(g_wlan, &g_card, wlan_intf_opcode_radio_state, sizeof p, &p, NULL);
    }
    WlanFreeMemory(r);
}


static void put_xml(wchar_t *out, size_t cap, const wchar_t *s) {
    for (; *s; s++) {
        const wchar_t one[2] = {*s, 0};
        wcscat_s(out, cap, *s == '&' ? L"&amp;" : *s == '<' ? L"&lt;" : *s == '>' ? L"&gt;" : one);
    }
}

// Writes the profile Windows needs to join a network it hasn't saved.
static void profile_xml(wchar_t out[4096], const DOT11_SSID *ssid, DOT11_AUTH_ALGORITHM auth, DOT11_CIPHER_ALGORITHM cipher, const wchar_t *key) {
    wchar_t name[TEXT_CAP], hex[80] = L"";
    wide(ssid->ucSSID, ssid->uSSIDLength, name);
    for (ULONG i = 0; i < ssid->uSSIDLength; i++) swprintf_s(hex + i * 2, 80 - i * 2, L"%02X", ssid->ucSSID[i]);
    const wchar_t *a = auth == DOT11_AUTH_ALGO_WPA3_SAE ? L"WPA3SAE" : auth == DOT11_AUTH_ALGO_RSNA_PSK ? L"WPA2PSK" : auth == DOT11_AUTH_ALGO_WPA_PSK ? L"WPAPSK" : auth == DOT11_AUTH_ALGO_OWE ? L"OWE" : L"open";
    const wchar_t *c = !wcscmp(a, L"open") ? L"none" : cipher == DOT11_CIPHER_ALGO_TKIP ? L"TKIP" : L"AES";
    wcscpy_s(out, 4096, L"<?xml version=\"1.0\"?><WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\"><name>");
    put_xml(out, 4096, name);
    size_t n = wcslen(out);
    swprintf_s(out + n, 4096 - n, L"</name><SSIDConfig><SSID><hex>%s</hex></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>auto</connectionMode>"
               L"<MSM><security><authEncryption><authentication>%s</authentication><encryption>%s</encryption><useOneX>false</useOneX></authEncryption>", hex, a, c);
    if (key[0]) {
        wcscat_s(out, 4096, wcslen(key) == 64 ? L"<sharedKey><keyType>networkKey" : L"<sharedKey><keyType>passPhrase");
        wcscat_s(out, 4096, L"</keyType><protected>false</protected><keyMaterial>");
        put_xml(out, 4096, key);
        wcscat_s(out, 4096, L"</keyMaterial></sharedKey>");
    }
    wcscat_s(out, 4096, L"</security></MSM></WLANProfile>");
}

static DWORD save_profile(const wchar_t *xml) {
    DWORD reason, e = WlanSetProfile(g_wlan, &g_card, 0, xml, NULL, TRUE, NULL, &reason);
    // Without the right to save it for everyone, save it for this user.
    return e == ERROR_ACCESS_DENIED ? WlanSetProfile(g_wlan, &g_card, WLAN_PROFILE_USER, xml, NULL, TRUE, NULL, &reason) : e;
}

// Joins a listed network, saving it first if there's a password or no profile.
static DWORD join(const uint8_t *ssid, size_t ssid_n, const uint8_t *key, size_t key_n) {
    WLAN_AVAILABLE_NETWORK_LIST *l = NULL;
    if (!wifi_card()) return ERROR_NOT_FOUND;
    DWORD e = WlanGetAvailableNetworkList(g_wlan, &g_card, 0, NULL, &l);
    if (e) return e;
    const WLAN_AVAILABLE_NETWORK *w = NULL;
    for (DWORD i = 0; i < l->dwNumberOfItems; i++)
        if (same_ssid(&l->Network[i].dot11Ssid, ssid, ssid_n) && (!w || l->Network[i].strProfileName[0])) w = &l->Network[i];
    e = ERROR_NOT_FOUND;
    if (w) {
        wchar_t name[TEXT_CAP], pass[TEXT_CAP], xml[4096];
        wcscpy_s(name, TEXT_CAP, w->strProfileName);
        wide(key, key_n, pass);
        e = 0;
        if (key_n || !name[0]) {
            wide(ssid, ssid_n, name);
            profile_xml(xml, &w->dot11Ssid, w->dot11DefaultAuthAlgorithm, w->dot11DefaultCipherAlgorithm, pass);
            e = save_profile(xml);
            SecureZeroMemory(xml, sizeof xml);
        }
        SecureZeroMemory(pass, sizeof pass);
        AcquireSRWLockExclusive(&g_fail_lock);
        g_failed.uSSIDLength = 0;
        ReleaseSRWLockExclusive(&g_fail_lock);
        WLAN_CONNECTION_PARAMETERS p = {.wlanConnectionMode = wlan_connection_mode_profile, .strProfile = name, .dot11BssType = dot11_BSS_type_any};
        if (!e) e = WlanConnect(g_wlan, &g_card, &p, NULL);
    }
    WlanFreeMemory(l);
    return e;
}

enum { WIFI_OFF, WIFI_ON, WIFI_LEAVE, WIFI_JOIN };

typedef struct { int what; size_t ssid_n, key_n; uint8_t ssid[DOT11_SSID_MAX_LENGTH], key[256]; } WifiTask;

static DWORD WINAPI wifi_thread(void *arg) {
    WifiTask *t = arg;
    AcquireSRWLockExclusive(&g_wlan_lock);
    if (t->what == WIFI_JOIN) {
        // The list says that it failed, as it does when the network refuses later.
        if (join(t->ssid, t->ssid_n, t->key, t->key_n)) {
            AcquireSRWLockExclusive(&g_fail_lock);
            g_failed.uSSIDLength = (ULONG)t->ssid_n;
            memcpy(g_failed.ucSSID, t->ssid, t->ssid_n);
            ReleaseSRWLockExclusive(&g_fail_lock);
        }
    } else if (t->what != WIFI_LEAVE) {
        set_radio(t->what == WIFI_ON);
    } else if (wifi_card()) {
        WlanDisconnect(g_wlan, &g_card, NULL);
    }
    ReleaseSRWLockExclusive(&g_wlan_lock);
    SecureZeroMemory(t, sizeof *t);
    free(t);
    return 0;
}

// Runs on its own thread, because Windows can take a few tenths of a second for these.
static void wifi_do(WifiTask task) {
    WifiTask *t = malloc(sizeof *t);
    if (!t) return;
    *t = task;
    HANDLE h = CreateThread(NULL, 0, wifi_thread, t, 0, NULL);
    if (h) CloseHandle(h); else free(t);
}

void bar_wifi_radio(uint32_t on) { wifi_do((WifiTask){.what = on ? WIFI_ON : WIFI_OFF}); }
void bar_wifi_leave(void) { wifi_do((WifiTask){.what = WIFI_LEAVE}); }

void bar_wifi_join(const uint8_t *ssid, size_t ssid_n, const uint8_t *key, size_t key_n) {
    WifiTask t = {.what = WIFI_JOIN, .ssid_n = ssid_n, .key_n = key_n};
    if (ssid_n > sizeof t.ssid || key_n > sizeof t.key) return;
    memcpy(t.ssid, ssid, ssid_n);
    memcpy(t.key, key, key_n);
    wifi_do(t);
    SecureZeroMemory(&t, sizeof t);
}

void bar_panels_stop(void) {
    if (g_win_thread) { PostThreadMessageW(g_win_tid, WM_QUIT, 0, 0); WaitForSingleObject(g_win_thread, 1000); }
}
