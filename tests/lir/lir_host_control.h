/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_host_control.h - A host that watches, refuses or fails the work of one program
 *
 * KEY CONCEPT:
 *   The runtime asks its host whether a request still stands. Each request here
 *   answers from what it sees at that moment, in the runtime or in the directory.
 */
#ifndef LIR_HOST_CONTROL_H
#define LIR_HOST_CONTROL_H
#include "os/os_time.h"
#include "runtime/native/xnative_blocking.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_values.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(XR_OS_WINDOWS)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <sys/stat.h>
#endif

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "host control:%d: %s\n", __LINE__, #expr); \
        exit(2); \
    } \
} while (0)

/* Run the program of a file under the host's control. */
typedef XrXirValueStatus (*HostProgram)(const char *path, const char *stdlib_path,
    const XrtHostExecutionControl *control);

typedef enum HostStatPhase {
    HOST_STAT_START,
    HOST_STAT_SCRATCH,
    HOST_STAT_SCRATCH_RELEASED,
    HOST_STAT_FOUND
} HostStatPhase;

typedef enum HostStatMode {
    HOST_STAT_RUN,
    HOST_STAT_WITHDRAW_FOUND,
    HOST_STAT_FAIL_ALLOCATION,
    HOST_PEER_RETRY
} HostStatMode;

typedef struct FileRequest {
    XrtHostExecutionControl control;
    XrtBillingOwner *billing;
    size_t baseline;
    HostStatPhase phase;
    HostStatMode mode;
    _Atomic(bool) withdrawn;
} FileRequest;

static bool file_request_current(void *context) {
    FileRequest *request = context;
    /* The scheduler's monitor asks too, on a thread that runs no code of the
       execution. The other threads follow the phases of the operation. */
    if (!xrt_value_root_active()) return !atomic_load_explicit(&request->withdrawn, memory_order_relaxed);
    CHECK(xrt_execution_host_control() == &request->control);
    if (request->mode == HOST_PEER_RETRY) return true;
    if (!request->billing) {
        CHECK(xrt_native_values_prepare(xrt_value_root_active(), &request->billing) == XRT_MANAGED_OK);
        CHECK(xrt_billing_owner_retain(request->billing));
        request->baseline = xrt_billing_owner_stats(request->billing).blocks;
        return true;
    }

    /* Both providers release their path scratch before the runtime asks a last
       time, with the metadata at hand and no result made. Observe that
       transition without counting polls. */
    size_t blocks = xrt_billing_owner_stats(request->billing).blocks;
    if (request->phase == HOST_STAT_START && blocks > request->baseline) {
        request->phase = HOST_STAT_SCRATCH;
    } else if (request->phase == HOST_STAT_SCRATCH && blocks == request->baseline) {
        request->phase = HOST_STAT_SCRATCH_RELEASED;
    } else if (request->phase == HOST_STAT_SCRATCH_RELEASED) {
        CHECK(blocks == request->baseline);
        request->phase = HOST_STAT_FOUND;
        /* The query still makes the numbers that it answers with. */
        if (request->mode == HOST_STAT_FAIL_ALLOCATION)
            xrt_billing_owner_fail_after(request->billing, 1);
    }
    if (request->mode != HOST_STAT_WITHDRAW_FOUND || request->phase != HOST_STAT_FOUND) return true;
    atomic_store_explicit(&request->withdrawn, true, memory_order_relaxed);
    return false;
}

/* Intercept only the hosted file observer. The scheduler and the pipe read
 * run normally, and the host withholds the byte until the peer runs. */
