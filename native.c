// Windows features that need COM or a window procedure. Everything else is in Blood.
// Strings cross as UTF-8 slices (pointer, length); functions that return text write to `out` and
// return its length. Window handles cross as uint64_t.
#define COBJMACROS
#include "native.h"
#include <initguid.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <propkey.h>
#include <wincodec.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define EV_MOVE 3u
#define EV_DOWN 4u
#define EV_UP 5u
#define BUTTON_RIGHT (1u << 16)
#define BUTTON_MIDDLE (2u << 16)
#define FLAG_REDOCK 1u
#define FLAG_PROMPT 2u
#define KIND_POPUP 0u
#define KIND_BAR 1u
#define KIND_PANEL 2u
#define WM_ASKED (WM_APP + 0x3b1)
#define WM_NEWS (WM_APP + 0x3b2)
#define NEWS_WINDOWS 1
#define NEWS_STATUS 2
#define NEWS_LOOKUP 4
#define MAX_THUMBS 16
#define MAX_SCREENS 8

// Exported by Blood's `ui` package, in the same executable.
extern uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);

void wide(const uint8_t *s, size_t n, wchar_t out[TEXT_CAP]) {
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, out, TEXT_CAP - 1) : 0;
    out[k > 0 ? k : 0] = 0;
}

uint64_t narrow(const wchar_t *w, uint8_t *out, size_t cap) {
    int len = (int)wcslen(w);
    int k = len ? WideCharToMultiByte(CP_UTF8, 0, w, len, (char *)out, (int)cap, NULL, NULL) : 0;
    return k > 0 ? (uint64_t)k : 0;
}

// ---------------------------------------------------------------- window messages

static UINT g_shell_hook, g_taskbar_created;
static uint32_t g_flags;
static uint64_t g_flash[32];
static uint32_t g_flash_n;
static uint32_t g_keys[16]; // Win plus a number, the oldest first
static uint32_t g_keys_n;
static HWND g_bars[MAX_SCREENS]; // the first one is on the main screen
static uint32_t g_heard;         // messages for the bar's windows, apart from news
static volatile LONG g_news;     // NEWS_ bits

// From any thread: there's something for the app loop to look at, which wakes it if it sleeps.
static void tell(LONG news) {
    InterlockedOr(&g_news, news);
    if (g_bars[0]) PostMessageW(g_bars[0], WM_NEWS, 0, 0);
}

// Something that was looked up is there.
void tell_lookup(void) { tell(NEWS_LOOKUP); }

uint32_t bar_news(void) { return (uint32_t)InterlockedExchange(&g_news, 0); }

// From the keyboard thread: the Windows key was pressed, alone or with a number. `what` is one of the ASK_ values.
void ask_bar(uint32_t what) { if (g_bars[0]) PostMessageW(g_bars[0], WM_ASKED, what, 0); }

static void post_pointer(HWND h, uint64_t host, uint32_t kind, uint32_t button, LPARAM l) {
    double k = 96.0 / GetDpiForWindow(h) * 16.0;
    blood_ui_post_event(host, kind, button, llround(GET_X_LPARAM(l) * k), llround(GET_Y_LPARAM(l) * k));
}

// Blood's Windows host reports only the left button and never reports the pointer leaving, although
// its event format has both. This adds them. `kind` is one of the KIND_ values.
static LRESULT CALLBACK bar_proc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR kind, DWORD_PTR host) {
    if (m != g_shell_hook && m != WM_NEWS) g_heard++;
    switch (m) {
        case WM_NEWS: return 0;
        // Panels are typed in, so they do take the focus.
        case WM_MOUSEACTIVATE: if (kind == KIND_PANEL) break; return MA_NOACTIVATE;
        // The event only wakes the app loop, which then reads the flag or the key.
        case WM_ASKED:
            if (w == ASK_PROMPT) g_flags |= FLAG_PROMPT;
            else if (g_keys_n < 16) g_keys[g_keys_n++] = (uint32_t)w;
            blood_ui_post_event(host, EV_MOVE, 0, -1600, -1600);
            return 0;
        case WM_RBUTTONDOWN: SetCapture(h); post_pointer(h, host, EV_DOWN, BUTTON_RIGHT, l); return 0;
        case WM_RBUTTONUP: ReleaseCapture(); post_pointer(h, host, EV_UP, BUTTON_RIGHT, l); return 0;
        case WM_MBUTTONDOWN: SetCapture(h); post_pointer(h, host, EV_DOWN, BUTTON_MIDDLE, l); return 0;
        case WM_MBUTTONUP: ReleaseCapture(); post_pointer(h, host, EV_UP, BUTTON_MIDDLE, l); return 0;
        // While a button is down the pointer can go anywhere, such as during a drag. It leaves on release.
        case WM_MOUSELEAVE: if (GetCapture() != h) blood_ui_post_event(host, EV_MOVE, 0, -1600, -1600); break;
        case WM_LBUTTONUP: {
            LRESULT r = DefSubclassProc(h, m, w, l);
            POINT p;
            if (GetCursorPos(&p) && WindowFromPoint(p) != h) blood_ui_post_event(host, EV_MOVE, 0, -1600, -1600);
            return r;
        }
        case WM_DISPLAYCHANGE: g_flags |= FLAG_REDOCK; break;
        case WM_NCDESTROY:
            for (int i = 0; i < MAX_SCREENS; i++) if (g_bars[i] == h) g_bars[i] = NULL;
            RemoveWindowSubclass(h, bar_proc, kind);
            break;
    }
    if (m == g_taskbar_created && m) g_flags |= FLAG_REDOCK;
    if (m == g_shell_hook && m) {
        if (w == HSHELL_FLASH && g_flash_n < 32) g_flash[g_flash_n++] = (uint64_t)l;
        // Titles can change many times a second, so they wait for the next scan.
        if (w != HSHELL_REDRAW) InterlockedOr(&g_news, NEWS_WINDOWS);
        return 0;
    }
    return DefSubclassProc(h, m, w, l);
}

