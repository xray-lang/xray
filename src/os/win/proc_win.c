/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * proc_win.c - Windows implementation of os_proc.h.
 *
 * Numeric PIDs map to retained process and optional job handles. Ordinary
 * waits consume their record; group records survive leader exit until close
 * terminates descendants and releases the job. Waiters lease independent
 * handles and serialize the single successful consumption of ordinary IDs.
 */

#include "../os_proc.h"
#include "../../base/xmalloc.h"
#include <windows.h>
#include <string.h>
#include <limits.h>

#define XR_PROC_MAX_LIVE 64
#define XR_PROC_KILLED_EXIT_CODE ((DWORD) 0xE0000001u)
typedef struct ProcLive {
    DWORD pid; HANDLE process, job; bool waited, releasing;
} ProcLive;
static ProcLive g_live[XR_PROC_MAX_LIVE];
static SRWLOCK g_live_lock = SRWLOCK_INIT;

static XrOsProcStatus proc_system_alloc(void *context, size_t bytes, void **out) {
    (void) context; void *p = xr_malloc(bytes);
    if (!p) return XR_PROC_OUT_OF_MEMORY;
    *out = p; return XR_PROC_OK;
}
static void proc_system_free(void *context, void *p) { (void) context; xr_free(p); }
XR_FUNC XrProcMemory xr_proc_system_memory(void) {
    XrProcMemory m = {NULL, proc_system_alloc, proc_system_free}; return m;
}
XR_FUNC XrOsProcStatus xr_proc_last_error(void) {
    DWORD e = GetLastError();
    if (e == ERROR_NOT_ENOUGH_MEMORY || e == ERROR_OUTOFMEMORY) return XR_PROC_OUT_OF_MEMORY;
    if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_DIRECTORY) return XR_PROC_UNRESOLVED;
    if (e == ERROR_INVALID_PARAMETER || e == ERROR_NO_UNICODE_TRANSLATION) return XR_PROC_INVALID_ARGUMENT;
    return XR_PROC_IO;
}
#include "proc_text_win.inc.c"

