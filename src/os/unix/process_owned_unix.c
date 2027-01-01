/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * process_owned_unix.c - Staged exec and owned group retirement
 */
#include "../os_process_owned.h"
#include "../file_metadata_path.inc.h"
#include "proc_group_unix.h"
#include "../xcwd_owned.h"
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct OwnedProcess {
    XrOsProcessOwner *anchor;
    XrOsIoPolicy memory;
    XrProcId process;
    int64_t pid;
    char **arguments;
    char *program;
    char *cwd;
    char **environment;
    size_t environment_count, environment_capacity;
    int streams[3];
    bool detached, prepared, closing;
} OwnedProcess;

typedef struct ProcessBuild {
    OwnedProcess *state;
    const XrOsProcessQuery *query;
    XrOsIoPolicy memory;
} ProcessBuild;

static OwnedProcess *process_state(XrOsProcessOwner *owner) {
    OwnedProcess *state = owner && !owner->busy ? owner->state : NULL;
    return state && state->anchor == owner ? state : NULL;
}

static bool process_current(void *context) {
    const ProcessBuild *build = context;
    return !build->query || build->query->current(build->query->context);
}

static XrOsIoStatus process_allocate(const XrOsIoPolicy *memory, size_t size, void **output) {
    void *storage = NULL;
    XrOsIoStatus status = memory->alloc(memory->context, size, &storage);
    if (status == XR_OS_IO_OK && (!storage || (uintptr_t)storage % _Alignof(OwnedProcess)))
        status = XR_OS_IO_BAD_ARGUMENT;
    if (status == XR_OS_IO_OK) *output = storage;
    else if (storage) memory->free(memory->context, storage);
    return status;
}

static void process_free(const XrOsIoPolicy *memory, void *storage) {
    if (storage) memory->free(memory->context, storage);
}

static XrOsIoStatus process_build_allocate(void *context, size_t bytes, void **output) {
    ProcessBuild *build = context;
    return process_current(build) ? process_allocate(&build->memory, bytes, output) : XR_OS_IO_CANCELLED;
}

static void process_build_free(void *context, void *storage) {
    ProcessBuild *build = context;
    process_free(&build->memory, storage);
}

static XrOsIoStatus process_append_environment(ProcessBuild *build, char *entry) {
    OwnedProcess *state = build->state;
    if (state->environment_count + 1 == state->environment_capacity) {
        if (state->environment_capacity > SIZE_MAX / sizeof(*state->environment) / 2)
            return XR_OS_IO_OVERFLOW;
        size_t capacity = state->environment_capacity * 2;
        char **entries = NULL;
        XrOsIoStatus status = process_build_allocate(build, capacity * sizeof(*entries), (void **)&entries);
        if (status != XR_OS_IO_OK) return status;
        memcpy(entries, state->environment, state->environment_count * sizeof(*entries));
        process_free(&state->memory, state->environment);
        state->environment = entries;
        state->environment_capacity = capacity;
    }
    state->environment[state->environment_count++] = entry;
    state->environment[state->environment_count] = NULL;
    return XR_OS_IO_OK;
}

static XrOsIoStatus process_copy_environment(ProcessBuild *build, const char *entry, size_t length) {
    char *copy = NULL;
    XrOsIoStatus status = process_build_allocate(build, length + 1, (void **)&copy);
    if (status != XR_OS_IO_OK) return status;
    memcpy(copy, entry, length + 1);
    status = process_append_environment(build, copy);
    if (status != XR_OS_IO_OK) process_build_free(build, copy);
    return status;
}

static XrOsIoStatus process_inherit_environment(ProcessBuild *build) {
    OwnedProcess *state = build->state;
    const XrOsIoPolicy policy = {build, process_build_allocate, process_build_free};
    char *block = NULL;
    size_t length = 0;
    XrOsIoStatus status = xr_os_io_environment_block(&policy, &block, &length);
    if (status != XR_OS_IO_OK) return status;
    status = process_build_allocate(build, 2 * sizeof(*state->environment), (void **)&state->environment);
    if (status == XR_OS_IO_OK) {
        state->environment_capacity = 2;
        state->environment[0] = NULL;
        for (size_t at = 0; at < length && status == XR_OS_IO_OK;) {
            const size_t size = strlen(block + at);
            status = process_copy_environment(build, block + at, size);
            at += size + 1;
        }
    }
    process_build_free(build, block);
    return status;
}