// Call first: the shell functions below need COM, and screens are measured in real pixels.
void bar_init(void) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // It rarely has much to do, but shouldn't stutter while other programs keep the processor busy.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
}

uint32_t bar_attach(uint64_t hwnd, uint64_t host, uint32_t kind) {
    HWND h = (HWND)hwnd;
    if (kind == KIND_BAR) {
        int i = 0;
        while (i < MAX_SCREENS - 1 && g_bars[i]) i++;
        g_bars[i] = h;
        // Once is enough for the news about other windows.
        if (i) return SetWindowSubclass(h, bar_proc, kind, (DWORD_PTR)host);
        g_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
        if (RegisterShellHookWindow(h)) g_shell_hook = RegisterWindowMessageW(L"SHELLHOOK");
    }
    return SetWindowSubclass(h, bar_proc, kind, (DWORD_PTR)host);
}

uint32_t bar_take_flags(void) { uint32_t f = g_flags; g_flags = 0; return f; }

// The next Win plus a number, or 0.
uint32_t bar_take_key(void) {
    if (!g_keys_n) return 0;
    uint32_t k = g_keys[0];
    memmove(g_keys, g_keys + 1, --g_keys_n * sizeof *g_keys);
    return k;
}

uint64_t bar_take_flash(void) { return g_flash_n ? g_flash[--g_flash_n] : 0; }

