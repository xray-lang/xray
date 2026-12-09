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
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

typedef struct OwnedProcess {
    XrOsProcessOwner *anchor;
    XrOsIoPolicy memory;
    XrProcId process;
    char **arguments;
    char *cwd;
    char **environment;
    size_t environment_count, environment_capacity;
    int streams[3];
    bool prepared, closing;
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

static bool process_snapshot_current(void *context, size_t work) {
    (void)work;
    return process_current(context);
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

static XrOsIoStatus process_copy_environment(void *context, const char *entry, size_t length) {
    ProcessBuild *build = context;
    char *copy = NULL;
    XrOsIoStatus status = process_build_allocate(build, length + 1, (void **)&copy);
    if (status != XR_OS_IO_OK) return status;
    memcpy(copy, entry, length + 1);
    status = process_append_environment(build, copy);
    if (status != XR_OS_IO_OK) process_build_free(build, copy);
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
    process_free(&state->memory, state->cwd);
    process_free(&state->memory, state->environment);
    state->arguments = NULL;
    state->cwd = NULL;
    state->environment = NULL;
    state->environment_count = state->environment_capacity = 0;
    state->prepared = false;
}

static XrOsIoStatus process_prepare_text(ProcessBuild *build, const XrOsProcessRequest *request, bool *refused) {
    OwnedProcess *state = build->state;
    XrOsIoPolicy policy = {build, process_build_allocate, process_build_free};
    if (request->argument_count > SIZE_MAX / sizeof(*state->arguments) - 2) return XR_OS_IO_OVERFLOW;
    size_t bytes = (request->argument_count + 2) * sizeof(*state->arguments);
    XrOsIoStatus status = process_build_allocate(build, bytes, (void **)&state->arguments);
    if (status != XR_OS_IO_OK) return status;
    memset(state->arguments, 0, bytes);
    status = metadata_path_owned(&policy, request->program.text, request->program.length,
        process_current, &state->arguments[0]);
    if (status != XR_OS_IO_OK) return status;
    if (!*state->arguments[0]) { *refused = true; return XR_OS_IO_OK; }
    if (!strchr(state->arguments[0], '/')) return XR_OS_IO_UNSUPPORTED;
    for (size_t i = 0; i < request->argument_count; ++i) {
        const XrOsProcessText text = request->arguments[i];
        status = metadata_path_owned(&policy, text.text, text.length, process_current, &state->arguments[i + 1]);
        if (status != XR_OS_IO_OK) return status;
    }
    if (request->cwd) {
        status = metadata_path_owned(&policy, request->cwd->text, request->cwd->length, process_current, &state->cwd);
        if (status != XR_OS_IO_OK) return status;
    }

    XrOsEnvironmentSnapshot snapshot = {0};
    status = xr_os_io_environment_snapshot_open(&policy, &snapshot, build, process_snapshot_current);
    if (status != XR_OS_IO_OK) return status;
    status = process_build_allocate(build, 2 * sizeof(*state->environment), (void **)&state->environment);
    if (status == XR_OS_IO_OK) {
        state->environment_capacity = 2;
        state->environment[0] = NULL;
        status = xr_os_io_environment_snapshot_each(&policy, &snapshot, process_snapshot_current, process_copy_environment);
    }
    (void)xr_os_io_environment_snapshot_close(&snapshot);
    if (status != XR_OS_IO_OK) return status;

    for (size_t i = 0; i < request->environment_count; ++i) {
        const XrOsProcessText key = request->env_keys[i], value = request->env_values[i];
        char *name = NULL, *text = NULL, *entry = NULL;
        status = metadata_path_owned(&policy, key.text, key.length, process_current, &name);
        if (status == XR_OS_IO_OK && (!key.length || strchr(name, '='))) *refused = true;
        if (status == XR_OS_IO_OK && !*refused)
            status = metadata_path_owned(&policy, value.text, value.length, process_current, &text);
        if (status == XR_OS_IO_OK && !*refused) {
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
        if (status != XR_OS_IO_OK || *refused) return status;
    }
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_os_io_process_prepare_shell(const XrOsIoPolicy *memory,
    const XrOsProcessQuery *query,const XrOsProcessRequest *request,
    const XrOsProcessText *command,XrOsProcessOwner *owner,bool *created) {
    (void)memory;(void)query;(void)request;(void)command;(void)owner;(void)created;return XR_OS_IO_UNSUPPORTED;
}
XR_FUNC XrOsIoStatus xr_os_io_process_prepare(const XrOsIoPolicy *memory,
    const XrOsProcessQuery *query,const XrOsProcessRequest *request,XrOsProcessOwner *owner,bool *created) {
    if (!io_policy_valid(memory) || !request || !owner || owner->state || owner->busy || !created ||
        (query && !query->current) || (request->argument_count && !request->arguments) ||
        (request->environment_count && (!request->env_keys || !request->env_values))) return XR_OS_IO_BAD_ARGUMENT;
    if (request->detached) return XR_OS_IO_UNSUPPORTED;
    for (size_t i = 0; i < 3; ++i)
        if (request->redirected[i] && (request->streams[i] < 0 || request->streams[i] > INT_MAX))
            return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    OwnedProcess *state = NULL;
    ProcessBuild build = {NULL, query, *memory};
    XrOsIoStatus status = process_build_allocate(&build, sizeof(*state), (void **)&state);
    if (status == XR_OS_IO_OK) {
        *state = (OwnedProcess){.anchor = owner, .memory = *memory, .process = XR_PROC_INVALID, .streams = {-1,-1,-1}};
        build.state = state;
        owner->state = state;
        bool refused = false;
        status = process_prepare_text(&build, request, &refused);
        for (size_t i = 0; i < 3 && status == XR_OS_IO_OK && !refused; ++i) {
            if (!process_current(&build)) status = XR_OS_IO_CANCELLED;
            else if (request->redirected[i]) {
                int copy;
                do { copy = fcntl((int)request->streams[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1); }
                while (copy < 0 && errno == EINTR);
                if (copy < 0) status = io_errno_status(errno);
                else state->streams[i] = copy;
            }
        }
        if (status == XR_OS_IO_OK && !process_current(&build)) status = XR_OS_IO_CANCELLED;
        if (status == XR_OS_IO_OK) *created = state->prepared = !refused;
    }
    owner->busy = false;
    return status;
}

static XrOsIoStatus process_launch_status(XrOsProcStatus status) {
    switch (status) {
        case XR_PROC_OK: return XR_OS_IO_OK;
        case XR_PROC_INVALID_ARGUMENT: return XR_OS_IO_BAD_ARGUMENT;
        case XR_PROC_UNRESOLVED: return XR_OS_IO_NOT_FOUND;
        case XR_PROC_BUDGET: case XR_PROC_MEMORY_LIMIT: return XR_OS_IO_MEMORY_LIMIT;
        case XR_PROC_OUT_OF_MEMORY: return XR_OS_IO_OUT_OF_MEMORY;
        case XR_PROC_UNSUPPORTED: return XR_OS_IO_UNSUPPORTED;
        case XR_PROC_OVERFLOW: return XR_OS_IO_OVERFLOW;
        case XR_PROC_IO: return XR_OS_IO_IO;
    }
    return XR_OS_IO_IO;
}

XR_FUNC XrOsIoStatus xr_os_io_process_start(XrOsProcessOwner *owner) {
    OwnedProcess *state = process_state(owner);
    if (!state || !state->prepared || state->closing) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    const XrProcSpawnOptions options = {
        .cwd = state->cwd,
        .has_stdin = state->streams[0] >= 0, .stdin_read = state->streams[0],
        .has_stdout = state->streams[1] >= 0, .stdout_write = state->streams[1],
        .has_stderr = state->streams[2] >= 0, .stderr_write = state->streams[2],
        .new_process_group = true
    };
    const XrOsProcStatus status = xr_proc_group_spawn_exact(state->arguments[0], state->arguments,
        state->environment, &options, &state->process);
    process_clear_launch(state);
    owner->busy = false;
    return process_launch_status(status);
}

XR_FUNC XrOsIoStatus xr_os_io_process_poll(XrOsProcessOwner *owner,XrOsProcessProgress *output) {
    OwnedProcess *state = process_state(owner);
    if (!state || !output || state->process == XR_PROC_INVALID || state->closing) return XR_OS_IO_BAD_ARGUMENT;
    int code = 0;
    const XrProcWaitResult wait = xr_proc_try_wait(state->process, &code);
    if (wait == XR_PROC_WAIT_ERROR) return io_errno_status(errno);
    *output = (XrOsProcessProgress){wait == XR_PROC_WAIT_EXITED, code};
    return XR_OS_IO_OK;
}
XR_FUNC XrOsIoStatus xr_os_io_process_kill(XrOsProcessOwner *owner,int64_t signal,bool *sent) {
    OwnedProcess *state = process_state(owner);
    if (!state || !sent || state->process == XR_PROC_INVALID || state->closing) return XR_OS_IO_BAD_ARGUMENT;
    if (signal <= 0 || signal > INT_MAX) { *sent = false; return XR_OS_IO_OK; }
    const XrProcWaitResult wait = xr_proc_try_wait(state->process, NULL);
    if (wait == XR_PROC_WAIT_ERROR) return io_errno_status(errno);
    if (wait == XR_PROC_WAIT_EXITED) *sent = false;
    else if (xr_proc_kill(state->process, (int)signal) == 0) *sent = true;
    else if (errno == EINVAL || errno == ESRCH || errno == EPERM) *sent = false;
    else return io_errno_status(errno);
    return XR_OS_IO_OK;
}
XR_FUNC XrOsIoStatus xr_os_io_process_close(XrOsProcessOwner *owner,bool *closed) {
    if (!owner || owner->busy || !closed) return XR_OS_IO_BAD_ARGUMENT;
    if (!owner->state) { *closed = true; return XR_OS_IO_OK; }
    OwnedProcess *state = process_state(owner);
    if (!state) return XR_OS_IO_BAD_ARGUMENT;
    owner->busy = true;
    state->closing = true;
    if (state->process != XR_PROC_INVALID) {
        const int result = xr_proc_group_close_poll(&state->process);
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
