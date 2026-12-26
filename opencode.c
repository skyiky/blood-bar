// Runs OpenCode's command line in the background and keeps what it prints until Blood reads it.
// The command line finds, starts and signs in to OpenCode's service, so the bar never handles its password.
#include "native.h"
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JOBS 3
#define LISTENER 2 // the slot of the one that never ends by itself
#define HOLD_CAP (4u << 20)
#define COMMAND_CAP 32767 // the longest Windows allows

enum { JOB_IDLE, JOB_RUNNING, JOB_DONE, JOB_FAILED };

typedef struct {
    HANDLE process, out;
    uint8_t *text;
    size_t n, cap, whole; // the first `whole` bytes are complete lines
    uint32_t state;
    bool dropped; // stopped or replaced, so its thread ends the program and frees this
    bool tied;    // ends with the bar
    wchar_t args[]; // one per line
} Job;

static SRWLOCK g_lock = SRWLOCK_INIT; // guards the list and every job in it
static Job *g_jobs[JOBS];
static bool g_failed[JOBS]; // there was no memory for the last start

static bool find_opencode(wchar_t out[TEXT_CAP]) {
    DWORD n = ExpandEnvironmentStringsW(L"%USERPROFILE%\\.opencode\\bin\\opencode.exe", out, TEXT_CAP);
    if (n && n <= TEXT_CAP && GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return true;
    n = SearchPathW(NULL, L"opencode.exe", NULL, TEXT_CAP, out, NULL);
    return n && n < TEXT_CAP;
}

// Adds one argument, quoted the way Windows programs split their command line. Returns the new length,
// or 0 if it didn't fit, now or earlier.
static size_t put_arg(wchar_t *out, size_t n, const wchar_t *s, size_t len) {
    size_t slashes = 0;
    if (!n && out[0]) return 0;
    if (n + len * 2 + 4 > COMMAND_CAP) return 0;
    if (n) out[n++] = ' ';
    out[n++] = '"';
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '"') for (size_t k = 0; k <= slashes; k++) out[n++] = '\\';
        slashes = s[i] == '\\' ? slashes + 1 : 0;
        out[n++] = s[i];
    }
    while (slashes--) out[n++] = '\\';
    out[n++] = '"';
    out[n] = 0;
    return n;
}

static void free_job(Job *j) {
    if (j->process) CloseHandle(j->process);
    if (j->out) CloseHandle(j->out);
    free(j->text);
    free(j);
}

static bool take(Job *j, const uint8_t *p, size_t n) {
    if (j->n + n + 1 > HOLD_CAP) return false;
    if (j->n + n + 1 > j->cap) {
        size_t cap = (j->n + n + 1) * 2;
        uint8_t *more = realloc(j->text, cap);
        if (!more) return false;
        j->text = more;
        j->cap = cap;
    }
    memcpy(j->text + j->n, p, n);
    j->n += n;
    for (size_t i = j->n; i > j->whole; i--) if (j->text[i - 1] == '\n') { j->whole = i; break; }
    return true;
}

// What's in here ends with the bar, even if that crashes. The service it may start doesn't.
static HANDLE tie(void) {
    static HANDLE job;
    if (job) return job;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK};
    job = CreateJobObjectW(NULL, NULL);
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    return job;
}

// Starts the program with nothing but its own output pipe, so it can't keep the bar's other handles open.
static HANDLE spawn(const wchar_t *exe, wchar_t *cmd, HANDLE out, HANDLE job) {
    SECURITY_ATTRIBUTES share = {.nLength = sizeof share, .bInheritHandle = TRUE};
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &share, OPEN_EXISTING, 0, NULL), list[] = {in, out};
    wchar_t home[TEXT_CAP];
    SIZE_T size = 0;
    PROCESS_INFORMATION pi = {0};
    if (!GetEnvironmentVariableW(L"USERPROFILE", home, TEXT_CAP)) wcscpy_s(home, TEXT_CAP, L"C:\\");
    InitializeProcThreadAttributeList(NULL, 2, 0, &size);
    STARTUPINFOEXW si = {.StartupInfo = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = in, .hStdOutput = out, .hStdError = out}};
    si.lpAttributeList = malloc(size);
    if (si.lpAttributeList && InitializeProcThreadAttributeList(si.lpAttributeList, 2, 0, &size)) {
        UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, sizeof list, NULL, NULL);
        if (job) UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof job, NULL, NULL);
        if (CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, home, &si.StartupInfo, &pi)) CloseHandle(pi.hThread);
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    free(si.lpAttributeList);
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    return pi.hProcess;
}