// Sleeps until a message arrives or the time is up. Returns 1 without sleeping if the windows got messages
// since the last call, because the app loop may not have seen them yet.
uint32_t bar_nap(uint32_t ms) {
    static uint32_t last;
    if (g_heard != last) { last = g_heard; return 1; }
    MsgWaitForMultipleObjectsEx(0, NULL, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    return 0;
}

// Bit 0: over a bar. Bit 1: over the popup. Bit 2: a button is down elsewhere. Bit 3: Esc.
uint32_t bar_pointer(uint64_t popup) {
    // The low bit means pressed since the last call. After a pause that's old news, such as an Esc meant
    // for another app, and would close a menu as it opens.
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    const int pressed = now - last > 200 ? 0x8000 : 0x8001;
    last = now;
    POINT p;
    GetCursorPos(&p);
    HWND at = GetAncestor(WindowFromPoint(p), GA_ROOT);
    uint32_t r = popup && at == (HWND)popup ? 2u : 0u;
    for (int i = 0; i < MAX_SCREENS && at; i++) if (g_bars[i] == at) r = 1u;
    bool down = (GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & pressed;
    if (down && !r) r |= 4u;
    if (GetAsyncKeyState(VK_ESCAPE) & pressed) r |= 8u;
    return r;
}

// ---------------------------------------------------------------- screens

typedef struct { RECT area, work; int32_t dpi, main; } Place;
typedef struct { Place at[MAX_SCREENS]; int n; } Places;

static BOOL CALLBACK add_screen(HMONITOR m, HDC dc, LPRECT r, LPARAM to) {
    (void)dc, (void)r;
    typedef HRESULT(WINAPI *DpiOf)(HMONITOR, int, UINT *, UINT *);
    static DpiOf dpi_of;
    if (!dpi_of) dpi_of = (DpiOf)(void *)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    Places *all = (Places *)to;
    MONITORINFO info = {.cbSize = sizeof info};
    UINT x = 96, y = 96;
    if (all->n == MAX_SCREENS || !GetMonitorInfoW(m, &info)) return TRUE;
    if (dpi_of) dpi_of(m, 0, &x, &y);
    all->at[all->n++] = (Place){info.rcMonitor, info.rcWork, (int32_t)x, info.dwFlags & MONITORINFOF_PRIMARY ? 1 : 0};
    return TRUE;
}

// The main screen first, then from left to right.
static int by_place(const void *a, const void *b) {
    const Place *p = a, *q = b;
    if (p->main != q->main) return q->main - p->main;
    return p->area.left != q->area.left ? (p->area.left > q->area.left) - (p->area.left < q->area.left)
                                        : (p->area.top > q->area.top) - (p->area.top < q->area.top);
}

// Writes ten numbers for each screen: its edges, those of its work area, its DPI and whether it's the main
// one. Returns how many screens.
uint64_t bar_screens(int32_t *out, size_t cap) {
    Places all = {.n = 0};
    EnumDisplayMonitors(NULL, NULL, add_screen, (LPARAM)&all);
    qsort(all.at, (size_t)all.n, sizeof *all.at, by_place);
    int n = min(all.n, (int)(cap * sizeof *out / sizeof *all.at));
    memcpy(out, all.at, (size_t)n * sizeof *all.at);
    return (uint64_t)n;
}

// Blood places a window with the scale of the screen it's on, so one that opens for a screen with another
// scale lands in the wrong place. This puts it right, and does nothing when it is. The size changes along
// with the scale, so it can take more than one try.
void bar_place(uint64_t hwnd, int32_t x, int32_t y, int32_t w, int32_t h) {
    HWND win = (HWND)hwnd;
    RECT r;
    for (int i = 0; i < 3 && GetWindowRect(win, &r); i++) {
        const int slack = (int)GetDpiForWindow(win) / 96 + 1;
        if (abs(r.left - x) < 2 && abs(r.top - y) < 2 && abs(r.right - r.left - w) <= slack && abs(r.bottom - r.top - h) <= slack) return;
        SetWindowPos(win, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

// Cuts a window off at these edges, so what sticks out doesn't take clicks on the next screen.
void bar_keep_inside(uint64_t hwnd, int32_t left, int32_t top, int32_t right, int32_t bottom) {
    RECT r, now, want, edge = {left, top, right, bottom};
    if (!GetWindowRect((HWND)hwnd, &r) || !IntersectRect(&want, &r, &edge)) return;
    OffsetRect(&want, -r.left, -r.top);
    if (GetWindowRgnBox((HWND)hwnd, &now) == SIMPLEREGION && EqualRect(&now, &want)) return;
    SetWindowRgn((HWND)hwnd, CreateRectRgnIndirect(&want), FALSE);
}

// Undoes that.
void bar_keep_whole(uint64_t hwnd) {
    RECT r;
    if (GetWindowRgnBox((HWND)hwnd, &r) != ERROR) SetWindowRgn((HWND)hwnd, NULL, FALSE);
}

// ---------------------------------------------------------------- app identity

// The shell's own mapping from a window or shortcut to the ID the taskbar groups by. Undocumented,
// so a failure falls back to the program's path.
typedef struct Resolver Resolver;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(Resolver *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(Resolver *);
    ULONG(STDMETHODCALLTYPE *Release)(Resolver *);
    HRESULT(STDMETHODCALLTYPE *ForShortcut)(Resolver *, IShellItem *, wchar_t **);
    HRESULT(STDMETHODCALLTYPE *ForShortcutObject)(Resolver *, IShellLinkW *, IShellItem *, wchar_t **);
    HRESULT(STDMETHODCALLTYPE *ForWindow)(Resolver *, HWND, wchar_t **, BOOL *, BOOL *, BOOL *);
} ResolverVtbl;
struct Resolver { const ResolverVtbl *v; };

static const GUID kResolverClass = {0x660b90c8, 0x73a9, 0x4b58, {0x8c, 0xae, 0x35, 0x5b, 0x7f, 0x55, 0x34, 0x1b}};
static const GUID kResolverId = {0xde25675a, 0x72de, 0x44b4, {0x93, 0x73, 0x05, 0x17, 0x04, 0x50, 0xc1, 0x40}};

static Resolver *resolver(void) {
    static Resolver *r;
    static bool tried;
    if (!tried) {
        tried = true;
        if (FAILED(CoCreateInstance(&kResolverClass, NULL, CLSCTX_INPROC_SERVER, &kResolverId, (void **)&r))) r = NULL;
    }
    return r;
}

bool exe_of(HWND h, wchar_t out[TEXT_CAP]) {
    DWORD pid = 0, n = TEXT_CAP;
    GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    bool ok = p && QueryFullProcessImageNameW(p, 0, out, &n);
    if (p) CloseHandle(p);
    if (!ok) out[0] = 0;
    return ok;
}

uint64_t bar_app_exe(uint64_t hwnd, uint8_t *out, size_t cap) {
    wchar_t w[TEXT_CAP];
    return exe_of((HWND)hwnd, w) ? narrow(w, out, cap) : 0;
}

uint64_t bar_app_id(uint64_t hwnd, uint8_t *out, size_t cap) {
    wchar_t *id = NULL;
    BOOL a, b, c;
    Resolver *r = resolver();
    if (r && SUCCEEDED(r->v->ForWindow(r, (HWND)hwnd, &id, &a, &b, &c)) && id) {
        uint64_t n = narrow(id, out, cap);
        CoTaskMemFree(id);
        if (n) return n;
    }
    return bar_app_exe(hwnd, out, cap);
}

static IShellItem *app_item(const uint8_t *id, size_t n) {
    wchar_t w[TEXT_CAP], path[TEXT_CAP + 32] = L"shell:AppsFolder\\";
    wide(id, n, w);
    if (!w[0]) return NULL;
    wcscat_s(path, TEXT_CAP + 32, w);
    IShellItem *item = NULL;
    return SUCCEEDED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item)) ? item : NULL;
}

static IShellItem *file_item(const uint8_t *path, size_t n) {
    wchar_t w[TEXT_CAP];
    wide(path, n, w);
    IShellItem *item = NULL;
    return w[0] && SUCCEEDED(SHCreateItemFromParsingName(w, NULL, &IID_IShellItem, (void **)&item)) ? item : NULL;
}

uint64_t bar_app_name(const uint8_t *id, size_t id_n, const uint8_t *exe, size_t exe_n, uint8_t *out, size_t cap) {
    uint64_t n = 0;
    wchar_t *name = NULL;
    IShellItem *item = app_item(id, id_n);
    if (item) {
        if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &name))) n = narrow(name, out, cap);
    } else if ((item = file_item(exe, exe_n))) {
        IShellItem2 *two = NULL;
        if (SUCCEEDED(IShellItem_QueryInterface(item, &IID_IShellItem2, (void **)&two))) {
            if (SUCCEEDED(IShellItem2_GetString(two, &PKEY_FileDescription, &name))) n = narrow(name, out, cap);
            IShellItem2_Release(two);
        }
        if (!n && SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_NORMALDISPLAY, &name))) n = narrow(name, out, cap);
    }
    CoTaskMemFree(name);
    if (item) IShellItem_Release(item);
    return n;
}

