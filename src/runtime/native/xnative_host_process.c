/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_process.c - Process groups published only to their owning Root
 */
#include "xnative_host_process.h"
#include "xnative_array_backing.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_values.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include <string.h>

struct XrtHostProcess {
    XrtHostProcess *next;
    XrOsProcessOwner child;
    XrtHostPipeStdio staged_stdio;
    int64_t token;
    bool busy, swept;
};

static XrtValueRoot *process_root(uint32_t source) {
    return xrt_value_root_active() ? xrt_execution_resource_root(source) : NULL;
}

typedef struct XrtProcessClaim {
    XrtHostProcess *entry;
    bool busy; /* another thread holds this child for one host call */
} XrtProcessClaim;

static XrtProcessClaim process_try_claim(XrtHostProcesses *list, int64_t token) {
    XrtProcessClaim claim = {0};
    if (!list || token <= 0) return claim;
    xr_lock_acquire(&list->lock);
    XrtHostProcess *entry = list->first;
    while (entry && entry->token != token) entry = entry->next;
    claim.busy = entry && entry->busy;
    if (entry && !claim.busy) {
        entry->busy = true;
        claim.entry = entry;
    }
    xr_lock_release(&list->lock);
    return claim;
}

/* The holder makes one nonblocking host call, so waiting for it is short. */
static XrtHostProcess *process_claim(XrtHostProcesses *list, int64_t token) {
    for (;;) {
        const XrtProcessClaim claim = process_try_claim(list, token);
        if (!claim.busy) return claim.entry;
        xr_thread_yield();
    }
}

static void process_release(XrtHostProcesses *list, XrtHostProcess *entry, int64_t token) {
    xr_lock_acquire(&list->lock);
    entry->token = token;
    entry->busy = false;
    xr_lock_release(&list->lock);
}

static void process_dispose(XrtHostProcesses *list, XrtHostProcess *entry, const XrOsIoPolicy *policy) {
    XR_CHECK(entry->busy && !entry->child.state, "only the claimed, closed process can leave its Root");
    xr_lock_acquire(&list->lock);
    XrtHostProcess **link = &list->first;
    while (*link != entry) {
        XR_CHECK(*link, "a busy process remains registered in its Root");
        link = &(*link)->next;
    }
    *link = entry->next;
    xr_lock_release(&list->lock);
    xrt_billing_finalizer_unregister(policy->context);
    policy->free(policy->context, entry);
}

typedef XrOsIoStatus (*XrtHostProcessRetirement)(XrOsProcessOwner *, bool *);
static XrOsIoStatus process_retire(XrtHostProcess *entry, XrtHostProcessRetirement retire, bool *closed) {
    const XrOsIoStatus stdio_status = xrt_host_pipe_stdio_close(&entry->staged_stdio);
    const XrOsIoStatus child_status = retire(&entry->child, closed);
    if (stdio_status != XR_OS_IO_OK) return stdio_status;
    return child_status;
}

static XrOsIoStatus process_billing_status(XrtManagedStatus status) {
    switch (status) {
    case XRT_MANAGED_LIMIT: return XR_OS_IO_MEMORY_LIMIT;
    case XRT_MANAGED_OOM: return XR_OS_IO_OUT_OF_MEMORY;
    case XRT_MANAGED_OVERFLOW: return XR_OS_IO_OVERFLOW;
    default: return XR_OS_IO_BAD_ARGUMENT;
    }
}

static XrOsIoStatus process_prepare(XrtHostProcess *entry, const XrtHostProcessRequest *request,
    const XrOsIoPolicy *policy, const XrtHostExecutionControl *control, uint32_t source,
    XrOsProcessRefusal *refusal) {
    bool attached = false;
    XrOsIoStatus status = xrt_host_pipe_stdio_copy(&request->stdio, &entry->staged_stdio,
        &attached, source);
    if (status == XR_OS_IO_OK && !attached) *refusal = XR_OS_PROCESS_BAD_STDIO;
    if (status == XR_OS_IO_OK && attached) {
        XrOsProcessRequest launch = request->launch;
        for (size_t stream = 0; stream < 3; ++stream) {
            launch.streams[stream] = entry->staged_stdio.streams[stream].handle;
            launch.redirected[stream] = request->stdio.redirected[stream];
        }
        const XrOsProcessQuery query = control ? (XrOsProcessQuery){control->context, control->current} :
            (XrOsProcessQuery){0};
        status = request->shell
            ? xr_os_io_process_prepare_shell(policy, control ? &query : NULL, &launch, request->shell, &entry->child, refusal)
            : xr_os_io_process_prepare(policy, control ? &query : NULL, &launch, &entry->child, refusal);
    }
    XrOsIoStatus retired = xrt_host_pipe_stdio_close(&entry->staged_stdio);
    return status == XR_OS_IO_OK ? retired : status;
}

