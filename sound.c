// Where the sound goes: listing the outputs, switching to one, and connecting paired headphones first. Also turns
// Bluetooth on and off. All of it can take a while, so each request gets a thread.
#define COBJMACROS
#include "native.h"
#include <initguid.h>
#include <mmdeviceapi.h>
#include <devicetopology.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <roapi.h>
#include <winstring.h>
#include <asyncinfo.h>
#include <windows.devices.radios.h>
#include <stdio.h>

#define MOST_OUTPUTS 32
#define NAME_CAP 128
#define LIST_CAP 16384
#define CONNECT_MS 15000

#define CALL(o, method, ...) (o)->lpVtbl->method((o)__VA_OPT__(, ) __VA_ARGS__)
#define DROP(o) do { if (o) CALL(o, Release); } while (0)

typedef __x_ABI_CWindows_CDevices_CRadios_CIRadioStatics RadioStatics;
typedef __x_ABI_CWindows_CDevices_CRadios_CIRadio Radio;
typedef __FIAsyncOperation_1___FIVectorView_1_Windows__CDevices__CRadios__CRadio RadiosOperation;
typedef __FIAsyncOperation_1_Windows__CDevices__CRadios__CRadioAccessStatus AccessOperation;
typedef __FIVectorView_1_Windows__CDevices__CRadios__CRadio RadioList;

static const GUID kEnumClass = {0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}};
static const GUID kEnumId = {0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}};
static const GUID kTopologyId = {0x2a07407e, 0x6497, 0x4a18, {0x97, 0x87, 0x32, 0xf7, 0x9b, 0xd0, 0xd9, 0x8f}};
static const GUID kControlId = {0x28f54685, 0x06fd, 0x11d2, {0xb2, 0x7a, 0x00, 0xa0, 0xc9, 0x22, 0x31, 0x96}};
static const GUID kRadioStatics = {0x5fb6a12e, 0x67cb, 0x46ae, {0xaa, 0xe9, 0x65, 0x91, 0x9f, 0x86, 0xef, 0xf4}};
static const GUID kAsync = {0x00000036, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const PROPERTYKEY kBox = {{0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}}, 2};
// Asks Windows' Bluetooth driver to connect headphones that are paired.
static const GUID kBluetoothAudio = {0x7fa06c40, 0xb8f6, 0x4c7e, {0x85, 0x56, 0xe8, 0xc3, 0x3a, 0x12, 0xe5, 0x4d}};
#define RECONNECT 0

// Windows has no documented way to choose the output, only this one that its own settings use.
typedef struct Policy Policy;
typedef struct {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(Policy *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(Policy *);
    ULONG(STDMETHODCALLTYPE *Release)(Policy *);
    void *others[10];
    HRESULT(STDMETHODCALLTYPE *SetDefaultEndpoint)(Policy *, const wchar_t *, ERole);
} PolicyVtbl;
struct Policy { const PolicyVtbl *lpVtbl; };
static const GUID kPolicyClass = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};
static const GUID kPolicyId = {0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};

// Windows lists headphones once for music and once or twice for calls. They share a `box`, and count as one here.
typedef struct {
    wchar_t *id;
    wchar_t name[NAME_CAP], maker[NAME_CAP];
    GUID box;
    uint32_t form;
    DWORD state;
    bool bluetooth;
    uint64_t key;
} Output;
typedef struct { Output at[MOST_OUTPUTS]; int n; IMMDeviceEnumerator *all; wchar_t *used; } Outputs;

static SRWLOCK g_lock = SRWLOCK_INIT; // guards the list
static uint8_t g_text[LIST_CAP];
static size_t g_text_n;
static volatile LONG g_rev, g_reading, g_chosen;

// ---------------------------------------------------------------- the outputs

static uint64_t mix(const void *p, size_t n) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 1099511628211ull;
    return h >> 1 | 1; // Blood reads it as a signed number, and 0 is none
}

static void text_of(IPropertyStore *p, const PROPERTYKEY *k, wchar_t out[NAME_CAP]) {
    PROPVARIANT v;
    PropVariantInit(&v);
    out[0] = 0;
    if (SUCCEEDED(IPropertyStore_GetValue(p, k, &v)) && v.vt == VT_LPWSTR && v.pwszVal) wcsncpy_s(out, NAME_CAP, v.pwszVal, _TRUNCATE);
    for (wchar_t *c = out; *c; c++) if (*c < 32) *c = ' ';
    PropVariantClear(&v);
}

