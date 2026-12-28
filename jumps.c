// The shortcuts and recent files an app offers when it's right-clicked, which Windows calls its jump list. Windows
// only documents how an app writes its own, so the two interfaces that read them may change. Then there are none.
#define COBJMACROS
#include "native.h"
#include <initguid.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shlguid.h>
#include <propkey.h>
#include <propvarutil.h>
#include <stdio.h>
#include <stdlib.h>

#define JUMP_CAP 32768
#define MOST_READ 24
#define LIST_PINNED 0
#define LIST_RECENT 1
#define LIST_FREQUENT 2

static const GUID kCustomClass = {0x77f10cf0, 0x3db5, 0x4966, {0xb5, 0x20, 0xb7, 0xc5, 0x4f, 0xd3, 0x5e, 0xd6}};
static const GUID kCustomIds[] = {
    {0x507101cd, 0xf6ad, 0x46c8, {0x8e, 0x20, 0xee, 0xb9, 0xe6, 0xba, 0xc4, 0x7f}},
    {0xfebd543d, 0x1f7b, 0x4b38, {0x94, 0x0b, 0x59, 0x33, 0xbd, 0x2c, 0xb2, 0x1b}},
};
static const GUID kAutoClass = {0xf0ae1542, 0xf497, 0x484b, {0xa1, 0x75, 0xa2, 0x0d, 0xb0, 0x91, 0x44, 0xba}};
static const GUID kAutoId = {0xe9c5ef8d, 0xfd41, 0x4f72, {0xba, 0x87, 0xeb, 0x03, 0xba, 0xd5, 0x81, 0x7c}};
static const PROPERTYKEY kHost = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 14};
static const PROPERTYKEY kContext = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 20};

typedef struct { int type; union { wchar_t *name; int kind; }; int count; int spare[10]; } Category;

// What the app put together itself.
typedef struct Custom Custom;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(Custom *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(Custom *);
    ULONG(STDMETHODCALLTYPE *Release)(Custom *);
    void *SetMinItems;
    HRESULT(STDMETHODCALLTYPE *SetApplicationID)(Custom *, const wchar_t *);
    void *GetSlotCount;
    HRESULT(STDMETHODCALLTYPE *GetCategoryCount)(Custom *, UINT *);
    HRESULT(STDMETHODCALLTYPE *GetCategory)(Custom *, UINT, int, Category *);
    void *DeleteCategory;
    HRESULT(STDMETHODCALLTYPE *EnumerateCategory)(Custom *, UINT, REFIID, void **);
} CustomVtbl;
struct Custom { const CustomVtbl *v; };

// What Windows keeps for every app: pinned, recent and frequent files.
typedef struct Auto Auto;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(Auto *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(Auto *);
    ULONG(STDMETHODCALLTYPE *Release)(Auto *);
    HRESULT(STDMETHODCALLTYPE *Initialize)(Auto *, const wchar_t *, const wchar_t *, const wchar_t *);
    HRESULT(STDMETHODCALLTYPE *HasList)(Auto *, BOOL *);
    HRESULT(STDMETHODCALLTYPE *GetList)(Auto *, int, UINT, UINT, REFIID, void **);
} AutoVtbl;
struct Auto { const AutoVtbl *v; };

// Reads a list into `out`, or looks for the entry with the key `want` in it.
typedef struct { uint8_t *out; size_t n; uint64_t want; IUnknown *found; uint64_t seen[128]; int seen_n; } Reader;

static uint64_t mix(uint64_t h, const wchar_t *s) {
    for (; *s; s++) h = (h ^ (uint64_t)towlower(*s)) * 1099511628211ull;
    return (h ^ 1) * 1099511628211ull;
}

static bool text_at(IPropertyStore *p, REFPROPERTYKEY k, wchar_t *out, UINT cap) {
    PROPVARIANT v;
    PropVariantInit(&v);
    out[0] = 0;
    bool ok = SUCCEEDED(IPropertyStore_GetValue(p, k, &v)) && v.vt != VT_EMPTY && SUCCEEDED(PropVariantToString(&v, out, cap)) && out[0];
    PropVariantClear(&v);
    return ok;
}

static void take_name(PIDLIST_ABSOLUTE at, SIGDN how, wchar_t *out) {
    wchar_t *s = NULL;
    out[0] = 0;
    if (SUCCEEDED(SHGetNameFromIDList(at, how, &s)) && s) wcsncpy_s(out, TEXT_CAP, s, _TRUNCATE);
    CoTaskMemFree(s);
}