/* An abandoned child whose end the host had not confirmed keeps no token.
 * Each launch finishes the ones that have ended since, so a program that
 * abandons children in a loop does not collect them until its exit. */
static void process_sweep(XrtHostProcesses *list, const XrOsIoPolicy *policy) {
    for (;;) {
        xr_lock_acquire(&list->lock);
        XrtHostProcess *entry = list->first;
        while (entry && (entry->token || entry->busy || entry->swept)) entry = entry->next;
        if (entry) entry->busy = entry->swept = true;
        xr_lock_release(&list->lock);
        if (!entry) break;
        bool closed = false;
        const XrOsIoStatus status = process_retire(entry, xr_os_io_process_close, &closed);
        if (status == XR_OS_IO_OK && closed) process_dispose(list, entry, policy);
        else process_release(list, entry, 0);
    }
    xr_lock_acquire(&list->lock);
    for (XrtHostProcess *entry = list->first; entry; entry = entry->next) entry->swept = false;
    xr_lock_release(&list->lock);
}

XR_FUNC XrtHostProcessStart xrt_host_process_spawn(const XrtHostProcessRequest *request, uint32_t source) {
    XrtValueRoot *root = process_root(source);
    if (!root || root->implicit || !request) return (XrtHostProcessStart){.status=XR_OS_IO_BAD_ARGUMENT};
    for (size_t stream = 0; stream < 3; ++stream)
        if (request->launch.redirected[stream] || request->launch.streams[stream])
            return (XrtHostProcessStart){.status=XR_OS_IO_BAD_ARGUMENT};
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context)) return (XrtHostProcessStart){.status=XR_OS_IO_CANCELLED};

    XrtBillingOwner *billing = NULL;
    const XrtManagedStatus prepared = xrt_native_values_prepare(root, &billing);
    if (prepared != XRT_MANAGED_OK) return (XrtHostProcessStart){.status=process_billing_status(prepared)};
    XrtHostProcesses *list = xrt_native_values_processes(root, NULL);
    XR_CHECK(list, "a prepared explicit Root has a process list");

    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    process_sweep(list, &policy);
    void *storage = NULL;
    XrOsIoStatus status = policy.alloc(policy.context, sizeof(XrtHostProcess), &storage);
    if (status != XR_OS_IO_OK) return (XrtHostProcessStart){.status=status};
    XrtHostProcess *entry = storage;
    *entry = (XrtHostProcess){.busy=true};
    xrt_billing_finalizer_register(billing);
    xr_lock_acquire(&list->lock);
    entry->next = list->first;
    list->first = entry;
    xr_lock_release(&list->lock);

    XrOsProcessRefusal refusal = XR_OS_PROCESS_ACCEPTED;
    status = process_prepare(entry, request, &policy, control, source, &refusal);
    if (status == XR_OS_IO_OK && control && !control->current(control->context)) status = XR_OS_IO_CANCELLED;
    if (status == XR_OS_IO_OK && !refusal) status = xr_os_io_process_start(&entry->child, &refusal);
    const int64_t token = status == XR_OS_IO_OK && !refusal ? xr_os_io_process_pid(&entry->child) : 0;
    if (token && !request->launch.detached) {
        process_release(list, entry, token);
        return (XrtHostProcessStart){.token=token};
    }
    if (status == XR_OS_IO_OK && !token && !refusal) refusal = XR_OS_PROCESS_REFUSED;

    /* A refused launch or a detached child leaves nothing to own. */
    bool closed = false;
    const XrOsIoStatus retired = process_retire(entry, xr_os_io_process_close, &closed);
    if (retired == XR_OS_IO_OK && closed) process_dispose(list, entry, &policy);
    else process_release(list, entry, 0);
    return (XrtHostProcessStart){.status=status == XR_OS_IO_OK ? retired : status, .token=token, .refusal=refusal};
}