XR_FUNC XrOsProcStatus xr_proc_spawn(const char *prog, const char *const argv[],
    const XrProcSpawnOptions *o, XrProcId *output) {
    if (o && o->os_error) *o->os_error = 0;
    if (!prog || !*prog || !argv || !argv[0] || !o || !output || *output != XR_PROC_INVALID ||
        !o->memory.alloc || !o->memory.free ||
        (o->env_count && (!o->env_keys || !o->env_values)) || (o->detached && o->new_process_group)) return XR_PROC_INVALID_ARGUMENT;
    ProcBuild b = {.memory=o->memory,.status=XR_PROC_OK};
    wchar_t *command = NULL, *program = NULL, *cwd = NULL, *environment = NULL;
    HANDLE job = NULL, redirected[4] = {NULL, NULL, NULL, NULL};
    STARTUPINFOEXW si = {0}; PROCESS_INFORMATION pi = {0}; bool attributes_ready = false, started = false;
    si.StartupInfo.cb = sizeof(si); int slot = -1;
    command = proc_command(&b, argv); if (!command) goto done;
    program = proc_wide(&b, prog); if (!program) goto done;
    bool exact_program = proc_exact_program(program);
    if (!o->complete_environment && !exact_program) {

        DWORD needed = SearchPathW(NULL, program, L".exe", 0, NULL, NULL);
        if (!needed) { b.status = proc_build_last_error(&b); goto done; }
        wchar_t *resolved = proc_alloc(&b, (size_t)needed * sizeof(wchar_t));
        if (!resolved) goto done;

        DWORD length = SearchPathW(NULL, program, L".exe", needed, resolved, NULL);
        if (!length || length >= needed) {
            b.status = !length ? proc_build_last_error(&b) : XR_PROC_IO; proc_free(&b, resolved); goto done;
        }
        proc_free(&b, program); program = resolved;
    }
    if (o->cwd && *o->cwd) { cwd = proc_wide(&b, o->cwd); if (!cwd) goto done; }
    environment = proc_environment(&b, o); if (!environment) goto done;
    if (!o->detached) {
        AcquireSRWLockExclusive(&g_live_lock);
        for (int i = 0; i < XR_PROC_MAX_LIVE; ++i) if (!g_live[i].pid) { slot = i; g_live[i].pid = UINT32_MAX; break; }
        ReleaseSRWLockExclusive(&g_live_lock);
        if (slot < 0) { b.status = XR_PROC_BUDGET; goto done; }
    }
    if (o->new_process_group) {

        job = CreateJobObjectW(NULL, NULL); if (!job) { b.status = proc_build_last_error(&b); goto done; }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) { b.status = proc_build_last_error(&b); goto done; }
    }
    {
        HANDLE originals[3] = {o->has_stdin ? (HANDLE)(intptr_t)o->stdin_read : GetStdHandle(STD_INPUT_HANDLE),
            o->has_stdout ? (HANDLE)(intptr_t)o->stdout_write : GetStdHandle(STD_OUTPUT_HANDLE),
            o->has_stderr ? (HANDLE)(intptr_t)o->stderr_write : GetStdHandle(STD_ERROR_HANDLE)};
        for (unsigned i = 0; i < 3; ++i) {
            if (!originals[i] || originals[i] == INVALID_HANDLE_VALUE) {
                SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
                redirected[i] = CreateFileW(L"NUL", i ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
                if (redirected[i] == INVALID_HANDLE_VALUE) { redirected[i] = NULL; b.status = proc_build_last_error(&b); goto done; }
            } else if (!DuplicateHandle(GetCurrentProcess(), originals[i], GetCurrentProcess(), &redirected[i], 0, TRUE, DUPLICATE_SAME_ACCESS)) { b.status = proc_build_last_error(&b); goto done; }
        }
        SIZE_T size = 0;

        (void)InitializeProcThreadAttributeList(NULL, 1, 0, &size);
        if (!size) { b.status = proc_build_last_error(&b); goto done; }
        si.lpAttributeList = proc_alloc(&b, size); if (!si.lpAttributeList) goto done;
        if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) { b.status = proc_build_last_error(&b); goto done; }
        attributes_ready = true;
        /* The first three handles are private duplicates. The optional file
         * belongs to the caller and keeps its number across CreateProcess. */
        redirected[3] = (HANDLE)o->shared_file;
        SIZE_T bytes = (o->shared_file ? 4u : 3u) * sizeof(HANDLE);
        if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, redirected,
                bytes, NULL, NULL)) { b.status = proc_build_last_error(&b); goto done; }
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = redirected[0]; si.StartupInfo.hStdOutput = redirected[1]; si.StartupInfo.hStdError = redirected[2];
    }
    if (!CreateProcessW(program, command, NULL, NULL, attributes_ready, CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED |
        ((o->new_process_group || o->no_console_window) ? CREATE_NO_WINDOW : 0) |
        (attributes_ready ? EXTENDED_STARTUPINFO_PRESENT : 0) | ((o->detached || o->new_process_group) ? CREATE_NEW_PROCESS_GROUP : 0), environment, cwd, &si.StartupInfo, &pi)) { b.status = proc_build_last_error(&b); goto done; }
    started = true;
    if (job) {
        if (!AssignProcessToJobObject(job, pi.hProcess)) { b.status = proc_build_last_error(&b); goto done; }
    }
    if (ResumeThread(pi.hThread) == (DWORD)-1) { b.status = proc_build_last_error(&b); goto done; }
    if (slot >= 0) {
        AcquireSRWLockExclusive(&g_live_lock);
        g_live[slot] = (ProcLive){pi.dwProcessId, pi.hProcess, job, false, false};
        ReleaseSRWLockExclusive(&g_live_lock); pi.hProcess = NULL; job = NULL;
    }
    *output = (XrProcId)pi.dwProcessId;
 done:
    if (b.status != XR_PROC_OK && started) {
        if (job) (void)TerminateJobObject(job, XR_PROC_KILLED_EXIT_CODE);
        (void)TerminateProcess(pi.hProcess, XR_PROC_KILLED_EXIT_CODE);
        (void)WaitForSingleObject(pi.hProcess, INFINITE);
    }
    if (pi.hThread) CloseHandle(pi.hThread);
    if (pi.hProcess) CloseHandle(pi.hProcess);
    if (job) CloseHandle(job);
    if (b.status != XR_PROC_OK && slot >= 0) {
        AcquireSRWLockExclusive(&g_live_lock); memset(&g_live[slot], 0, sizeof(g_live[slot])); ReleaseSRWLockExclusive(&g_live_lock);
    }
    if (attributes_ready) DeleteProcThreadAttributeList(si.lpAttributeList);
    proc_free(&b, si.lpAttributeList);
    for (unsigned i = 0; i < 3; ++i) if (redirected[i]) CloseHandle(redirected[i]);
    proc_free(&b, environment); proc_free(&b, cwd); proc_free(&b, program); proc_free(&b, command);
    if (o->os_error) *o->os_error = (uint32_t)b.os_error;
    return b.status;
}
static ProcLive *proc_find(XrProcId pid) {
    if (pid <= 0 || (uint64_t)pid > UINT32_MAX) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    for (int i = 0; i < XR_PROC_MAX_LIVE; ++i) if (g_live[i].pid == (DWORD)pid && g_live[i].process) return &g_live[i];
    SetLastError(ERROR_INVALID_HANDLE); return NULL;
}