// Adds an entry as a "key<TAB>group<TAB>name" line. The same one can be in several groups, and counts once.
static void add(Reader *r, IUnknown *u, const wchar_t *group) {
    wchar_t name[TEXT_CAP] = L"", path[TEXT_CAP] = L"", args[TEXT_CAP] = L"";
    IShellItem *item = NULL;
    IShellLinkW *link = NULL;
    PIDLIST_ABSOLUTE at = NULL;
    if (SUCCEEDED(IUnknown_QueryInterface(u, &IID_IShellItem, (void **)&item))) {
        SHGetIDListFromObject((IUnknown *)item, &at);
        IShellItem_Release(item);
    } else if (SUCCEEDED(IUnknown_QueryInterface(u, &IID_IShellLinkW, (void **)&link))) {
        IPropertyStore *p = NULL;
        if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPropertyStore, (void **)&p))) {
            wchar_t raw[TEXT_CAP];
            if (text_at(p, &PKEY_Title, raw, TEXT_CAP) && FAILED(SHLoadIndirectString(raw, name, TEXT_CAP, NULL))) wcscpy_s(name, TEXT_CAP, raw);
            text_at(p, &PKEY_Link_Arguments, args, TEXT_CAP);
            wchar_t context[TEXT_CAP];
            if (text_at(p, &kContext, context, TEXT_CAP)) wcsncat_s(args, TEXT_CAP, context, _TRUNCATE);
            IPropertyStore_Release(p);
        }
        IShellLinkW_GetIDList(link, &at);
        IShellLinkW_Release(link);
    }
    if (at) {
        take_name(at, SIGDN_DESKTOPABSOLUTEPARSING, path);
        if (!name[0]) take_name(at, SIGDN_NORMALDISPLAY, name);
        CoTaskMemFree((void *)at);
    }
    // Separators have no name.
    if (!name[0]) return;
    uint64_t k = mix(mix(14695981039346656037ull, path), args) >> 1; // Blood reads it as a signed number
    for (int i = 0; i < r->seen_n; i++) if (r->seen[i] == k) return;
    if (r->seen_n == 128) return;
    r->seen[r->seen_n++] = k;
    if (r->want) {
        if (k == r->want && !r->found) { r->found = u; IUnknown_AddRef(u); }
        return;
    }
    for (wchar_t *c = name; *c; c++) if (*c < 32) *c = ' ';
    size_t room = JUMP_CAP - r->n, need = 24 + (wcslen(group) + wcslen(name)) * 3;
    if (need > room) return;
    r->n += (size_t)sprintf_s((char *)r->out + r->n, room, "%llu\t", (unsigned long long)k);
    r->n += narrow(group, r->out + r->n, JUMP_CAP - r->n);
    r->out[r->n++] = '\t';
    r->n += narrow(name, r->out + r->n, JUMP_CAP - r->n);
    r->out[r->n++] = '\n';
}

static void add_all(Reader *r, IObjectCollection *c, const wchar_t *group) {
    UINT n = 0;
    if (!c) return;
    IObjectCollection_GetCount(c, &n);
    for (UINT i = 0; i < n && i < 64; i++) {
        IUnknown *u = NULL;
        if (SUCCEEDED(IObjectCollection_GetAt(c, i, &IID_IUnknown, (void **)&u)) && u) { add(r, u, group); IUnknown_Release(u); }
    }
    IObjectCollection_Release(c);
}

static void add_auto(Reader *r, Auto *a, int list, const wchar_t *group) {
    IObjectCollection *c = NULL;
    if (a && SUCCEEDED(a->v->GetList(a, list, MOST_READ, 1, &IID_IObjectCollection, (void **)&c))) add_all(r, c, group);
}