static int64_t process_publish(XrtHostProcessStart result, uint32_t source) {
    if (result.status == XR_OS_IO_CANCELLED) {
        (void)xrt_fail_cancel(xrt_exec_current(), source);
        return 0;
    }
    if (result.status != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(result.status), source);
    return result.refusal ? -(int64_t)result.refusal : result.token;
}

static XrOsProcessText process_text_view(const XrtManagedHeader *owner) {
    const XrtStringBacking *text = (const XrtStringBacking *)owner;
    return (XrOsProcessText){text->bytes, text->length};
}

static XrOsIoStatus process_text_rows(const XrtArrayBacking *array, XrOsProcessText *rows,
    const XrtHostExecutionControl *control) {
    for (size_t i = 0; i < array->length; ++i) {
        if ((i & 63u) == 0 && control && !control->current(control->context)) return XR_OS_IO_CANCELLED;
        const XrtStringBacking *value = NULL;
        if (xrt_array_backing_string_at(array, i, &value) != XRT_MANAGED_OK || !value)
            return XR_OS_IO_BAD_ARGUMENT;
        rows[i] = process_text_view((const XrtManagedHeader *)value);
    }
    return XR_OS_IO_OK;
}

static XrtHostProcessStart process_spawn_arguments(const XrtNativeProcessArguments *input, uint32_t source) {
    const XrtArrayBacking *arguments = (const XrtArrayBacking *)input->arguments;
    const XrtArrayBacking *keys = (const XrtArrayBacking *)input->environment_keys;
    const XrtArrayBacking *values = (const XrtArrayBacking *)input->environment_values;
    const XrOsProcessText cwd = input->cwd ? process_text_view(input->cwd) : (XrOsProcessText){0};
    const XrOsProcessText program = process_text_view(input->program);
    const bool shell = input->mode == XRT_PROCESS_SHELL;
    XrtHostProcessRequest request = {.shell=shell ? &program : NULL,
        .launch={.program=shell ? (XrOsProcessText){0} : program,
        .argument_count=arguments->length, .cwd=input->cwd ? &cwd : NULL,
        .environment_count=keys ? keys->length : 0, .detached=input->mode == XRT_PROCESS_DETACHED}};
    if (shell && arguments->length) return (XrtHostProcessStart){.status=XR_OS_IO_BAD_ARGUMENT};
    if (!shell && !program.length) return (XrtHostProcessStart){.refusal=XR_OS_PROCESS_NOT_FOUND};
    if (keys && keys->length != values->length) return (XrtHostProcessStart){.refusal=XR_OS_PROCESS_BAD_TEXT};
    for (size_t stream = 0; stream < 3; ++stream) {
        request.stdio.tokens[stream] = input->tokens[stream];
        request.stdio.redirected[stream] = input->redirected[stream];
    }
    const size_t capacity = SIZE_MAX / sizeof(XrOsProcessText);
    if (arguments->length > capacity || request.launch.environment_count > (capacity - arguments->length) / 2)
        return (XrtHostProcessStart){.status=XR_OS_IO_OVERFLOW};
    const size_t total = arguments->length + 2 * request.launch.environment_count;
    if (!total) return xrt_host_process_spawn(&request, source);

    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context)) return (XrtHostProcessStart){.status=XR_OS_IO_CANCELLED};
    XrtValueRoot *root = process_root(source);
    if (!root || root->implicit) return (XrtHostProcessStart){.status=XR_OS_IO_BAD_ARGUMENT};
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus managed = xrt_native_values_prepare(root, &billing);
    if (managed != XRT_MANAGED_OK) return (XrtHostProcessStart){.status=process_billing_status(managed)};
    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *storage = NULL;
    XrOsIoStatus status = policy.alloc(policy.context, total * sizeof(XrOsProcessText), &storage);
    if (status != XR_OS_IO_OK) return (XrtHostProcessStart){.status=status};
    XrOsProcessText *argv = storage;
    XrOsProcessText *environment_keys = argv + arguments->length;
    XrOsProcessText *environment_values = environment_keys + request.launch.environment_count;
    status = process_text_rows(arguments, argv, control);
    if (status == XR_OS_IO_OK && keys) status = process_text_rows(keys, environment_keys, control);
    if (status == XR_OS_IO_OK && values) status = process_text_rows(values, environment_values, control);
    request.launch.arguments = argv;
    request.launch.env_keys = environment_keys;
    request.launch.env_values = environment_values;
    const XrtHostProcessStart result = status == XR_OS_IO_OK ? xrt_host_process_spawn(&request, source) :
        (XrtHostProcessStart){.status=status};
    policy.free(policy.context, storage);
    return result;
}