static XrOsIoStatus process_override_environment(ProcessBuild *build, char **owned_entry, size_t key_length) {
    OwnedProcess *state = build->state;
    size_t kept = 0;
    for (size_t i = 0; i < state->environment_count; ++i) {
        char *entry = state->environment[i];
        if (strncmp(entry, *owned_entry, key_length) != 0 || entry[key_length] != '=') {
            state->environment[kept++] = entry;
        } else process_free(&state->memory, entry);
    }
    state->environment_count = kept;
    state->environment[kept] = NULL;
    const XrOsIoStatus status = process_append_environment(build, *owned_entry);
    if (status == XR_OS_IO_OK) *owned_entry = NULL;
    return status;
}

static void process_clear_launch(OwnedProcess *state) {
    for (size_t i = 0; i < 3; ++i) {
        if (state->streams[i] >= 0) (void)close(state->streams[i]);
        state->streams[i] = -1;
    }
    if (state->arguments)
        for (size_t i = 0; state->arguments[i]; ++i) process_free(&state->memory, state->arguments[i]);
    for (size_t i = 0; i < state->environment_count; ++i) process_free(&state->memory, state->environment[i]);
    process_free(&state->memory, state->arguments);
    process_free(&state->memory, state->program);
    process_free(&state->memory, state->cwd);
    process_free(&state->memory, state->environment);
    state->arguments = NULL;
    state->program = state->cwd = NULL;
    state->environment = NULL;
    state->environment_count = state->environment_capacity = 0;
    state->prepared = false;
}

/* Strings are valid UTF-8, so the only text a host cannot take holds a NUL. */
static XrOsIoStatus process_text(ProcessBuild *build, XrOsProcessText text,
    XrOsProcessRefusal *refusal, char **output) {
    if (text.length && memchr(text.text, 0, text.length)) { *refusal = XR_OS_PROCESS_BAD_TEXT; return XR_OS_IO_OK; }
    const XrOsIoPolicy policy = {build, process_build_allocate, process_build_free};
    return metadata_path_owned(&policy, text.text, text.length, process_current, output);
}

static XrOsIoStatus process_join(ProcessBuild *build, const char *directory, size_t directory_length,
    const char *name, char **output) {
    const size_t name_length = strlen(name);
    if (directory_length > SIZE_MAX - name_length - 2) return XR_OS_IO_OVERFLOW;
    char *path = NULL;
    const XrOsIoStatus status = process_build_allocate(build, directory_length + name_length + 2, (void **)&path);
    if (status != XR_OS_IO_OK) return status;
    memcpy(path, directory, directory_length);
    path[directory_length] = '/';
    memcpy(path + directory_length + 1, name, name_length + 1);
    *output = path;
    return XR_OS_IO_OK;
}

static XrOsIoStatus process_caller_path(ProcessBuild *build, const char *name, XrOsProcessRefusal *refusal) {
    const XrOsIoPolicy policy = {build, process_build_allocate, process_build_free};
    char *directory = NULL;
    XrOsIoStatus status = xr_os_io_getcwd_owned(&policy, &directory);
    if (status == XR_OS_IO_OK) status = process_join(build, directory, strlen(directory), name, &build->state->program);
    else if (status == XR_OS_IO_IO || status == XR_OS_IO_NOT_FOUND || status == XR_OS_IO_BAD_ARGUMENT) {
        /* Nothing names a directory that was removed or is not UTF-8. */
        *refusal = XR_OS_PROCESS_NOT_FOUND;
        status = XR_OS_IO_OK;
    }
    process_build_free(build, directory);
    return status;
}

/* The PATH that the child reads, which is the first one if the host holds the
 * name twice. */
static const char *process_child_path(const OwnedProcess *state) {
    for (size_t i = 0; i < state->environment_count; ++i)
        if (!strncmp(state->environment[i], "PATH=", 5)) return state->environment[i] + 5;
    return "/usr/bin:/bin";
}