static void add_output(Outputs *o, IMMDevice *d) {
    Output *a = &o->at[o->n];
    IPropertyStore *p = NULL;
    PROPVARIANT v;
    wchar_t maker[NAME_CAP];
    *a = (Output){0};
    if (FAILED(IMMDevice_GetState(d, &a->state)) || FAILED(IMMDevice_GetId(d, &a->id))) return;
    if (FAILED(IMMDevice_OpenPropertyStore(d, STGM_READ, &p))) { CoTaskMemFree(a->id); return; }
    text_of(p, &PKEY_Device_DeviceDesc, a->name);
    text_of(p, &PKEY_DeviceInterface_FriendlyName, a->maker);
    text_of(p, &PKEY_Device_EnumeratorName, maker);
    a->bluetooth = !wcsncmp(maker, L"BTH", 3);
    PropVariantInit(&v);
    if (SUCCEEDED(IPropertyStore_GetValue(p, &PKEY_AudioEndpoint_FormFactor, &v)) && v.vt == VT_UI4) a->form = v.ulVal;
    PropVariantClear(&v);
    if (SUCCEEDED(IPropertyStore_GetValue(p, &kBox, &v)) && v.vt == VT_CLSID) a->box = *v.puuid;
    PropVariantClear(&v);
    IPropertyStore_Release(p);
    a->key = mix(a->id, wcslen(a->id) * sizeof(wchar_t));
    o->n++;
}

static void free_outputs(Outputs *o) {
    for (int i = 0; i < o->n; i++) CoTaskMemFree(o->at[i].id);
    CoTaskMemFree(o->used);
    if (o->all) IMMDeviceEnumerator_Release(o->all);
    *o = (Outputs){0};
}

static bool find_outputs(Outputs *o) {
    IMMDeviceCollection *c = NULL;
    IMMDevice *d = NULL;
    UINT n = 0;
    *o = (Outputs){0};
    if (FAILED(CoCreateInstance(&kEnumClass, NULL, CLSCTX_ALL, &kEnumId, (void **)&o->all))) { o->all = NULL; return false; }
    if (SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(o->all, eRender, eMultimedia, &d))) { IMMDevice_GetId(d, &o->used); IMMDevice_Release(d); }
    // Those that aren't there tell which ones are Bluetooth, because a pair's other entries don't always say.
    if (FAILED(IMMDeviceEnumerator_EnumAudioEndpoints(o->all, eRender, DEVICE_STATEMASK_ALL, &c))) return false;
    IMMDeviceCollection_GetCount(c, &n);
    // Connected ones first, in case there are too many.
    for (int gone = 0; gone < 2; gone++) for (UINT i = 0; i < n && o->n < MOST_OUTPUTS; i++) {
        DWORD state = 0;
        if (FAILED(IMMDeviceCollection_Item(c, i, &d))) continue;
        if (SUCCEEDED(IMMDevice_GetState(d, &state)) && (state == DEVICE_STATE_ACTIVE) == !gone) add_output(o, d);
        IMMDevice_Release(d);
    }
    IMMDeviceCollection_Release(c);
    for (int i = 0; i < o->n; i++) if (o->at[i].bluetooth)
        for (int k = 0; k < o->n; k++) if (IsEqualGUID(&o->at[k].box, &o->at[i].box)) { o->at[k].bluetooth = true; o->at[k].key = mix(&o->at[k].box, sizeof(GUID)); }
    return true;
}

// The best of a pair's entries: one that's connected, and for music rather than calls.
static Output *best_of(Outputs *o, uint64_t key) {
    Output *best = NULL;
    int most = -1;
    for (int i = 0; i < o->n; i++) {
        Output *a = &o->at[i];
        int rank = (a->state == DEVICE_STATE_ACTIVE ? 4 : a->state == DEVICE_STATE_UNPLUGGED ? 2 : 0) + (a->form != Headset);
        if (a->key == key && rank > most) { best = a; most = rank; }
    }
    return best;
}

static size_t put_text(const wchar_t *s, uint8_t *out, size_t n) { return n + narrow(s, out + n, LIST_CAP - n); }