// The groups in the order Windows has them. An app without its own list gets its recent files.
static void read_jumps(Reader *r, const wchar_t *id) {
    Custom *own = NULL;
    Auto *kept = NULL;
    for (int i = 0; i < 2 && !own; i++) if (FAILED(CoCreateInstance(&kCustomClass, NULL, CLSCTX_INPROC_SERVER, &kCustomIds[i], (void **)&own))) own = NULL;
    if (own && FAILED(own->v->SetApplicationID(own, id))) { own->v->Release(own); own = NULL; }
    if (FAILED(CoCreateInstance(&kAutoClass, NULL, CLSCTX_INPROC_SERVER, &kAutoId, (void **)&kept))) kept = NULL;
    if (kept && FAILED(kept->v->Initialize(kept, id, NULL, NULL))) { kept->v->Release(kept); kept = NULL; }

    UINT count = 0;
    if (own && FAILED(own->v->GetCategoryCount(own, &count))) count = 0;
    add_auto(r, kept, LIST_PINNED, L"Pinned");
    for (int tasks = 0; tasks < 2; tasks++) for (UINT i = 0; i < count && i < 32; i++) {
        Category c = {0};
        if (FAILED(own->v->GetCategory(own, i, 1, &c))) continue;
        wchar_t name[256] = L"Tasks";
        if (c.type == 0 && c.name) {
            if (FAILED(SHLoadIndirectString(c.name, name, 256, NULL))) wcsncpy_s(name, 256, c.name, _TRUNCATE);
            CoTaskMemFree(c.name);
        }
        if ((c.type == 2) != (tasks == 1)) continue;
        if (c.type == 1) { add_auto(r, kept, c.kind == 1 ? LIST_FREQUENT : LIST_RECENT, c.kind == 1 ? L"Frequent" : L"Recent"); continue; }
        IObjectCollection *all = NULL;
        if (SUCCEEDED(own->v->EnumerateCategory(own, i, &IID_IObjectCollection, (void **)&all))) add_all(r, all, name);
    }
    if (!count) add_auto(r, kept, LIST_RECENT, L"Recent");
    if (own) own->v->Release(own);
    if (kept) kept->v->Release(kept);
}

// ---------------------------------------------------------------- called from Blood

typedef struct { uint64_t ticket, key; wchar_t id[TEXT_CAP], exe[TEXT_CAP]; } Ask;

static SRWLOCK g_lock = SRWLOCK_INIT; // guards what was read last
static uint64_t g_ticket;
static uint8_t g_text[JUMP_CAP];
static size_t g_text_n;

static DWORD WINAPI read_thread(void *arg) {
    Ask *a = arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    Reader r = {.out = malloc(JUMP_CAP)};
    if (r.out) read_jumps(&r, a->id);
    CoUninitialize();
    AcquireSRWLockExclusive(&g_lock);
    if (a->ticket > g_ticket) {
        g_ticket = a->ticket;
        g_text_n = r.n;
        if (r.n) memcpy(g_text, r.out, r.n);
    }
    ReleaseSRWLockExclusive(&g_lock);
    free(r.out);
    free(a);
    tell_lookup();
    return 0;
}

static void run(LPTHREAD_START_ROUTINE what, Ask *a) {
    HANDLE t = CreateThread(NULL, 0, what, a, 0, NULL);
    if (t) CloseHandle(t); else free(a);
}

// Reads an app's list on another thread. Each request has a higher ticket than the last.
void bar_jumps_ask(uint64_t ticket, const uint8_t *id, size_t id_n) {
    Ask *a = calloc(1, sizeof *a);
    if (!a) return;
    a->ticket = ticket;
    wide(id, id_n, a->id);
    run(read_thread, a);
}

// The length of that list, or -1 while it isn't there.
int64_t bar_jumps_take(uint64_t ticket, uint8_t *out, size_t cap) {
    int64_t n = -1;
    AcquireSRWLockShared(&g_lock);
    if (g_ticket == ticket) {
        n = g_text_n <= cap ? (int64_t)g_text_n : 0;
        if (n) memcpy(out, g_text, (size_t)n);
    }
    ReleaseSRWLockShared(&g_lock);
    return n;
}

// Opens a file with the app whose list it's in. False if Windows doesn't know that the app can.
static bool open_with(IShellItem *item, const wchar_t *path, const wchar_t *exe) {
    if (GetFileAttributesW(path) & FILE_ATTRIBUTE_DIRECTORY) {
        const wchar_t *name = PathFindFileNameW(exe);
        if (!exe[0] || !_wcsicmp(name, L"explorer.exe") || wcsstr(exe, L"\\WindowsApps\\")) return false;
        wchar_t args[TEXT_CAP + 2];
        swprintf_s(args, TEXT_CAP + 2, L"\"%s\"", path);
        return (INT_PTR)ShellExecuteW(NULL, NULL, exe, args, NULL, SW_SHOWNORMAL) > 32;
    }
    IEnumAssocHandlers *all = NULL;
    IAssocHandler *one = NULL;
    IDataObject *data = NULL;
    bool ok = false;
    if (!exe[0] || FAILED(SHAssocEnumHandlers(PathFindExtensionW(path), ASSOC_FILTER_NONE, &all))) return false;
    while (!ok && IEnumAssocHandlers_Next(all, 1, &one, NULL) == S_OK) {
        wchar_t *name = NULL;
        if (SUCCEEDED(IAssocHandler_GetName(one, &name)) && name && !_wcsicmp(name, exe) &&
            SUCCEEDED(IShellItem_BindToHandler(item, NULL, &BHID_DataObject, &IID_IDataObject, (void **)&data))) {
            ok = SUCCEEDED(IAssocHandler_Invoke(one, data));
            IDataObject_Release(data);
        }
        CoTaskMemFree(name);
        IAssocHandler_Release(one);
    }
    IEnumAssocHandlers_Release(all);
    return ok;
}