// The apps pinned to the Windows taskbar, one "id<TAB>exe" line each.
uint64_t bar_windows_pins(uint8_t *out, size_t cap) {
    wchar_t dir[MAX_PATH], pat[MAX_PATH + 16], path[MAX_PATH * 2];
    if (!ExpandEnvironmentStringsW(L"%APPDATA%\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar", dir, MAX_PATH)) return 0;
    swprintf_s(pat, MAX_PATH + 16, L"%s\\*.lnk", dir);
    WIN32_FIND_DATAW f;
    HANDLE find = FindFirstFileW(pat, &f);
    if (find == INVALID_HANDLE_VALUE) return 0;
    uint64_t n = 0;
    Resolver *r = resolver();
    do {
        swprintf_s(path, MAX_PATH * 2, L"%s\\%s", dir, f.cFileName);
        IShellItem *item = NULL;
        if (FAILED(SHCreateItemFromParsingName(path, NULL, &IID_IShellItem, (void **)&item))) continue;
        wchar_t exe[MAX_PATH] = L"", *id = NULL;
        IShellLinkW *link = NULL;
        if (SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_SFUIObject, &IID_IShellLinkW, (void **)&link))) {
            IShellLinkW_GetPath(link, exe, MAX_PATH, NULL, 0);
            IShellLinkW_Release(link);
        }
        if (r) r->v->ForShortcut(r, item, &id);
        const wchar_t *key = id && id[0] ? id : exe;
        if (key[0] && n + 4 * (wcslen(key) + wcslen(exe)) + 2 < cap) {
            n += narrow(key, out + n, cap - n);
            out[n++] = '\t';
            n += narrow(exe, out + n, cap - n);
            out[n++] = '\n';
        }
        CoTaskMemFree(id);
        IShellItem_Release(item);
    } while (FindNextFileW(find, &f));
    FindClose(find);
    return n;
}

// ---------------------------------------------------------------- icons

static Pixels bitmap_pixels(HBITMAP bmp) {
    BITMAP b;
    if (!bmp || !GetObjectW(bmp, sizeof b, &b) || b.bmWidth <= 0 || b.bmHeight == 0) return (Pixels){0};
    int h = abs(b.bmHeight);
    BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), b.bmWidth, -h, 1, 32, BI_RGB}};
    Pixels p = {malloc((size_t)b.bmWidth * h * 4), b.bmWidth, h};
    HDC dc = GetDC(NULL);
    if (p.px && !GetDIBits(dc, bmp, 0, h, p.px, &bi, DIB_RGB_COLORS)) { free(p.px); p.px = NULL; }
    ReleaseDC(NULL, dc);
    return p;
}

Pixels item_pixels(IShellItem *item) {
    Pixels p = {0};
    IShellItemImageFactory *f = NULL;
    HBITMAP bmp = NULL;
    if (SUCCEEDED(IShellItem_QueryInterface(item, &IID_IShellItemImageFactory, (void **)&f))) {
        if (SUCCEEDED(IShellItemImageFactory_GetImage(f, ((SIZE){256, 256}), SIIGBF_ICONONLY, &bmp))) p = bitmap_pixels(bmp);
        IShellItemImageFactory_Release(f);
    }
    if (bmp) DeleteObject(bmp);
    return p;
}