// Starts the job's program. Returns whether that worked.
static bool run(Job *j) {
    wchar_t exe[TEXT_CAP], *cmd = calloc(COMMAND_CAP + 1, sizeof *cmd);
    HANDLE write = NULL;
    size_t len = 0;
    if (cmd && find_opencode(exe)) len = put_arg(cmd, 0, exe, wcslen(exe));
    for (const wchar_t *s = j->args; len && s;) {
        const wchar_t *end = wcschr(s, '\n');
        len = put_arg(cmd, len, s, end ? (size_t)(end - s) : wcslen(s));
        s = end ? end + 1 : NULL;
    }
    if (len && CreatePipe(&j->out, &write, NULL, 1 << 16)) {
        SetHandleInformation(write, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        j->process = spawn(exe, cmd, write, j->tied ? tie() : NULL);
        CloseHandle(write);
    }
    free(cmd);
    return j->process != NULL;
}

static DWORD WINAPI job_thread(void *arg) {
    Job *j = arg;
    uint8_t part[8192];
    bool ok = run(j), dropped = false;
    DWORD rest = 15;
    // Waits for the program and not for the pipe to close, because a service it started may hold on to that.
    while (ok) {
        bool ended = WaitForSingleObject(j->process, 0) == WAIT_OBJECT_0;
        DWORD ready = 0, got = 0;
        if (PeekNamedPipe(j->out, NULL, 0, NULL, &ready, NULL) && ready)
            ReadFile(j->out, part, ready < sizeof part ? ready : sizeof part, &got, NULL);
        AcquireSRWLockExclusive(&g_lock);
        if (got && !take(j, part, got)) ok = false;
        dropped = j->dropped;
        ReleaseSRWLockExclusive(&g_lock);
        if (dropped || !ok) { TerminateProcess(j->process, 1); break; }
        if (got) { rest = 15; continue; }
        if (ended) break;
        // The listener can be quiet for hours.
        WaitForSingleObject(j->process, rest);
        if (j->tied && rest < 100) rest += 5;
    }
    DWORD code = 1;
    if (ok && !dropped) GetExitCodeProcess(j->process, &code);
    AcquireSRWLockExclusive(&g_lock);
    dropped = j->dropped;
    if (!dropped) {
        if (j->n > j->whole) take(j, (const uint8_t *)"\n", 1);
        j->state = code ? JOB_FAILED : JOB_DONE;
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (dropped) free_job(j);
    return 0;
}

// Everything happens on the job's own thread, because starting a program takes Windows a few frames.
static Job *start_job(const uint8_t *args, size_t n, bool tied) {
    if (n > COMMAND_CAP) return NULL;
    Job *j = calloc(1, sizeof *j + (n + 1) * sizeof(wchar_t));
    if (!j) return NULL;
    j->state = JOB_RUNNING;
    j->tied = tied;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)args, (int)n, j->args, (int)n);
    HANDLE t = CreateThread(NULL, 0, job_thread, j, 0, NULL);
    if (t) { CloseHandle(t); return j; }
    free_job(j);
    return NULL;
}

static void drop_job(uint32_t slot) {
    Job *done = NULL;
    AcquireSRWLockExclusive(&g_lock);
    Job *j = g_jobs[slot];
    g_jobs[slot] = NULL;
    g_failed[slot] = false;
    if (j && j->state == JOB_RUNNING) j->dropped = true; else done = j;
    ReleaseSRWLockExclusive(&g_lock);
    if (done) free_job(done);
}