static XrOsIoStatus process_search(ProcessBuild *build, const char *name, XrOsProcessRefusal *refusal) {
    const char *search = process_child_path(build->state);
    *refusal = XR_OS_PROCESS_NOT_FOUND;
    for (const char *entry = search, *end; entry; entry = *end ? end + 1 : NULL) {
        end = entry + strcspn(entry, ":");
        /* A relative entry would run whatever the current directory holds. */
        if (*entry != '/') continue;
        char *candidate = NULL;
        const XrOsIoStatus status = process_join(build, entry, (size_t)(end - entry), name, &candidate);
        if (status != XR_OS_IO_OK) return status;
        struct stat file;
        const bool regular = stat(candidate, &file) == 0 && S_ISREG(file.st_mode);
        if (regular && faccessat(AT_FDCWD, candidate, X_OK, AT_EACCESS) == 0) {
            build->state->program = candidate;
            *refusal = XR_OS_PROCESS_ACCEPTED;
            return XR_OS_IO_OK;
        }
        if (regular) *refusal = XR_OS_PROCESS_NOT_PERMITTED;
        process_build_free(build, candidate);
    }
    return XR_OS_IO_OK;
}

static XrOsIoStatus process_resolve(ProcessBuild *build, XrOsProcessRefusal *refusal) {
    OwnedProcess *state = build->state;
    const char *name = state->arguments[0];
    if (!strchr(name, '/')) return process_search(build, name, refusal);
    /* The child enters its directory before it runs the program. */
    if (*name != '/' && state->cwd) return process_caller_path(build, name, refusal);
    const size_t bytes = strlen(name) + 1;
    const XrOsIoStatus status = process_build_allocate(build, bytes, (void **)&state->program);
    if (status == XR_OS_IO_OK) memcpy(state->program, name, bytes);
    return status;
}

static XrOsIoStatus process_environment(ProcessBuild *build, const XrOsProcessRequest *request,
    XrOsProcessRefusal *refusal) {
    for (size_t i = 0; i < request->environment_count; ++i) {
        const XrOsProcessText key = request->env_keys[i], value = request->env_values[i];
        char *name = NULL, *text = NULL, *entry = NULL;
        XrOsIoStatus status = process_text(build, key, refusal, &name);
        if (name && (!*name || strchr(name, '='))) *refusal = XR_OS_PROCESS_BAD_TEXT;
        if (status == XR_OS_IO_OK && !*refusal) status = process_text(build, value, refusal, &text);
        if (status == XR_OS_IO_OK && !*refusal) {
            if (key.length > SIZE_MAX - value.length - 2) status = XR_OS_IO_OVERFLOW;
            else status = process_build_allocate(build, key.length + value.length + 2, (void **)&entry);
            if (status == XR_OS_IO_OK) {
                memcpy(entry, name, key.length);
                entry[key.length] = '=';
                memcpy(entry + key.length + 1, text, value.length + 1);
                status = process_override_environment(build, &entry, key.length);
            }
        }
        process_build_free(build, entry);
        process_build_free(build, text);
        process_build_free(build, name);
        if (status != XR_OS_IO_OK || *refusal) return status;
    }
    return XR_OS_IO_OK;
}

static XrOsIoStatus process_prepare_text(ProcessBuild *build, const XrOsProcessRequest *request,
    XrOsProcessRefusal *refusal) {
    OwnedProcess *state = build->state;
    if (request->argument_count > SIZE_MAX / sizeof(*state->arguments) - 2) return XR_OS_IO_OVERFLOW;
    size_t bytes = (request->argument_count + 2) * sizeof(*state->arguments);
    XrOsIoStatus status = process_build_allocate(build, bytes, (void **)&state->arguments);
    if (status != XR_OS_IO_OK) return status;
    memset(state->arguments, 0, bytes);
    status = process_text(build, request->program, refusal, &state->arguments[0]);
    if (status != XR_OS_IO_OK || *refusal) return status;
    if (!*state->arguments[0]) { *refusal = XR_OS_PROCESS_NOT_FOUND; return XR_OS_IO_OK; }
    for (size_t i = 0; i < request->argument_count; ++i) {
        status = process_text(build, request->arguments[i], refusal, &state->arguments[i + 1]);
        if (status != XR_OS_IO_OK || *refusal) return status;
    }
    if (request->cwd) {
        status = process_text(build, *request->cwd, refusal, &state->cwd);
        if (status != XR_OS_IO_OK || *refusal) return status;
    }

    status = process_inherit_environment(build);
    if (status == XR_OS_IO_OK) status = process_environment(build, request, refusal);
    return status != XR_OS_IO_OK || *refusal ? status : process_resolve(build, refusal);
}