static Pixels draw_icon(HICON icon, int w, int h, UINT how) {
    BITMAPINFO bi = {.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    Pixels p = {bmp ? malloc((size_t)w * h * 4) : NULL, w, h};
    if (p.px) {
        HGDIOBJ old = SelectObject(dc, bmp);
        DrawIconEx(dc, 0, 0, icon, w, h, 0, NULL, how);
        GdiFlush();
        memcpy(p.px, bits, (size_t)w * h * 4);
        SelectObject(dc, old);
    }
    if (bmp) DeleteObject(bmp);
    DeleteDC(dc);
    return p;
}

// Reads an icon at its own size. Old icons have no alpha channel, so theirs comes from the mask.
Pixels icon_pixels(HICON icon) {
    ICONINFO info;
    BITMAP b = {0};
    if (!icon || !GetIconInfo(icon, &info)) return (Pixels){0};
    GetObjectW(info.hbmColor ? info.hbmColor : info.hbmMask, sizeof b, &b);
    int w = b.bmWidth, h = info.hbmColor ? b.bmHeight : b.bmHeight / 2;
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return (Pixels){0};
    Pixels p = draw_icon(icon, w, h, DI_NORMAL);
    if (!p.px) return p;
    for (int i = 0; i < w * h; i++) if (p.px[i * 4 + 3]) return p;
    Pixels mask = draw_icon(icon, w, h, DI_MASK);
    for (int i = 0; mask.px && i < w * h; i++) {
        if (mask.px[i * 4]) memset(p.px + i * 4, 0, 4); else p.px[i * 4 + 3] = 255;
    }
    free(mask.px);
    return p;
}

static Pixels window_pixels(HWND h) {
    DWORD_PTR icon = 0;
    SendMessageTimeoutW(h, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 100, &icon);
    if (!icon) icon = GetClassLongPtrW(h, GCLP_HICON);
    return icon_pixels((HICON)icon);
}

static Pixels file_pixels(const wchar_t *path) {
    Pixels p = {0};
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *d = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *src = NULL;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(d, 0, &frame)) &&
        SUCCEEDED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppPBGRA, (IWICBitmapSource *)frame, &src)) &&
        SUCCEEDED(IWICBitmapSource_GetSize(src, &w, &h)) && w && h && w <= 2048 && h <= 2048) {
        p = (Pixels){malloc((size_t)w * h * 4), (int)w, (int)h};
        if (p.px && FAILED(IWICBitmapSource_CopyPixels(src, NULL, w * 4, w * h * 4, p.px))) { free(p.px); p.px = NULL; }
    }
    if (src) IWICBitmapSource_Release(src);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (d) IWICBitmapDecoder_Release(d);
    if (f) IWICImagingFactory_Release(f);
    return p;
}

// Trims the transparent margin, so every icon fills the same square, then area-averages down to
// `size` and writes straight-alpha RGBA.
void fit(Pixels p, int size, uint8_t *out) {
    int l = p.w, t = p.h, r = 0, b = 0;
    bool any = false;
    for (int i = 0; i < p.w * p.h; i++) any |= p.px[i * 4 + 3] != 0;
    for (int y = 0; y < p.h; y++) for (int x = 0; x < p.w; x++) {
        uint8_t *q = p.px + (y * p.w + x) * 4;
        if (!any) q[3] = 255; // an old icon with no alpha channel
        if (q[3] > 12) {
            if (x < l) l = x;
            if (x >= r) r = x + 1;
            if (y < t) t = y;
            if (y >= b) b = y + 1;
        }
    }
    if (r <= l || b <= t) { l = t = 0; r = p.w; b = p.h; }
    double side = r - l > b - t ? r - l : b - t;
    double ox = (l + r - side) / 2, oy = (t + b - side) / 2, step = side / size;
    for (int dy = 0; dy < size; dy++) for (int dx = 0; dx < size; dx++) {
        double x0 = ox + dx * step, y0 = oy + dy * step, x1 = x0 + step, y1 = y0 + step, s[4] = {0};
        for (int y = (int)floor(y0); y < y1; y++) for (int x = (int)floor(x0); x < x1; x++) {
            if (x < 0 || y < 0 || x >= p.w || y >= p.h) continue;
            double k = (fmin(x1, x + 1) - fmax(x0, x)) * (fmin(y1, y + 1) - fmax(y0, y));
            const uint8_t *q = p.px + (y * p.w + x) * 4;
            for (int c = 0; c < 4; c++) s[c] += q[c] * k;
        }
        uint8_t *o = out + (dy * size + dx) * 4;
        double a = s[3];
        for (int c = 0; c < 3; c++) o[c] = a > 0 ? (uint8_t)fmin(255, s[2 - c] / a * 255 + 0.5) : 0;
        o[3] = (uint8_t)fmin(255, a / (step * step) + 0.5);
    }
}

// Tries the custom file, then the app's own icon, then its program file, then the window.
static bool find_icon(const uint8_t *file, size_t file_n, const uint8_t *id, size_t id_n, const uint8_t *exe, size_t exe_n,
                      uint64_t hwnd, uint32_t size, uint8_t *out) {
    wchar_t w[TEXT_CAP];
    wide(file, file_n, w);
    Pixels p = {0};
    if (w[0] && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) p = file_pixels(w);
    for (int i = 0; i < 2 && !p.px; i++) {
        IShellItem *item = i ? file_item(exe, exe_n) : app_item(id, id_n);
        if (item) { p = item_pixels(item); IShellItem_Release(item); }
    }
    if (!p.px && hwnd) p = window_pixels((HWND)hwnd);
    if (!p.px) return false;
    fit(p, (int)size, out);
    free(p.px);
    return true;
}

// ---------------------------------------------------------------- lookups

#define PART_CAP 3072

typedef struct { size_t n; uint8_t at[PART_CAP]; } Part;

// An app's name or icon. Windows can take a tenth of a second to find one, so each has its own thread.
typedef struct Lookup {
    struct Lookup *next;
    uint64_t ticket, hwnd; // without a ticket it's for a name
    uint32_t size;
    bool ok;
    Part id, exe, file;
    size_t n;
    uint8_t out[]; // the name after the ID and a tab, or the icon
} Lookup;