static XrProcWaitResult proc_wait(XrProcId pid, DWORD timeout, int *exit_code) {
    HANDLE lease = NULL, original = NULL;
    AcquireSRWLockExclusive(&g_live_lock); ProcLive *p = proc_find(pid);
    if (p && p->releasing) {
        ReleaseSRWLockExclusive(&g_live_lock); SetLastError(ERROR_INVALID_PARAMETER); return XR_PROC_WAIT_ERROR;
    }
    if (p && !p->waited) {
        original = p->process;
        if (!DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &lease,
                             0, FALSE, DUPLICATE_SAME_ACCESS)) {
            DWORD error = GetLastError(); ReleaseSRWLockExclusive(&g_live_lock);
            SetLastError(error); return XR_PROC_WAIT_ERROR;
        }
    }
    ReleaseSRWLockExclusive(&g_live_lock);
    if (!lease) { SetLastError(ERROR_INVALID_HANDLE); return XR_PROC_WAIT_ERROR; }
    XrProcWaitResult result = XR_PROC_WAIT_ERROR; DWORD error = ERROR_SUCCESS;
    DWORD wait = WaitForSingleObject(lease, timeout), code = 0;
    if (wait == WAIT_TIMEOUT) result = XR_PROC_WAIT_RUNNING;
    else if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(lease, &code)) error = GetLastError();
    else {
        AcquireSRWLockExclusive(&g_live_lock); p = proc_find(pid);
        if (!p || p->process != original || p->waited) error = ERROR_INVALID_HANDLE;
        else {
            if (exit_code) *exit_code = code == XR_PROC_KILLED_EXIT_CODE ? -1 : (int)code;
            p->waited = true; result = XR_PROC_WAIT_EXITED;
            if (!p->job) { CloseHandle(p->process); memset(p, 0, sizeof(*p)); }
        }
        ReleaseSRWLockExclusive(&g_live_lock);
    }
    CloseHandle(lease);
    if (result == XR_PROC_WAIT_ERROR) SetLastError(error);
    return result;
}
XR_FUNC int xr_proc_wait(XrProcId pid, int *exit_code) { return proc_wait(pid, INFINITE, exit_code) == XR_PROC_WAIT_EXITED ? 0 : -1; }
XR_FUNC XrProcWaitResult xr_proc_try_wait(XrProcId pid, int *exit_code) { return proc_wait(pid, 0, exit_code); }
XR_FUNC int xr_proc_kill(XrProcId pid, int signal) {
    if (pid <= 0 || (uint64_t)pid > UINT32_MAX || signal <= 0) { SetLastError(ERROR_INVALID_PARAMETER); return -1; }
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (!process) return -1;
    BOOL ok = TerminateProcess(process, XR_PROC_KILLED_EXIT_CODE); DWORD error = GetLastError();
    CloseHandle(process); if (!ok) SetLastError(error); return ok ? 0 : -1;
}
XR_FUNC int xr_proc_kill_tree(XrProcId pid, int signal) {
    AcquireSRWLockExclusive(&g_live_lock); ProcLive *p = proc_find(pid);
    bool ok = p && p->job && !p->releasing && signal > 0 && TerminateJobObject(p->job, XR_PROC_KILLED_EXIT_CODE);
    DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    ReleaseSRWLockExclusive(&g_live_lock);
    if (!ok) SetLastError(error);
    return ok ? 0 : -1;
}
static void proc_close_failure(bool *okay, DWORD *first, DWORD error) {
    if (*okay) *first = error;
    *okay = false;
}
static void proc_close_stop_root(HANDLE process, bool *okay, DWORD *first) {
    if (TerminateProcess(process, XR_PROC_KILLED_EXIT_CODE)) return;
    DWORD error = GetLastError();
    if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0)
        proc_close_failure(okay, first, error);
}
XR_FUNC int xr_proc_close(XrProcId pid) {
    AcquireSRWLockExclusive(&g_live_lock); ProcLive *p = proc_find(pid); ProcLive owner = {0};
    if (p && p->releasing) {
        ReleaseSRWLockExclusive(&g_live_lock); SetLastError(ERROR_INVALID_PARAMETER); return -1;
    }
    if (p && p->job) { owner = *p; memset(p, 0, sizeof(*p)); }
    ReleaseSRWLockExclusive(&g_live_lock);
    if (!owner.process) { SetLastError(ERROR_INVALID_HANDLE); return -1; }
    bool ok = true, job_stopped = false;
    DWORD error = ERROR_SUCCESS;
    if (owner.job) {
        if (!TerminateJobObject(owner.job, XR_PROC_KILLED_EXIT_CODE))
            proc_close_failure(&ok, &error, GetLastError());
        else job_stopped = true;
        /* Closing the kill-on-close job still stops descendants after a failed explicit termination. */
        if (!CloseHandle(owner.job)) proc_close_failure(&ok, &error, GetLastError());
        else job_stopped = true;
    }
    if (!owner.waited) {
        /* Job termination already revoked execution. A second termination can
         * race the leader's final signal and report a spurious ACCESS_DENIED. */
        if (!job_stopped) proc_close_stop_root(owner.process, &ok, &error);
        DWORD wait = WaitForSingleObject(owner.process, INFINITE);
        if (wait != WAIT_OBJECT_0)
            proc_close_failure(&ok, &error, wait == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS);
    }
    if (!CloseHandle(owner.process)) proc_close_failure(&ok, &error, GetLastError());
    if (!ok) SetLastError(error);
    return ok ? 0 : -1;
}
#include "proc_handoff_win.inc.c"
