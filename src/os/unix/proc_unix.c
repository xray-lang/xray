/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * proc_unix.c - POSIX implementation of os_proc.h.
 */

#include "proc_group_unix.h"
#include "../os_exec_fd.h"
#include "../../base/xmalloc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* An owned group says so in its id, above the pid bits, so telling it from an
 * ordinary child needs no table and puts no limit on the number of groups. */
#define PROC_GROUP_OWNER (INT64_C(1) << 32)
typedef struct ProcChild { pid_t pid; bool group; } ProcChild;
static bool proc_child(XrProcId id, ProcChild *child) {
    const XrProcId pid = id & ~PROC_GROUP_OWNER;
    if (id <= 0 || pid <= 0 || (XrProcId)(pid_t)pid != pid) { errno = EINVAL; return false; }
    *child = (ProcChild){(pid_t)pid, pid != id};
    return true;
}
/* Only an unreaped child keeps its pid from being reused. Ask the kernel
 * before signaling, so a stale id reaches no unrelated process. */
static bool proc_group_owned(XrProcId id, ProcChild *child) {
    if (!proc_child(id, child)) return false;
    if (!child->group) { errno = EINVAL; return false; }
    siginfo_t info = {0}; int result;
    do { result = waitid(P_PID, (id_t)child->pid, &info, WEXITED | WNOWAIT | WNOHANG); }
    while (result < 0 && errno == EINTR);
    return result == 0;
}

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
    if (errno == ENOMEM) return XR_PROC_OUT_OF_MEMORY;
    if (errno == ENOENT || errno == ENOTDIR) return XR_PROC_UNRESOLVED;
    if (errno == EINVAL || errno == EILSEQ) return XR_PROC_INVALID_ARGUMENT;
    return XR_PROC_IO;
}

static XrOsProcStatus proc_spawn_options_valid(const XrProcSpawnOptions *o) {
    if (o->shared_file && (o->shared_file <= STDERR_FILENO || o->shared_file > INT_MAX))
        return XR_PROC_INVALID_ARGUMENT;
    if (o->env_count && (!o->env_keys || !o->env_values)) return XR_PROC_INVALID_ARGUMENT;
    for (size_t i = 0; i < o->env_count; ++i) {
        const char *key = o->env_keys[i];
        if (!key || !*key || !o->env_values[i]) return XR_PROC_INVALID_ARGUMENT;
        for (size_t j = 0;; ++j) {
            if (!key[j]) break;
            if (key[j] == '=') return XR_PROC_INVALID_ARGUMENT;
        }
    }
    return XR_PROC_OK;
}

/* In a parent without standard streams a pipe end can itself be descriptor 0,
 * 1 or 2. Such a source first moves above them: another stream's dup2 would
 * otherwise replace it, and a dup2 onto itself keeps close-on-exec set. */