static void observe_file_enter(void *context) {
    XrtBlockingCall *call = context;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    FileRequest *request = control && control->current == file_request_current ? control->context : NULL;
    if (!request || request->mode != HOST_PEER_RETRY || strcmp(call->operation, "__fileRead") != 0) {
        xrt_blocking_enter(context);
        return;
    }

    XrtScheduler *s = xrt_execution_tasks();
    CHECK(call->policy == XRT_BLOCKING_PEER && s && s->core && s->requested_workers == 1);
    CHECK(!request->billing && xrt_billing_owner_retain(s->billing));
    request->billing = s->billing;
    xrt_sched_lock(s);
    uint64_t rounds = xrt_sched_monitor_rounds(s);
    xrt_billing_owner_fail_after(s->billing, 0);
    xrt_blocking_enter(context);
    CHECK(call->runner && xrt_sched_threads(s) == 1);
    xrt_sched_unlock(s);

    /* Deny both the initial handoff and subsequent monitor attempts.
     * Restoring the budget does not signal the sleeping monitor. */
    uint64_t start = xr_time_monotonic_ns();
    while (xrt_sched_monitor_rounds(s) - rounds < 3) {
        CHECK(xr_time_monotonic_ns() - start < UINT64_C(60000000000));
        xr_thread_sleep_ms(1);
    }
    CHECK(xrt_sched_threads(s) == 1);
    xrt_billing_owner_fail_after(s->billing, SIZE_MAX);
}

#define xrt_blocking_enter observe_file_enter
#include "runtime/native/xnative_host_file.c"
#undef xrt_blocking_enter

static int run_file_request(int argc, char **argv, HostProgram run_program) {
    CHECK(argc == 4);
    HostStatMode mode = HOST_STAT_RUN;
    if (strcmp(argv[3], "withdraw") == 0) mode = HOST_STAT_WITHDRAW_FOUND;
    else if (strcmp(argv[3], "fail-allocation") == 0) mode = HOST_STAT_FAIL_ALLOCATION;
    else if (strcmp(argv[3], "retry-peer") == 0) mode = HOST_PEER_RETRY;
    else CHECK(strcmp(argv[3], "run") == 0);
    FileRequest request = {.mode = mode};
    request.control = (XrtHostExecutionControl){file_request_current, &request};
    XrXirValueStatus status = run_program(argv[1], argv[2], &request.control);
    CHECK(!xrt_execution_host_control() && !xrt_value_root_active());
    CHECK(request.billing && xrt_billing_owner_stats(request.billing).blocks == 1);
    xrt_billing_owner_drop(request.billing);
    /* Allocation failure must have terminated inside the guest. A withdrawn
     * query is an ordinary refusal, so every other execution completes. */
    CHECK(mode != HOST_STAT_FAIL_ALLOCATION);
    CHECK(status == XR_XIR_VALUE_OK);
    if (mode != HOST_PEER_RETRY) {
        CHECK(request.phase >= HOST_STAT_SCRATCH_RELEASED);
        CHECK(mode == HOST_STAT_RUN || request.phase == HOST_STAT_FOUND);
    }
    return 0;
}

typedef enum CancelMode { KEEP_CURRENT, CANCEL_DESTINATION, CANCEL_BEFORE } CancelMode;

typedef struct PathRequest {
    XrtHostExecutionControl control;
    CancelMode mode;
    bool permissions;
    unsigned commit_poll;
    unsigned polls;
    bool observed_before;
    bool observed_after;
} PathRequest;

static bool leaf_exists(void) {
#if defined(XR_OS_WINDOWS)
    if (GetFileAttributesW(L"leaf") != INVALID_FILE_ATTRIBUTES) return true;
    CHECK(GetLastError() == ERROR_FILE_NOT_FOUND);
#else
    struct stat information;
    if (stat("leaf", &information) == 0) return true;
    CHECK(errno == ENOENT);
#endif
    return false;
}

static bool permissions_changed(void) {
#if defined(XR_OS_WINDOWS)
    DWORD attributes = GetFileAttributesW(L"\x6743\x9650.txt");
    CHECK(attributes != INVALID_FILE_ATTRIBUTES);
    return (attributes & FILE_ATTRIBUTE_READONLY) != 0;
#else
    struct stat information;
    CHECK(stat("\xe6\x9d\x83\xe9\x99\x90.txt", &information) == 0);
    return (information.st_mode & S_IWUSR) == 0;
#endif
}

static unsigned short_path_checks(void) {
    /* Entry, strict input scan, owned copy and the completed span. Windows
     * also checks its converted native locator. */
#if defined(XR_OS_WINDOWS)
    return 5u;
#else
    return 4u;
#endif
}