static SRWLOCK g_found_lock = SRWLOCK_INIT; // guards the next one
static Lookup *g_found;

static void put_part(Part *p, const uint8_t *s, size_t n) { if (n <= PART_CAP) memcpy(p->at, s, p->n = n); }

static DWORD WINAPI lookup_thread(void *arg) {
    Lookup *l = arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (l->ticket) {
        l->ok = find_icon(l->file.at, l->file.n, l->id.at, l->id.n, l->exe.at, l->exe.n, l->hwnd, l->size, l->out);
    } else {
        memcpy(l->out, l->id.at, l->id.n);
        l->out[l->id.n] = '\t';
        l->n = l->id.n + 1 + bar_app_name(l->id.at, l->id.n, l->exe.at, l->exe.n, l->out + l->id.n + 1, PART_CAP);
    }
    CoUninitialize();
    AcquireSRWLockExclusive(&g_found_lock);
    l->next = g_found;
    g_found = l;
    ReleaseSRWLockExclusive(&g_found_lock);
    tell(NEWS_LOOKUP);
    return 0;
}

static void look_up(Lookup *l) {
    HANDLE t = l ? CreateThread(NULL, 0, lookup_thread, l, 0, NULL) : NULL;
    if (t) CloseHandle(t); else free(l);
}

// Takes one that's done off the list. The caller frees it.
static Lookup *take_found(bool icon) {
    AcquireSRWLockExclusive(&g_found_lock);
    Lookup **at = &g_found;
    while (*at && ((*at)->ticket != 0) != icon) at = &(*at)->next;
    Lookup *l = *at;
    if (l) *at = l->next;
    ReleaseSRWLockExclusive(&g_found_lock);
    return l;
}

void bar_name_ask(const uint8_t *id, size_t id_n, const uint8_t *exe, size_t exe_n) {
    Lookup *l = calloc(1, sizeof *l + PART_CAP * 2 + 1);
    if (l) { put_part(&l->id, id, id_n); put_part(&l->exe, exe, exe_n); }
    look_up(l);
}

// One "id<TAB>name" that was found, or nothing.
uint64_t bar_name_take(uint8_t *out, size_t cap) {
    Lookup *l = take_found(false);
    uint64_t n = l && l->n <= cap ? l->n : 0;
    if (n) memcpy(out, l->out, n);
    free(l);
    return n;
}

void bar_icon_ask(uint64_t ticket, const uint8_t *file, size_t file_n, const uint8_t *id, size_t id_n, const uint8_t *exe, size_t exe_n,
                  uint64_t hwnd, uint32_t size) {
    if (!size) return;
    Lookup *l = calloc(1, sizeof *l + (size_t)size * size * 4);
    if (l) {
        l->ticket = ticket;
        l->hwnd = hwnd;
        l->size = size;
        put_part(&l->file, file, file_n);
        put_part(&l->id, id, id_n);
        put_part(&l->exe, exe, exe_n);
    }
    look_up(l);
}

// The size of the next icon that was looked up, or 0.
uint32_t bar_icon_ready(void) {
    AcquireSRWLockShared(&g_found_lock);
    const Lookup *l = g_found;
    while (l && !l->ticket) l = l->next;
    uint32_t r = l ? l->size : 0;
    ReleaseSRWLockShared(&g_found_lock);
    return r;
}

// Its ticket, which is negative if there was none to find.
int64_t bar_icon_take(uint8_t *out, size_t cap) {
    Lookup *l = take_found(true);
    if (!l) return 0;
    size_t n = (size_t)l->size * l->size * 4;
    int64_t r = l->ok && n <= cap ? (int64_t)l->ticket : -(int64_t)l->ticket;
    if (r > 0) memcpy(out, l->out, n);
    free(l);
    return r;
}

// ---------------------------------------------------------------- actions

typedef struct { bool admin; size_t id_n; uint8_t id[TEXT_CAP * 3]; wchar_t target[TEXT_CAP]; } Launch;

static DWORD WINAPI launch_thread(void *arg) {
    Launch *l = arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t w[TEXT_CAP], path[TEXT_CAP + 32] = L"shell:AppsFolder\\";
    IShellItem *item = app_item(l->id, l->id_n);
    if (item) {
        IShellItem_Release(item);
        wide(l->id, l->id_n, w);
        wcscat_s(path, TEXT_CAP + 32, w);
    }
    const wchar_t *target = item ? path : l->target;
    if (target[0]) ShellExecuteW(NULL, l->admin ? L"runas" : NULL, target, NULL, NULL, SW_SHOWNORMAL);
    CoUninitialize();
    free(l);
    return 0;
}

// Runs on its own thread, because an elevation prompt would freeze the bar. `exe` is for an app Windows
// doesn't list.
void bar_launch(const uint8_t *id, size_t id_n, const uint8_t *exe, size_t exe_n, uint32_t admin) {
    Launch *l = calloc(1, sizeof *l);
    if (!l) return;
    l->admin = admin;
    if (id_n <= sizeof l->id) memcpy(l->id, id, l->id_n = id_n);
    wide(exe, exe_n, l->target);
    HANDLE t = CreateThread(NULL, 0, launch_thread, l, 0, NULL);
    if (t) CloseHandle(t); else free(l);
}