static int proc_dup_stdio(const XrProcSpawnOptions *options) {
    if (!options)
        return 0;
    int sources[3] = {
        options->has_stdin ? (int) options->stdin_read : -1,
        options->has_stdout ? (int) options->stdout_write : -1,
        options->has_stderr ? (int) options->stderr_write : -1,
    };
    for (int i = 0; i < 3; ++i) {
        if (sources[i] < 0 || sources[i] > STDERR_FILENO)
            continue;
        sources[i] = fcntl(sources[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        if (sources[i] < 0)
            return -1;
    }
    for (int i = 0; i < 3; ++i) {
        if (sources[i] >= 0 && dup2(sources[i], i) < 0)
            return -1;
    }
    return 0;
}

static bool proc_write_i64(int fd, int64_t value) {
    const char *p = (const char *) &value;
    size_t left = sizeof(value);
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        p += n;
        left -= (size_t) n;
    }
    return true;
}

static bool proc_read_i64(int fd, int64_t *out) {
    if (!out)
        return false;
    char *p = (char *) out;
    size_t left = sizeof(*out);
    while (left > 0) {
        ssize_t n = read(fd, p, left);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        p += n;
        left -= (size_t) n;
    }
    return true;
}

/* A parent may run with closed standard descriptors. Do not let redirected
 * stdio overwrite the child's exec-error channel before the report. */
static bool proc_report_pipe(int report[2]) {
    if (!xr_os_exec_pipe(report, false)) return false;
    for (int i = 0; i < 2; ++i) {
        if (report[i] > STDERR_FILENO) continue;
        int moved;
        do { moved = fcntl(report[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1); }
        while (moved < 0 && errno == EINTR);
        if (moved < 0) return false;
        (void)close(report[i]);
        report[i] = moved;
    }
    return true;
}

/* The child's failure report: errno, with a mark when the working directory
 * rather than the program was refused. */
#define PROC_REPORT_DIRECTORY (INT64_C(1) << 32)

static XrOsProcStatus proc_spawn(const char *prog, const char *const argv[],
    char *const exact_environment[], const XrProcSpawnOptions *o, XrProcId *output) {
    if (o && o->os_error) *o->os_error = 0;
    if (o && o->completion_policy != XR_PROC_COMPLETE_TREE)
        return o->completion_policy == XR_PROC_COMPLETE_ROOT ? XR_PROC_UNSUPPORTED : XR_PROC_INVALID_ARGUMENT;
    if (o && o->image_mode != XR_PROC_IMAGES_NONE)
        return o->image_mode == XR_PROC_IMAGES_WINDOWS_TREE ? XR_PROC_UNSUPPORTED : XR_PROC_INVALID_ARGUMENT;
    if (o && o->image_observer.observe) return XR_PROC_INVALID_ARGUMENT;
    if (!prog || !*prog || !argv || !argv[0] || !o || !output || *output != XR_PROC_INVALID ||
        (!exact_environment && (!o->memory.alloc || !o->memory.free)) ||
        (o->detached && o->new_process_group)) return XR_PROC_INVALID_ARGUMENT;
    int os_error = 0;
    XrProcMemory m = o->memory;
    XrOsProcStatus status = proc_spawn_options_valid(o);
    if (status != XR_PROC_OK) return status;
    char **environment = NULL; size_t count = 0;
    int report[2] = {-1, -1}, detached_pipe[2] = {-1, -1}; pid_t pid = -1;
    if (o->directory_refused) *o->directory_refused = false;
    if (o->complete_environment && !exact_environment) {
        if (o->env_count >= SIZE_MAX / sizeof(char *)) { status = XR_PROC_OVERFLOW; goto done; }
        status = m.alloc(m.context, (o->env_count + 1) * sizeof(char *), (void **)&environment);
        if (status != XR_PROC_OK) goto done;
        for (; count < o->env_count; ++count) {
            size_t k = 0, v = 0;
            while (o->env_keys[count][k]) ++k;
            while (o->env_values[count][v]) ++v;
            if (v > SIZE_MAX - 2 || k > SIZE_MAX - v - 2) { status = XR_PROC_OVERFLOW; goto done; }
            char *pair = NULL; status = m.alloc(m.context, k + v + 2, (void **)&pair);
            if (status != XR_PROC_OK) goto done;
            memcpy(pair, o->env_keys[count], k); pair[k] = '=';
            memcpy(pair + k + 1, o->env_values[count], v + 1); environment[count] = pair;
        }
        environment[count] = NULL;
    }
    if (!proc_report_pipe(report)) { os_error = errno; status = xr_proc_last_error(); goto done; }
    if (o->detached) {
        if (!proc_report_pipe(detached_pipe)) { os_error = errno; status = xr_proc_last_error(); goto done; }
    }

    pid = xr_os_exec_fork(); if (pid < 0) { os_error = errno; status = xr_proc_last_error(); goto done; }
    if (!pid) {
        close(report[0]);
        if (o->detached) {
            close(detached_pipe[0]);
            if (setsid() < 0) goto child_failed;
            pid_t grandchild = fork(); if (grandchild < 0) goto child_failed;
            if (grandchild > 0) { (void)proc_write_i64(detached_pipe[1], grandchild); _exit(0); }
            close(detached_pipe[1]);
        }
        /* Only the child moves itself into a new group. A concurrent parent
         * setpgid(pid, pid) makes Darwin fail this call with EPERM while the
         * parent's change is still unpublished, so getpgrp() cannot tell the
         * race from a real failure. The parent instead waits on the report
         * pipe, which closes only at exec, after this call has succeeded. */
        if (o->new_process_group && setpgid(0, 0) != 0) goto child_failed;
        /* A child starts from default signal handling: a standalone parent
         * ignores SIGPIPE, and the forking thread may hold signals blocked. */
        struct sigaction pipe_default;
        memset(&pipe_default, 0, sizeof(pipe_default));
        pipe_default.sa_handler = SIG_DFL;
        sigemptyset(&pipe_default.sa_mask);
        sigset_t unblocked;
        sigemptyset(&unblocked);
        if (sigaction(SIGPIPE, &pipe_default, NULL) != 0 ||
            sigprocmask(SIG_SETMASK, &unblocked, NULL) != 0) goto child_failed;
        if (proc_dup_stdio(o) != 0) goto child_failed;
        if (o->cwd && *o->cwd && chdir(o->cwd) != 0) {
            (void)proc_write_i64(report[1], errno | PROC_REPORT_DIRECTORY); _exit(127);
        }
        /* Leave the parent's descriptor closed on every other exec. */
        if (o->shared_file && fcntl((int)o->shared_file, F_SETFD, 0) < 0) goto child_failed;
        if (exact_environment) execve(prog, (char *const *)argv, exact_environment);
        else if (o->complete_environment) execve(prog, (char *const *)argv, environment);
        else {
            for (size_t i = 0; i < o->env_count; ++i) if (setenv(o->env_keys[i], o->env_values[i], 1) != 0) goto child_failed;
            execvp(prog, (char *const *)argv);
        }
    child_failed:
        (void)proc_write_i64(report[1], errno); _exit(127);
    }
    close(report[1]); report[1] = -1;
    int64_t failure = 0; ssize_t received;
    do { received = read(report[0], &failure, sizeof(failure)); } while (received < 0 && errno == EINTR);
    if (received != 0) {
        if (received > 0) errno = (int)(failure & ~PROC_REPORT_DIRECTORY);
        if (received == (ssize_t)sizeof(failure) && o->directory_refused)
            *o->directory_refused = (failure & PROC_REPORT_DIRECTORY) != 0;
        if (received < 0 || received == (ssize_t)sizeof(failure)) os_error = errno;
        status = received > 0 && received != sizeof(failure) ? XR_PROC_IO : xr_proc_last_error();
        /* A complete exec failure report is followed by _exit. Only an
         * interrupted report needs termination before an otherwise blocking wait. */
        if (received != (ssize_t)sizeof(failure)) (void)kill(pid, SIGKILL);
        pid_t reaped; do { reaped = waitpid(pid, NULL, 0); } while (reaped < 0 && errno == EINTR);
        goto done;
    }
    if (o->detached) {
        close(detached_pipe[1]); detached_pipe[1] = -1;
        int64_t detached_pid = -1; bool ok = proc_read_i64(detached_pipe[0], &detached_pid);
        pid_t reaped; do { reaped = waitpid(pid, NULL, 0); } while (reaped < 0 && errno == EINTR);
        if (!ok || reaped < 0 || detached_pid <= 0) {
            if (reaped < 0) os_error = errno;
            status = XR_PROC_IO; goto done;
        }
        *output = detached_pid;
    } else {
        *output = o->new_process_group ? (XrProcId)pid | PROC_GROUP_OWNER : (XrProcId)pid;
    }
 done:
    for (int i = 0; i < 2; ++i) { if (report[i] >= 0) close(report[i]); if (detached_pipe[i] >= 0) close(detached_pipe[i]); }
    for (size_t i = 0; i < count; ++i) m.free(m.context, environment[i]);
    if (environment) m.free(m.context, environment);
    if (o->os_error) *o->os_error = (uint32_t)os_error;
    return status;
}

XR_FUNC XrOsProcStatus xr_proc_spawn(const char *prog, const char *const argv[],
    const XrProcSpawnOptions *options, XrProcId *output) {
    return proc_spawn(prog, argv, NULL, options, output);
}

XR_FUNC XrOsProcStatus xr_proc_spawn_exact(const char *program, char *const argv[],
    char *const environment[], const XrProcSpawnOptions *options, XrProcId *output) {
    if (!options || options->new_process_group == options->detached || !environment) return XR_PROC_INVALID_ARGUMENT;
    struct sigaction child_action;
    if (sigaction(SIGCHLD, NULL, &child_action) != 0) return xr_proc_last_error();
    if (child_action.sa_handler == SIG_IGN || (child_action.sa_flags & SA_NOCLDWAIT)) return XR_PROC_UNSUPPORTED;
    return proc_spawn(program, (const char *const *)argv, environment, options, output);
}

/* Signal every member of an owned group. Darwin skips zombies and reports
 * EPERM when only zombies remain, which is the normal state of a group whose
 * exited leader this owner has not reaped yet; that group has nothing left to
 * stop, so it reads as ESRCH. Linux signals the zombie leader instead. */
static int proc_group_signal(pid_t group, int signal) {
    if (kill(-group, signal) == 0) return 0;
#ifdef XR_OS_MACOS
    if (errno == EPERM) errno = ESRCH;
#endif
    return -1;
}

static int proc_group_terminate(pid_t pid) {
    int error = 0;
    if (proc_group_signal(pid, SIGKILL) != 0 && errno != ESRCH) error = errno;
    if (kill(pid, SIGKILL) != 0 && errno != ESRCH && !error) error = errno;
    return error;
}

/* A group owner retains its unreaped leader until descendants are stopped. */
XR_FUNC XrOsProcStatus xr_proc_release(XrProcId *owner) {
    ProcChild child;
    if (!owner || !proc_child(*owner, &child)) return XR_PROC_INVALID_ARGUMENT;
    /* Forgetting an unreaped child would leak a zombie. An explicit reaper
     * provider is required before a POSIX group may relinquish its owner. */
    return XR_PROC_UNSUPPORTED;
}
XR_FUNC int xr_proc_close(XrProcId id) {
    ProcChild child;
    if (!proc_group_owned(id, &child)) { if (errno == ECHILD) errno = EINVAL; return -1; }
    /* The leader is unreaped, so both identifiers still name this owner
     * while termination is sent. */
    const int stop_error = proc_group_terminate(child.pid);
    pid_t result;
    do { result = waitpid(child.pid, NULL, stop_error ? WNOHANG : 0); } while (result < 0 && errno == EINTR);
    if (result == 0 || (result < 0 && errno != ECHILD)) {
        if (stop_error) errno = stop_error;
        return -1;
    }
    if (stop_error) errno = stop_error;
    return stop_error ? -1 : 0;
}

XR_FUNC XrProcWaitResult xr_proc_group_poll(XrProcId id, bool block, XrProcGroupExit *output) {
    ProcChild child;
    if (!proc_child(id, &child)) return XR_PROC_WAIT_ERROR;
    siginfo_t info = {0}; int result;
    do { result = waitid(P_PID, (id_t)child.pid, &info, WEXITED | WNOWAIT | (block ? 0 : WNOHANG)); }
    while (result < 0 && errno == EINTR);
    if (result < 0) return XR_PROC_WAIT_ERROR;
    if (!info.si_pid) return XR_PROC_WAIT_RUNNING;
    if (output) *output = info.si_code == CLD_EXITED ?
        (XrProcGroupExit){.code = info.si_status} : (XrProcGroupExit){.code = -1, .signal = info.si_status};
    return XR_PROC_WAIT_EXITED;
}

/* Reap the leader without waiting. The waits above leave it unreaped while the
 * group is signaled; embedders must reserve reaping these children. */
static int proc_group_reap(XrProcId *owner, pid_t pid) {
    pid_t result;
    do { result = waitpid(pid, NULL, WNOHANG); } while (result < 0 && errno == EINTR);
    if (result == 0) return 0;
    if (result < 0 && errno != ECHILD) return -1;
    *owner = XR_PROC_INVALID;
    return result == pid ? 1 : -1;
}
static bool proc_group_retirable(XrProcId *owner, ProcChild *child) {
    if (!owner) { errno = EINVAL; return false; }
    if (proc_group_owned(*owner, child)) return true;
    if (errno == ECHILD) *owner = XR_PROC_INVALID;
    return false;
}
XR_FUNC int xr_proc_group_close_poll(XrProcId *owner) {
    ProcChild child;
    if (!proc_group_retirable(owner, &child)) return -1;
    const int stop_error = proc_group_terminate(child.pid);
    if (stop_error) { errno = stop_error; return -1; }
    return proc_group_reap(owner, child.pid);
}
XR_FUNC int xr_proc_group_release_poll(XrProcId *owner) {
    ProcChild child;
    return proc_group_retirable(owner, &child) ? proc_group_reap(owner, child.pid) : -1;
}
XR_FUNC int64_t xr_proc_group_pid(XrProcId id) {
    ProcChild child;
    return proc_child(id, &child) ? (int64_t)child.pid : -1;
}

static XrProcWaitResult proc_wait(XrProcId id, bool block, int *exit_code) {
    ProcChild child = {0};
    XrProcGroupExit exited = {.code = -1};
    XrProcWaitResult result = XR_PROC_WAIT_ERROR;
    if (proc_child(id, &child)) {
        if (child.group) result = xr_proc_group_poll(id, block, &exited);
        else {
            int status = 0;
            pid_t reaped;
            do { reaped = waitpid(child.pid, &status, block ? 0 : WNOHANG); } while (reaped < 0 && errno == EINTR);
            if (reaped >= 0) result = reaped ? XR_PROC_WAIT_EXITED : XR_PROC_WAIT_RUNNING;
            if (reaped > 0 && WIFEXITED(status)) exited.code = WEXITSTATUS(status);
        }
    }
    if (exit_code && result != XR_PROC_WAIT_RUNNING) *exit_code = exited.code;
    return result;
}
int xr_proc_wait(XrProcId id, int *exit_code) {
    return proc_wait(id, true, exit_code) == XR_PROC_WAIT_EXITED ? 0 : -1;
}
XrProcWaitResult xr_proc_try_wait(XrProcId id, int *exit_code) {
    return proc_wait(id, false, exit_code);
}

int xr_proc_kill(XrProcId id, int signal) {
    ProcChild child;
    if (signal <= 0 || !proc_child(id, &child)) return -1;
    return kill(child.pid, signal) == 0 ? 0 : -1;
}

int xr_proc_kill_tree(XrProcId id, int signal) {
    ProcChild child;
    if (signal <= 0 || !proc_group_owned(id, &child)) { errno = EINVAL; return -1; }
    return proc_group_signal(child.pid, signal) == 0 || errno == ESRCH ? 0 : -1;
}

XR_FUNC XrOsProcStatus xr_proc_pump_images(XrProcId pid, XrProcImagePumpResult *output) {
    (void)pid; (void)output; return XR_PROC_UNSUPPORTED;
}