// Writes "on", "off" or "none" for Bluetooth, and then a "key<TAB>form<TAB>connected<TAB>in use<TAB>Bluetooth<TAB>name
// <TAB>maker" line for each output.
static size_t write_outputs(Outputs *o, int bluetooth, uint8_t *out) {
    size_t n = (size_t)sprintf_s((char *)out, LIST_CAP, "%s\n", bluetooth < 0 ? "none" : bluetooth ? "on" : "off");
    for (int i = 0; i < o->n; i++) {
        Output *a = &o->at[i];
        bool live = a->state == DEVICE_STATE_ACTIVE, used = false;
        // Something else that's unplugged can't be connected from here.
        if (best_of(o, a->key) != a || (!live && !(a->bluetooth && a->state == DEVICE_STATE_UNPLUGGED))) continue;
        for (int k = 0; k < o->n && o->used; k++) if (o->at[k].key == a->key && !wcscmp(o->at[k].id, o->used)) used = true;
        if (LIST_CAP - n < 64 + NAME_CAP * 6) break;
        n += (size_t)sprintf_s((char *)out + n, LIST_CAP - n, "%llu\t%u\t%d\t%d\t%d\t", (unsigned long long)a->key, a->form, live, used, a->bluetooth);
        n = put_text(a->name, out, n);
        out[n++] = '\t';
        n = put_text(a->maker, out, n);
        out[n++] = '\n';
    }
    return n;
}

static bool switch_to(const wchar_t *id) {
    Policy *p = NULL;
    if (FAILED(CoCreateInstance(&kPolicyClass, NULL, CLSCTX_ALL, &kPolicyId, (void **)&p))) return false;
    // For music, for calls and for everything else, like Windows' own list.
    bool ok = SUCCEEDED(CALL(p, SetDefaultEndpoint, id, eConsole));
    CALL(p, SetDefaultEndpoint, id, eMultimedia);
    CALL(p, SetDefaultEndpoint, id, eCommunications);
    CALL(p, Release);
    return ok;
}

// Asks one of a pair's entries to connect. The driver answers right away, and the headphones follow later.
static void reconnect(IMMDeviceEnumerator *all, const wchar_t *id) {
    IMMDevice *d = NULL, *driver = NULL;
    IDeviceTopology *t = NULL;
    IConnector *c = NULL;
    IKsControl *k = NULL;
    wchar_t *to = NULL;
    if (SUCCEEDED(IMMDeviceEnumerator_GetDevice(all, id, &d)) && SUCCEEDED(IMMDevice_Activate(d, &kTopologyId, CLSCTX_ALL, NULL, (void **)&t)) &&
        SUCCEEDED(IDeviceTopology_GetConnector(t, 0, &c)) && SUCCEEDED(IConnector_GetDeviceIdConnectedTo(c, &to)) &&
        SUCCEEDED(IMMDeviceEnumerator_GetDevice(all, to, &driver)) && SUCCEEDED(IMMDevice_Activate(driver, &kControlId, CLSCTX_ALL, NULL, (void **)&k))) {
        KSPROPERTY ask = {{{kBluetoothAudio, RECONNECT, KSPROPERTY_TYPE_GET}}};
        ULONG got = 0;
        CALL(k, KsProperty, &ask, sizeof ask, NULL, 0, &got);
    }
    CoTaskMemFree(to);
    DROP(k); DROP(driver); DROP(c); DROP(t); DROP(d);
}

// ---------------------------------------------------------------- Bluetooth

static bool finish(void *op) {
    IAsyncInfo *a = NULL;
    AsyncStatus st = Started;
    if (FAILED(CALL((IUnknown *)op, QueryInterface, &kAsync, (void **)&a))) return false;
    for (int i = 0; i < 500 && SUCCEEDED(CALL(a, get_Status, &st)) && st == Started; i++) Sleep(10);
    CALL(a, Release);
    return st == Completed;
}