void bar_open(const uint8_t *target, size_t n) { bar_launch(NULL, 0, target, n, 0); }

static void key(WORD vk, bool up) {
    INPUT i = {.type = INPUT_KEYBOARD, .ki = {.wVk = vk, .dwFlags = up ? KEYEVENTF_KEYUP : 0}};
    SendInput(1, &i, sizeof i);
}

// Presses Win plus a key.
void bar_win_key(uint32_t vk) {
    key(VK_LWIN, false);
    key((WORD)vk, false);
    key((WORD)vk, true);
    key(VK_LWIN, true);
}

// mode 0 asks, 1 turns on, 2 turns off. Returns whether the bar starts at login.
uint32_t bar_login(uint32_t mode) {
    static const wchar_t kRun[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", kName[] = L"BloodBar";
    if (mode == 1) {
        wchar_t exe[TEXT_CAP], cmd[TEXT_CAP + 2];
        GetModuleFileNameW(NULL, exe, TEXT_CAP);
        swprintf_s(cmd, TEXT_CAP + 2, L"\"%s\"", exe);
        RegSetKeyValueW(HKEY_CURRENT_USER, kRun, kName, REG_SZ, cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
    } else if (mode == 2) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRun, kName);
    }
    return RegGetValueW(HKEY_CURRENT_USER, kRun, kName, RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

// ---------------------------------------------------------------- live previews

static HTHUMBNAIL g_thumbs[MAX_THUMBS];
static int g_thumb_n;

void bar_thumbs_clear(void) {
    while (g_thumb_n) DwmUnregisterThumbnail(g_thumbs[--g_thumb_n]);
}

// Draws a live picture of `src` centred in the given pixel box of `popup`.
uint32_t bar_thumb(uint64_t popup, uint64_t src, int32_t x, int32_t y, int32_t w, int32_t h) {
    HTHUMBNAIL t;
    SIZE s;
    if (g_thumb_n == MAX_THUMBS || FAILED(DwmRegisterThumbnail((HWND)popup, (HWND)src, &t))) return 0;
    g_thumbs[g_thumb_n++] = t;
    if (FAILED(DwmQueryThumbnailSourceSize(t, &s)) || s.cx <= 0 || s.cy <= 0) return 0;
    double k = fmin((double)w / s.cx, (double)h / s.cy);
    int tw = (int)(s.cx * k), th = (int)(s.cy * k), l = x + (w - tw) / 2, top = y + (h - th) / 2;
    DWM_THUMBNAIL_PROPERTIES p = {
        .dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY,
        .rcDestination = {l, top, l + tw, top + th}, .opacity = 255, .fVisible = TRUE,
    };
    return SUCCEEDED(DwmUpdateThumbnailProperties(t, &p));
}

// ---------------------------------------------------------------- system status

DEFINE_GUID(kEnumClass, 0xbcde0395, 0xe52f, 0x467c, 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e);
DEFINE_GUID(kEnumId, 0xa95664d2, 0x9614, 0x4f35, 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6);
DEFINE_GUID(kVolumeId, 0x5cdf2c82, 0x841e, 0x4546, 0x97, 0x22, 0x0c, 0xf7, 0x40, 0x78, 0x22, 0x9a);

DEFINE_GUID(kVolumeEventsId, 0x657804fa, 0xd6ad, 0x4496, 0x8a, 0x60, 0x35, 0x27, 0x52, 0xaf, 0x4f, 0x89);

typedef struct { int32_t battery, charging, volume, muted, network; } Status;

static HANDLE g_status_due;                  // set when there's a reason to look before two seconds are over
static SRWLOCK g_status_lock = SRWLOCK_INIT; // guards the rest
static Status g_status;
static bool g_status_asked, g_flip;
static int32_t g_level = -1, g_delta;

static HRESULT STDMETHODCALLTYPE events_query(IAudioEndpointVolumeCallback *me, REFIID id, void **out) {
    *out = IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &kVolumeEventsId) ? me : NULL;
    return *out ? S_OK : E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE events_count(IAudioEndpointVolumeCallback *me) { (void)me; return 1; } // never freed
static HRESULT STDMETHODCALLTYPE on_volume(IAudioEndpointVolumeCallback *me, PAUDIO_VOLUME_NOTIFICATION_DATA d) {
    (void)me; (void)d;
    SetEvent(g_status_due);
    return S_OK;
}
static IAudioEndpointVolumeCallbackVtbl g_events_calls = {events_query, events_count, events_count, on_volume};
static IAudioEndpointVolumeCallback g_events = {&g_events_calls};

// The volume control of the speakers in use, which is kept until others are.
static IAudioEndpointVolume *speakers(void) {
    static IMMDeviceEnumerator *all;
    static IAudioEndpointVolume *volume;
    static wchar_t *id;
    IMMDevice *d = NULL;
    wchar_t *now = NULL;
    if (!all && FAILED(CoCreateInstance(&kEnumClass, NULL, CLSCTX_ALL, &kEnumId, (void **)&all))) { all = NULL; return NULL; }
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eMultimedia, &d))) IMMDevice_GetId(d, &now);
    float level;
    // It also stops working when Windows' audio service restarts.
    if (volume && (!now || !id || wcscmp(now, id) || FAILED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(volume, &level)))) {
        IAudioEndpointVolume_UnregisterControlChangeNotify(volume, &g_events);
        IAudioEndpointVolume_Release(volume);
        volume = NULL;
    }
    if (now && !volume) {
        if (SUCCEEDED(IMMDevice_Activate(d, &kVolumeId, CLSCTX_ALL, NULL, (void **)&volume))) IAudioEndpointVolume_RegisterControlChangeNotify(volume, &g_events);
        else volume = NULL;
    }
    CoTaskMemFree(id);
    id = now;
    if (d) IMMDevice_Release(d);
    if (!now) { IMMDeviceEnumerator_Release(all); all = NULL; }
    return volume;
}