static void open_item(IShellItem *item, const wchar_t *exe) {
    wchar_t *path = NULL;
    bool ok = SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path)) && path && open_with(item, path, exe);
    CoTaskMemFree(path);
    PIDLIST_ABSOLUTE at = NULL;
    if (ok || FAILED(SHGetIDListFromObject((IUnknown *)item, &at))) return;
    SHELLEXECUTEINFOW x = {.cbSize = sizeof x, .fMask = SEE_MASK_IDLIST | SEE_MASK_NOASYNC, .lpIDList = (void *)at, .nShow = SW_SHOWNORMAL};
    ShellExecuteExW(&x);
    CoTaskMemFree((void *)at);
}

// A Store app takes the entry's own text, and everything else is an ordinary shortcut.
static IContextMenu *menu_of(IShellLinkW *link, wchar_t context[TEXT_CAP]) {
    IContextMenu *menu = NULL;
    IPropertyStore *p = NULL;
    IShellItem2 *app = NULL;
    wchar_t id[TEXT_CAP];
    ULONG modern = 0;
    context[0] = 0;
    if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPropertyStore, (void **)&p))) {
        if (text_at(p, &PKEY_AppUserModel_ID, id, TEXT_CAP) && SUCCEEDED(SHCreateItemInKnownFolder(&FOLDERID_AppsFolder, 0, id, &IID_IShellItem2, (void **)&app))) {
            if (SUCCEEDED(IShellItem2_GetUInt32(app, &kHost, &modern)) && modern &&
                SUCCEEDED(IShellItem2_BindToHandler(app, NULL, &BHID_SFUIObject, &IID_IContextMenu, (void **)&menu))) text_at(p, &kContext, context, TEXT_CAP);
            IShellItem2_Release(app);
        }
        IPropertyStore_Release(p);
    }
    if (!menu && FAILED(IShellLinkW_QueryInterface(link, &IID_IContextMenu, (void **)&menu))) menu = NULL;
    return menu;
}

static bool open_link(IShellLinkW *link) {
    wchar_t context[TEXT_CAP];
    IContextMenu *menu = menu_of(link, context);
    HMENU m = menu ? CreatePopupMenu() : NULL;
    bool ok = false;
    if (m && SUCCEEDED(IContextMenu_QueryContextMenu(menu, m, 0, 1, 1000, CMF_DEFAULTONLY))) {
        UINT id = GetMenuDefaultItem(m, FALSE, 0);
        CMINVOKECOMMANDINFOEX x = {.cbSize = sizeof x, .fMask = CMIC_MASK_UNICODE | CMIC_MASK_NOASYNC, .nShow = SW_SHOWNORMAL};
        x.lpVerb = MAKEINTRESOURCEA(id - 1);
        x.lpVerbW = MAKEINTRESOURCEW(id - 1);
        if (context[0]) x.lpParametersW = context;
        ok = id != 0 && id != (UINT)-1 && SUCCEEDED(IContextMenu_InvokeCommand(menu, (CMINVOKECOMMANDINFO *)&x));
    }
    if (m) DestroyMenu(m);
    if (menu) IContextMenu_Release(menu);
    return ok;
}

static DWORD WINAPI open_thread(void *arg) {
    Ask *a = arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    Reader r = {.want = a->key};
    read_jumps(&r, a->id);
    IShellItem *item = NULL;
    IShellLinkW *link = NULL;
    if (r.found) {
        if (SUCCEEDED(IUnknown_QueryInterface(r.found, &IID_IShellItem, (void **)&item))) { open_item(item, a->exe); IShellItem_Release(item); }
        else if (SUCCEEDED(IUnknown_QueryInterface(r.found, &IID_IShellLinkW, (void **)&link))) { open_link(link); IShellLinkW_Release(link); }
        IUnknown_Release(r.found);
    }
    CoUninitialize();
    free(a);
    return 0;
}

// Opens an entry of an app's list, which is read again because its objects belong to the thread that read them.
void bar_jumps_open(const uint8_t *id, size_t id_n, const uint8_t *exe, size_t exe_n, uint64_t key) {
    Ask *a = calloc(1, sizeof *a);
    if (!a) return;
    a->key = key;
    wide(id, id_n, a->id);
    wide(exe, exe_n, a->exe);
    run(open_thread, a);
}
