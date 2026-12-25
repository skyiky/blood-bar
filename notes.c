// Windows' notifications: listing and removing them, and do not disturb. One thread does all of it,
// because every call can take a while. Windows only tells packaged apps about new ones, so it looks every
// second.
#define COBJMACROS
#include "native.h"
#include <roapi.h>
#include <winstring.h>
#include <asyncinfo.h>
#include <windows.ui.notifications.management.h>
#include <stdio.h>
#include <string.h>

#define LOOK_MS 1000

typedef __x_ABI_CWindows_CUI_CNotifications_CManagement_CIUserNotificationListenerStatics ListenerStatics;
typedef __x_ABI_CWindows_CUI_CNotifications_CManagement_CIUserNotificationListener Listener;
typedef __FIAsyncOperation_1___FIVectorView_1_Windows__CUI__CNotifications__CUserNotification ListOperation;
typedef __FIVectorView_1_Windows__CUI__CNotifications__CUserNotification NoteList;
typedef __x_ABI_CWindows_CUI_CNotifications_CIUserNotification UserNote;
typedef __x_ABI_CWindows_CUI_CNotifications_CINotification Toast;
typedef __x_ABI_CWindows_CUI_CNotifications_CINotificationVisual Visual;
typedef __x_ABI_CWindows_CUI_CNotifications_CINotificationBinding Binding;
typedef __FIVectorView_1_Windows__CUI__CNotifications__CAdaptiveNotificationText TextList;
typedef __x_ABI_CWindows_CUI_CNotifications_CIAdaptiveNotificationText NoteText;
typedef __x_ABI_CWindows_CApplicationModel_CIAppInfo AppInfo;
typedef __x_ABI_CWindows_CApplicationModel_CIAppDisplayInfo AppDisplay;

#define CALL(o, method, ...) (o)->lpVtbl->method((o)__VA_OPT__(, ) __VA_ARGS__)
#define DROP(o) do { if (o) CALL(o, Release); } while (0)

static const GUID kListenerStatics = {0xff6123cf, 0x4386, 0x4aa3, {0xb7, 0x3d, 0xb8, 0x04, 0xe5, 0xb6, 0x3b, 0x23}};
static const GUID kAsyncInfo = {0x00000036, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};

static HANDLE g_wake, g_thread;
static volatile LONG g_stop, g_rev;
// Whether the bar shows new notifications itself: 0 no, 1 yes, 2 yes, and do not disturb stays on after it.
static volatile LONG g_hold;
static volatile LONG g_choice; // what the user chose in Windows: 1 do not disturb, 2 not
static SRWLOCK g_lock = SRWLOCK_INIT; // guards the rest
static uint8_t g_text[65536];
static uint64_t g_text_n;
static UINT32 g_drop[64];
static int g_drop_n;
static bool g_drop_all;
static int g_quiet_want = -1;

// ---------------------------------------------------------------- do not disturb

// The shell's own switch. Undocumented, so without it the bar just doesn't offer one.
typedef struct Quiet Quiet;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(Quiet *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(Quiet *);
    ULONG(STDMETHODCALLTYPE *Release)(Quiet *);
    HRESULT(STDMETHODCALLTYPE *GetProfile)(Quiet *, wchar_t **);
    HRESULT(STDMETHODCALLTYPE *SetProfile)(Quiet *, const wchar_t *);
} QuietVtbl;
struct Quiet { const QuietVtbl *lpVtbl; };

static const GUID kQuietClass = {0xf53321fa, 0x34f8, 0x4b7f, {0xb9, 0xa3, 0x36, 0x18, 0x77, 0xcb, 0x94, 0xcf}};
static const GUID kQuiet = {0x6bff4732, 0x81ec, 0x4ffb, {0xae, 0x67, 0xb6, 0xc1, 0xbc, 0x29, 0x63, 0x1f}};
#define PROFILE L"Microsoft.QuietHoursProfile."

// Turns it on or off unless `want` is negative. Returns whether it's on, or -1 if that isn't known.
static int quiet(int want) {
    Quiet *q = NULL;
    if (FAILED(CoCreateInstance(&kQuietClass, NULL, CLSCTX_ALL, &kQuiet, (void **)&q)) || !q) return -1;
    if (want >= 0) CALL(q, SetProfile, want ? PROFILE L"PriorityOnly" : PROFILE L"Unrestricted");
    wchar_t *now = NULL;
    int on = -1;
    if (SUCCEEDED(CALL(q, GetProfile, &now)) && now) on = wcscmp(now, PROFILE L"Unrestricted") != 0;
    CoTaskMemFree(now);
    CALL(q, Release);
    return on;
}