static bool path_request_current(void *context) {
    PathRequest *request = context;
    CHECK(xrt_execution_host_control() == &request->control);
    ++request->polls;
    if (request->permissions) {
        bool changed = permissions_changed();
        request->observed_before |= !changed;
        request->observed_after |= changed;
        if (request->mode == CANCEL_BEFORE) return request->polls < 2;
        return true;
    }
    bool present = leaf_exists();
    if (request->commit_poll) {
        request->observed_before |= !present;
        request->observed_after |= present;
        if (request->mode == CANCEL_DESTINATION) return request->polls <= short_path_checks();
        if (request->mode == CANCEL_BEFORE) return request->polls < request->commit_poll;
        return true;
    }
    request->observed_before |= present;
    request->observed_after |= !present;
    return request->mode == KEEP_CURRENT;
}

static int run_path_request(int argc, char **argv, HostProgram run_program) {
    CHECK(argc == 5);
    const bool rename_call = strcmp(argv[4], "rename") == 0;
    const bool mkdir_call = strcmp(argv[4], "mkdir") == 0;
    const bool symlink_call = strcmp(argv[4], "symlink") == 0;
    const bool permissions = strcmp(argv[4], "chmod") == 0;
    const bool destination = strcmp(argv[3], "destination") == 0;
    CHECK(strcmp(argv[3], "run") == 0 || strcmp(argv[3], "before") == 0 || (destination && rename_call));
    CHECK(strcmp(argv[4], "remove") == 0 || permissions || symlink_call || mkdir_call || rename_call);
    PathRequest request = {
        .mode = destination ? CANCEL_DESTINATION : strcmp(argv[3], "before") == 0 ? CANCEL_BEFORE :
            KEEP_CURRENT,
        .permissions = permissions,
        /* Windows symlink checks the target type in place of the extra
         * locator check on its source text. */
        .commit_poll = mkdir_call ? short_path_checks() + 1u :
            (rename_call || symlink_call) ? 2u * short_path_checks() + 1u : 0u,
    };
    request.control = (XrtHostExecutionControl){path_request_current, &request};
    /* A refusal is an ordinary result; the program always completes. */
    CHECK(run_program(argv[1], argv[2], &request.control) == XR_XIR_VALUE_OK);
    CHECK(!xrt_execution_host_control() && !xrt_value_root_active());
    CHECK(request.observed_before);
    /* Nothing asks the host again once the change is made: it is reported. */
    CHECK(!request.observed_after);
    if (destination) CHECK(request.polls == short_path_checks() + 1u);
    if (request.commit_poll && request.mode == CANCEL_BEFORE) CHECK(request.polls == request.commit_poll);
    if (request.commit_poll && request.mode == KEEP_CURRENT) CHECK(request.polls == request.commit_poll);
    /* On entry and directly before the change. */
    if (request.permissions) CHECK(request.polls == 2u);
    return 0;
}

/* A request that stands until the program makes the file "withdrawn". */
typedef struct LeftRequest {
    XrtHostExecutionControl control;
    _Atomic(unsigned) polls;
} LeftRequest;

static bool left_request_current(void *context) {
    LeftRequest *request = context;
    CHECK(!xrt_value_root_active() || xrt_execution_host_control() == &request->control);
    atomic_fetch_add_explicit(&request->polls, 1u, memory_order_relaxed);
    FILE *withdrawal = fopen("withdrawn", "rb");
    if (withdrawal) fclose(withdrawal);
    return !withdrawal;
}

static int run_left_request(char **argv, HostProgram run_program) {
    LeftRequest request = {0};
    request.control = (XrtHostExecutionControl){left_request_current, &request};
    XrXirValueStatus status = run_program(argv[1], argv[2], &request.control);
    CHECK(!xrt_execution_host_control() && !xrt_value_root_active());
    CHECK(atomic_load_explicit(&request.polls, memory_order_relaxed) && status == XR_XIR_VALUE_CANCELLED);
    return 1;
}

/* SOURCE STDLIB MODE is a request about a file or one that the host leaves,
 * SOURCE STDLIB MODE OPERATION one that changes a path. */
static int run_host_control(int argc, char **argv, HostProgram program) {
    if (argc == 4 && strcmp(argv[3], "leave") == 0) return run_left_request(argv, program);
    return argc == 4 ? run_file_request(argc, argv, program) : run_path_request(argc, argv, program);
}

#endif // LIR_HOST_CONTROL_H