// 0 offline, 1 Wi-Fi, 2 wired. A VPN counts as whatever carries it.
static int32_t network(void) {
    DWORD best = 0;
    if (GetBestInterface(0x08080808, &best) != NO_ERROR) return 0; // only a routing lookup
    MIB_IF_ROW2 row = {.InterfaceIndex = best};
    if (GetIfEntry2(&row) == NO_ERROR) {
        if (row.Type == IF_TYPE_IEEE80211) return 1;
        if (row.InterfaceAndOperStatusFlags.HardwareInterface) return 2;
    }
    int32_t kind = 2;
    MIB_IF_TABLE2 *t = NULL;
    if (GetIfTable2(&t) == NO_ERROR) {
        for (ULONG i = 0; i < t->NumEntries; i++)
            if (t->Table[i].Type == IF_TYPE_IEEE80211 && t->Table[i].OperStatus == IfOperStatusUp &&
                t->Table[i].InterfaceAndOperStatusFlags.HardwareInterface) kind = 1;
        FreeMibTable(t);
    }
    return kind;
}

// -1 means there is no battery or no audio device.
static Status read_status(IAudioEndpointVolume *v) {
    Status s = {-1, 0, -1, 0, network()};
    SYSTEM_POWER_STATUS p;
    if (GetSystemPowerStatus(&p) && !(p.BatteryFlag & 128) && p.BatteryLifePercent <= 100) {
        s.battery = p.BatteryLifePercent;
        s.charging = p.ACLineStatus == 1;
    }
    float level = 0;
    BOOL muted = FALSE;
    if (v && SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &level))) {
        IAudioEndpointVolume_GetMute(v, &muted);
        s.volume = (int32_t)lroundf(level * 100);
        s.muted = muted;
    }
    return s;
}

// Changes the volume and reads the status. The audio service can take a twentieth of a second to answer.
static DWORD WINAPI status_thread(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (;;) {
        AcquireSRWLockExclusive(&g_status_lock);
        int32_t level = g_level, delta = g_delta;
        bool flip = g_flip, asked = g_status_asked;
        g_level = -1;
        g_delta = 0;
        g_flip = g_status_asked = false;
        ReleaseSRWLockExclusive(&g_status_lock);
        IAudioEndpointVolume *v = speakers();
        float was = 0;
        BOOL muted = FALSE;
        if (v && level >= 0) {
            IAudioEndpointVolume_SetMasterVolumeLevelScalar(v, fminf(1, level / 100.0f), NULL);
            IAudioEndpointVolume_SetMute(v, level == 0, NULL);
        }
        if (v && delta && SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(v, &was)))
            IAudioEndpointVolume_SetMasterVolumeLevelScalar(v, fminf(1, fmaxf(0, was + delta / 100.0f)), NULL);
        if (v && flip && SUCCEEDED(IAudioEndpointVolume_GetMute(v, &muted))) IAudioEndpointVolume_SetMute(v, !muted, NULL);
        Status s = read_status(v);
        AcquireSRWLockExclusive(&g_status_lock);
        bool changed = asked || memcmp(&s, &g_status, sizeof s);
        g_status = s;
        ReleaseSRWLockExclusive(&g_status_lock);
        if (changed) tell(NEWS_STATUS);
        WaitForSingleObject(g_status_due, 2000);
    }
}

// Asks for a change: to a level unless that's negative, by `delta` percent, and flipping mute if `mute` is set.
void bar_volume(int32_t level, int32_t delta, uint32_t mute) {
    AcquireSRWLockExclusive(&g_status_lock);
    if (level >= 0) { g_level = level; g_delta = 0; }
    g_delta += delta;
    g_flip ^= mute != 0;
    g_status_asked = true;
    ReleaseSRWLockExclusive(&g_status_lock);
    SetEvent(g_status_due);
}

// Copies the last status, unless the volume is about to change again.
void bar_status(Status *s) {
    AcquireSRWLockShared(&g_status_lock);
    if (!g_status_asked) *s = g_status;
    ReleaseSRWLockShared(&g_status_lock);
}

// From now on, there's news when the status changes.
void bar_status_start(void) {
    g_status = (Status){-1, 0, -1, 0, 0};
    g_status_due = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = CreateThread(NULL, 0, status_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}