// While the bar shows new notifications itself, do not disturb keeps Windows' own pop-ups away. This is
// what to put back afterwards. It's in the registry, so that it's known even if the bar is killed.
#define KEPT_KEY L"Software\\BloodBar"
#define KEPT_VALUE L"DoNotDisturbAfter"

// -1 if there's nothing to put back.
static int kept(void) {
    DWORD v = 0, n = sizeof v;
    return RegGetValueW(HKEY_CURRENT_USER, KEPT_KEY, KEPT_VALUE, RRF_RT_REG_DWORD, NULL, &v, &n) ? -1 : v != 0;
}

static void keep(DWORD v) { RegSetKeyValueW(HKEY_CURRENT_USER, KEPT_KEY, KEPT_VALUE, REG_DWORD, &v, sizeof v); }

static void put_back(void) {
    int v = kept();
    if (v < 0) return;
    quiet(v);
    RegDeleteKeyW(HKEY_CURRENT_USER, KEPT_KEY);
}

// For the copy of this program that cleans up after the bar.
void put_quiet_back(void) {
    if (kept() < 0 || FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return;
    put_back();
    RoUninitialize();
}

// Returns whether do not disturb is on, or -1 if that isn't known. If the bar can't see notifications, it
// leaves Windows' pop-ups alone.
static int hold_quiet(int want, bool sees) {
    static bool held;
    LONG hold = sees ? g_hold : 0;
    if (!hold) {
        put_back();
        held = false;
        return quiet(want);
    }
    int on = quiet(-1), after = kept();
    if (on < 0) return on;
    // With nothing to put back, what's set now is the user's choice. Turned off meanwhile, it is too.
    if (!held && after < 0) InterlockedExchange(&g_choice, on ? 1 : 2);
    else if (held && !on) InterlockedExchange(&g_choice, 2);
    if (after != (hold == 2)) keep(hold == 2);
    held = true;
    return on ? on : quiet(1);
}

// ---------------------------------------------------------------- the list

static Listener *get_listener(void) {
    static const wchar_t kName[] = L"Windows.UI.Notifications.Management.UserNotificationListener";
    HSTRING_HEADER head;
    HSTRING name;
    ListenerStatics *s = NULL;
    Listener *l = NULL;
    if (FAILED(WindowsCreateStringReference(kName, ARRAYSIZE(kName) - 1, &head, &name))) return NULL;
    if (SUCCEEDED(RoGetActivationFactory(name, &kListenerStatics, (void **)&s))) CALL(s, get_Current, &l);
    DROP(s);
    return l;
}

static bool finish(ListOperation *op) {
    IAsyncInfo *a = NULL;
    AsyncStatus st = Started;
    if (FAILED(CALL(op, QueryInterface, &kAsyncInfo, (void **)&a))) return false;
    for (int i = 0; i < 500 && !g_stop && SUCCEEDED(CALL(a, get_Status, &st)) && st == Started; i++) Sleep(10);
    CALL(a, Release);
    return st == Completed;
}

typedef struct { char *at; size_t n, cap; } Out;

// Appends at most 600 letters. Fields end at tabs and notifications at line ends, so lines inside a text
// are kept apart by vertical tabs.
static void put(Out *o, HSTRING s) {
    UINT32 len = 0;
    const wchar_t *w = WindowsGetStringRawBuffer(s, &len);
    if (len > 600) len = 600;
    if (len && IS_HIGH_SURROGATE(w[len - 1])) len--;
    int k = len ? WideCharToMultiByte(CP_UTF8, 0, w, (int)len, o->at + o->n, (int)(o->cap - o->n), NULL, NULL) : 0;
    for (int i = 0; i < k; i++) {
        char *c = &o->at[o->n + (size_t)i];
        if (*c == '\n') *c = '\v'; else if (*c == '\t' || *c == '\r') *c = ' ';
    }
    if (k > 0) o->n += (size_t)k;
    WindowsDeleteString(s);
}

static void put_char(Out *o, char c) { if (o->n < o->cap) o->at[o->n++] = c; }

// False if the user turned off this app's pop-ups in Windows.
static bool pops_up(HSTRING app) {
    wchar_t key[512];
    DWORD v = 1, n = sizeof v;
    if (swprintf_s(key, ARRAYSIZE(key), L"Software\\Microsoft\\Windows\\CurrentVersion\\Notifications\\Settings\\%s", WindowsGetStringRawBuffer(app, NULL)) < 0) return true;
    return RegGetValueW(HKEY_CURRENT_USER, key, L"ShowBanner", RRF_RT_REG_DWORD, NULL, &v, &n) || v;
}

static void put_app(Out *o, UserNote *u) {
    AppInfo *a = NULL;
    AppDisplay *d = NULL;
    HSTRING s = NULL;
    // Fails for apps that are no longer installed.
    if (FAILED(CALL(u, get_AppInfo, &a))) a = NULL;
    if (a && FAILED(CALL(a, get_AppUserModelId, &s))) s = NULL;
    put_char(o, !s || pops_up(s) ? '1' : '0');
    put_char(o, '\t');
    put(o, s);
    put_char(o, '\t');
    s = NULL;
    if (a && SUCCEEDED(CALL(a, get_DisplayInfo, &d)) && d && SUCCEEDED(CALL(d, get_DisplayName, &s))) put(o, s);
    DROP(d);
    DROP(a);
}

static void put_texts(Out *o, UserNote *u) {
    static const wchar_t kGeneric[] = L"ToastGeneric";
    HSTRING_HEADER head;
    HSTRING name;
    Toast *t = NULL;
    Visual *v = NULL;
    Binding *b = NULL;
    TextList *l = NULL;
    UINT32 n = 0;
    WindowsCreateStringReference(kGeneric, ARRAYSIZE(kGeneric) - 1, &head, &name);
    if (SUCCEEDED(CALL(u, get_Notification, &t)) && t && SUCCEEDED(CALL(t, get_Visual, &v)) && v &&
        SUCCEEDED(CALL(v, GetBinding, name, &b)) && b && SUCCEEDED(CALL(b, GetTextElements, &l)) && l) CALL(l, get_Size, &n);
    for (UINT32 i = 0; i < n; i++) {
        NoteText *x = NULL;
        HSTRING s = NULL;
        // The first one is the title.
        put_char(o, i ? '\v' : '\t');
        if (SUCCEEDED(CALL(l, GetAt, i, &x)) && x && SUCCEEDED(CALL(x, get_Text, &s))) put(o, s);
        DROP(x);
    }
    if (!n) put_char(o, '\t');
    DROP(l);
    DROP(b);
    DROP(v);
    DROP(t);
}

static bool allowed(Listener *l) {
    enum __x_ABI_CWindows_CUI_CNotifications_CManagement_CUserNotificationListenerAccessStatus access = 0;
    return l && SUCCEEDED(CALL(l, GetAccessStatus, &access)) && access == UserNotificationListenerAccessStatus_Allowed;
}

// The first line is "allowed" or "denied", a tab, and whether do not disturb is on. Then one
// "id<TAB>age<TAB>year-month-day<TAB>hour:minute<TAB>pops up<TAB>app ID<TAB>app<TAB>title<VT>text<VT>text"
// line per notification, where a larger age is newer.
static size_t list_notes(Listener *l, int quiet_on, char *out, size_t cap) {
    ListOperation *op = NULL;
    NoteList *list = NULL;
    UINT32 n = 0;
    bool ok = allowed(l);
    Out o = {out, (size_t)sprintf_s(out, cap, "%s\t%d\n", ok ? "allowed" : "denied", quiet_on), cap};
    if (ok && SUCCEEDED(CALL(l, GetNotificationsAsync, NotificationKinds_Toast, &op)) && op && finish(op) &&
        SUCCEEDED(CALL(op, GetResults, &list)) && list) CALL(list, get_Size, &n);
    for (UINT32 i = 0; i < n && o.n + 8192 < cap; i++) {
        UserNote *u = NULL;
        UINT32 id = 0;
        __x_ABI_CWindows_CFoundation_CDateTime when = {0};
        if (FAILED(CALL(list, GetAt, i, &u)) || !u) continue;
        CALL(u, get_Id, &id);
        CALL(u, get_CreationTime, &when);
        FILETIME f = {(DWORD)when.UniversalTime, (DWORD)(when.UniversalTime >> 32)};
        SYSTEMTIME utc, t = {0};
        if (FileTimeToSystemTime(&f, &utc)) SystemTimeToTzSpecificLocalTime(NULL, &utc, &t);
        o.n += (size_t)sprintf_s(out + o.n, cap - o.n, "%u\t%lld\t%d-%d-%d\t%02d:%02d\t", id, when.UniversalTime, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
        put_app(&o, u);
        put_texts(&o, u);
        put_char(&o, '\n');
        CALL(u, Release);
    }
    DROP(list);
    DROP(op);
    return o.n;
}

static DWORD WINAPI notes_thread(void *arg) {
    (void)arg;
    static char text[sizeof g_text];
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return 1;
    Listener *l = get_listener();
    while (WaitForSingleObject(g_wake, LOOK_MS) != WAIT_FAILED && !g_stop) {
        UINT32 drop[ARRAYSIZE(g_drop)];
        AcquireSRWLockExclusive(&g_lock);
        int drop_n = g_drop_n, want = g_quiet_want;
        bool all = g_drop_all;
        memcpy(drop, g_drop, sizeof drop);
        g_drop_n = 0;
        g_drop_all = false;
        g_quiet_want = -1;
        ReleaseSRWLockExclusive(&g_lock);
        if (l && all) CALL(l, ClearNotifications);
        for (int i = 0; l && i < drop_n; i++) CALL(l, RemoveNotification, drop[i]);
        size_t n = list_notes(l, hold_quiet(want, allowed(l)), text, sizeof text);
        AcquireSRWLockExclusive(&g_lock);
        // Something was asked for meanwhile, so this list is already out of date.
        if (!g_drop_n && !g_drop_all && g_quiet_want < 0 && (n != g_text_n || memcmp(g_text, text, n))) {
            memcpy(g_text, text, n);
            g_text_n = n;
            InterlockedIncrement(&g_rev);
        }
        ReleaseSRWLockExclusive(&g_lock);
    }
    put_back();
    DROP(l);
    RoUninitialize();
    return 0;
}

static void wake(void) {
    if (!g_wake) g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (g_wake && !g_thread) g_thread = CreateThread(NULL, 0, notes_thread, NULL, 0, NULL);
    if (g_wake) SetEvent(g_wake);
}

// A number that changes with the list. The first call starts looking.
uint32_t bar_notes_rev(void) {
    if (!g_thread) wake();
    return (uint32_t)g_rev;
}

// Returns the last list read. It's empty after a change, until that shows.
uint64_t bar_notes_list(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_lock);
    uint64_t n = g_text_n <= cap ? g_text_n : 0;
    memcpy(out, g_text, n);
    ReleaseSRWLockShared(&g_lock);
    return n;
}
// Removes a notification, or all of them if `id` is 0.
void bar_notes_drop(uint32_t id) {
    AcquireSRWLockExclusive(&g_lock);
    if (!id) g_drop_all = true;
    else if (g_drop_n < (int)ARRAYSIZE(g_drop)) g_drop[g_drop_n++] = id;
    g_text_n = 0;
    ReleaseSRWLockExclusive(&g_lock);
    wake();
}

void bar_notes_quiet(uint32_t on) {
    AcquireSRWLockExclusive(&g_lock);
    g_quiet_want = on ? 1 : 0;
    g_text_n = 0;
    ReleaseSRWLockExclusive(&g_lock);
    wake();
}

// See `g_hold`.
void bar_notes_hold(uint32_t how) {
    if (InterlockedExchange(&g_hold, (LONG)how) == (LONG)how) return;
    if (how) {
        start_guard();
        // Before Explorer when signing out, since do not disturb is one of its services.
        SetProcessShutdownParameters(0x3F0, 0);
    }
    wake();
}

// What the user last chose in Windows, once: 1 for do not disturb, 2 for no longer, or 0.
uint32_t bar_notes_choice(void) { return (uint32_t)InterlockedExchange(&g_choice, 0); }

// Also puts do not disturb back.
void bar_notes_stop(void) {
    if (!g_thread) return;
    InterlockedExchange(&g_stop, 1);
    SetEvent(g_wake);
    WaitForSingleObject(g_thread, 3000);
}
// The day weeks start with in the user's region, where 0 is Sunday.
uint32_t bar_week_start(void) {
    DWORD day = 6;
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK | LOCALE_RETURN_NUMBER, (wchar_t *)&day, sizeof day / sizeof(wchar_t));
    return (day + 1) % 7;
}