XRAY_API int64_t xrt_native_process_spawn(const XrtNativeProcessArguments *input, uint32_t source) {
    XRT_PROVEN(input && xrt_backing_string_matches(input->program) &&
        xrt_backing_array_matches(input->arguments, XRT_BACKING_ARRAY_STRING) &&
        (!input->cwd || xrt_backing_string_matches(input->cwd)) &&
        (!input->environment_keys || xrt_backing_array_matches(input->environment_keys, XRT_BACKING_ARRAY_STRING)) &&
        (!input->environment_values || xrt_backing_array_matches(input->environment_values, XRT_BACKING_ARRAY_STRING)),
        "a process launch uses String paths and arrays of String");
    /* The optional arguments can be absent independently at run time. */
    if (!!input->environment_keys != !!input->environment_values ||
        input->mode < XRT_PROCESS_PROGRAM || input->mode > XRT_PROCESS_SHELL)
        xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
    return process_publish(process_spawn_arguments(input, source), source);
}

static XrOsIoStatus process_poll_claimed(XrtHostProcesses *list, XrtHostProcess *entry, int64_t token,
    XrOsProcessProgress *output) {
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    XrOsProcessProgress observed = {0};
    XrOsIoStatus status = XR_OS_IO_CANCELLED;
    if (!control || control->current(control->context)) {
        status = xr_os_io_process_poll(&entry->child, &observed);
        if (status == XR_OS_IO_OK && control && !control->current(control->context)) status = XR_OS_IO_CANCELLED;
    }
    process_release(list, entry, token);
    if (status == XR_OS_IO_OK) *output = observed;
    return status;
}

XR_FUNC XrOsIoStatus xrt_host_process_poll(int64_t token, XrOsProcessProgress *output, uint32_t source) {
    XrtHostProcesses *list = xrt_native_values_processes(process_root(source), NULL);
    XrtHostProcess *entry = output ? process_claim(list, token) : NULL;
    return entry ? process_poll_claimed(list, entry, token, output) : XR_OS_IO_BAD_ARGUMENT;
}

static XrOsIoStatus process_leave(int64_t token, XrtHostProcessRetirement retire, bool *closed, uint32_t source) {
    XrtBillingOwner *billing = NULL;
    XrtHostProcesses *list = xrt_native_values_processes(process_root(source), &billing);
    XrtHostProcess *entry = closed ? process_claim(list, token) : NULL;
    if (!entry) return XR_OS_IO_BAD_ARGUMENT;
    bool disposed = false;
    const XrOsIoStatus status = process_retire(entry, retire, &disposed);
    if (status == XR_OS_IO_OK && disposed) {
        const XrOsIoPolicy policy = xrt_host_io_policy(billing);
        process_dispose(list, entry, &policy);
    } else process_release(list, entry, token);
    if (status == XR_OS_IO_OK) *closed = disposed;
    return status;
}

/* Keeps a child that could not be retired for a later sweep, out of reach of
 * its token. */
static void process_orphan(int64_t token, uint32_t source) {
    XrtHostProcesses *list = xrt_native_values_processes(process_root(source), NULL);
    XrtHostProcess *entry = process_claim(list, token);
    if (entry) process_release(list, entry, 0);
}

/* The exit code and the signal of an observed exit in one integer: the signal
 * in the upper half and the unsigned 32-bit code in the lower one. The host no
 * longer knowing how a child ended is -1. */