// Runs `opencode` with these arguments, one per line, in place of what the slot was running.
void bar_job_start(uint32_t slot, const uint8_t *args, size_t n) {
    if (slot >= JOBS) return;
    drop_job(slot);
    Job *j = start_job(args, n, slot == LISTENER);
    AcquireSRWLockExclusive(&g_lock);
    g_jobs[slot] = j;
    g_failed[slot] = !j;
    ReleaseSRWLockExclusive(&g_lock);
}

void bar_job_stop(uint32_t slot) { if (slot < JOBS) drop_job(slot); }

// 0 idle, 1 running, 2 finished, 3 failed.
uint32_t bar_job_state(uint32_t slot) {
    if (slot >= JOBS) return JOB_IDLE;
    AcquireSRWLockShared(&g_lock);
    uint32_t r = g_jobs[slot] ? g_jobs[slot]->state : g_failed[slot] ? JOB_FAILED : JOB_IDLE;
    ReleaseSRWLockShared(&g_lock);
    return r;
}

// How many bytes of whole lines are waiting.
uint64_t bar_job_ready(uint32_t slot) {
    if (slot >= JOBS) return 0;
    AcquireSRWLockShared(&g_lock);
    uint64_t n = g_jobs[slot] ? g_jobs[slot]->whole : 0;
    ReleaseSRWLockShared(&g_lock);
    return n;
}

// Takes those lines. More may have arrived, but never fewer than `bar_job_ready` said.
uint64_t bar_job_read(uint32_t slot, uint8_t *out, size_t cap) {
    if (slot >= JOBS) return 0;
    AcquireSRWLockExclusive(&g_lock);
    Job *j = g_jobs[slot];
    size_t n = j ? j->whole : 0;
    while (n > cap || (n && j->text[n - 1] != '\n')) n--;
    if (n) {
        memcpy(out, j->text, n);
        memmove(j->text, j->text + n, j->n - n);
        j->n -= n;
        j->whole -= n;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return n;
}

typedef struct { wchar_t exe[TEXT_CAP], dir[TEXT_CAP], tab[TEXT_CAP * 4], alone[TEXT_CAP]; } Terminal;

static DWORD WINAPI terminal_thread(void *arg) {
    Terminal *t = arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    // Without Windows Terminal, OpenCode opens in a console window of its own.
    if ((INT_PTR)ShellExecuteW(NULL, NULL, L"wt.exe", t->tab, NULL, SW_SHOWNORMAL) <= 32)
        ShellExecuteW(NULL, NULL, t->exe, t->alone, t->dir, SW_SHOWNORMAL);
    CoUninitialize();
    free(t);
    return 0;
}

// Opens a session in a new tab of the terminal window used last.
void bar_open_session(const uint8_t *id, size_t id_n, const uint8_t *dir, size_t dir_n) {
    wchar_t session[TEXT_CAP], *cmd = calloc(COMMAND_CAP + 1, sizeof *cmd);
    Terminal *t = calloc(1, sizeof *t);
    size_t n = 0;
    if (t && cmd && find_opencode(t->exe)) {
        wide(id, id_n, session);
        wide(dir, dir_n, t->dir);
        const wchar_t *args[] = {L"-w", L"0", L"new-tab", L"-d", t->dir, t->exe, L"--session", session};
        for (int i = 0; i < 8; i++) n = put_arg(cmd, n, args[i], wcslen(args[i]));
        swprintf_s(t->alone, TEXT_CAP, L"--session %.200s", session);
    }
    if (n && n < TEXT_CAP * 4) {
        wcscpy_s(t->tab, TEXT_CAP * 4, cmd);
        HANDLE thread = CreateThread(NULL, 0, terminal_thread, t, 0, NULL);
        if (thread) { CloseHandle(thread); t = NULL; }
    }
    free(t);
    free(cmd);
}