XR_FUNC XrOsIoStatus xr_os_io_process_prepare(const XrOsIoPolicy *memory,
    const XrOsProcessQuery *query,const XrOsProcessRequest *request,XrOsProcessOwner *owner,XrOsProcessRefusal *refusal) {
    if (!io_policy_valid(memory) || !request || !owner || owner->state || owner->busy || !refusal ||
        (query && !query->current) || (request->argument_count && !request->arguments) ||
        (request->environment_count && (!request->env_keys || !request->env_values))) return XR_OS_IO_BAD_ARGUMENT;
    for (size_t i = 0; i < 3; ++i)
        if (request->redirected[i] && (request->streams[i] < 0 || request->streams[i] > INT_MAX))
            return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    OwnedProcess *state = NULL;
    ProcessBuild build = {NULL, query, *memory};
    XrOsIoStatus status = process_build_allocate(&build, sizeof(*state), (void **)&state);
    if (status == XR_OS_IO_OK) {
        *state = (OwnedProcess){.anchor = owner, .memory = *memory, .process = XR_PROC_INVALID,
            .streams = {-1,-1,-1}, .detached = request->detached};
        build.state = state;
        owner->state = state;
        XrOsProcessRefusal refused = XR_OS_PROCESS_ACCEPTED;
        status = process_prepare_text(&build, request, &refused);
        for (size_t i = 0; i < 3 && status == XR_OS_IO_OK && !refused; ++i) {
            if (!process_current(&build)) status = XR_OS_IO_CANCELLED;
            else if (request->redirected[i]) {
                int copy;
                do { copy = fcntl((int)request->streams[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1); }
                while (copy < 0 && errno == EINTR);
                if (copy >= 0) state->streams[i] = copy;
                else if (errno == EMFILE) refused = XR_OS_PROCESS_EXHAUSTED;
                else status = io_errno_status(errno);
            }
        }
        if (status == XR_OS_IO_OK && !process_current(&build)) status = XR_OS_IO_CANCELLED;
        if (status == XR_OS_IO_OK) {
            state->prepared = !refused;
            *refusal = refused;
        }
    }
    owner->busy = false;
    return status;
}

XR_FUNC XrOsIoStatus xr_os_io_process_prepare_shell(const XrOsIoPolicy *memory,
    const XrOsProcessQuery *query,const XrOsProcessRequest *request,
    const XrOsProcessText *command,XrOsProcessOwner *owner,XrOsProcessRefusal *refusal) {
    if (!request || !command || request->program.length || request->argument_count || request->detached)
        return XR_OS_IO_BAD_ARGUMENT;
    const XrOsProcessText arguments[] = {{"-c", 2}, *command};
    XrOsProcessRequest shell = *request;
    shell.program = (XrOsProcessText){"/bin/sh", 7};
    shell.arguments = arguments;
    shell.argument_count = 2;
    return xr_os_io_process_prepare(memory, query, &shell, owner, refusal);
}

static XrOsProcessRefusal process_refusal(uint32_t error, bool directory) {
    if (directory) return XR_OS_PROCESS_BAD_DIRECTORY;
    switch (error) {
        case ENOENT: case ENOTDIR: return XR_OS_PROCESS_NOT_FOUND;
        case EACCES: case EPERM: return XR_OS_PROCESS_NOT_PERMITTED;
#if defined(XR_OS_MACOS)
        case EBADARCH: case EBADEXEC: case EBADMACHO:
#endif
        case ENOEXEC: return XR_OS_PROCESS_NOT_EXECUTABLE;
        case E2BIG: return XR_OS_PROCESS_TOO_LONG;
        case EAGAIN: case EMFILE: case ENFILE: return XR_OS_PROCESS_EXHAUSTED;
        default: return XR_OS_PROCESS_REFUSED;
    }
}

static XrOsIoStatus process_launch_status(XrOsProcStatus status, uint32_t error, bool directory,
    XrOsProcessRefusal *refusal) {
    if (status == XR_PROC_OUT_OF_MEMORY) return XR_OS_IO_OUT_OF_MEMORY;
    /* Without a host error only a parent that cannot wait for its children is
     * ordinary; every other status means a malformed request. */
    if (status != XR_PROC_OK && !error && status != XR_PROC_UNSUPPORTED) return XR_OS_IO_BAD_ARGUMENT;
    *refusal = status == XR_PROC_OK ? XR_OS_PROCESS_ACCEPTED : process_refusal(error, directory);
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_process_start(XrOsProcessOwner *owner,XrOsProcessRefusal *refusal) {
    OwnedProcess *state = process_state(owner);
    if (!state || !refusal || !state->prepared || state->closing) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    uint32_t error = 0;
    bool directory = false;
    const XrProcSpawnOptions options = {
        .cwd = state->cwd,
        .has_stdin = state->streams[0] >= 0, .stdin_read = state->streams[0],
        .has_stdout = state->streams[1] >= 0, .stdout_write = state->streams[1],
        .has_stderr = state->streams[2] >= 0, .stderr_write = state->streams[2],
        .new_process_group = !state->detached, .detached = state->detached,
        .os_error = &error, .directory_refused = &directory
    };
    XrProcId child = XR_PROC_INVALID;
    const XrOsProcStatus status = xr_proc_spawn_exact(state->program, state->arguments,
        state->environment, &options, &child);
    /* A detached child belongs to no one, so this owner never waits for it. */
    if (!state->detached) state->process = child;
    if (status == XR_PROC_OK) state->pid = xr_proc_group_pid(child);
    process_clear_launch(state);
    owner->busy = false;
    return process_launch_status(status, error, directory, refusal);
}

XR_FUNC int64_t xr_os_io_process_pid(XrOsProcessOwner *owner) {
    const OwnedProcess *state = process_state(owner);
    return state ? state->pid : 0;
}

XR_FUNC XrOsIoStatus xr_os_io_process_poll(XrOsProcessOwner *owner,XrOsProcessProgress *output) {
    OwnedProcess *state = process_state(owner);
    if (!state || !output || state->process == XR_PROC_INVALID || state->closing) return XR_OS_IO_BAD_ARGUMENT;
    XrProcGroupExit exited = {0};
    const XrProcWaitResult wait = xr_proc_group_poll(state->process, false, &exited);
    if (wait == XR_PROC_WAIT_ERROR) return io_errno_status(errno);
    *output = (XrOsProcessProgress){wait == XR_PROC_WAIT_EXITED, exited.code, exited.signal};
    return XR_OS_IO_OK;
}
XR_FUNC XrOsIoStatus xr_os_io_process_kill(XrOsProcessOwner *owner,int64_t signal,bool *sent) {
    OwnedProcess *state = process_state(owner);
    if (!state || !sent || state->process == XR_PROC_INVALID || state->closing) return XR_OS_IO_BAD_ARGUMENT;
    if (signal <= 0 || signal > INT_MAX) { *sent = false; return XR_OS_IO_OK; }
    const XrProcWaitResult wait = xr_proc_group_poll(state->process, false, NULL);
    if (wait == XR_PROC_WAIT_ERROR) return io_errno_status(errno);
    if (wait == XR_PROC_WAIT_EXITED) *sent = false;
    else if (xr_proc_kill(state->process, (int)signal) == 0) *sent = true;
    else if (errno == EINVAL || errno == ESRCH || errno == EPERM) *sent = false;
    else return io_errno_status(errno);
    return XR_OS_IO_OK;
}
static XrOsIoStatus process_retire(XrOsProcessOwner *owner, int (*retire)(XrProcId *), bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) { *closed = true; return XR_OS_IO_OK; }
    OwnedProcess *state = process_state(owner);
    if (!state) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    if (state->process != XR_PROC_INVALID) {
        const int result = retire(&state->process);
        if (result <= 0) {
            owner->busy = false;
            if (result < 0) return io_errno_status(errno);
            *closed = false;
            return XR_OS_IO_OK;
        }
    }
    process_clear_launch(state);
    const XrOsIoPolicy memory = state->memory;
    owner->state = NULL;
    process_free(&memory, state);
    owner->busy = false;
    *closed = true;
    return XR_OS_IO_OK;
}
XR_FUNC XrOsIoStatus xr_os_io_process_close(XrOsProcessOwner *owner,bool *closed) {
    OwnedProcess *state = process_state(owner);
    if (state && closed) state->closing = true;
    return process_retire(owner, xr_proc_group_close_poll, closed);
}
XR_FUNC XrOsIoStatus xr_os_io_process_release(XrOsProcessOwner *owner,bool *closed) {
    return process_retire(owner, xr_proc_group_release_poll, closed);
}