// Turns Bluetooth on or off unless `want` is negative. Returns whether it's on, or -1 without it.
static int bluetooth(int want) {
    static const wchar_t kName[] = L"Windows.Devices.Radios.Radio";
    HSTRING_HEADER head;
    HSTRING name;
    RadioStatics *s = NULL;
    RadiosOperation *op = NULL;
    RadioList *all = NULL;
    AccessOperation *access = NULL;
    UINT32 n = 0;
    int on = -1;
    if (FAILED(WindowsCreateStringReference(kName, ARRAYSIZE(kName) - 1, &head, &name)) || FAILED(RoGetActivationFactory(name, &kRadioStatics, (void **)&s))) return -1;
    if (want >= 0 && SUCCEEDED(CALL(s, RequestAccessAsync, &access)) && access) { finish(access); CALL(access, Release); }
    if (SUCCEEDED(CALL(s, GetRadiosAsync, &op)) && op && finish(op) && SUCCEEDED(CALL(op, GetResults, &all)) && all) CALL(all, get_Size, &n);
    for (UINT32 i = 0; i < n && on < 0; i++) {
        Radio *r = NULL;
        __x_ABI_CWindows_CDevices_CRadios_CRadioKind kind;
        __x_ABI_CWindows_CDevices_CRadios_CRadioState state;
        if (FAILED(CALL(all, GetAt, i, &r)) || !r) continue;
        if (SUCCEEDED(CALL(r, get_Kind, &kind)) && kind == RadioKind_Bluetooth) {
            AccessOperation *set = NULL;
            if (want >= 0 && SUCCEEDED(CALL(r, SetStateAsync, want ? RadioState_On : RadioState_Off, &set)) && set) { finish(set); CALL(set, Release); }
            if (SUCCEEDED(CALL(r, get_State, &state))) on = state == RadioState_On;
        }
        CALL(r, Release);
    }
    DROP(all); DROP(op); DROP(s);
    return on;
}

// ---------------------------------------------------------------- called from Blood

static void read_outputs(void) {
    static uint8_t text[LIST_CAP]; // only one thread at a time gets here
    Outputs o;
    if (InterlockedExchange(&g_reading, 1)) return;
    int radio = bluetooth(-1);
    find_outputs(&o);
    size_t n = write_outputs(&o, radio, text);
    free_outputs(&o);
    AcquireSRWLockExclusive(&g_lock);
    if (n != g_text_n || memcmp(text, g_text, n)) {
        memcpy(g_text, text, n);
        g_text_n = n;
        InterlockedIncrement(&g_rev);
    }
    ReleaseSRWLockExclusive(&g_lock);
    InterlockedExchange(&g_reading, 0);
}

static DWORD WINAPI read_thread(void *arg) {
    (void)arg;
    RoInitialize(RO_INIT_MULTITHREADED);
    read_outputs();
    RoUninitialize();
    return 0;
}

static DWORD WINAPI radio_thread(void *arg) {
    RoInitialize(RO_INIT_MULTITHREADED);
    bluetooth((int)(intptr_t)arg);
    read_outputs();
    RoUninitialize();
    return 0;
}

static DWORD WINAPI use_thread(void *arg) {
    uint64_t key = (uint64_t)(uintptr_t)arg;
    LONG chosen = InterlockedIncrement(&g_chosen);
    ULONGLONG until = GetTickCount64() + CONNECT_MS;
    bool asked = false;
    RoInitialize(RO_INIT_MULTITHREADED);
    // Until it's connected, unless something else is chosen meanwhile.
    while (g_chosen == chosen && GetTickCount64() < until) {
        Outputs o;
        find_outputs(&o);
        Output *a = best_of(&o, key);
        bool live = a && a->state == DEVICE_STATE_ACTIVE, wait = a && a->bluetooth && !live;
        if (live) switch_to(a->id);
        if (wait && !asked) for (int i = 0; i < o.n; i++) if (o.at[i].key == key && o.at[i].state == DEVICE_STATE_UNPLUGGED) reconnect(o.all, o.at[i].id);
        asked = true;
        free_outputs(&o);
        if (!wait) break;
        Sleep(250);
    }
    read_outputs();
    RoUninitialize();
    bar_volume(-1, 0, 0); // the volume is another one now
    return 0;
}

static void run(LPTHREAD_START_ROUTINE what, uintptr_t arg) {
    HANDLE t = CreateThread(NULL, 0, what, (void *)arg, 0, NULL);
    if (t) CloseHandle(t);
}

// Reads the list again. `bar_outputs_rev` goes up if it changed.
void bar_outputs_ask(void) { if (!g_reading) run(read_thread, 0); }
uint32_t bar_outputs_rev(void) { return (uint32_t)g_rev; }

uint64_t bar_outputs_list(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&g_lock);
    size_t n = g_text_n <= cap ? g_text_n : 0;
    memcpy(out, g_text, n);
    ReleaseSRWLockShared(&g_lock);
    return n;
}

// Sends the sound to an output, and connects it first if it's Bluetooth.
void bar_output_use(uint64_t key) { run(use_thread, (uintptr_t)key); }
void bar_bluetooth(uint32_t on) { run(radio_thread, on != 0); }