static int64_t process_outcome(const XrOsProcessProgress *progress) {
    return (int64_t)((uint64_t)(uint32_t)progress->signal << 32 | (uint32_t)progress->code);
}

XRAY_API bool xrt_native_process_poll(int64_t token, int64_t *outcome, uint32_t source) {
    XR_CHECK(outcome, "a verified process poll supplies its nullable payload");
    XrtHostProcesses *list = xrt_native_values_processes(process_root(source), NULL);
    XrOsProcessProgress progress = {0};
    XrOsIoStatus status = XR_OS_IO_OK;
    const XrtProcessClaim claim = process_try_claim(list, token);
    if (claim.busy) return false;
    if (!claim.entry) {
        *outcome = -1;
        return true;
    }
    status = process_poll_claimed(list, claim.entry, token, &progress);
    if (status == XR_OS_IO_CANCELLED) {
        (void)xrt_fail_cancel(xrt_exec_current(), source);
        return false;
    }
    if (status == XR_OS_IO_OK && !progress.exited) return false;
    *outcome = status == XR_OS_IO_OK ? process_outcome(&progress) : -1;
    /* An observed exit ends the ownership, so finished children cost nothing
     * and do not accumulate. */
    bool released = false;
    if (status == XR_OS_IO_OK) (void)process_leave(token, xr_os_io_process_release, &released, source);
    if (!released) process_orphan(token, source);
    return true;
}

XRAY_API bool xrt_native_process_signal(int64_t token, int64_t signal, uint32_t source) {
    bool sent = false;
    const XrOsIoStatus status = xrt_host_process_kill(token, signal, &sent, source);
    if (status == XR_OS_IO_CANCELLED) (void)xrt_fail_cancel(xrt_exec_current(), source);
    return status == XR_OS_IO_OK && sent;
}

XRAY_API bool xrt_native_process_abandon(int64_t token, uint32_t source) {
    bool closed = false;
    if (token <= 0) return false;
    const XrOsIoStatus status = process_leave(token, xr_os_io_process_close, &closed, source);
    if (!closed) process_orphan(token, source);
    return status == XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xrt_host_process_kill(int64_t token, int64_t signal, bool *sent, uint32_t source) {
    XrtHostProcesses *list = xrt_native_values_processes(process_root(source), NULL);
    XrtHostProcess *entry = sent ? process_claim(list, token) : NULL;
    if (!entry) return XR_OS_IO_BAD_ARGUMENT;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    XrOsIoStatus status = XR_OS_IO_CANCELLED;
    if (!control || control->current(control->context)) status = xr_os_io_process_kill(&entry->child, signal, sent);
    process_release(list, entry, token);
    return status;
}

XR_FUNC XrOsIoStatus xrt_host_process_close(int64_t token, bool *closed, uint32_t source) {
    return process_leave(token, xr_os_io_process_close, closed, source);
}

XR_FUNC XrOsIoStatus xrt_host_processes_drain(XrtHostProcesses *list, XrtBillingOwner *billing) {
    if (!list->first) return XR_OS_IO_OK;
    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const uint64_t started = xr_time_monotonic_ns();
    /* The last Root owner can wait for kernel retirement, independent of
     * scheduler cancellation. A bounded wait retains exact handles on error. */
    while (list->first) {
        XrOsIoStatus status = XR_OS_IO_OK;
        for (XrtHostProcess *entry = list->first, *next; entry; entry = next) {
            next = entry->next;
            XR_CHECK(!entry->busy, "all callers have left before Root process retirement");
            entry->busy = true;
            bool closed = false;
            XrOsIoStatus result = process_retire(entry, xr_os_io_process_close, &closed);
            if (status == XR_OS_IO_OK) status = result;
            if (result == XR_OS_IO_OK && closed) process_dispose(list, entry, &policy);
            else process_release(list, entry, entry->token);
        }
        if (status != XR_OS_IO_OK || !list->first) return status;
        const uint64_t now = xr_time_monotonic_ns();
        if (!started || now < started) return XR_OS_IO_CLOCK_FAILURE;
        if (now - started >= UINT64_C(2000000000)) return XR_OS_IO_DEADLINE;
        xr_time_sleep_ms(1);
    }
    return XR_OS_IO_OK;
}
