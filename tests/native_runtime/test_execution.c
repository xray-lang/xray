/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_execution.c - Real fatal leaves and nested synchronous bindings
 *
 * KEY CONCEPT:
 *   Controlled host callbacks test the common boundary, independently of VM
 *   dispatch. No standalone global is supplied to satisfy this executable.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "runtime/native/xnative_execution.h"
#include "proven_rejection.h"
#include "slot_support.h"
#include "runtime/native/xnative_array_backing.h"
#include "runtime/native/xnative_host_environment.h"
#include "runtime/native/xnative_host_file.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_managed.h"
#include "runtime/native/xnative_host_io.h"
#include "runtime/native/xnative_host_links.h"
#include "runtime/native/xnative_host_pipe.h"
#include "runtime/native/xnative_host_stat.h"
#include "runtime/native/xnative_host_temp.h"
#include "runtime/native/xnative_managed_root.h"
#include "runtime/native/xnative_values.h"
#include "runtime/native/xnative_string_backing_ops.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_blocking.h"
#include "base/xmalloc.h"
#include "os/os_proc.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "xray_native_values.h"
#include "xray_native_array.h"
#include "xray_native_channel.h"
#include "xray_native_runtime.h"
#include "xray_native_place.h"
#include "xray_native_state.h"
#include "xray_native_map.h"
#include "xray_native_pipe.h"
#include "xray_native_task.h"
#include "base/xmalloc.h"
#include "shared/xnative_declaration.h"
#include "shared/xerror_codes.h"
#include "shared/xr_atomic_order.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdalign.h>
#include <string.h>
#if defined(XR_OS_WINDOWS)
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "../vm/vm_death.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(2); } } while (0)
#define VALUE_AT(status, file) VM_VALUE_FAILURE(status, file ":7:9-8:11")
#define GUARD_FAILURE(status) VALUE_AT(status, "guarded-unit-allocation.xr")
#if defined(XR_OS_WINDOWS)
#define BAD_OUTPUT " [win32=6]\n"
#else
#define BAD_OUTPUT " [errno=9]\n"
#endif
#define OUTPUT_AT(file) "xray: output write failed at " file ":7:9-8:11" BAD_OUTPUT
#define EXPECT_OUTPUT(action, file) do { \
    static unsigned iteration_; \
    const char *diagnostic_ = OUTPUT_AT(file); \
    if (vm_death_enter_report(__func__, __LINE__, ++iteration_, "-", diagnostic_, strlen(diagnostic_), 74, "")) { \
        disable_output(); (void)(action); exit(2); \
    } \
} while (0)
typedef struct Context {
    XrtLocationOwner *owner;
    XrtExecutionFailure failure;
    unsigned visits, after;
    uint32_t panic_code, source_id;
    bool fail_inner;
    XrtExecutionStatus inner_status;
    struct Context *inner;
} Context;

static XrtManagedRoot *test_root(void) {
    XrtManagedRoot *root = xrt_native_managed_root(1);
    CHECK(root);
    return root;
}

static bool slot_text(XrtManagedFrame *frame, size_t slot, const char *bytes, size_t length) {
    XrtManagedHeader *made = xrt_native_string_create(bytes, length, 1);
    CHECK(made);
    slot_keep(frame, slot, made);
    return true;
}

static void normal_root(void *data) { ++((Context *)data)->visits; }
static void process_exit_root(void *data) {
    ++((Context *)data)->visits;
    XrtExec *exec = xrt_exec_current();
    xrt_fatal_process_exit(exec, 17);
}
static void output_root(void *data) {
    Context *context = data;
    ++context->visits;
    XrtPrintPiece piece = {"17", 2};
    xrt_print_line(&piece, 1, 1);
    ++context->after;
}
static void panic_root(void *data) {
    Context *context = data;
    ++context->visits;
    xrt_fatal_typed(xrt_exec_current(), context->panic_code, context->source_id);
}
static void string_root(void *data) {
    Context *context = data;
    ++context->visits;
    XrtPrintPiece piece = {"embedded\0text", 13};
    xrt_print_line(&piece, 1, 1);
    ++context->after;
}
static void nested_root(void *data) {
    Context *context = data;
    context->inner_status = xrt_run_embedded(context->inner->owner, &context->inner->failure,
        context->inner->panic_code ? panic_root : context->fail_inner ? output_root : normal_root,
        context->inner);
    if (context->panic_code) panic_root(context);
    else output_root(context);
}

static XrtLocationOwner *locations(const char *path) {
    XrtSourceLocation location = {path, strlen(path), 7, 9, 8, 11};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(&location, 1, &owner) == XRT_LOCATION_OK);
    return owner;
}

static void disable_output(void) {
#if defined(XR_OS_WINDOWS)
    CHECK(SetStdHandle(STD_OUTPUT_HANDLE, INVALID_HANDLE_VALUE));
#else
    CHECK(close(STDOUT_FILENO) == 0);
#endif
}

typedef struct ManagedCall {
    XrtValueRoot *owner;
    XrtLocationOwner *locations;
    XrtManagedRoot *outer;
    XrtManagedHeader *escaped;
    unsigned mode, after;
} ManagedCall;
static bool managed_ok(XrtManagedStatus status) {
    if (status == XRT_MANAGED_OK) return true;
    XrtExec *exec = xrt_exec_current();
    CHECK(exec);
    xrt_fatal_managed(exec, status, 1);
}

typedef struct FrameBoundaryCall {
    XrtManagedOps *array_ops;
    bool fail;
    unsigned entered;
} FrameBoundaryCall;

static void boundary_child(void *data) {
    FrameBoundaryCall *call = data;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *child = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &child))) return;
    ++call->entered;
    if (call->fail) {
        XrtManagedHeader *pending = NULL, *message = NULL;
        const XrtBackingTypes *backings = NULL;
        if (!managed_ok(xrt_native_values_backings(xrt_value_root_active(), &backings))) return;
        CHECK(backings->arrays[XRT_BACKING_ARRAY_U8] == call->array_ops);
        if (!managed_ok(xrt_array_backing_u8_create(backings, NULL, 0, 0, &pending))) return;
        CHECK(pending);
        if (!managed_ok(xrt_managed_slot_adopt(child, 0, &pending))) return;
        XrtManagedFrame *grandchild = NULL;
        if (!managed_ok(xrt_managed_frame_enter(root, 2, &grandchild))) return;
        if (!slot_text(grandchild, 0, "private child value", 19)) return;
        if (!slot_text(grandchild, 1, "original callback panic", 23)) return;
        if (!managed_ok(xrt_managed_slot_take(grandchild, 1, &message))) return;
        if (vm_death_name && !strcmp(vm_death_name, "boundary_root"))
            xrt_fatal_message_take(xrt_exec_current(), &message, 445, 1);
        xrt_managed_drop(message);
        (void)xrt_fail_cancel(xrt_exec_current(), 1);
        return;
    }
    if (!managed_ok(xrt_managed_frame_leave(root, child))) return;
}

static void boundary_root(void *data) {
    XrtBillingOwner *billing = data;
    XrtValueRoot *values = xrt_value_root_active();
    const XrtBackingTypes *backings = NULL;
    if (!managed_ok(xrt_native_values_backings(values, &backings))) return;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *outer = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &outer))) return;
    if (!slot_text(outer, 0, "caller value", 12)) return;
    XrtManagedHeader *original = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(outer, 0, &original))) return;
    CHECK(original);
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    FrameBoundaryCall call = {.array_ops=backings->arrays[XRT_BACKING_ARRAY_U8], .fail=true};
    XrtExecutionFailure failure = {0};
    VM_FATAL(xrt_execution_task_guard(boundary_child, &call, &failure),
        "[Uncaught Panic] E0445: original callback panic\n    at callback-boundary.xr:7:9\n");
    xrt_billing_owner_fail_after(billing, 0);
    VM_FATAL(xrt_execution_task_guard(boundary_child, &call, &failure), VALUE_AT(3, "callback-boundary.xr"));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtExecutionFrameBoundary boundary = xrt_execution_frame_boundary(values);
    bool completed = xrt_execution_task_guard(boundary_child, &call, &failure);
    xrt_execution_finish_frames(boundary, completed);
    CHECK(!completed && call.entered == 1 && xrt_managed_frame_boundary(root) == outer);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.blocks == before.blocks && after.bytes == before.bytes);


    call.fail = false;
    completed = xrt_execution_task_guard(boundary_child, &call, &failure);
    xrt_execution_finish_frames(boundary, completed);
    CHECK(completed && call.entered == 2 && xrt_managed_frame_boundary(root) == outer);
    XrtManagedHeader *owner = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(outer, 0, &owner))) return;
    CHECK(owner == original);
    after = xrt_billing_owner_stats(billing);
    CHECK(after.blocks == before.blocks && after.bytes == before.bytes);
    if (!managed_ok(xrt_managed_frame_leave(root, outer))) return;
}

static void frame_boundary_guard(void) {
    XrtLocationOwner *map = locations("callback-boundary.xr");
    XrtValueRoot owner = {0};
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(&owner, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(map, &failure, boundary_root, billing, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(map);
}

typedef struct NativeUnitGuardProbe {
    XrtNativeClassField release;
    unsigned completed;
} NativeUnitGuardProbe;

static void native_unit_guard_child(uintptr_t environment) {
    NativeUnitGuardProbe *probe = (NativeUnitGuardProbe *)environment;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &frame))) return;
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
    ++probe->completed;
}

static void native_unit_guard_call(void *data) {
    NativeUnitGuardProbe *probe = data;
    xrt_native_guarded_unit_call(native_unit_guard_child, (uintptr_t)probe, &probe->release, 0, 1);
}

typedef enum GuardedStepMode {
    GUARDED_READY, GUARDED_FIRST_PANIC, GUARDED_RESUME_PANIC,
    GUARDED_CANCEL, GUARDED_ABANDON, GUARDED_OWNER_RETIRED
} GuardedStepMode;

typedef struct GuardedStepProbe {
    XrtNativeClassField release;
    XrtManagedHeader *held;
    GuardedStepMode mode;
    unsigned starts, resumes, drops;
    XrtTaskStep pending;
} GuardedStepProbe;

typedef struct GuardedStepFrame {
    GuardedStepProbe *probe;
    XrtTaskHandle dependency;
    XrtSleepWait sleep;
} GuardedStepFrame;

static void guarded_step_leaf_drop(void *data) {
    GuardedStepFrame *frame = data;
    CHECK(xrt_native_atomic_bool_load(frame->probe->held, XR_ORDER_ACQUIRE, 1));
    if (frame->dependency) xrt_native_task_release(frame->dependency, 1);
    xrt_native_sleep_drop(&frame->sleep);
    ++frame->probe->drops;
    xrt_native_task_frame_free(frame);
}

static XrtTaskStep guarded_step_leaf_resume(void *data, XrtTaskResult result) {
    GuardedStepFrame *frame = data;
    GuardedStepProbe *probe = frame->probe;
    CHECK(xrt_native_atomic_bool_load(probe->held, XR_ORDER_ACQUIRE, 1));
    ++probe->resumes;
    if (xrt_native_task_result_status(result, 1)) return (XrtTaskStep){.failed=true};
    if (probe->resumes == 1)
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD, .resume=guarded_step_leaf_resume,
            .frame=frame, .drop_frame=guarded_step_leaf_drop, .wait_source=1};
    if (probe->mode == GUARDED_RESUME_PANIC) {
        XrtManagedFrame *managed = NULL;
        XrtManagedRoot *active = test_root();
        if (!active) return (XrtTaskStep){.failed=true};
        if (!managed_ok(xrt_managed_frame_enter(active, 1, &managed))) return (XrtTaskStep){.failed=true};
        slot_keep(managed, 0, xrt_native_atomic_bool_new(true, 1));
        xrt_fatal_typed(xrt_exec_current(), 421, 1);
    }
    return (XrtTaskStep){.result.kind=XRT_TASK_VALUE};
}

static XrtTaskResult guarded_step_cancelled_worker(const int64_t *unused, uint32_t count) {
    (void)unused;
    CHECK(!count);
    CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    return (XrtTaskResult){0};
}

static XrtTaskStep guarded_step_leaf_start(void *data) {
    GuardedStepProbe *probe = data;
    ++probe->starts;
    CHECK(xrt_native_atomic_bool_load(probe->held, XR_ORDER_ACQUIRE, 1));
    if (probe->mode == GUARDED_FIRST_PANIC) {
        xrt_fatal_typed(xrt_exec_current(), 420, 1);
    }
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(GuardedStepFrame), &storage) == XRT_MANAGED_OK);
    GuardedStepFrame *frame = storage;
    frame->probe = probe;
    XrtTaskHandle wait = XRT_TASK_YIELD;
    if (probe->mode == GUARDED_CANCEL) {
        frame->dependency = xrt_native_task_spawn_status(guarded_step_cancelled_worker, NULL, 0, 1, NULL, 0);
        CHECK(frame->dependency && xrt_exec_current()->status == XRT_STATUS_OK);
        xrt_native_task_cancel(frame->dependency, 1);
        wait = frame->dependency;
    } else if (probe->mode == GUARDED_ABANDON || probe->mode == GUARDED_OWNER_RETIRED) {
        xrt_native_sleep_begin(3600000, &frame->sleep, 1);
        wait = frame->sleep.ready;
    }
    return (XrtTaskStep){.wait_for=wait, .resume=guarded_step_leaf_resume,
        .frame=frame, .drop_frame=guarded_step_leaf_drop, .wait_source=1};
}

static void guarded_step_call(void *data) {
    GuardedStepProbe *probe = data;
    probe->pending = xrt_native_guarded_unit_step(guarded_step_leaf_start, probe, &probe->release, 0, 1);
}

static void guarded_step_drive(void *data) {
    GuardedStepProbe *probe = data;
    (void)xrt_native_task_drive_step(probe->pending, 1);
}

typedef struct GuardedCallerProbe {
    GuardedStepProbe child;
    unsigned returns, drops;
    void *saved;
} GuardedCallerProbe;

typedef struct GuardedCallerFrame {
    XrtTaskCaller caller;
    GuardedCallerProbe *probe;
} GuardedCallerFrame;

static void guarded_caller_drop(void *data) {
    GuardedCallerFrame *frame = data;
    ++frame->probe->drops;
    xrt_native_task_frame_free(frame);
}

static XrtTaskStep guarded_caller_return(void *data, XrtTaskResult result) {
    GuardedCallerFrame *frame = data;
    GuardedCallerProbe *probe = frame->probe;
    CHECK(probe->child.drops == 1);
    CHECK(xrt_native_atomic_bool_load(probe->child.held, XR_ORDER_ACQUIRE, 1) ==
        (result.kind == XRT_TASK_VALUE));
    ++probe->returns;
    if (xrt_native_task_result_status(result, 1)) return (XrtTaskStep){.failed=true};
    const XrtNativeClassField *release = &probe->child.release;
    xrt_native_cleanup_class_bool_clear(release->instance, release->image, release->type, 0, release->field, 1);
    uint64_t previous = 0;
    CHECK(xrt_native_atomic_compare_exchange(probe->child.held, XRT_VALUE_ATOMIC_BOOL, &previous, 1,
        XR_ORDER_ACQUIRE_RELEASE, 1));
    return (XrtTaskStep){.result.kind=XRT_TASK_VALUE};
}

static void guarded_caller_start(void *data) {
    GuardedCallerProbe *probe = data;
    probe->child.pending = xrt_native_guarded_unit_start_caller(guarded_step_leaf_start, &probe->child,
        sizeof(GuardedCallerFrame), guarded_caller_return, guarded_caller_drop, &probe->saved,
        &probe->child.release, 0, 1);
    /* A first step that failed leaves its failure pending, as a step does. */
    if (probe->child.pending.failed) return;
    CHECK(probe->saved && probe->child.pending.wait_for);
    GuardedCallerFrame *frame = probe->saved;
    frame->probe = probe;
}

static void guarded_caller_refuse_publication(void *data) {
    GuardedCallerProbe *probe = data;
    guarded_caller_start(probe);
    CHECK(!probe->child.pending.failed && probe->child.pending.drop_frame);
    probe->child.pending.drop_frame(probe->child.pending.frame);
    probe->child.pending = (XrtTaskStep){0};
    CHECK(probe->child.starts == 1 && probe->child.drops == 1 && probe->drops == 1 && !probe->returns);
    CHECK(!xrt_native_atomic_bool_load(probe->child.held, XR_ORDER_ACQUIRE, 1));
    xrt_fatal_typed(xrt_exec_current(), 422, 1);
}

static void native_guarded_caller_checks(XrtNativeClassField release, XrtManagedHeader *held, XrtBillingOwner *billing) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    XrtExecutionFailure failure = {0};
    for (size_t allowed = 0; allowed < 3; ++allowed) {
        GuardedCallerProbe probe = {.child={.release=release, .held=held}};
        xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
        xrt_billing_owner_fail_after(billing, allowed);
        VM_FATAL(xrt_execution_task_guard(guarded_caller_start, &probe, &failure), GUARD_FAILURE(3));
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        CHECK(!probe.child.starts && !probe.saved && !xrt_sched_frames_held(scheduler));
    }

    GuardedCallerProbe probe = {.child={.release=release, .held=held, .mode=GUARDED_ABANDON}};
    xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
    VM_FATAL(xrt_execution_task_guard(guarded_caller_refuse_publication, &probe, &failure), VM_OUT_OF_RANGE);
    CHECK(!xrt_sched_frames_held(scheduler) && !xrt_sched_live(scheduler));

    for (unsigned mode = GUARDED_READY; mode <= GUARDED_RESUME_PANIC; ++mode) {
        probe = (GuardedCallerProbe){.child={.release=release, .held=held, .mode=(GuardedStepMode)mode}};
        xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
        if (mode == GUARDED_FIRST_PANIC) {
            VM_FATAL(xrt_execution_task_guard(guarded_caller_start, &probe, &failure), VM_DIV_ZERO);
            continue;
        }
        if (mode == GUARDED_RESUME_PANIC) {
            if (vm_death_enter(__func__, __LINE__, 1, "-", VM_REM_ZERO)) {
                CHECK(xrt_execution_task_guard(guarded_caller_start, &probe, &failure));
                (void)xrt_execution_task_guard(guarded_step_drive, &probe.child, &failure);
                exit(2);
            }
            continue;
        }
        CHECK(xrt_execution_task_guard(guarded_caller_start, &probe, &failure));
        CHECK(xrt_execution_task_guard(guarded_step_drive, &probe.child, &failure));
        CHECK(probe.child.drops == 1 && probe.drops == 1 && probe.returns == 1);
        CHECK(xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1));
        CHECK(!xrt_sched_frames_held(scheduler) && !xrt_sched_live(scheduler));
        xrt_execution_failure_drop(&failure);
    }
}

static void native_guarded_steps(XrtNativeClassField release, XrtManagedHeader *held,
    XrtBillingOwner *billing, XrtManagedFrame *receiver_frame) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    GuardedStepProbe probe = {.release=release, .held=held};
    XrtExecutionFailure failure = {0};
    xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
    xrt_billing_owner_fail_after(billing, 0);
    VM_FATAL(xrt_execution_task_guard(guarded_step_call, &probe, &failure), GUARD_FAILURE(3));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!probe.starts);

    xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
    probe.release.field = 1;
    VM_FATAL(xrt_execution_task_guard(guarded_step_call, &probe, &failure), GUARD_FAILURE(6));
    CHECK(xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1) && !probe.starts);

    for (unsigned mode = GUARDED_READY; mode <= GUARDED_OWNER_RETIRED; ++mode) {
        probe = (GuardedStepProbe){.release=release, .held=held, .mode=(GuardedStepMode)mode};
        xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
        if (mode == GUARDED_FIRST_PANIC) {
            VM_FATAL(xrt_execution_task_guard(guarded_step_call, &probe, &failure), VM_DIV_ZERO);
            continue;
        }
        if (mode == GUARDED_RESUME_PANIC) {
            if (vm_death_enter(__func__, __LINE__, 1, "-", VM_REM_ZERO)) {
                CHECK(xrt_execution_task_guard(guarded_step_call, &probe, &failure));
                (void)xrt_execution_task_guard(guarded_step_drive, &probe, &failure);
                exit(2);
            }
            continue;
        }
        bool started = xrt_execution_task_guard(guarded_step_call, &probe, &failure);
        CHECK(probe.starts == 1 && started);
        if (started) {
            CHECK(probe.pending.wait_for && xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1));
            if (mode == GUARDED_ABANDON || mode == GUARDED_OWNER_RETIRED) {
                if (mode == GUARDED_OWNER_RETIRED) {
                    XrtManagedHeader *instance = NULL, *observer = NULL;
                    if (!managed_ok(xrt_managed_slot_take(receiver_frame, 1, &instance))) return;
                    if (!managed_ok(xrt_managed_slot_take(receiver_frame, 0, &observer))) return;
                    xrt_managed_drop(instance);
                    xrt_managed_drop(observer);
                }
                probe.pending.drop_frame(probe.pending.frame);
            } else {
                bool returned = xrt_execution_task_guard(guarded_step_drive, &probe, &failure);
                CHECK(returned == (mode == GUARDED_READY));
            }
        }
        if (mode == GUARDED_READY) {
            CHECK(probe.resumes == 2 && xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1));
            xrt_native_cleanup_class_bool_clear(release.instance, release.image, release.type, 0, release.field, 1);
        } else if (mode == GUARDED_CANCEL) {
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
            CHECK(probe.resumes == 1);
        }
        xrt_execution_failure_drop(&failure);
        CHECK(probe.drops == (started ? 1u : 0u));
        if (mode != GUARDED_OWNER_RETIRED)
            CHECK(!xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1));
        CHECK(!xrt_sched_frames_held(scheduler) && !xrt_sched_live(scheduler));
        CHECK(xrt_managed_frame_boundary(test_root()) == receiver_frame);
    }
}

typedef struct OnceGateRace OnceGateRace;
typedef struct OnceGateActor {
    OnceGateRace *race;
    XrtOnceGateWait wait;
    bool first;
    unsigned resumes, drops;
} OnceGateActor;

struct OnceGateRace {
    XrtManagedHeader *gate;
    XrtTaskHandle first;
    atomic_bool first_queued, second_queued;
};

static void once_gate_actor_drop(void *data) {
    OnceGateActor *actor = data;
    xrt_native_once_gate_drop(&actor->wait);
    ++actor->drops;
}

static XrtTaskStep once_gate_actor_resume(void *data, XrtTaskResult input) {
    OnceGateActor *actor = data;
    ++actor->resumes;
    /* A cancelled wait ends without the token; the step leaves with it. */
    if (xrt_native_once_gate_finish(&actor->wait, input, 1)) return (XrtTaskStep){.failed=true};
    CHECK(!actor->first && xrt_native_atomic_bool_load(actor->race->gate, XR_ORDER_ACQUIRE, 1));
    xrt_native_atomic_bool_store(actor->race->gate, false, XR_ORDER_RELEASE, 1);
    return (XrtTaskStep){.result.value=81};
}

static XrtTaskStep once_gate_actor_step(OnceGateActor *actor);

static XrtTaskStep once_gate_actor_retry(void *data, XrtTaskResult input) {
    CHECK(input.kind == XRT_TASK_VALUE);
    return once_gate_actor_step(data);
}

static XrtTaskStep once_gate_actor_step(OnceGateActor *actor) {
    OnceGateRace *race = actor->race;
    if (!actor->first && !atomic_load_explicit(&race->first_queued, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD, .resume=once_gate_actor_retry,
            .frame=actor, .drop_frame=once_gate_actor_drop, .wait_source=1};
    CHECK(!xrt_native_once_gate_acquire(race->gate, &actor->wait, 1));
    atomic_store_explicit(actor->first ? &race->first_queued : &race->second_queued,
        true, memory_order_release);
    return (XrtTaskStep){.wait_for=actor->wait.channel.ready, .resume=once_gate_actor_resume,
        .frame=actor, .drop_frame=once_gate_actor_drop,
        .wait_source=1, .cancel_masked=actor->wait.channel.masked};
}

static XrtTaskStep once_gate_actor_start(void *data, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    return once_gate_actor_step(data);
}

static void once_gate_control_drop(void *unused) { (void)unused; }

static XrtTaskStep once_gate_control(void *data, XrtTaskResult input) {
    OnceGateRace *race = data;
    CHECK(input.kind == XRT_TASK_VALUE);
    if (!atomic_load_explicit(&race->second_queued, memory_order_acquire))
        return (XrtTaskStep){.wait_for=XRT_TASK_YIELD, .resume=once_gate_control,
            .frame=race, .drop_frame=once_gate_control_drop, .wait_source=1};
    CHECK(xrt_native_atomic_bool_load(race->gate, XR_ORDER_ACQUIRE, 1));
    xrt_native_task_cancel(race->first, 1);
    xrt_native_atomic_bool_store(race->gate, false, XR_ORDER_RELEASE, 1);
    return (XrtTaskStep){.result.kind=XRT_TASK_VALUE};
}

static XrtTaskStep once_gate_control_start(void *data, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    return once_gate_control(data, (XrtTaskResult){.kind=XRT_TASK_VALUE});
}

typedef struct OnceGateAbandon {
    XrtManagedHeader *gate;
    atomic_bool waiting;
    bool concurrent;
} OnceGateAbandon;

static XrtTaskStep once_gate_abandon_task(void *data, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker;
    (void)args;
    CHECK(!count);
    OnceGateAbandon *abandon = data;
    XrtOnceGateWait unpublished = {0};
    CHECK(!xrt_native_once_gate_acquire(abandon->gate, &unpublished, 1));
    if (abandon->concurrent) atomic_store_explicit(&abandon->waiting, true, memory_order_release);
    else xrt_native_atomic_bool_store(abandon->gate, false, XR_ORDER_RELEASE, 1);
    /* A publisher that won the receive must hand back the token if this
     * activation retires before publishing its pending Step. */
    xrt_native_once_gate_drop(&unpublished);
    CHECK(!unpublished.gate && !unpublished.channel.ready);
    return (XrtTaskStep){.result.kind=XRT_TASK_VALUE};
}

static void *once_gate_release_thread(void *data) {
    OnceGateAbandon *abandon = data;
    while (!atomic_load_explicit(&abandon->waiting, memory_order_acquire)) xr_thread_yield();
    xrt_native_atomic_bool_store(abandon->gate, false, XR_ORDER_RELEASE, 1);
    return NULL;
}

static void once_gate_abandon_trial(XrtScheduler *scheduler, XrtManagedHeader *gate, bool concurrent) {
    OnceGateAbandon abandon = {.gate=gate, .concurrent=concurrent};
    atomic_init(&abandon.waiting, false);
    xr_thread_t releaser = {0};
    if (concurrent) CHECK(xr_thread_create(&releaser, once_gate_release_thread, &abandon));
    XrtTaskHandle actor = 0;
    if (!managed_ok(xrt_sched_spawn(scheduler, once_gate_abandon_task, &abandon, 0, NULL, 0, &actor))) return;
    XrtTaskResult result = {0};
    if (!managed_ok(xrt_sched_await(scheduler, actor, &result))) return;
    CHECK(result.kind == XRT_TASK_VALUE);
    xrt_native_task_release(actor, 1);
    if (concurrent) CHECK(xr_thread_join(releaser, NULL) == 0);
}

static void once_gate_cancel_trial(XrtScheduler *scheduler, XrtManagedHeader *gate) {
    OnceGateRace race = {.gate=gate};
    atomic_init(&race.first_queued, false);
    atomic_init(&race.second_queued, false);
    OnceGateActor first = {.race=&race, .first=true}, second = {.race=&race};
    XrtTaskHandle other = 0, release = 0;
    if (!managed_ok(xrt_sched_spawn(scheduler, once_gate_actor_start, &first, 0, NULL, 0, &race.first))) return;
    if (!managed_ok(xrt_sched_spawn(scheduler, once_gate_actor_start, &second, 0, NULL, 0, &other))) return;
    if (!managed_ok(xrt_sched_spawn(scheduler, once_gate_control_start, &race, 0, NULL, 0, &release))) return;
    XrtTaskResult result = {0};
    if (!managed_ok(xrt_sched_await(scheduler, release, &result))) return;
    CHECK(result.kind == XRT_TASK_VALUE);
    if (!managed_ok(xrt_sched_await(scheduler, race.first, &result))) return;
    CHECK(result.kind == XRT_TASK_CANCELLED);
    if (!managed_ok(xrt_sched_await(scheduler, other, &result))) return;
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 81);
    xrt_native_task_release(release, 1);
    xrt_native_task_release(race.first, 1);
    xrt_native_task_release(other, 1);
    CHECK(!first.wait.gate && !second.wait.gate && second.resumes == 1);
}

static void once_gate_runtime_root(void *data) {
    (void)data;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &frame))) return;
    slot_keep(frame, 0, xrt_native_once_gate_new(1));
    XrtManagedHeader *gate = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &gate))) return;
    XrtOnceGateWait immediate = {0};
    CHECK(xrt_native_once_gate_acquire(gate, &immediate, 1) && !immediate.gate);

    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(scheduler->values, &billing))) return;
    XrtOnceGateWait denied = {0};
    xrt_billing_owner_fail_after(billing, 0);
    VM_FATAL(xrt_native_once_gate_new(1), VALUE_AT(3, "once-gate-runtime.xr"));
    VM_FATAL(xrt_native_once_gate_acquire(gate, &denied, 1), VALUE_AT(3, "once-gate-runtime.xr"));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!denied.gate && !denied.channel.operation && !denied.channel.ready &&
        xrt_native_atomic_bool_load(gate, XR_ORDER_ACQUIRE, 1));

    once_gate_cancel_trial(scheduler, gate);
    CHECK(xrt_native_once_gate_acquire(gate, &immediate, 1) && !immediate.gate);
    once_gate_abandon_trial(scheduler, gate, false);
    for (unsigned i = 0; i < 12; ++i) {
        CHECK(xrt_native_once_gate_acquire(gate, &immediate, 1) && !immediate.gate);
        once_gate_abandon_trial(scheduler, gate, true);
    }
    CHECK(!xrt_sched_frames_held(scheduler) && !xrt_sched_live(scheduler));
    CHECK(xrt_native_once_gate_acquire(gate, &immediate, 1) && !immediate.gate);
    xrt_native_atomic_bool_store(gate, false, XR_ORDER_RELEASE, 1);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void once_gate_runtime(void) {
    XrtLocationOwner *map = locations("once-gate-runtime.xr");
    XrtValueRoot owner = {0};
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(&owner, &billing))) return;
    CHECK(xrt_billing_owner_retain(billing));
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(map, &failure, once_gate_runtime_root, NULL, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(map);
}

typedef struct ProtectedEditTrial {
    XrtManagedHeader *slot;
    unsigned entries;
    bool panic, cancel;
} ProtectedEditTrial;

static int64_t protected_edit(uintptr_t environment, XrtNativeI64Ref reference) {
    ProtectedEditTrial *trial = (ProtectedEditTrial *)environment;
    CHECK(reference.address && !reference.module);
    XrtProtectedI64Read contested = {0};
    CHECK(xrt_protected_i64_begin_read(trial->slot, &contested) == XRT_MANAGED_ARGUMENT && !contested.owner);
    ++trial->entries;
    *reference.address += 2;
    if (trial->panic) {
        if (!trial->cancel)
            xrt_fatal_typed(xrt_exec_current(), 420, 1);
        (void)xrt_fail_cancel(xrt_exec_current(), 1);
        return 0;
    }
    return *reference.address + 10;
}

static void protected_edit_trial(void *data) {
    ProtectedEditTrial *trial = data;
    (void)xrt_native_protected_i64_call(trial->slot, protected_edit, (uintptr_t)trial, 1);
}

typedef struct GuardedSlotEditTrial {
    XrtNativeClassField field;
    ProtectedEditTrial edit;
} GuardedSlotEditTrial;

static void guarded_slot_edit_trial(void *context) {
    GuardedSlotEditTrial *trial = context;
    (void)xrt_native_guarded_slot_write(&trial->field, 1, 0, protected_edit, (uintptr_t)&trial->edit, 1);
}

#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
static void malformed_scope_result(void) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskScope *scope = xrt_native_scope_open(1);
    XrtTaskHandle task = 0;
    CHECK(scope && xrt_sched_promise(scheduler, &task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(scheduler, task, (XrtTaskResult){.kind=XRT_TASK_NULLABLE_CAPTURE}) == XRT_MANAGED_OK);
    xrt_native_scope_watch_unit(scope, task);
    XrtTaskResult result = {0};
    CHECK(!xrt_native_scope_await_unit(scope, &result, 1));
    (void)xrt_native_scope_finish_unit(scope, result, 1);
}
#endif

static void guarded_slot_snapshot(void) {
    enum { SLOT_TYPE = 2, WRAPPER_TYPE = 5, WRITER_TYPE = 8 };
    static const size_t owned[] = {0, sizeof(void *)};
    static const XrtValueImageSlot fields[] = {{.type=SLOT_TYPE,.name_length=4},
        {.type=3,.offset=sizeof(void *),.name_offset=4,.name_length=5},
        {.type=SLOT_TYPE,.name_length=4},{.type=6,.offset=sizeof(void *),.name_offset=9,.name_length=4}};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=1,
            .class_storage=XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE},
        {.kind=XRT_VALUE_ATOMIC_I64,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=2*sizeof(void *),.alignment=alignof(void *),.owned_count=2,.field_count=2},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=4},
        {.kind=XRT_VALUE_ATOMIC_BOOL,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=2*sizeof(void *),.alignment=alignof(void *),.owned_count=2,.first_field=2,.field_count=2},
        {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,.element=7}
    };
    static const XrtValueImage image = {.types=types,.type_count=8,.slots=fields,.slot_count=4,
        .owned_offsets=owned,.owned_count=2,.names="slotcountheld",.name_bytes=13};
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(xrt_native_managed_root(1), 5, &frame))) return;
    slot_keep(frame, 0, xrt_native_protected_i64_create(&image, SLOT_TYPE, 41, 1));
    slot_keep(frame, 1, xrt_native_atomic_i64_new(2, 1));
    XrtManagedHeader *payload[2] = {0}, *wrapper = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &payload[0]))) return;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 1, &payload[1]))) return;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    REJECT_PROVEN("a successful scalar scope observation has a value", malformed_scope_result());
    REJECT_PROVEN("a nullable class call ends with the expected result or a failure",
        xrt_native_task_receive_exec_result((XrtTaskResult){.kind=XRT_TASK_VALUE}, true, NULL, 0, NULL, 1));
    REJECT_PROVEN("a nullable class result has its declared backing",
        xrt_native_task_receive_nullable_capture((XrtTaskResult){.kind=XRT_TASK_NULLABLE_CAPTURE, .managed=payload[1]},
            true, NULL, 0, NULL, 1));
    XrtTaskArgument malformed = {.kind=XRT_TASK_ARGUMENT_BOOL, .as.scalar=2};
    REJECT_PROVEN("a Bool task argument has a canonical representation",
        xrt_native_task_spawn_arguments_status(guarded_step_leaf_start, &malformed, 1, 1, NULL, 0));
#endif
    REJECT_PROVEN("an Atomic i64 update names a verified operation",
        xrt_native_atomic_i64_rmw(payload[1], 1, (XrtAtomicI64Rmw)99, XR_ORDER_SEQ_CST, 1));
    slot_keep(frame, 2, xrt_native_class_create(&image, WRAPPER_TYPE, payload, 1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 2, &wrapper))) return;
    const XrtValuePlan *plan = NULL;
    if (!managed_ok(xrt_native_values_bound_class_plan(xrt_value_root_current(1), &image, WRAPPER_TYPE, &plan))) return;
    XrtProtectedI64Write writer = {0};
    if (!managed_ok(xrt_protected_i64_begin_write(payload[0], &writer))) return;
    int64_t result = 17;
    CHECK(xrt_guarded_slot_read(wrapper, plan, 0, 1, 0, true, 1, &result) == XRT_MANAGED_ARGUMENT);
    CHECK(result == 17 && xrt_native_atomic_i64_load(payload[1], XR_ORDER_ACQUIRE, 1) == 1);
    *writer.value = 42;
    xrt_protected_i64_end_write(&writer);
    CHECK(xrt_native_guarded_slot_read(&(XrtNativeClassField){wrapper, &image, WRAPPER_TYPE, 0}, 1, 0, true, 1) == 42);
    CHECK(xrt_native_atomic_i64_load(payload[1], XR_ORDER_ACQUIRE, 1) == 1);
    XrtManagedHeader *rejected = NULL;
    CHECK(xrt_guarded_slot_owner_read(wrapper, plan, 0, 1, 0, true, 1, XRT_VALUE_STRING, &rejected) ==
        XRT_MANAGED_ARGUMENT && !rejected);
    CHECK(xrt_native_atomic_i64_load(payload[1], XR_ORDER_ACQUIRE, 1) == 0);
    XrtManagedHeader *unchanged = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 4, &unchanged))) return;
    CHECK(!unchanged);
    ProtectedEditTrial trial = {.slot=payload[0]};
    XrtExecutionFailure failure = {0};
    XrtProtectedI64Read reader = {0};
    if (!managed_ok(xrt_protected_i64_begin_read(trial.slot, &reader))) return;
    VM_FATAL(xrt_execution_task_guard(protected_edit_trial, &trial, &failure), GUARD_FAILURE(1));
    CHECK(!trial.entries);
    xrt_protected_i64_end_read(&reader);
    CHECK(xrt_native_protected_i64_call(trial.slot, protected_edit, (uintptr_t)&trial, 1) == 54);
    trial.panic = true;
    VM_FATAL(xrt_execution_task_guard(protected_edit_trial, &trial, &failure), VM_DIV_ZERO);
    trial.cancel = true;
    CHECK(!xrt_execution_task_guard(protected_edit_trial, &trial, &failure) && trial.entries == 2);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_native_protected_i64_read(trial.slot, 1) == 46);

    XrtManagedHeader *pair[] = {payload[0], NULL}, *writer_owner = NULL;
    slot_keep(frame, 3, xrt_native_atomic_bool_new(true, 1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 3, &pair[1]))) return;
    slot_keep(frame, 4, xrt_native_class_create(&image, WRITER_TYPE, pair, 1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 4, &writer_owner))) return;
    GuardedSlotEditTrial scoped = {.field={writer_owner, &image, WRITER_TYPE, 0}, .edit={.slot=payload[0]}};
    CHECK(xrt_native_guarded_slot_write(&scoped.field, 1, 0, protected_edit, (uintptr_t)&scoped.edit, 1) == 58);
    CHECK(xrt_native_atomic_bool_load(pair[1], XR_ORDER_ACQUIRE, 1));
    scoped.edit.panic = true;
    VM_FATAL(xrt_execution_task_guard(guarded_slot_edit_trial, &scoped, &failure), VM_DIV_ZERO);
    scoped.edit.cancel = true;
    CHECK(!xrt_execution_task_guard(guarded_slot_edit_trial, &scoped, &failure) && scoped.edit.entries == 2);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&failure);
    CHECK(!xrt_native_atomic_bool_load(pair[1], XR_ORDER_ACQUIRE, 1));
    CHECK(xrt_native_protected_i64_read(payload[0], 1) == 50);
    xrt_native_atomic_bool_store(pair[1], true, XR_ORDER_RELEASE, 1);
    if (!managed_ok(xrt_protected_i64_begin_read(payload[0], &reader))) return;
    VM_FATAL(xrt_execution_task_guard(guarded_slot_edit_trial, &scoped, &failure), GUARD_FAILURE(1));
    CHECK(scoped.edit.entries == 2 && *reader.value == 50);
    xrt_native_atomic_bool_store(pair[1], false, XR_ORDER_RELEASE, 1);
    xrt_protected_i64_end_read(&reader);

    if (!slot_text(frame, 0, "held", 4)) return;
    XrtManagedHeader *text = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &text))) return;
    slot_keep(frame, 3, xrt_native_protected_owner_create(&image, SLOT_TYPE, XRT_VALUE_STRING, text, 1));
    payload[0] = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 3, &payload[0]))) return;
    slot_keep(frame, 2, xrt_native_class_create(&image, WRAPPER_TYPE, payload, 1));
    wrapper = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 2, &wrapper))) return;
    xrt_native_atomic_i64_store(payload[1], 1, XR_ORDER_RELEASE, 1);
    int32_t held = xr_signed_rc_read(&text->references);
    slot_keep(frame, 4, xrt_native_guarded_slot_owner_read(XRT_VALUE_STRING,
        &(XrtNativeClassField){wrapper, &image, WRAPPER_TYPE, 0}, 1, 0, true, 1));
    XrtManagedHeader *snapshot = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 4, &snapshot))) return;
    CHECK(snapshot == text && xr_signed_rc_read(&text->references) == held - 1 &&
        xrt_native_atomic_i64_load(payload[1], XR_ORDER_ACQUIRE, 1) == 1);
    if (!managed_ok(xrt_managed_frame_leave(xrt_native_managed_root(1), frame))) return;
}

static void native_unit_guard_root(void *data) {
    XrtTaskResult failed = {.kind=XRT_TASK_CANCELLED, .source_id=1};
    CHECK(!xrt_native_task_receive_nullable_capture(failed, true, NULL, 0, NULL, 1));
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    XrtExecutionFailure observed = {0};
    xrt_exec_take(xrt_exec_current(), &observed);
    CHECK(observed.kind == XRT_FAILURE_VALUE && observed.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        observed.detail.value.source_id == 1);
    xrt_execution_failure_drop(&observed);
    guarded_slot_snapshot();
    static const size_t owned[] = {0};
    static const XrtValueImageSlot field[] = {{.type=1,.name_length=4}};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ATOMIC_BOOL,.size=8,.alignment=8,.owned_count=1},
        {.kind=XRT_VALUE_RECORD,.size=8,.alignment=8,.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_CLASS,.size=8,.alignment=8,.owned_count=1,.element=2}
    };
    static const XrtValueImage image = {.types=types,.type_count=3,.owned_offsets=owned,.owned_count=1,
        .slots=field,.slot_count=1,.names="held",.name_bytes=4};
    XrtBillingOwner *billing = data;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 2, &frame))) return;
    slot_keep(frame, 0, xrt_native_atomic_bool_new(true, 1));
    XrtManagedHeader *held = NULL, *instance = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &held))) return;
    slot_keep(frame, 1, xrt_native_class_create(&image, 3, &held, 1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 1, &instance))) return;
    XrtPlace local = {.frame=frame, .slot=1, .nulls=XRT_PLACE_NONNULL}, through = {0};
    XrtScopedFrameSlot lent = {0}, rejected = {0};
    XrtExternalOwner turn = {0};
    CHECK(xrt_native_local_class_ref(&image, 3, (XrtPlace){.frame=frame, .slot=0, .nulls=XRT_PLACE_NONNULL},
        &rejected) == XRT_MANAGED_ARGUMENT && !rejected.owner);
    if (!managed_ok(xrt_native_local_class_ref(&image, 3, local, &lent))) return;
    XrtManagedFrame *parked = NULL;
    if (!managed_ok(xrt_managed_frame_park(root, frame, &parked))) return;
    if (!managed_ok(xrt_native_local_class_ref_place(&lent, &turn, &through))) return;
    const XrtManagedHeader *borrowed = NULL;
    if (!managed_ok(xrt_place_borrow(through, &borrowed))) return;
    CHECK(borrowed == instance);
    /* Another task's frame root can share the entire billing owner. It still
     * cannot bind the suspended caller's slot, or obtain a place to it. */
    XrtManagedRoot *foreign = NULL;
    if (!managed_ok(xrt_managed_root_new(billing, &foreign))) return;
    XrtManagedRoot **previous = xrt_value_frame_root_bind(&foreign);
    XrtPlace unchanged = local;
    CHECK(xrt_native_local_class_ref(&image, 3, local, &rejected) == XRT_MANAGED_ARGUMENT && !rejected.owner);
    XrtExternalOwner other_turn = {0};
    CHECK(xrt_native_local_class_ref_place(&lent, &other_turn, &unchanged) == XRT_MANAGED_ARGUMENT &&
        unchanged.frame == frame && !unchanged.external && !other_turn.owner);
    borrowed = NULL;
    CHECK(xrt_place_borrow(through, &borrowed) == XRT_MANAGED_ARGUMENT && !borrowed);
    CHECK(xrt_value_frame_root_bind(previous) == &foreign);
    if (!managed_ok(xrt_managed_root_destroy(&foreign))) return;
    XrtManagedFrameLocations restored = {0};
    xrt_managed_frame_resume(root, &parked, &restored);
    CHECK(restored.frame == frame && !parked);
    NativeUnitGuardProbe probe = {.release={instance, &image, 3, 0}};
    const XrtBillingStats before = xrt_billing_owner_stats(billing);
    XrtExecutionFailure failure = {0};
    xrt_billing_owner_fail_after(billing, 0);
    VM_FATAL(xrt_execution_task_guard(native_unit_guard_call, &probe, &failure), GUARD_FAILURE(3));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!probe.completed);
    CHECK(xrt_managed_frame_boundary(root) == frame);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);

    xrt_native_atomic_bool_store(held, true, XR_ORDER_RELEASE, 1);
    CHECK(xrt_execution_task_guard(native_unit_guard_call, &probe, &failure) && probe.completed == 1);
    CHECK(xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1));
    xrt_native_cleanup_class_bool_clear(instance, &image, 3, 0, 0, 1);
    CHECK(!xrt_native_atomic_bool_load(held, XR_ORDER_ACQUIRE, 1));
    CHECK(xrt_managed_frame_boundary(root) == frame);
    after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
    native_guarded_caller_checks(probe.release, held, billing);
    native_guarded_steps(probe.release, held, billing, frame);

    /* A failure after parking must terminate inside the resumed step. */
    XrtManagedHeader *gate = NULL, *instance_with_gate = NULL;
    slot_keep(frame, 0, xrt_native_once_gate_new(1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &gate))) return;
    slot_keep(frame, 1, xrt_native_class_create(&image, 3, &gate, 1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 1, &instance_with_gate))) return;
    XrtOnceGateWait wait = {0};
    CHECK(xrt_native_once_gate_acquire(gate, &wait, 1) && !wait.gate);
    GuardedCallerProbe suspended = {.child={.release={instance_with_gate, &image, 3, 0}, .held=gate,
        .mode=GUARDED_RESUME_PANIC}};
    if (vm_death_enter(__func__, __LINE__, 1, "-", VM_REM_ZERO)) {
        CHECK(xrt_execution_task_guard(guarded_caller_start, &suspended, &failure));
        (void)xrt_execution_task_guard(guarded_step_drive, &suspended.child, &failure);
        exit(2);
    }
    xrt_native_cleanup_class_bool_clear(instance_with_gate, &image, 3, 0, 0, 1);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void native_unit_guard_resource_failure(void) {
    XrtLocationOwner *map = locations("guarded-unit-allocation.xr");
    XrtValueRoot owner = {0};
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(&owner, &billing))) return;
    CHECK(xrt_billing_owner_retain(billing));
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(map, &failure, native_unit_guard_root, billing, &owner) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(map);
}

typedef struct DeadlineCase {
    XrtLocationOwner *locations;
    unsigned cleanup, retirements;
} DeadlineCase;

static void no_deadline(void *context) {
    (void)context;
    CHECK(!xrt_test_action_deadline_begin_unwind(1));
}

static void late_return(void *context) {
    (void)context;
    xr_time_sleep_ms(20);
}

static XrtTaskResult deadline_cancel_worker(const int64_t *args, uint32_t count) {
    (void)args;
    CHECK(!count);
    XrtTaskResult result;
    while (!xrt_native_task_take_cancel(1, &result)) xr_thread_yield();
    return result;
}

static void late_cancel(void *context) {
    late_return(context);
    XrtTaskHandle worker = xrt_native_task_spawn_status(deadline_cancel_worker, NULL, 0, 1, NULL, 0);
    CHECK(worker && xrt_exec_current()->status == XRT_STATUS_OK);
    xrt_native_task_cancel(worker, 1);
    (void)xrt_native_task_await(worker, 1);
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
}

static XrtTaskResult deadline_worker(const int64_t *args, uint32_t count) {
    (void)args;
    CHECK(!count && !xrt_test_action_deadline_begin_unwind(1));
    return (XrtTaskResult){.value=42};
}

static void deadline_cleanup(void *context) {
    DeadlineCase *test = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &frame))) return;
    static const char resource[] = "action resource";
    if (!slot_text(frame, 0, resource, sizeof(resource) - 1)) return;

    late_return(context);
    XrtExecutionFailure inner = {0};
    CHECK(xrt_run_embedded(test->locations, &inner, no_deadline, NULL) == XRT_EXECUTION_COMPLETED);
    XrtTaskHandle worker = xrt_native_task_spawn_status(deadline_worker, NULL, 0, 1, NULL, 0);
    CHECK(worker && xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK(xrt_native_task_await(worker, 1).value == 42);
    xrt_native_task_release(worker, 1);

    bool previous = xrt_native_task_mask_cleanup();
    CHECK(!xrt_test_action_deadline_begin_unwind(1));
    xrt_native_task_restore_cleanup_mask(previous);
    CHECK(xrt_test_action_deadline_begin_unwind(1));
    CHECK(!xrt_test_action_deadline_begin_unwind(0));
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
    ++test->cleanup;
    CHECK(xrt_test_action_deadline_fail(xrt_exec_current()) != XRT_STATUS_OK);
}

static void deadline_retirement(void *context) {
    DeadlineCase *test = context;
    CHECK(!xrt_test_action_deadline_begin_unwind(1));
    ++test->retirements;
}

static void test_action_deadline(void) {
    XrtLocationOwner *where = locations("test-action-deadline.xr");
    static const struct {
        XrtSynchronousRoot invoke;
        XrtTestActionOptions budget;
        XrtExecutionStatus status;
        XrtExecutionFailureKind failure;
        unsigned cleanup;
    } cases[] = {
        {no_deadline, {.milliseconds=INT32_MAX, .source_id=1}, XRT_EXECUTION_COMPLETED, XRT_FAILURE_TEST_TIMEOUT, 0},
        {late_return, {0}, XRT_EXECUTION_COMPLETED, XRT_FAILURE_TEST_TIMEOUT, 0},
        {late_return, {.milliseconds=1, .source_id=1}, XRT_EXECUTION_FAILURE, XRT_FAILURE_TEST_TIMEOUT, 0},
        {late_cancel, {.milliseconds=1, .source_id=0}, XRT_EXECUTION_FAILURE, XRT_FAILURE_VALUE, 0},
        {deadline_cleanup, {.milliseconds=1, .source_id=0}, XRT_EXECUTION_FAILURE, XRT_FAILURE_TEST_TIMEOUT, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrtValueRoot root = {0};
        XrtBillingOwner *billing = NULL;
        if (!managed_ok(xrt_native_values_prepare(&root, &billing))) return;
        CHECK(xrt_billing_owner_retain(billing));
        DeadlineCase test = {.locations=where};
        const XrtTestRetirementHook hook = {deadline_retirement, &test};
        XrtExecutionFailure failure = {.kind=XRT_FAILURE_TEST_TIMEOUT,.detail.test_timeout_source=1};
        unsigned char prior[sizeof(failure)];
        memcpy(prior, &failure, sizeof(prior));
        CHECK(xrt_run_embedded_test_action(where, &failure, cases[i].invoke, &test, &root,
            xr_os_io_file_metadata_close, &hook, NULL, cases[i].budget) == cases[i].status);
        CHECK(failure.kind == cases[i].failure && test.retirements == 1 && test.cleanup == cases[i].cleanup);
        if (cases[i].status == XRT_EXECUTION_COMPLETED) CHECK(!memcmp(&failure, prior, sizeof(prior)));
        if (failure.kind == XRT_FAILURE_TEST_TIMEOUT) CHECK(failure.detail.test_timeout_source == 1);
        if (failure.kind == XRT_FAILURE_VALUE) CHECK(failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
        CHECK(xrt_value_root_empty(&root) && xrt_billing_owner_stats(billing).blocks == 1);
        xrt_execution_failure_drop(&failure);
        xrt_billing_owner_drop(billing);
    }
    XrtValueRoot root = {0};
    XrtBillingOwner *billing = NULL;
    XrtExecutionFailure failure = {.kind=XRT_FAILURE_TEST_TIMEOUT,.detail.test_timeout_source=421};
    if (!managed_ok(xrt_native_values_prepare(&root, &billing))) return;
    CHECK(xrt_run_embedded_test_action(where, &failure, no_deadline, NULL, &root,
        xr_os_io_file_metadata_close, NULL, NULL, (XrtTestActionOptions){.milliseconds=UINT32_MAX, .source_id=1}) == XRT_EXECUTION_INVALID);
    CHECK(xrt_run_embedded_test_action(where, &failure, no_deadline, NULL, &root,
        xr_os_io_file_metadata_close, NULL, NULL, (XrtTestActionOptions){.milliseconds=1, .source_id=2}) == XRT_EXECUTION_INVALID);
    CHECK(failure.kind == XRT_FAILURE_TEST_TIMEOUT && failure.detail.test_timeout_source == 421);
    CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK && xrt_value_root_empty(&root));
    xrt_locations_release(where);
}

typedef struct HostPathCall {
    XrtBillingOwner *billing;
    size_t allowance;
} HostPathCall;

static void host_path_root(void *context) {
    HostPathCall *call = context;
    XrtManagedFrame *frame = NULL;
    XrtManagedRoot *active = test_root();
    if (!active) return;
    if (!managed_ok(xrt_managed_frame_enter(active, 1, &frame))) return;
    const char path[] = "native-execution-test-missing-parent/child";
    if (!slot_text(frame, 0, path, sizeof(path) - 1)) return;
    XrtManagedHeader *text = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &text))) return;
    xrt_billing_owner_fail_after(call->billing, call->allowance);
    CHECK(!xrt_native_host_path_bool(XR_NATIVE_CALLABLE_IO_MKDIR, (const XrtStringBacking *)text, 1));
    CHECK(false);
    if (!managed_ok(xrt_managed_frame_leave(active, frame))) return;
}

static void managed_host_path_scratch(void) {
    XrtLocationOwner *owner = locations("host-path.xr");
    size_t allocations = 1;
#if defined(XR_OS_WINDOWS)
    allocations = 2; /* Terminated UTF-8 and the wide OS path. */
#endif
    for (size_t allowance = 0; allowance < allocations; ++allowance) {
        XrtValueRoot root = {0};
        HostPathCall call = {.allowance=allowance};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_native_values_prepare(&root, &call.billing) == XRT_MANAGED_OK);
        CHECK(xrt_billing_owner_retain(call.billing));
        VM_FATAL(xrt_run_embedded_owned(owner, &failure, host_path_root, &call, &root), VALUE_AT(3, "host-path.xr"));
        CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
        CHECK(xrt_value_root_empty(&root) && xrt_billing_owner_stats(call.billing).blocks == 1);
        xrt_billing_owner_drop(call.billing);
    }
    xrt_locations_release(owner);
}

typedef struct MetadataRetirement {
    XrtValueRoot *root;
    XrtBillingOwner *billing;
    XrOsFileMetadataOwner *metadata;
    XrtManagedHeader *result, *witness;
    size_t cold_bytes;
    unsigned visits, closes;
    bool fail_guest, guard_result, reserve_slot;
} MetadataRetirement;

static MetadataRetirement *metadata_retirement;

static void metadata_root(void *context) {
    MetadataRetirement *call = context;
    ++call->visits;
    CHECK(xrt_value_root_active() == call->root);
    if (call->reserve_slot) {
        if (!managed_ok(xrt_native_values_prepare(call->root, &call->billing))) return;
        xrt_billing_owner_fail_after(call->billing, 0);
        CHECK(xrt_native_values_metadata_reserve(call->root, call->billing, &call->metadata) == XRT_MANAGED_OOM &&
            !call->metadata);
        xrt_billing_owner_fail_after(call->billing, SIZE_MAX);
        if (!managed_ok(xrt_native_values_metadata_reserve(call->root, call->billing, &call->metadata))) return;
    } else {
        if (!managed_ok(xrt_native_values_stat_prepare(call->root, &call->billing, &call->metadata))) return;
    }
    CHECK(call->metadata && !call->metadata->handle && xrt_billing_owner_retain(call->billing));
    call->cold_bytes = xrt_billing_owner_stats(call->billing).bytes;
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_native_values_backings(call->root, &types))) return;
    XrtManagedRoot *active = test_root();
    if (!active) return;
    if (!managed_ok(xrt_managed_frame_enter(active, 1, &frame))) return;
    if (!managed_ok(SLOT_INTO(frame, 0, xrt_string_backing_create(types, "live", 4, 0, &slot_out)))) return;
    CHECK(xrt_billing_owner_stats(call->billing).bytes > call->cold_bytes);
    if (call->guard_result) {
        xrt_standalone_guard_result(&call->result);
        if (!managed_ok(xrt_managed_slot_take(frame, 0, &call->result))) return;
        CHECK(xrt_managed_retain(call->result));
        call->witness = call->result;
    }
    call->metadata->handle = 17; /* Token used only with the injected closer. */
    if (call->reserve_slot) {
        xrt_billing_owner_fail_after(call->billing, 0);
        xrt_native_values_metadata_finish(call->root, call->metadata);
        xrt_billing_owner_fail_after(call->billing, SIZE_MAX);
        XrOsFileMetadataOwner *next = NULL;
        if (!managed_ok(xrt_native_values_metadata_reserve(call->root, call->billing, &next))) return;
        CHECK(next != call->metadata && next->handle == 0);
        xrt_native_values_metadata_finish(call->root, next);
    }
    if (call->fail_guest) (void)xrt_fail_cancel(xrt_exec_current(), 1);
}

static XrOsIoStatus metadata_close(XrOsFileMetadataOwner *owner) {
    MetadataRetirement *call = metadata_retirement;
    CHECK(call && call->visits == 1 && owner == call->metadata && owner->handle == 17);
    if (call->result) {
        CHECK(!call->closes && call->result == call->witness &&
            xr_signed_rc_read(&call->witness->references) == 2);
    } else {
        CHECK(xrt_billing_owner_stats(call->billing).bytes == call->cold_bytes);
    }
    CHECK(xrt_value_root_drain(call->root) == XR_OS_IO_BAD_ARGUMENT);
    if (++call->closes <= 2) return XR_OS_IO_IO;
    owner->handle = 0;
    return XR_OS_IO_OK;
}

static void managed_metadata_retirement(void) {
    XrtLocationOwner *where = locations("metadata-close.xr");
    XrtValueRoot *previous = xrt_value_root_active();
    for (unsigned scenario = 0; scenario < 8; ++scenario) {
        XrtValueRoot root = {.byte_limit=1024 * 1024};
        MetadataRetirement call = {.root=&root, .fail_guest=(scenario & 1) != 0,
            .guard_result=(scenario & 2) != 0, .reserve_slot=(scenario & 4) != 0};
        XrtExecutionFailure failure = {0};
        metadata_retirement = &call;
        CHECK(xrt_run_embedded_owned_with_metadata_close(where, &failure, metadata_root, &call, &root, metadata_close) ==
            XRT_EXECUTION_FAILURE);
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == (uint32_t)call.fail_guest);
        CHECK(failure.detail.value.status == (call.fail_guest ? XR_XIR_VALUE_CANCELLED : XR_XIR_VALUE_IO));
        if (call.guard_result) {
            CHECK(!call.result && xr_signed_rc_read(&call.witness->references) == 1);
            xrt_managed_drop(call.witness);
            call.witness = NULL;
        }
        unsigned char original_failure[sizeof(failure)];
        memcpy(original_failure, &failure, sizeof(failure));
        CHECK(call.closes == 1 && call.metadata->handle == 17 && !xrt_value_root_empty(&root));
        CHECK(xrt_value_root_active() == previous);
        Context refused = {0};
        CHECK(xrt_run_embedded_owned(where, &failure, normal_root, &refused, &root) == XRT_EXECUTION_INVALID);
        XrOsFileMetadataOwner *unused = NULL;
        XrtBillingOwner *billing = NULL;
        const XrtBackingTypes *types = NULL;
        CHECK(xrt_native_values_stat_prepare(&root, &billing, &unused) == XRT_MANAGED_CLOSED);
        CHECK(xrt_native_values_backings(&root, &types) == XRT_MANAGED_CLOSED);
        CHECK(!refused.visits && !billing && !unused && !types);

        CHECK(xrt_value_root_drain_with(&root, metadata_close) == XR_OS_IO_IO);
        CHECK(call.closes == 2 && call.metadata->handle == 17 && !xrt_value_root_empty(&root));
        CHECK(xrt_value_root_drain_with(&root, metadata_close) == XR_OS_IO_OK);
        CHECK(call.closes == 3 && call.visits == 1 && xrt_value_root_empty(&root));
        CHECK(root.byte_limit == 1024 * 1024 && xrt_billing_owner_stats(call.billing).blocks == 1);
        CHECK(xrt_value_root_drain_with(&root, metadata_close) == XR_OS_IO_OK && call.closes == 3);
        CHECK(xrt_run_embedded_owned(where, &failure, normal_root, &refused, &root) == XRT_EXECUTION_COMPLETED);
        CHECK(refused.visits == 1 && xrt_value_root_empty(&root));
        CHECK(!memcmp(original_failure, &failure, sizeof(failure)));
        metadata_retirement = NULL;
        xrt_billing_owner_drop(call.billing);
    }
    CHECK(xrt_value_root_active() == previous);
    xrt_locations_release(where);
}

static XrtTestSession *metadata_session;
static unsigned session_initializations, session_successes;

static void session_initialize(void *unused, XrtModuleState *state) {
    (void)unused;
    CHECK(!state);
    ++session_initializations;
    CHECK(xrt_test_session_active(metadata_session));
    XrtExecutionFailure refused = {0};
    CHECK(xrt_test_session_run_native(metadata_session, 1, &refused) == XRT_EXECUTION_INVALID);
    CHECK(xrt_test_session_free(&metadata_session) == XR_OS_IO_BAD_ARGUMENT && metadata_session);
}

static void session_metadata_failure(void *unused, XrtModuleState *state) {
    (void)unused;
    CHECK(!state);
    metadata_retirement->root = xrt_value_root_active();
    metadata_root(metadata_retirement);
}

static void session_after_metadata(void *unused, XrtModuleState *state) {
    (void)unused;
    CHECK(!state && metadata_retirement->closes == 3);
    CHECK(xrt_billing_owner_stats(metadata_retirement->billing).blocks == 1);
    ++session_successes;
}

static void managed_test_session_close_only(void) {
    XrtLocationOwner *where = locations("session-metadata-close.xr");
    XrtSourceMap sources = {xrt_locations_get(where, 1), xrt_locations_count(where), NULL, 0};
    XrtSynchronousStateRoot actions[] = {session_metadata_failure, session_after_metadata};
    XrtNativeTestFile file = {
        .sources = &sources, .initializer = session_initialize, .actions = actions, .action_count = 2
    };
    for (unsigned retire = 0; retire < 2; ++retire) {
        MetadataRetirement call = {.fail_guest=true};
        metadata_retirement = &call;
        session_initializations = session_successes = 0;
        if (!managed_ok(xrt_test_session_create_native_with_metadata_close(&file, metadata_close, &metadata_session))) return;
        XrtExecutionFailure first = {0}, second = {0};
        CHECK(xrt_test_session_run_native(metadata_session, 2, &first) == XRT_EXECUTION_INVALID);
        CHECK(!session_initializations);
        CHECK(xrt_test_session_run_native(metadata_session, 0, &first) == XRT_EXECUTION_FAILURE);
        CHECK(session_initializations == 1 && call.closes == 1 && call.metadata->handle == 17);
        CHECK(first.kind == XRT_FAILURE_VALUE && first.detail.value.status == XR_XIR_VALUE_CANCELLED);
        if (retire) {
            CHECK(xrt_test_session_free(&metadata_session) == XR_OS_IO_IO && metadata_session);
        } else {
            CHECK(xrt_test_session_run_native(metadata_session, 1, &second) == XRT_EXECUTION_FAILURE);
            CHECK(second.kind == XRT_FAILURE_VALUE && second.detail.value.status == XR_XIR_VALUE_IO);
        }
        CHECK(!session_successes && session_initializations == 1 && call.closes == 2 && call.metadata->handle == 17);
        if (!retire) {
            xrt_execution_failure_drop(&second);
            CHECK(xrt_test_session_run_native(metadata_session, 1, &second) == XRT_EXECUTION_COMPLETED);
        }
        CHECK(xrt_test_session_free(&metadata_session) == XR_OS_IO_OK && !metadata_session);
        CHECK(call.closes == 3 && call.visits == 1 && session_successes == (retire ? 0u : 1u));
        CHECK(xrt_billing_owner_stats(call.billing).blocks == 1);
        xrt_billing_owner_drop(call.billing);
        metadata_retirement = NULL;
    }
    xrt_locations_release(where);
}

typedef struct HostStatControl {
    atomic_bool cancelled;
    unsigned polls;
    bool bad_path;
} HostStatControl;

static bool stat_control_current(void *context) {
    HostStatControl *request = context;
    ++request->polls;
    return !atomic_load_explicit(&request->cancelled, memory_order_acquire);
}

static void controlled_metadata_root(void *context) {
    HostStatControl *request = context;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    CHECK(control && control->context == request);
    XrtValueRoot *root = xrt_value_root_active();
    XrtHostStatQuery query = {.current=control->current, .context=control->context};
    if (!managed_ok(xrt_native_values_stat_prepare(root, &query.billing, &query.owner))) return;
    const XrtBackingTypes *types = NULL;
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *path = NULL;
    if (!managed_ok(xrt_native_values_backings(root, &types))) return;
    XrtManagedRoot *active = test_root();
    if (!active) return;
    if (!managed_ok(xrt_managed_frame_enter(active, 1, &frame))) return;
    const char name[] = ".\0invalid";
    if (!managed_ok(SLOT_INTO(frame, 0, xrt_string_backing_create(types, name, request->bad_path ? sizeof(name) - 1 : 1, 0, &slot_out)))) return;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &path))) return;
    XrOsFileMetadata result = {.size=77};
    XrOsIoStatus status = xrt_host_stat_query(&query, path, &result);
    if (status != XR_OS_IO_OK) {
        CHECK(result.size == 77 && !result.present);
        if (request->bad_path) {
            CHECK(status == XR_OS_IO_BAD_ARGUMENT);
            atomic_store_explicit(&request->cancelled, true, memory_order_release);
            xrt_fatal_value(xrt_exec_current(), (XrtValueFailure){.status=xrt_host_io_failure(status),.source_id=1});
        }
        CHECK(status == XR_OS_IO_CANCELLED);
        (void)xrt_fail_cancel(xrt_exec_current(), 1);
        return;
    }
    CHECK(result.present && result.is_dir);
}

static void metadata_without_control(void *context) {
    CHECK(!xrt_execution_host_control());
    ++*(unsigned *)context;
}

typedef struct NestedStatControl {
    HostStatControl outer, inner;
    const XrtLocationOwner *where;
} NestedStatControl;

static void nested_metadata_control(void *context) {
    NestedStatControl *calls = context;
    const XrtHostExecutionControl *outer = xrt_execution_host_control();
    CHECK(outer && outer->context == &calls->outer);
    unsigned ordinary = 0;
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(calls->where, &failure, metadata_without_control, &ordinary) == XRT_EXECUTION_COMPLETED);
    CHECK(ordinary == 1 && xrt_execution_host_control() == outer);
    for (unsigned bad_path = 0; bad_path <= 1; ++bad_path) {
        XrtValueRoot owned = {0};
        calls->inner.bad_path = bad_path != 0;
        atomic_store_explicit(&calls->inner.cancelled, !bad_path, memory_order_release);
        const XrtHostExecutionControl inner = {stat_control_current, &calls->inner};
        if (bad_path) {
            VM_FATAL(xrt_run_embedded_owned_controlled(calls->where, &failure, controlled_metadata_root, &calls->inner,
                &owned, &inner), VALUE_AT(1,"metadata-control.xr"));
            continue;
        }
        CHECK(xrt_run_embedded_owned_controlled(calls->where, &failure, controlled_metadata_root, &calls->inner,
            &owned, &inner) == XRT_EXECUTION_FAILURE);
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == 1 &&
            failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
        CHECK(xrt_value_root_empty(&owned) && xrt_execution_host_control() == outer);
    }
    controlled_metadata_root(&calls->outer);
}

static void managed_host_stat_control(void) {
    XrtLocationOwner *where = locations("metadata-control.xr");
    NestedStatControl calls = {.where=where};
    atomic_init(&calls.outer.cancelled, false);
    atomic_init(&calls.inner.cancelled, false);
    const XrtHostExecutionControl control = {stat_control_current, &calls.outer};
    XrtValueRoot root = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned_controlled(where, &failure, nested_metadata_control, &calls, &root, &control) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(calls.outer.polls && calls.inner.polls && !xrt_execution_host_control() && xrt_value_root_empty(&root));
    xrt_locations_release(where);
}

typedef struct HostChdirProbe {
    const char *directory;
    XrtBillingOwner *billing;
    unsigned polls, allowed;
    bool fail_storage, invalid_span, changed;
} HostChdirProbe;

static bool managed_chdir_current(void *context) {
    HostChdirProbe *probe = context;
    ++probe->polls;
    if (probe->fail_storage) xrt_billing_owner_fail_after(probe->billing, 0);
    return probe->polls <= probe->allowed;
}

static void managed_chdir_root(void *context) {
    static const size_t offsets[] = {0};
    static const XrtValueImageSlot raw_fields[] = {
        {.type=1, .flags=XRT_VALUE_FIELD_MUTABLE, .name_length=3},
    };
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1},
        {.kind=XRT_VALUE_RECORD, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1, .field_count=1},
        {.kind=XRT_VALUE_CLASS, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1,
            .element=2, .flags=XRT_VALUE_IO_PATH},
    };
    static const XrtValueImage image = {.types=types, .type_count=3, .owned_offsets=offsets, .owned_count=1,
        .slots=raw_fields, .slot_count=1, .names="raw", .name_bytes=3};
    HostChdirProbe *probe = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 2, &frame))) return;
    const size_t length = strlen(probe->directory);
    char bytes[64];
    CHECK(length + 2 <= sizeof(bytes));
    memcpy(bytes, probe->directory, length + 1);
    bytes[length + 1] = 'x';
    if (!slot_text(frame, 0, bytes, length + (probe->invalid_span ? 2u : 0u))) return;
    XrtManagedHeader *raw = NULL, *target = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &raw))) return;
    slot_keep(frame, 1, xrt_native_class_create(&image, 3, &raw, 1));
    if (!managed_ok(xrt_managed_slot_borrow(frame, 1, &target))) return;
    if (!managed_ok(xrt_native_values_prepare(xrt_value_root_current(1), &probe->billing))) return;
    probe->changed = xrt_native_host_chdir(target, &image, 3, 1);
    CHECK(!probe->invalid_span);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void managed_host_chdir(void) {
    static const char marker[] = "xray-chdir-child-marker";
    char directory[64], physical_marker[96];
#if defined(XR_OS_WINDOWS)
    const unsigned long pid = GetCurrentProcessId();
#else
    const unsigned long pid = (unsigned long)getpid();
#endif
    int length = snprintf(directory, sizeof(directory), "xray-chdir-control-%lu", pid);
    CHECK(length > 0 && (size_t)length < sizeof(directory));
    if (vm_death_name) {
        CHECK(strlen(vm_death_argument) < sizeof(directory));
        memcpy(directory, vm_death_argument, strlen(vm_death_argument) + 1);
    }
#if defined(XR_OS_WINDOWS)
    wchar_t wide[64];
    CHECK(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, directory, -1, wide, 64) > 0);
    if (!vm_death_name) CHECK(CreateDirectoryW(wide, NULL));
#else
    if (!vm_death_name) CHECK(mkdir(directory, 0700) == 0);
#endif
    length = snprintf(physical_marker, sizeof(physical_marker), "%s/%s", directory, marker);
    CHECK(length > 0 && (size_t)length < sizeof(physical_marker));
    if (!vm_death_name) {
        FILE *file = fopen(physical_marker, "wb");
        CHECK(file && fclose(file) == 0);
    }

    XrtLocationOwner *where = locations("host-chdir-control.xr");
    static const unsigned expected_polls[] = {1, 2, 3, 4, 4, 1, 0};
    for (unsigned scenario = 0; scenario < sizeof(expected_polls) / sizeof(*expected_polls); ++scenario) {
        if (vm_death_name && scenario < 5) continue;
        XrtValueRoot root = {0};
        XrtExecutionFailure failure = {0};
        HostChdirProbe probe = {.directory=directory, .allowed=scenario, .fail_storage=scenario == 5,
            .invalid_span=scenario == 6};
        const XrtHostExecutionControl control = {managed_chdir_current, &probe};
        if (scenario == 5) {
            VM_FATAL_ARG(xrt_run_embedded_owned_controlled(where, &failure, managed_chdir_root, &probe, &root,
                &control), VALUE_AT(3, "host-chdir-control.xr"), directory);
            continue;
        }
        if (scenario == 6) {
            VM_FATAL_ARG(xrt_run_embedded_owned_controlled(where, &failure, managed_chdir_root, &probe, &root,
                &control), VALUE_AT(1, "host-chdir-control.xr"), directory);
            continue;
        }
        const XrtExecutionStatus run = xrt_run_embedded_owned_controlled(where, &failure,
            managed_chdir_root, &probe, &root, &control);
        const bool committed = scenario == 3 || scenario == 4;
        FILE *observed = fopen(marker, "rb");
        CHECK((observed != NULL) == committed);
        if (observed) {
            CHECK(fclose(observed) == 0);
#if defined(XR_OS_WINDOWS)
            CHECK(SetCurrentDirectoryW(L".."));
#else
            CHECK(chdir("..") == 0);
#endif
        }
        if (scenario == 4) CHECK(run == XRT_EXECUTION_COMPLETED && probe.changed);
        else {
            XrXirValueStatus expected = XR_XIR_VALUE_CANCELLED;
            CHECK(run == XRT_EXECUTION_FAILURE && !probe.changed && failure.kind == XRT_FAILURE_VALUE &&
                failure.detail.value.status == expected && failure.detail.value.source_id == 1);
        }
        CHECK(probe.polls == expected_polls[scenario] && xrt_value_root_empty(&root));
        xrt_execution_failure_drop(&failure);
    }
    xrt_locations_release(where);
    CHECK(remove(physical_marker) == 0);
#if defined(XR_OS_WINDOWS)
    CHECK(RemoveDirectoryW(wide));
#else
    CHECK(rmdir(directory) == 0);
#endif
}

typedef struct SystemQueryControl {
    int64_t (*query)(uint32_t source);
    unsigned polls, cancel_at;
    int64_t result;
} SystemQueryControl;

static bool system_query_current(void *context) {
    SystemQueryControl *control = context;
    return ++control->polls < control->cancel_at;
}

static void system_query_root(void *context) {
    SystemQueryControl *control = context;
    const int64_t result = control->query(1);
    if (xrt_exec_current()->status == XRT_STATUS_OK) control->result = result;
}

static void managed_host_system_query(int64_t (*query)(uint32_t), bool parent) {
    XrtLocationOwner *where = locations("system-query-control.xr");
    for (unsigned scenario = 1; scenario <= 3; ++scenario) {
        XrtValueRoot root = {0};
        XrtExecutionFailure failure = {0};
        SystemQueryControl call = {.query=query, .cancel_at=scenario == 3 ? UINT32_MAX : scenario, .result=-1};
        const XrtHostExecutionControl control = {system_query_current, &call};
        XrtExecutionStatus status = xrt_run_embedded_owned_controlled(where, &failure, system_query_root, &call,
            &root, &control);
        if (scenario == 3) {
            CHECK(status == XRT_EXECUTION_COMPLETED && !failure.kind && call.result >= 0);
#if defined(XR_OS_POSIX)
            if (parent) CHECK(call.result == (int64_t)getppid());
#endif
            CHECK(parent ? call.polls >= 3 : call.polls == 2);
        } else {
            CHECK(status == XRT_EXECUTION_FAILURE && call.result == -1 && failure.kind == XRT_FAILURE_VALUE &&
                failure.detail.value.source_id == 1 && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
            CHECK(call.polls == scenario);
        }
        CHECK(xrt_value_root_empty(&root));
    }
    xrt_locations_release(where);
}

static int64_t probe_current_process(uint32_t source) {
    return xrt_os_kill(xrt_os_getpid(source), 0, source);
}

static void managed_host_process_probe(void) {
    XrtLocationOwner *where = locations("process-probe-control.xr");
    for (unsigned scenario = 1; scenario <= 3; ++scenario) {
        XrtValueRoot root = {0};
        XrtExecutionFailure failure = {0};
        SystemQueryControl call = {.query=probe_current_process, .cancel_at=scenario == 3 ? UINT32_MAX : scenario, .result=-1};
        const XrtHostExecutionControl control = {system_query_current, &call};
        XrtExecutionStatus status = xrt_run_embedded_owned_controlled(where, &failure, system_query_root, &call,
            &root, &control);
        if (scenario == 3) {
            CHECK(status == XRT_EXECUTION_COMPLETED && !failure.kind && call.result == 1 && call.polls >= 2);
        } else {
            CHECK(status == XRT_EXECUTION_FAILURE && call.result == -1 && failure.kind == XRT_FAILURE_VALUE &&
                failure.detail.value.source_id == 1 && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
            CHECK(call.polls == scenario);
        }
        CHECK(xrt_value_root_empty(&root));
    }
    xrt_locations_release(where);
}

typedef struct LoadAverageProbe {
    XrtBillingOwner *billing;
    XrtManagedFrame *frame;
    XrtManagedHeader *before;
    unsigned scenario, polls;
    bool available, check_request, published, retired;
} LoadAverageProbe;

static bool load_average_current(void *context) {
    LoadAverageProbe *probe = context;
    if (!probe->check_request) return true;
    ++probe->polls;
    return probe->scenario == 0 || probe->scenario == 3 || probe->polls < probe->scenario;
}

/* Store a lookup the way generated code does: owner and tag after return. */
static void host_environment_store(XrtHostNullableOwner *result, XrtManagedHeader *made) {
    xrt_managed_home_replace(&result->owner, made);
    result->present = made != NULL;
}
/* Land a nullable producer the way generated code does: leave on a failure,
 * otherwise store the owner and its tag. */
static void nullable_land(void *row, XrtManagedHeader *made) {
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    host_environment_store(row, made);
}

static void load_average_value(void *context) {
    static const size_t image_offsets[] = {0, offsetof(XrtHostNullableOwner, owner)};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ARRAY_F64, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1},
        {.kind=XRT_VALUE_NULLABLE, .size=sizeof(XrtHostNullableOwner), .alignment=_Alignof(XrtHostNullableOwner),
            .first_owned=1, .owned_count=1, .nullable_element=1, .nullable_payload=offsetof(XrtHostNullableOwner, owner)},
    };
    static const XrtValueImage image = {.types=types, .type_count=2, .owned_offsets=image_offsets, .owned_count=2};
    static const size_t frame_offsets[] = {offsetof(XrtHostNullableOwner, owner),
        sizeof(XrtHostNullableOwner) + offsetof(XrtHostNullableOwner, owner)};
    static const XrtManagedFrameSpec frame = {.slot_count=2, .payload_size=2 * sizeof(XrtHostNullableOwner),
        .payload_alignment=_Alignof(XrtHostNullableOwner), .owned_offsets=frame_offsets};
    LoadAverageProbe *probe = context;
    void *payload = NULL;
    XrtManagedRoot *active = test_root();
    if (!active) return;
    if (!managed_ok(xrt_managed_frame_enter_payload(active, &frame, &probe->frame, &payload))) return;
    XrtHostNullableOwner *result = payload;
    XrtManagedHeader *made = xrt_native_os_loadavg(&image, 2, 1);
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        CHECK(!made);
        return;
    }
    host_environment_store(result, made);
    if (!managed_ok(xrt_managed_slot_borrow(probe->frame, 0, &probe->before))) return;
    probe->available = probe->before != NULL;
    CHECK(*(const unsigned char *)payload == probe->available);
#if defined(XR_OS_LINUX) || defined(XR_OS_MACOS)
    CHECK(probe->before);
#else
    CHECK(!probe->before);
#endif
    probe->check_request = true;
    if (probe->scenario == 3) xrt_billing_owner_fail_after(probe->billing, 0);
    made = xrt_native_os_loadavg(&image, 2, 1);
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        CHECK(!made);
        return;
    }
    host_environment_store(result, made);
    probe->published = true;
}

static void load_average_retirement(void *context) {
    LoadAverageProbe *probe = context;
    XrtManagedHeader *current = NULL, *temporary = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(probe->frame, 0, &current))) return;
    if (!managed_ok(xrt_managed_slot_borrow(probe->frame, 1, &temporary))) return;
    CHECK(!temporary);
    if (!probe->published) CHECK(current == probe->before);
    probe->retired = true;
}

static void managed_host_load_average(void) {
    XrtLocationOwner *where = locations("load-average-control.xr");
    for (unsigned scenario = 0; scenario <= 3; ++scenario) {
        XrtValueRoot root = {0};
        XrtExecutionFailure failure = {0};
        LoadAverageProbe probe = {.scenario=scenario};
        if (!managed_ok(xrt_native_values_prepare(&root, &probe.billing))) return;
        CHECK(xrt_billing_owner_retain(probe.billing));
        const XrtHostExecutionControl control = {load_average_current, &probe};
        const XrtTestRetirementHook retiring = {load_average_retirement, &probe};
#if defined(XR_OS_LINUX) || defined(XR_OS_MACOS)
        if (scenario == 3) {
            VM_FATAL(xrt_run_embedded_test_action(where, &failure, load_average_value, &probe, &root,
                xr_os_io_file_metadata_close, &retiring, &control, (XrtTestActionOptions){0}),
                VALUE_AT(3, "load-average-control.xr"));
            CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
            CHECK(xrt_billing_owner_stats(probe.billing).blocks == 1);
            xrt_billing_owner_drop(probe.billing);
            continue;
        }
#endif
        XrtExecutionStatus status = xrt_run_embedded_test_action(where, &failure, load_average_value, &probe,
            &root, xr_os_io_file_metadata_close, &retiring, &control, (XrtTestActionOptions){0});
        bool succeeded = scenario == 0 || (scenario == 3 && !probe.available);
        CHECK(probe.published == succeeded && probe.retired && xrt_value_root_empty(&root));
        if (succeeded) CHECK(status == XRT_EXECUTION_COMPLETED && !failure.kind && probe.polls == 2);
        else {
            CHECK(status == XRT_EXECUTION_FAILURE && failure.kind == XRT_FAILURE_VALUE &&
                failure.detail.value.source_id == 1);
            CHECK(failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
            CHECK(probe.polls == (scenario == 2 ? 2u : 1u));
        }
        CHECK(xrt_billing_owner_stats(probe.billing).blocks == 1);
        xrt_billing_owner_drop(probe.billing);
        xrt_execution_failure_drop(&failure);
    }
    xrt_locations_release(where);
}

typedef enum HostFileMode {
    HOST_FILE_VALID, HOST_FILE_WRONG_BACKING, HOST_FILE_INVALID_LENGTH,
} HostFileMode;
typedef struct HostFileCall {
    const char *path;
    HostFileMode mode;
} HostFileCall;

static const size_t host_file_image_offset = 0;
static const XrtValueImageType host_file_image_types[] = {
    {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=1,
        .class_storage=XR_NATIVE_DECLARATION_FILE_STORAGE},
};
static const XrtValueImage host_file_image = {.types=host_file_image_types,.type_count=2,
    .owned_offsets=&host_file_image_offset,.owned_count=1};

static void host_file_root(void *context) {
    const HostFileCall *call = context;
    const size_t owner_offset = offsetof(XrtHostNullableOwner, owner);
    const size_t frame_offsets[] = {owner_offset, SIZE_MAX, SIZE_MAX, SIZE_MAX};
    const XrtManagedFrameSpec spec = {.slot_count=4,.payload_size=sizeof(XrtHostNullableOwner),
        .payload_alignment=_Alignof(XrtHostNullableOwner),.owned_offsets=frame_offsets};
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload))) return;
    if (!slot_text(frame, 2, call->path, strlen(call->path))) return;
    XrtManagedHeader *text = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, 2, &text))) return;
    bool invalid_data = call->mode == HOST_FILE_WRONG_BACKING || call->mode == HOST_FILE_INVALID_LENGTH;
    const XrtNativeFileOpen open = {
        .image=&host_file_image,.type=2,.path=(const XrtStringBacking *)text,.append=invalid_data,
    };
    XrtManagedHeader *opened = xrt_native_host_file_open_write(XR_NATIVE_CALLABLE_IO_FILE_OPEN_WRITE, &open, 1);
    CHECK(opened && payload);
    slot_keep(frame, 0, opened);
    if (invalid_data) {
        XrtManagedHeader *file = NULL;
        if (!managed_ok(xrt_managed_slot_borrow(frame, 0, &file))) return;
        XrtManagedHeader *data = text;
        if (call->mode == HOST_FILE_INVALID_LENGTH) {
            const uint8_t byte = 0xff;
            const XrtArrayInput input = {XRT_BACKING_ARRAY_U8,&byte,1};
            slot_keep(frame, 3, xrt_native_array_create(&input, 1));
            data = NULL;
            if (!managed_ok(xrt_managed_slot_borrow(frame, 3, &data))) return;
            XrtArrayBacking *array = (XrtArrayBacking *)data;
            array->length = array->capacity + 1;
        }
        const XrtNativeFileWrite forged = {.image=&host_file_image,.type=2,.file=file,.data=data};
        (void)xrt_native_host_file_write(XR_NATIVE_CALLABLE_IO_FILE_WRITE, &forged, 1);
        CHECK(false);
    }
    const XrtPlace owner = {.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    const XrtPlace alias = {.frame=frame,.slot=3,.nulls=XRT_PLACE_NONNULL};
    if (!managed_ok(xrt_place_copy_replace(alias, owner, NULL))) return;
    if (!managed_ok(xrt_managed_slot_drop(frame, 0))) return;
#if defined(XR_OS_WINDOWS)
    HANDLE probe = CreateFileA(call->path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(probe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION);
#endif
    if (!managed_ok(xrt_managed_slot_drop(frame, 3))) return;
#if defined(XR_OS_WINDOWS)
    probe = CreateFileA(call->path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(probe != INVALID_HANDLE_VALUE && CloseHandle(probe));
#endif
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void managed_host_file(void) {
    XrtLocationOwner *owner = locations("host-file.xr");
    char path[64];
#if defined(XR_OS_WINDOWS)
    unsigned long process = GetCurrentProcessId();
#else
    unsigned long process = (unsigned long)getpid();
#endif
    CHECK(snprintf(path, sizeof(path), "native-execution-owned-file-%lu.dat", process) < (int)sizeof(path));
    FILE *seed;
    if (vm_death_name) {
        CHECK(strlen(vm_death_argument) < sizeof(path));
        memcpy(path, vm_death_argument, strlen(vm_death_argument) + 1);
    } else {
        seed = fopen(path, "wbx");
        CHECK(seed && fputs("keep", seed) >= 0 && fclose(seed) == 0);
    }
    XrtValueRoot root = {0};
    const HostFileMode invalid[] = {HOST_FILE_WRONG_BACKING, HOST_FILE_INVALID_LENGTH};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        HostFileCall call = {path,invalid[i]};
        XrtExecutionFailure failure = {0};
        if (invalid[i] == HOST_FILE_WRONG_BACKING) {
            VM_FATAL_ARG(xrt_run_embedded_owned(owner, &failure, host_file_root, &call, &root),
                VALUE_AT(1, "host-file.xr"), path);
        } else {
            VM_FATAL_ARG(xrt_run_embedded_owned(owner, &failure, host_file_root, &call, &root),
                VALUE_AT(1, "host-file.xr"), path);
        }
        seed = fopen(path, "rb");
        char content[5] = {0};
        CHECK(seed && fread(content, 1, 4, seed) == 4 && !strcmp(content, "keep") &&
            fgetc(seed) == EOF && fclose(seed) == 0);
    }
    CHECK(!vm_death_name);
    HostFileCall valid = {path,HOST_FILE_VALID};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, host_file_root, &valid, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root) && remove(path) == 0);
    xrt_locations_release(owner);
}

static XrtManagedHeader *host_file_borrow(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, slot, &owner) == XRT_MANAGED_OK);
    return owner;
}

static void check_file_read_result(XrtHostFileRead read, bool present) {
    CHECK(read.managed == XRT_MANAGED_OK && read.host == XR_OS_IO_OK && read.present == present);
}

/* Each leaf returns its owner; like generated code, keep it in one slot. A
 * refusal or failure returns none and leaves the slot alone. */
static XrtHostFileOpen file_open_into(XrtManagedFrame *frame, size_t slot, XrtBoundClass binding,
    const XrOsIoPolicy *policy, const XrtStringBacking *name, bool write) {
    XrtManagedHeader *made = NULL;
    XrtHostFileOpen opened = write ? xrt_host_file_open_write(binding, policy, name, true, 0, &made) :
        xrt_host_file_open_read(binding, policy, name, 0, &made);
    CHECK(opened.opened == (made != NULL));
    slot_keep(frame, slot, made);
    return opened;
}

static XrtHostFileRead file_read_into(XrtManagedFrame *frame, size_t slot, XrtBoundClass binding,
    const XrtManagedHeader *file, const XrtBackingTypes *types, int64_t max_bytes) {
    XrtManagedHeader *made = NULL;
    XrtHostFileRead read = xrt_host_file_read(binding, file, types, max_bytes, 0, &made);
    CHECK(read.present == (made != NULL));
    slot_keep(frame, slot, made);
    return read;
}

static void check_file_read_bytes(XrtManagedFrame *frame, size_t slot, const uint8_t *bytes,
    size_t length, size_t capacity) {
    const XrtManagedHeader *owner = host_file_borrow(frame, slot);
    CHECK(xrt_backing_array_matches(owner, XRT_BACKING_ARRAY_U8));
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    CHECK(array->length == length && array->capacity == capacity);
    CHECK(!length || !memcmp(array->elements, bytes, length));
}

typedef struct HostFileReadPublicationCall {
    const char *path;
    const uint8_t *bytes;
    size_t length;
} HostFileReadPublicationCall;

static void host_file_read_publication(void *context) {
    const HostFileReadPublicationCall *call = context;
    enum { READER, RESULT, PATH, MISSING, SLOT_COUNT };
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtValueRoot *execution = xrt_value_root_current(1);
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *backings = NULL;
    if (!managed_ok(xrt_native_values_prepare(execution, &billing))) return;
    if (!managed_ok(xrt_native_values_backings(execution, &backings))) return;
    XrtValueImagePlans *plans = NULL;
    XrtBoundClass binding = {0};
    if (!managed_ok(xrt_value_image_bind(billing, &host_file_image, (XrtManagedLease){0}, &plans))) return;
    if (!managed_ok(xrt_value_image_class(plans, 2, &binding))) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, SLOT_COUNT, &frame))) return;
    if (!managed_ok(SLOT_INTO(frame, PATH, xrt_string_backing_create(backings, call->path, strlen(call->path), 0, &slot_out)))) return;
    const XrtStringBacking *path = (const XrtStringBacking *)host_file_borrow(frame, PATH);
    XrtManagedHeader *made = NULL;
    XrtHostFileOpen opened = xrt_host_file_open_current(binding, path, false, false, 1, &made);
    CHECK(opened.managed == XRT_MANAGED_OK && opened.host == XR_OS_IO_OK && opened.opened && made);
    slot_keep(frame, READER, made);
    const XrtManagedHeader *reader = host_file_borrow(frame, READER);

    /* Typed failures return no owner and leave the real file at its offset. */
    xrt_billing_owner_fail_after(billing, 0);
    made = NULL;
    XrtHostFileRead read = xrt_host_file_read(binding, reader, backings, 8, 1, &made);
    CHECK(read.managed == XRT_MANAGED_OOM && read.host == XR_OS_IO_OK && !read.present && !made);
    opened = xrt_host_file_open_current(binding, path, false, false, 1, &made);
    CHECK(opened.managed == XRT_MANAGED_OOM && !opened.opened && !made);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);

    check_file_read_result(file_read_into(frame, RESULT, binding, reader, backings, 2), true);
    check_file_read_bytes(frame, RESULT, call->bytes, 2, 2);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, backings, 8), true);
    check_file_read_bytes(frame, RESULT, call->bytes + 2, call->length - 2, 8);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, backings, -1), false);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, backings, 8), true);
    check_file_read_bytes(frame, RESULT, NULL, 0, 8);

    char missing[96];
    int length = snprintf(missing, sizeof(missing), "%s/no-entry", call->path);
    CHECK(length > 0 && (size_t)length < sizeof(missing));
    if (!managed_ok(SLOT_INTO(frame, MISSING, xrt_string_backing_create(backings, missing, (size_t)length, 0, &slot_out)))) return;
    const XrtStringBacking *missing_path = (const XrtStringBacking *)host_file_borrow(frame, MISSING);
    opened = xrt_host_file_open_current(binding, missing_path, false, false, 1, &made);
    CHECK(opened.managed == XRT_MANAGED_OK && opened.host == XR_OS_IO_OK && !opened.opened && !made);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
    xrt_value_image_drop(&plans);
}

enum {
    READ_ABI_RECORD = 1, READ_ABI_FILE, READ_ABI_OTHER_FILE, READ_ABI_NULL_FILE, READ_ABI_NULL_OTHER,
    READ_ABI_BYTES, READ_ABI_NULL_BYTES, READ_ABI_INTS, READ_ABI_NULL_INTS,
};
static const size_t file_read_abi_owned[] = {0, offsetof(XrtHostNullableOwner, owner)};
static const XrtValueImageType file_read_abi_types[] = {
    {.kind=XRT_VALUE_RECORD,.size=1,.alignment=1},
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=READ_ABI_RECORD,
        .class_storage=XR_NATIVE_DECLARATION_FILE_STORAGE},
    {.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1,.element=READ_ABI_RECORD,
        .class_storage=XR_NATIVE_DECLARATION_FILE_STORAGE},
    {.kind=XRT_VALUE_NULLABLE,.size=sizeof(XrtHostNullableOwner),.alignment=_Alignof(XrtHostNullableOwner),
        .first_owned=1,.owned_count=1,.nullable_element=READ_ABI_FILE,.nullable_payload=offsetof(XrtHostNullableOwner, owner)},
    {.kind=XRT_VALUE_NULLABLE,.size=sizeof(XrtHostNullableOwner),.alignment=_Alignof(XrtHostNullableOwner),
        .first_owned=1,.owned_count=1,.nullable_element=READ_ABI_OTHER_FILE,.nullable_payload=offsetof(XrtHostNullableOwner, owner)},
    {.kind=XRT_VALUE_ARRAY_U8,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
    {.kind=XRT_VALUE_NULLABLE,.size=sizeof(XrtHostNullableOwner),.alignment=_Alignof(XrtHostNullableOwner),
        .first_owned=1,.owned_count=1,.nullable_element=READ_ABI_BYTES,.nullable_payload=offsetof(XrtHostNullableOwner, owner)},
    {.kind=XRT_VALUE_ARRAY_I64,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
    {.kind=XRT_VALUE_NULLABLE,.size=sizeof(XrtHostNullableOwner),.alignment=_Alignof(XrtHostNullableOwner),
        .first_owned=1,.owned_count=1,.nullable_element=READ_ABI_INTS,.nullable_payload=offsetof(XrtHostNullableOwner, owner)},
};
static const XrtValueImage file_read_abi_image = {.types=file_read_abi_types,.type_count=READ_ABI_NULL_INTS,
    .owned_offsets=file_read_abi_owned,.owned_count=2};
enum { FILE_ABI_RESULT, FILE_ABI_PATH, FILE_ABI_SLOTS };
static const size_t file_read_abi_offsets[] = {offsetof(XrtHostNullableOwner, owner), SIZE_MAX};
static const XrtManagedFrameSpec file_read_abi_frame = {
    .slot_count=FILE_ABI_SLOTS, .payload_size=sizeof(XrtHostNullableOwner),
        .payload_alignment=_Alignof(XrtHostNullableOwner), .owned_offsets=file_read_abi_offsets};

typedef enum HostFileReadAbiFault {
    READ_ABI_STANDARD_INDEX, READ_ABI_READ_OOM,
} HostFileReadAbiFault;

typedef struct HostFileReadAbiCall {
    XrtModuleState *state;
    const XrtManagedHeader *reader;
    HostFileReadAbiFault fault;
} HostFileReadAbiCall;

static void host_file_read_abi_fault(void *context) {
    HostFileReadAbiCall *call = context;
    CHECK(test_root());
    XrtValueRoot *execution = xrt_value_root_current(1);
    xrt_native_values_use_state(execution, call->state, &file_read_abi_image);
    if (call->fault == READ_ABI_STANDARD_INDEX) {
        (void)xrt_native_host_file_standard(XR_NATIVE_CALLABLE_IO_FILE_STANDARD,
            &file_read_abi_image, READ_ABI_FILE, 3, 1);
        CHECK(false);
    }
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    if (!managed_ok(xrt_native_values_prepare(execution, &billing))) return;
    if (!managed_ok(xrt_native_values_backings(execution, &types))) return;
    xrt_billing_owner_fail_after(billing, 0);
    const XrtNativeFileRead read = {
        .image=&file_read_abi_image,.type=READ_ABI_FILE,.result_type=READ_ABI_NULL_BYTES,
        .file=call->reader,.max_bytes=1,
    };
    (void)xrt_native_host_file_read(XR_NATIVE_CALLABLE_IO_FILE_READ, &read, 1);
    CHECK(false);
}

static void host_file_read_native_abi(void *context) {
    const HostFileReadPublicationCall *call = context;
    XrtValueRoot *execution = xrt_value_root_current(1);
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(execution, &billing))) return;
    const XrtModuleSpec module = {0};
    const XrtModuleSlotSpec module_slot = {0, READ_ABI_FILE, 0, 0, sizeof(void *), _Alignof(void *)};
    const XrtModuleLayoutSpec module_spec = {&file_read_abi_image, &module, 1, NULL, 0, &module_slot, 1,
        sizeof(void *), _Alignof(void *)};
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    if (!managed_ok(xrt_module_layout_new(billing, &module_spec, (XrtManagedLease){0}, &layout))) return;
    if (!managed_ok(xrt_module_state_new(layout, billing, &state))) return;
    xrt_module_layout_drop(&layout);
    xrt_native_values_use_state(execution, state, &file_read_abi_image);

    XrtManagedFrame *file_frame = NULL, *read_frame = NULL;
    void *file_payload = NULL, *read_payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &file_read_abi_frame, &file_frame, &file_payload))) return;
    if (!slot_text(file_frame, FILE_ABI_PATH, call->path, strlen(call->path))) return;
    const XrtManagedHeader *path = host_file_borrow(file_frame, FILE_ABI_PATH);
    const XrtNativeFileOpenRead open = {.image=&file_read_abi_image,.type=READ_ABI_FILE,
        .result_type=READ_ABI_NULL_FILE,.path=path};
    slot_keep(file_frame, FILE_ABI_RESULT, xrt_native_host_file_open_read(XR_NATIVE_CALLABLE_IO_FILE_OPEN, &open, 1));
    const XrtManagedHeader *reader = host_file_borrow(file_frame, FILE_ABI_RESULT);
    CHECK(file_payload && reader);

    XrtLocationOwner *location = locations("file-read-abi-fault.xr");
    for (int fault = READ_ABI_STANDARD_INDEX; fault <= READ_ABI_READ_OOM; ++fault) {
        HostFileReadAbiCall rejected = {state, reader, (HostFileReadAbiFault)fault};
        XrtExecutionFailure failure = {0};
        XrtValueRoot inner = {0};
        if (fault == READ_ABI_READ_OOM) {
            VM_FATAL_ARG(xrt_run_embedded_owned(location, &failure, host_file_read_abi_fault, &rejected, &inner),
                VALUE_AT(3, "file-read-abi-fault.xr"), call->path);
        } else {
            VM_FATAL_ARG(xrt_run_embedded_owned(location, &failure, host_file_read_abi_fault, &rejected, &inner),
                VALUE_AT(1, "file-read-abi-fault.xr"), call->path);
        }
    }
    xrt_locations_release(location);

    /* The caller's live reader still starts at the first byte. */
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &file_read_abi_frame, &read_frame, &read_payload))) return;
    XrtNativeFileRead read = {.image=&file_read_abi_image,.type=READ_ABI_FILE,
        .result_type=READ_ABI_NULL_BYTES,.file=reader,.max_bytes=2};
    slot_keep(read_frame, FILE_ABI_RESULT, xrt_native_host_file_read(XR_NATIVE_CALLABLE_IO_FILE_READ, &read, 1));
    CHECK(read_payload);
    check_file_read_bytes(read_frame, FILE_ABI_RESULT, call->bytes, 2, 2);
    read.max_bytes = 8;
    slot_keep(read_frame, FILE_ABI_RESULT, xrt_native_host_file_read(XR_NATIVE_CALLABLE_IO_FILE_READ, &read, 1));
    check_file_read_bytes(read_frame, FILE_ABI_RESULT, call->bytes + 2, call->length - 2, 8);
    slot_keep(read_frame, FILE_ABI_RESULT, xrt_native_host_file_read(XR_NATIVE_CALLABLE_IO_FILE_READ, &read, 1));
    check_file_read_bytes(read_frame, FILE_ABI_RESULT, NULL, 0, 8);
    CHECK(xrt_native_host_file_close(XR_NATIVE_CALLABLE_IO_FILE_CLOSE, &file_read_abi_image, READ_ABI_FILE, reader, 1));
    CHECK(!xrt_native_host_file_read(XR_NATIVE_CALLABLE_IO_FILE_READ, &read, 1));

    if (!managed_ok(xrt_managed_frame_leave(root, read_frame))) return;
    if (!managed_ok(xrt_managed_frame_leave(root, file_frame))) return;
    xrt_module_state_drop(&state);
}

static void managed_standard_files(XrtManagedRoot *root, XrtBillingOwner *billing,
    XrtBoundClass binding, const XrtBackingTypes *backings) {
    enum { STREAM, RESULT, TEXT, SLOT_COUNT };
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, SLOT_COUNT, &frame) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, TEXT, xrt_string_backing_create(backings, "x", 1, 0, &slot_out)) == XRT_MANAGED_OK);
    XrtManagedHeader *text = host_file_borrow(frame, TEXT);
    CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, 0, &slot_out)) == XRT_MANAGED_OK);
    XrtManagedHeader *input = host_file_borrow(frame, STREAM);
    CHECK(input && !xrt_billing_finalizer_count(billing));
    bool flushed = false;
    CHECK(xrt_host_file_flush(binding, text, &flushed, 0) == XR_OS_IO_BAD_ARGUMENT && !flushed);
    CHECK(xrt_host_file_flush(binding, input, NULL, 0) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xrt_host_file_flush(binding, input, &flushed, 0) == XR_OS_IO_OK && flushed);
    int64_t written = 42;
    XrtHostFileWriteInput write = {.file=input,.data=text};
    CHECK(xrt_host_file_write(binding, XR_NATIVE_HOST_FILE_WRITE_STRING, write, &written, 0) == XR_OS_IO_OK);
    CHECK(written == -1);
    check_file_read_result(file_read_into(frame, RESULT, binding, input, backings, 0), true);
    check_file_read_bytes(frame, RESULT, NULL, 0, 0);
    XrtManagedHeader *prior = host_file_borrow(frame, RESULT);

    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, -1, &slot_out)) == XRT_MANAGED_ARGUMENT);
    CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, 3, &slot_out)) == XRT_MANAGED_ARGUMENT);
    CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, INT64_MAX, &slot_out)) == XRT_MANAGED_ARGUMENT);
    CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, 1, &slot_out)) == XRT_MANAGED_OOM);
    XrtHostFileRead failed = file_read_into(frame, RESULT, binding, input, backings, 1);
    CHECK(failed.managed == XRT_MANAGED_OOM && failed.host == XR_OS_IO_OK && !failed.present);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
    CHECK(host_file_borrow(frame, STREAM) == input && host_file_borrow(frame, RESULT) == prior);

    /* A retained alias shares close with its wrapper. A new wrapper for the
     * same process stream remains usable after the old one is dropped. */
    CHECK(xrt_managed_retain(input));
    bool closed = false;
    CHECK(xrt_host_file_close(binding, host_file_borrow(frame, STREAM), &closed) == XRT_MANAGED_OK);
    CHECK(closed && xrt_host_file_flush(binding, input, &flushed, 0) == XR_OS_IO_OK && !flushed);
    check_file_read_result(file_read_into(frame, RESULT, binding, input, backings, 0), false);
    CHECK(host_file_borrow(frame, RESULT) == prior);
    CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, 0, &slot_out)) == XRT_MANAGED_OK);
    CHECK(host_file_borrow(frame, STREAM) != input);
    CHECK(xrt_host_file_close(binding, input, &closed) == XRT_MANAGED_OK);
    CHECK(closed);
    xrt_managed_drop(input);
    check_file_read_result(file_read_into(frame, RESULT, binding, host_file_borrow(frame, STREAM), backings, 0), true);

    for (int stream = 1; stream <= 2; ++stream) {
        CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, stream, &slot_out)) == XRT_MANAGED_OK);
        XrtManagedHeader *output = host_file_borrow(frame, STREAM);
        CHECK(!xrt_billing_finalizer_count(billing));
        CHECK(xrt_host_file_flush(binding, output, &flushed, 0) == XR_OS_IO_OK && flushed);
        prior = host_file_borrow(frame, RESULT);
        check_file_read_result(file_read_into(frame, RESULT, binding, output, backings, 1), false);
        CHECK(host_file_borrow(frame, RESULT) == prior);
        write.file = output;
        write.offset = 1;
        CHECK(xrt_host_file_write(binding, XR_NATIVE_HOST_FILE_WRITE_STRING, write, &written, 0) == XR_OS_IO_OK);
        CHECK(!written);
        CHECK(xrt_host_file_close(binding, output, &closed) == XRT_MANAGED_OK);
        CHECK(closed && xrt_host_file_flush(binding, output, &flushed, 0) == XR_OS_IO_OK && !flushed);
        CHECK(xrt_host_file_write(binding, XR_NATIVE_HOST_FILE_WRITE_STRING, write, &written, 0) == XR_OS_IO_OK);
        CHECK(written == -1);
        CHECK(SLOT_INTO(frame, STREAM, xrt_host_file_standard(binding, stream, &slot_out)) == XRT_MANAGED_OK);
        CHECK(xrt_host_file_flush(binding, host_file_borrow(frame, STREAM), &flushed, 0) == XR_OS_IO_OK && flushed);
    }
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(!xrt_billing_finalizer_count(billing));
}

static void managed_host_file_read(void) {
    enum { PATH, READER, WRITER, RESULT, DIRECTORY_PATH, DIRECTORY, SLOT_COUNT };
    const uint8_t bytes[] = {0, 127, 128, 255, 10};
    char path[64];
#if defined(XR_OS_WINDOWS)
    unsigned long process = GetCurrentProcessId();
#else
    unsigned long process = (unsigned long)getpid();
#endif
    int length = snprintf(path, sizeof(path), "native-execution-read-file-%lu.dat", process);
    CHECK(length > 0 && (size_t)length < sizeof(path));
    FILE *seed = fopen(path, "wbx");
    CHECK(seed && fwrite(bytes, 1, sizeof(bytes), seed) == sizeof(bytes) && fclose(seed) == 0);

    XrtBillingOwner *billing = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing) == XRT_MANAGED_OK);
    XrtValueImagePlans *plans = NULL;
    CHECK(xrt_value_image_bind(billing, &host_file_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
    XrtBoundClass binding = {0};
    CHECK(xrt_value_image_class(plans, 2, &binding) == XRT_MANAGED_OK);
    XrtBackingTypes backings = {0};
    CHECK(xrt_backing_types_init(billing, &backings) == XRT_MANAGED_OK);
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_root_new(billing, &root) == XRT_MANAGED_OK);
    managed_standard_files(root, billing, binding, &backings);
    CHECK(xrt_managed_frame_enter(root, SLOT_COUNT, &frame) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, PATH, xrt_string_backing_create(&backings, path, (size_t)length, 0, &slot_out)) == XRT_MANAGED_OK);
    const XrtStringBacking *name = (const XrtStringBacking *)host_file_borrow(frame, PATH);
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    XrtHostFileOpen opened = file_open_into(frame, READER, binding, &policy, name, false);
    CHECK(opened.managed == XRT_MANAGED_OK && opened.host == XR_OS_IO_OK && opened.opened);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    opened = file_open_into(frame, WRITER, binding, &policy, name, true);
    CHECK(opened.managed == XRT_MANAGED_OK && opened.host == XR_OS_IO_OK && opened.opened);
    CHECK(xrt_billing_finalizer_count(billing) == 2);
    XrtManagedHeader *reader = host_file_borrow(frame, READER), *writer = host_file_borrow(frame, WRITER);
    bool flushed = false;
    CHECK(xrt_host_file_flush(binding, reader, &flushed, 0) == XR_OS_IO_OK && flushed);
    CHECK(xrt_host_file_flush(binding, writer, &flushed, 0) == XR_OS_IO_OK && flushed);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 1);
    opened = file_open_into(frame, READER, binding, &policy, name, false);
    CHECK(opened.managed == XRT_MANAGED_OK && opened.host == XR_OS_IO_OUT_OF_MEMORY && !opened.opened);
    CHECK(xrt_billing_finalizer_count(billing) == 2);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks && after.allocations == before.allocations + 1);
    CHECK(host_file_borrow(frame, READER) == reader);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);

    check_file_read_result(file_read_into(frame, RESULT, binding, writer, &backings, 0), true);
    check_file_read_bytes(frame, RESULT, NULL, 0, 0);
    XrtManagedHeader *prior = host_file_borrow(frame, RESULT);
    before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    XrtHostFileRead failed = file_read_into(frame, RESULT, binding, reader, &backings, 2);
    CHECK(failed.managed == XRT_MANAGED_OOM && failed.host == XR_OS_IO_OK && !failed.present);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, -1), false);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, (int64_t)INT32_MAX + 1), false);
    check_file_read_result(file_read_into(frame, RESULT, binding, writer, &backings, 2), false);
    after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks && after.allocations == before.allocations);
    CHECK(host_file_borrow(frame, RESULT) == prior);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);

    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, 0), true);
    check_file_read_bytes(frame, RESULT, NULL, 0, 0);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, 2), true);
    check_file_read_bytes(frame, RESULT, bytes, 2, 2);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, 8), true);
    check_file_read_bytes(frame, RESULT, bytes + 2, sizeof(bytes) - 2, 8);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, 8), true);
    check_file_read_bytes(frame, RESULT, NULL, 0, 8);

    bool closed = false;
    CHECK(xrt_host_file_close(binding, reader, &closed) == XRT_MANAGED_OK && closed);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_host_file_close(binding, reader, &closed) == XRT_MANAGED_OK && closed);
    CHECK(xrt_billing_finalizer_count(billing) == 1);
    CHECK(xrt_host_file_flush(binding, reader, &flushed, 0) == XR_OS_IO_OK && !flushed);
    prior = host_file_borrow(frame, RESULT);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, 0), false);
    check_file_read_result(file_read_into(frame, RESULT, binding, reader, &backings, 1), false);
    CHECK(host_file_borrow(frame, RESULT) == prior);

    CHECK(SLOT_INTO(frame, DIRECTORY_PATH, xrt_string_backing_create(&backings, ".", 1, 0, &slot_out)) == XRT_MANAGED_OK);
    const XrtStringBacking *directory = (const XrtStringBacking *)host_file_borrow(frame, DIRECTORY_PATH);
    opened = file_open_into(frame, DIRECTORY, binding, &policy, directory, false);
    CHECK(opened.managed == XRT_MANAGED_OK && opened.host == XR_OS_IO_OK);
#if defined(XR_OS_WINDOWS)
    CHECK(!opened.opened);
#else
    CHECK(opened.opened);
    before = xrt_billing_owner_stats(billing);
    check_file_read_result(file_read_into(frame, RESULT, binding, host_file_borrow(frame, DIRECTORY), &backings, 1), false);
    after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks && after.allocations == before.allocations + 1);
    CHECK(host_file_borrow(frame, RESULT) == prior);
#endif

    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(!xrt_billing_finalizer_count(billing));
    CHECK(xrt_managed_root_destroy(&root) == XRT_MANAGED_OK);
    xrt_backing_types_drop(&backings);
    xrt_value_image_drop(&plans);
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    HostFileReadPublicationCall publication = {path, bytes, sizeof(bytes)};
    XrtLocationOwner *owner = locations("host-file-read.xr");
    XrtValueRoot execution = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, host_file_read_publication, &publication, &execution) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&execution));
    CHECK(xrt_run_embedded_owned(owner, &failure, host_file_read_native_abi, &publication, &execution) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&execution));
    xrt_locations_release(owner);
    CHECK(remove(path) == 0);
}

static void host_environment_fixture_set(const char *name, const char *value) {
#if defined(XR_OS_WINDOWS)
    wchar_t wide_name[64], wide_value[32];
    CHECK(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide_name, 64) > 0);
    if (value)
        CHECK(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, wide_value, 32) > 0);
    CHECK(SetEnvironmentVariableW(wide_name, value ? wide_value : NULL));
#else
    CHECK((value ? setenv(name, value, 1) : unsetenv(name)) == 0);
#endif
}

#if !defined(XR_OS_WINDOWS)
static const char posix_environment_key[] = "XRAY_TEST_OWNED_ENVIRONMENT";
static const char posix_environment_value[] = "map-aot-\xc3\xa9";

static bool posix_environment_current(void *context) {
    (void)context;
    return true;
}

static bool posix_environment_cancelled(void *context) {
    (void)context;
    return false;
}

typedef struct PosixEnvironmentWriter {
    XrOsIoPolicy policy;
    atomic_bool start;
} PosixEnvironmentWriter;

static void *posix_environment_overwrite(void *context) {
    PosixEnvironmentWriter *writer = context;
    while (!atomic_load_explicit(&writer->start, memory_order_acquire)) xr_thread_yield();
    for (unsigned i = 0; i < 256; ++i) {
        bool applied = false;
        const char *value = i % 2 ? posix_environment_value : "";
        CHECK(xr_os_io_environment_set(&writer->policy, posix_environment_key,
            value, posix_environment_current, &applied) == XR_OS_IO_OK && applied);
    }
    return NULL;
}

static void posix_environment_check_snapshot(const XrOsIoPolicy *policy);

static void posix_environment_mutation(void) {
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing) == XRT_MANAGED_OK);
    PosixEnvironmentWriter writer = {.policy=xrt_host_io_policy(billing)};
    XrOsIoPolicy *policy = &writer.policy;
    const XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    bool applied = false;
    char original[] = "hello-aot";
    CHECK(xr_os_io_environment_set(policy, posix_environment_key, original,
        posix_environment_current, &applied) == XR_OS_IO_OK && applied);
    original[0] = '?';
    CHECK(!strcmp(getenv(posix_environment_key), "hello-aot"));

    char *owned = NULL;
    CHECK(xr_os_io_environment_get(policy, posix_environment_key, &owned) == XR_OS_IO_OK);
    CHECK(owned && !strcmp(owned, "hello-aot"));
    CHECK(xr_os_io_environment_set(policy, posix_environment_key, "discard",
        posix_environment_cancelled, &applied) == XR_OS_IO_CANCELLED && applied);
    CHECK(xr_os_io_environment_set(policy, posix_environment_key, "\xff",
        posix_environment_current, &applied) == XR_OS_IO_BAD_ARGUMENT && applied);
    CHECK(xr_os_io_environment_set(policy, "invalid=name", "discard",
        posix_environment_current, &applied) == XR_OS_IO_OK && !applied);
    CHECK(xr_os_io_environment_set(policy, "", "discard",
        posix_environment_current, &applied) == XR_OS_IO_OK && !applied);
    CHECK(!strcmp(getenv(posix_environment_key), "hello-aot"));

    CHECK(xr_os_io_environment_set(policy, posix_environment_key, "",
        posix_environment_current, &applied) == XR_OS_IO_OK && applied);
    char *empty = NULL;
    CHECK(xr_os_io_environment_get(policy, posix_environment_key, &empty) == XR_OS_IO_OK);
    CHECK(empty && !*empty);
    policy->free(policy->context, empty);

    xr_thread_t worker;
    CHECK(xr_thread_create(&worker, posix_environment_overwrite, &writer));
    atomic_store_explicit(&writer.start, true, memory_order_release);
    for (unsigned i = 0; i < 256; ++i) {
        char *value = NULL;
        CHECK(xr_os_io_environment_get(policy, posix_environment_key, &value) == XR_OS_IO_OK);
        CHECK(value && (!*value || !strcmp(value, posix_environment_value)));
        policy->free(policy->context, value);
        if (!(i % 8)) posix_environment_check_snapshot(policy);
    }
    CHECK(xr_thread_join(worker, NULL) == 0);
    CHECK(!strcmp(getenv(posix_environment_key), posix_environment_value));
    CHECK(!strcmp(owned, "hello-aot"));
    policy->free(policy->context, owned);

    xrt_billing_owner_fail_after(billing, 0);
    char *unpublished = NULL;
    CHECK(xr_os_io_environment_get(policy, posix_environment_key, &unpublished) == XR_OS_IO_OUT_OF_MEMORY);
    CHECK(!unpublished && !strcmp(getenv(posix_environment_key), posix_environment_value));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingOwner *limited = NULL;
    CHECK(xrt_billing_owner_new(NULL, baseline.bytes, &limited) == XRT_MANAGED_OK);
    XrOsIoPolicy limited_policy = xrt_host_io_policy(limited);
    CHECK(xr_os_io_environment_get(&limited_policy, posix_environment_key, &unpublished) == XR_OS_IO_MEMORY_LIMIT);
    CHECK(!unpublished && !strcmp(getenv(posix_environment_key), posix_environment_value));
    xrt_billing_owner_drop(limited);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(xr_os_io_environment_set(policy, posix_environment_key, NULL,
            posix_environment_current, &applied) == XR_OS_IO_OK && applied);
        CHECK(xr_os_io_environment_get(policy, posix_environment_key, &unpublished) == XR_OS_IO_NOT_FOUND);
        CHECK(!unpublished && !getenv(posix_environment_key));
    }
    const XrtBillingStats final = xrt_billing_owner_stats(billing);
    CHECK(final.blocks == baseline.blocks && final.bytes == baseline.bytes);
    xrt_billing_owner_drop(billing);
}
#endif

static XrtManagedHeader *host_environment_slot(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, slot, &owner) == XRT_MANAGED_OK);
    return owner;
}

static void host_environment_value(const XrtManagedHeader *owner, const char *expected) {
    CHECK(xrt_backing_string_matches(owner));
    const XrtStringBacking *value = (const XrtStringBacking *)owner;
    CHECK(value->length == strlen(expected) && !memcmp(value->bytes, expected, value->length));
}

static XrtHostStringLookup host_environment_into(XrtManagedFrame *frame, size_t slot, XrtBillingOwner *billing,
    const XrtBackingTypes *types, const XrtManagedHeader *name) {
    XrtManagedHeader *made = NULL;
    XrtHostStringLookup got = xrt_host_optional_string_read(billing, types, XR_NATIVE_CALLABLE_OS_GETENV, name, 1, &made);
    CHECK(got.present == (made != NULL));
    slot_keep(frame, slot, made);
    return got;
}

static void host_environment_publication(void *context) {
    const char *key = context;
    enum { RESULT, STAGE, NAME, SLOT_COUNT };
    static const size_t owned[] = {0, offsetof(XrtHostNullableOwner, owner)};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING,.size=sizeof(void *),.alignment=_Alignof(void *),.owned_count=1},
        {.kind=XRT_VALUE_NULLABLE,.size=sizeof(XrtHostNullableOwner),.alignment=_Alignof(XrtHostNullableOwner),
            .owned_count=1,.first_owned=1,.nullable_element=1,.nullable_payload=offsetof(XrtHostNullableOwner, owner)},
    };
    static const XrtValueImage image = {.types=types,.type_count=2,.owned_offsets=owned,.owned_count=2};
    const size_t owner = offsetof(XrtHostNullableOwner, owner);
    const size_t offsets[] = {owner, sizeof(XrtHostNullableOwner) + owner, SIZE_MAX};
    const XrtManagedFrameSpec spec = {.slot_count=SLOT_COUNT, .payload_size=2 * sizeof(XrtHostNullableOwner),
        .payload_alignment=_Alignof(XrtHostNullableOwner), .owned_offsets=offsets};
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &spec, &frame, &payload))) return;
    if (!slot_text(frame, NAME, key, strlen(key))) return;
    const XrtManagedHeader *name = host_environment_slot(frame, NAME);
    XrtHostNullableOwner *result = payload;
    uint8_t *tag = &result->present;
    const XrtNativeHostStringLookup call = {&image, 2, name};

    host_environment_fixture_set(key, "present");
    XrtManagedHeader *value = xrt_native_host_optional_string_query(XR_NATIVE_CALLABLE_OS_GETENV, &call, 1);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    host_environment_store(result, value);
    const XrtManagedHeader *prior = host_environment_slot(frame, RESULT);
    CHECK(*tag == 1 && !host_environment_slot(frame, STAGE));
    host_environment_value(prior, "present");
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(xrt_value_root_current(1), &billing))) return;
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    XrtManagedHeader *made = NULL;
    XrtHostStringLookup rejected = {0};
    if (xrt_execution_host_control()) {
        rejected = xrt_host_optional_string_lookup(XR_NATIVE_CALLABLE_OS_SYSTEM_USERNAME, NULL, 1, &made);
        CHECK(rejected.managed == XRT_MANAGED_OK && rejected.host == XR_OS_IO_CANCELLED && !made);
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(after.bytes == before.bytes && after.blocks == before.blocks && !host_environment_slot(frame, STAGE));
        CHECK(*tag == 1 && host_environment_slot(frame, RESULT) == prior);
    }
    xrt_billing_owner_fail_after(billing, 0);
    rejected = xrt_host_optional_string_lookup(XR_NATIVE_CALLABLE_OS_GETENV, name, 1, &made);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(rejected.host == XR_OS_IO_OUT_OF_MEMORY && !made && *tag == 1 && host_environment_slot(frame, RESULT) == prior);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks && !host_environment_slot(frame, STAGE));

    xrt_billing_owner_fail_after(billing, 0);
    VM_FATAL(xrt_native_host_optional_string_query(XR_NATIVE_CALLABLE_OS_GETENV, &call, 1),
        VALUE_AT(3, "host-environment.xr"));
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks && !host_environment_slot(frame, STAGE));
    CHECK(*tag == 1 && host_environment_slot(frame, RESULT) == prior);

    host_environment_fixture_set(key, "");
    value = xrt_native_host_optional_string_query(XR_NATIVE_CALLABLE_OS_GETENV, &call, 1);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    host_environment_store(result, value);
    CHECK(*tag == 1 && !host_environment_slot(frame, STAGE));
    host_environment_value(host_environment_slot(frame, RESULT), "");
    host_environment_fixture_set(key, NULL);
    value = xrt_native_host_optional_string_query(XR_NATIVE_CALLABLE_OS_GETENV, &call, 1);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    host_environment_store(result, value);
    CHECK(*tag == 0 && !host_environment_slot(frame, RESULT) && !host_environment_slot(frame, STAGE));
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

typedef struct HostLookupControl {
    unsigned polls, allowed;
} HostLookupControl;

static bool host_lookup_current(void *context) {
    HostLookupControl *control = context;
    return ++control->polls <= control->allowed;
}

static void revoked_link_query(void *context) {
    const bool follow = *(const bool *)context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &frame)) || !slot_text(frame, 0, ".", 1)) return;
    XrtManagedHeader *made = NULL;
    XrtHostLinkResult result = xrt_host_link_text_publish(host_environment_slot(frame, 0), follow, 1, &made);
    CHECK(result.host == XR_OS_IO_CANCELLED && result.managed == XRT_MANAGED_OK && !made && !result.present);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void managed_host_link_revocation(void) {
    XrtLocationOwner *owner = locations("revoked-link.xr");
    for (unsigned query = 0; query < 2; ++query) {
        bool follow = query != 0;
        XrtExecutionFailure failure = {0};
        XrtValueRoot root = {0};
        HostLookupControl lookup = {0};
        const XrtHostExecutionControl control = {host_lookup_current, &lookup};
        CHECK(xrt_run_embedded_owned_controlled(owner, &failure, revoked_link_query, &follow, &root,
            &control) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&root) && lookup.polls == 1);
    }
    xrt_locations_release(owner);
}

typedef struct HostEnvironmentSnapshotProbe {
    XrOsIoPolicy memory;
    const char *key, *expected;
    unsigned found, polls, stop_at;
    bool allowed, empty_allowed;
} HostEnvironmentSnapshotProbe;

static XrOsIoStatus host_environment_snapshot_alloc(void *context, size_t bytes, void **out) {
    const HostEnvironmentSnapshotProbe *probe = context;
    return probe->memory.alloc(probe->memory.context, bytes, out);
}

static void host_environment_snapshot_free(void *context, void *memory) {
    const HostEnvironmentSnapshotProbe *probe = context;
    probe->memory.free(probe->memory.context, memory);
}

static bool host_environment_snapshot_current(void *context, size_t work) {
    HostEnvironmentSnapshotProbe *probe = context;
    CHECK(work);
    ++probe->polls;
    return probe->allowed && (!probe->stop_at || probe->polls < probe->stop_at);
}

static XrOsIoStatus host_environment_snapshot_entry(void *context, const char *text, size_t length) {
    HostEnvironmentSnapshotProbe *probe = context;
    const size_t key_length = strlen(probe->key);
    if (length > key_length && text[key_length] == '=' && !memcmp(text, probe->key, key_length)) {
        const size_t value_length = strlen(probe->expected);
        const size_t actual = length - key_length - 1;
        CHECK((probe->empty_allowed && !actual) ||
            (actual == value_length && !memcmp(text + key_length + 1, probe->expected, value_length)));
        CHECK(!text[length]);
        ++probe->found;
    }
    return XR_OS_IO_OK;
}

#if defined(XR_OS_POSIX)
static void posix_environment_check_snapshot(const XrOsIoPolicy *policy) {
    HostEnvironmentSnapshotProbe probe = {.memory=*policy, .key=posix_environment_key,
        .expected=posix_environment_value, .allowed=true, .empty_allowed=true};
    const XrOsIoPolicy visit = {&probe, host_environment_snapshot_alloc, host_environment_snapshot_free};
    XrOsEnvironmentSnapshot snapshot = {0};
    CHECK(xr_os_io_environment_snapshot_open(policy, &snapshot, &probe,
        host_environment_snapshot_current) == XR_OS_IO_OK && snapshot.block);
    CHECK(xr_os_io_environment_snapshot_each(&visit, &snapshot, host_environment_snapshot_current,
        host_environment_snapshot_entry) == XR_OS_IO_OK && probe.found == 1);
    CHECK(xr_os_io_environment_snapshot_close(&snapshot) == XR_OS_IO_OK && !snapshot.block);
}
#endif

static void managed_host_environment_snapshot(const char *key, XrtBillingOwner *billing) {
    HostEnvironmentSnapshotProbe probe = {.memory=xrt_host_io_policy(billing), .key=key,
        .expected="prior-\xc3\xa9", .allowed=false};
    const XrOsIoPolicy visit = {&probe, host_environment_snapshot_alloc, host_environment_snapshot_free};
    XrOsEnvironmentSnapshot snapshot = {0};
    const XrtBillingStats baseline = xrt_billing_owner_stats(billing);
    host_environment_fixture_set(key, probe.expected);
    CHECK(xr_os_io_environment_snapshot_open(&probe.memory, &snapshot, &probe,
        host_environment_snapshot_current) == XR_OS_IO_CANCELLED && !snapshot.block && probe.polls == 1);
    probe.allowed = true;
#if defined(XR_OS_POSIX)
    probe.polls = 0;
    probe.stop_at = 2;
    CHECK(xr_os_io_environment_snapshot_open(&probe.memory, &snapshot, &probe,
        host_environment_snapshot_current) == XR_OS_IO_CANCELLED && !snapshot.block && probe.polls == 2);
    probe.stop_at = 0;
    char long_value[512];
    memset(long_value, 'x', sizeof(long_value) - 1);
    long_value[sizeof(long_value) - 1] = '\0';
    host_environment_fixture_set(key, long_value);
    for (size_t initial_allocations = 0; initial_allocations < 2; ++initial_allocations) {
        xrt_billing_owner_fail_after(billing, initial_allocations);
        CHECK(xr_os_io_environment_snapshot_open(&probe.memory, &snapshot, &probe,
            host_environment_snapshot_current) == XR_OS_IO_OUT_OF_MEMORY && !snapshot.block);
        const XrtBillingStats failed = xrt_billing_owner_stats(billing);
        CHECK(failed.blocks == baseline.blocks && failed.bytes == baseline.bytes);
    }
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    host_environment_fixture_set(key, probe.expected);
#endif
    CHECK(xr_os_io_environment_snapshot_open(&probe.memory, &snapshot, &probe,
        host_environment_snapshot_current) == XR_OS_IO_OK && snapshot.block);
    host_environment_fixture_set(key, "");
    CHECK(xr_os_io_environment_snapshot_each(&visit, &snapshot, host_environment_snapshot_current,
        host_environment_snapshot_entry) == XR_OS_IO_OK && probe.found == 1);
    probe.allowed = false;
    CHECK(xr_os_io_environment_snapshot_each(&visit, &snapshot, host_environment_snapshot_current,
        host_environment_snapshot_entry) == XR_OS_IO_CANCELLED && snapshot.block && probe.found == 1);
    CHECK(xr_os_io_environment_snapshot_close(&snapshot) == XR_OS_IO_OK && !snapshot.block);

    probe.allowed = true;
    probe.found = 0;
    probe.expected = "";
    CHECK(xr_os_io_environment_snapshot_open(&probe.memory, &snapshot, &probe,
        host_environment_snapshot_current) == XR_OS_IO_OK && snapshot.block);
    host_environment_fixture_set(key, NULL);
    CHECK(xr_os_io_environment_snapshot_each(&visit, &snapshot, host_environment_snapshot_current,
        host_environment_snapshot_entry) == XR_OS_IO_OK && probe.found == 1);
    CHECK(xr_os_io_environment_snapshot_close(&snapshot) == XR_OS_IO_OK && !snapshot.block);
#if defined(XR_OS_POSIX)
    /* A process snapshot preserves host bytes before a guest validates them. */
    probe.expected = "\xff";
    probe.found = 0;
    host_environment_fixture_set(key, probe.expected);
    CHECK(xr_os_io_environment_snapshot_open(&probe.memory, &snapshot, &probe,
        host_environment_snapshot_current) == XR_OS_IO_OK && snapshot.block);
    host_environment_fixture_set(key, NULL);
    CHECK(xr_os_io_environment_snapshot_each(&visit, &snapshot, host_environment_snapshot_current,
        host_environment_snapshot_entry) == XR_OS_IO_OK && probe.found == 1);
    CHECK(xr_os_io_environment_snapshot_close(&snapshot) == XR_OS_IO_OK && !snapshot.block);
#endif
    CHECK(xr_os_io_environment_snapshot_close(&snapshot) == XR_OS_IO_OK && !snapshot.block);
    const XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.blocks == baseline.blocks && after.bytes == baseline.bytes);
}

typedef struct EnvironmentSnapshotRetirement {
    XrtBillingOwner *billing;
    XrOsEnvironmentSnapshot *snapshot;
    void *block;
    unsigned polls, acquires, closes, fail_closes;
    bool released, cancel_acquired, cancel_after_close, partial_oom;
} EnvironmentSnapshotRetirement;

static XR_THREAD_LOCAL EnvironmentSnapshotRetirement *environment_snapshot_retirement;

static bool environment_snapshot_retirement_current(void *context) {
    EnvironmentSnapshotRetirement *probe = context;
    ++probe->polls;
    if (!probe->acquires && xrt_billing_finalizer_count(probe->billing)) {
        ++probe->acquires;
        if (probe->partial_oom)
#if defined(XR_OS_WINDOWS)
            xrt_billing_owner_fail_after(probe->billing, 3);
#else
            xrt_billing_owner_fail_after(probe->billing, 2);
#endif
    }
    return (!probe->cancel_acquired || !probe->acquires) &&
        (!probe->cancel_after_close || !probe->released);
}

static XrOsIoStatus environment_snapshot_retirement_close(XrOsEnvironmentSnapshot *snapshot) {
    EnvironmentSnapshotRetirement *probe = environment_snapshot_retirement;
    CHECK(probe && snapshot->block);
    if (!probe->snapshot) {
        probe->snapshot = snapshot;
        probe->block = snapshot->block;
    }
    CHECK(probe->snapshot == snapshot && probe->block == snapshot->block);
    if (++probe->closes <= probe->fail_closes) return XR_OS_IO_IO;
    XrOsIoStatus status = xr_os_io_environment_snapshot_close(snapshot);
    probe->released = status == XR_OS_IO_OK;
    return status;
}

static void managed_host_environment_retirement(const char *key) {
    const char *seed = "owned-snapshot";
    const char *extra = "XRAY_TEST_HOST_SNAPSHOT_SECOND_ENTRY";
    host_environment_fixture_set(key, seed);
    host_environment_fixture_set(extra, "owned-snapshot-second");
#if defined(XR_OS_POSIX)
    const unsigned scenarios = 6;
#else
    const unsigned scenarios = 5;
#endif
    for (unsigned scenario = 0; scenario < scenarios; ++scenario) {
#if defined(XR_OS_POSIX)
        if (scenario == 5) host_environment_fixture_set(extra, "\xff");
#endif
        XrtValueRoot instance = {0}, call = {0};
        XrtBillingOwner *instance_billing = NULL;
        XrtBillingOwner *call_billing = NULL;
        if (!managed_ok(xrt_native_values_prepare(&instance, &instance_billing))) return;
        if (!managed_ok(xrt_native_values_prepare(&call, &call_billing))) return;
        CHECK(call_billing != instance_billing && xrt_billing_owner_retain(call_billing));

        XrtManagedRoot *frames = NULL;
        if (!managed_ok(xrt_managed_root_new(call_billing, &frames))) return;
        XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=&call, .frames=&frames});
        XrtManagedFrame *output = NULL;
        if (!managed_ok(xrt_managed_frame_enter(frames, 1, &output))) return;

        EnvironmentSnapshotRetirement probe = {.billing=call_billing, .fail_closes=scenario == 3 ? 3u : 0u,
            .cancel_acquired=scenario == 4, .cancel_after_close=scenario == 1,
            .partial_oom=scenario == 2 || scenario == 3};
        const XrtHostExecutionControl control = {environment_snapshot_retirement_current, &probe};
        environment_snapshot_retirement = &probe;
        XrtManagedHeader *snapshot = NULL;
        const XrtHostEnvironmentResult result = xrt_host_environment_snapshot_read(&call, &instance, &control,
            environment_snapshot_retirement_close, &snapshot);
        slot_keep(output, 0, snapshot);

        XrtManagedHeader *array = host_environment_slot(output, 0);
        CHECK(probe.acquires == 1 && probe.closes == 1 && probe.released == (scenario != 3));
        CHECK((result.close == XR_OS_IO_IO) == (scenario == 3));
        if (scenario == 0) {
            CHECK(result.managed == XRT_MANAGED_OK && result.host == XR_OS_IO_OK && result.close == XR_OS_IO_OK);
            CHECK(xrt_backing_array_matches(array, XRT_BACKING_ARRAY_STRING));
            const XrtArrayBacking *entries = (const XrtArrayBacking *)array;
            size_t key_length = strlen(key);
            unsigned found = 0;
            for (size_t i = 0; i < entries->length; ++i) {
                const XrtStringBacking *text = NULL;
                if (!managed_ok(xrt_array_backing_string_at(entries, i, &text))) return;
                if (text->length > key_length && text->bytes[key_length] == '=' && !memcmp(text->bytes, key, key_length)) {
                    CHECK(text->length == key_length + 1 + strlen(seed) && !strcmp(text->bytes + key_length + 1, seed));
                    ++found;
                }
            }
            CHECK(found == 1);
        } else {
            CHECK(!array);
            if (scenario == 1 || scenario == 4)
                CHECK(result.managed == XRT_MANAGED_OK && result.host == XR_OS_IO_CANCELLED);
            else if (scenario == 5) CHECK(result.managed == XRT_MANAGED_BAD_UTF8);
            else CHECK(result.managed == XRT_MANAGED_OOM || result.host == XR_OS_IO_OUT_OF_MEMORY);
        }

        xrt_billing_owner_fail_after(call_billing, SIZE_MAX);
        if (!managed_ok(xrt_managed_frame_leave(frames, output))) return;
        (void)xrt_value_root_bind(previous);
        if (!managed_ok(xrt_managed_root_destroy(&frames))) return;
        CHECK(xrt_value_root_drain(&call) == XR_OS_IO_OK && xrt_value_root_empty(&call));
        CHECK(xrt_billing_finalizer_count(call_billing) == (scenario == 3 ? 1u : 0u));
        const unsigned polls = probe.polls;
        if (scenario == 3) {
            for (unsigned i = 0; i < 2; ++i) {
                CHECK(xrt_value_root_drain_environment_with(&instance, environment_snapshot_retirement_close) == XR_OS_IO_IO);
                CHECK(!xrt_value_root_empty(&instance) && probe.closes == i + 2 && !probe.released);
                CHECK(xrt_billing_finalizer_count(call_billing) == 1);
            }
        }
        CHECK(xrt_value_root_drain_environment_with(&instance, environment_snapshot_retirement_close) == XR_OS_IO_OK);
        CHECK(xrt_value_root_empty(&instance) && probe.released && probe.polls == polls);
        CHECK(probe.closes == (scenario == 3 ? 4u : 1u));
        CHECK(xrt_billing_finalizer_count(call_billing) == 0 &&
            xrt_billing_owner_stats(call_billing).blocks == 1);
        xrt_billing_owner_drop(call_billing);
        environment_snapshot_retirement = NULL;
    }
    host_environment_fixture_set(extra, NULL);
    host_environment_fixture_set(key, NULL);
}

typedef struct HostEnvironmentEditCall {
    const char *name;
    uint32_t callable;
    bool result;
    size_t fail_after;
} HostEnvironmentEditCall;

static void host_environment_edit_root(void *context) {
    HostEnvironmentEditCall *call = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 2, &frame))) return;
    if (!slot_text(frame, 0, call->name, strlen(call->name))) return;
    const XrtManagedHeader *name = host_environment_slot(frame, 0);
    const XrtManagedHeader *value = NULL;
    if (call->callable == XR_NATIVE_CALLABLE_OS_SETENV) {
        if (!slot_text(frame, 1, "next", 4)) return;
        value = host_environment_slot(frame, 1);
    }
#if defined(XR_OS_WINDOWS)
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(xrt_value_root_current(1), &billing))) return;
    xrt_billing_owner_fail_after(billing, call->fail_after);
#endif
    call->result = xrt_native_host_environment_edit(call->callable, name, value, 1);
    CHECK(call->result == (xrt_exec_current()->status == XRT_STATUS_OK));
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void managed_host_environment_edit(const char *key, XrtBillingOwner *billing) {
    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    XrtLocationOwner *owner = locations("host-environment-edit.xr");
    const struct {
        uint32_t id;
        unsigned allowed, polls;
        const char *expected;
        XrXirValueStatus fault;
        size_t fail_after;
    } scenarios[] = {
        {XR_NATIVE_CALLABLE_OS_SETENV, 0, 1, "before", XR_XIR_VALUE_CANCELLED, SIZE_MAX},
        {XR_NATIVE_CALLABLE_OS_SETENV, 1, 1, "next", XR_XIR_VALUE_OK, SIZE_MAX},
        {XR_NATIVE_CALLABLE_OS_UNSETENV, 0, 1, "next", XR_XIR_VALUE_CANCELLED, SIZE_MAX},
        {XR_NATIVE_CALLABLE_OS_UNSETENV, 1, 1, NULL, XR_XIR_VALUE_OK, SIZE_MAX},
        {XR_NATIVE_CALLABLE_OS_UNSETENV, 1, 1, NULL, XR_XIR_VALUE_OK, SIZE_MAX},
#if defined(XR_OS_WINDOWS)
        {XR_NATIVE_CALLABLE_OS_SETENV, 1, 0, NULL, XR_XIR_VALUE_OOM, 0},
        {XR_NATIVE_CALLABLE_OS_SETENV, 1, 0, NULL, XR_XIR_VALUE_OOM, 1},
#endif
    };
    host_environment_fixture_set(key, "before");
    char *initial_setting = xrt_environment_setting_read(key);
    CHECK(initial_setting && !strcmp(initial_setting, "before"));
    for (size_t i = 0; i < sizeof(scenarios) / sizeof(*scenarios); ++i) {
        HostLookupControl lookup = {.allowed=scenarios[i].allowed};
        HostEnvironmentEditCall call = {.name=key, .callable=scenarios[i].id,
            .fail_after=scenarios[i].fail_after};
        const XrtHostExecutionControl control = {host_lookup_current, &lookup};
        XrtValueRoot execution = {0};
        XrtExecutionFailure failure = {0};
        if (scenarios[i].fault == XR_XIR_VALUE_OOM) {
            VM_FATAL(xrt_run_embedded_owned_controlled(owner, &failure,
                host_environment_edit_root, &call, &execution, &control), VALUE_AT(3, "host-environment-edit.xr"));
        } else {
            const XrtExecutionStatus status = xrt_run_embedded_owned_controlled(owner, &failure,
                host_environment_edit_root, &call, &execution, &control);
            CHECK(xrt_value_root_empty(&execution) && lookup.polls == scenarios[i].polls);
            if (scenarios[i].fault == XR_XIR_VALUE_OK)
                CHECK(status == XRT_EXECUTION_COMPLETED && call.result);
            else
                CHECK(status == XRT_EXECUTION_FAILURE && !call.result && failure.kind == XRT_FAILURE_VALUE &&
                    failure.detail.value.status == scenarios[i].fault && failure.detail.value.source_id == 1);
            xrt_execution_failure_drop(&failure);
        }
        char *observed = NULL;
        const XrOsIoStatus lookup_status = xr_os_io_environment_get(&policy, key, &observed);
        if (scenarios[i].expected) {
            CHECK(lookup_status == XR_OS_IO_OK && observed && !strcmp(observed, scenarios[i].expected));
            policy.free(policy.context, observed);
        } else {
            CHECK(lookup_status == XR_OS_IO_NOT_FOUND && !observed);
        }
        char *setting = xrt_environment_setting_read(key);
        if (scenarios[i].expected) CHECK(setting && !strcmp(setting, scenarios[i].expected));
        else CHECK(!setting);
        xrt_environment_setting_release(setting);
    }
    CHECK(!strcmp(initial_setting, "before"));
    xrt_environment_setting_release(initial_setting);
    xrt_locations_release(owner);
}

static void managed_host_environment(void) {
    enum { NAME, RESULT, PREFIX, INVALID, SLOT_COUNT };
    char key[64];
#if defined(XR_OS_WINDOWS)
    unsigned long process = GetCurrentProcessId();
#else
    unsigned long process = (unsigned long)getpid();
#endif
    int key_length = snprintf(key, sizeof(key), "XRAY_NATIVE_ENV_TEST_%lu", process);
    CHECK(key_length > 0 && (size_t)key_length < sizeof(key));
    const char sample[] = "v\xc3\xa9\xe4\xb8\xad";
    XrtBillingOwner *billing = NULL;
    XrtBackingTypes backings = {0};
    XrtManagedRoot *root = NULL;
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing) == XRT_MANAGED_OK);
    CHECK(xrt_backing_types_init(billing, &backings) == XRT_MANAGED_OK);
    CHECK(xrt_managed_root_new(billing, &root) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_enter(root, SLOT_COUNT, &frame) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, NAME, xrt_string_backing_create(&backings, key, (size_t)key_length, 0, &slot_out)) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, RESULT, xrt_string_backing_create(&backings, "existing", 8, 0, &slot_out)) == XRT_MANAGED_OK);
    const XrtManagedHeader *name = host_environment_slot(frame, NAME);
    const XrtManagedHeader *prior = host_environment_slot(frame, RESULT);
    XrtHostStringLookup got = host_environment_into(frame, RESULT, billing, &backings, name);
    CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OK && !got.present);
    CHECK(host_environment_slot(frame, RESULT) == prior);

    host_environment_fixture_set(key, sample);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    got = host_environment_into(frame, RESULT, billing, &backings, name);
    CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OK && got.present);
    prior = host_environment_slot(frame, RESULT);
    host_environment_value(prior, sample);
    XrtBillingStats retained = xrt_billing_owner_stats(billing);
    size_t allocations = retained.allocations - before.allocations;
    CHECK(allocations > 1);
    for (size_t allowed = 0; allowed < allocations; ++allowed) {
        xrt_billing_owner_fail_after(billing, allowed);
        got = host_environment_into(frame, RESULT, billing, &backings, name);
        CHECK(!got.present);
        if (allowed + 1 == allocations) {
            CHECK(got.managed == XRT_MANAGED_OOM && got.host == XR_OS_IO_OK);
        } else {
            CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OUT_OF_MEMORY);
        }
        XrtBillingStats after = xrt_billing_owner_stats(billing);
        CHECK(after.blocks == retained.blocks && after.bytes == retained.bytes);
        CHECK(host_environment_slot(frame, RESULT) == prior);
    }
    xrt_billing_owner_fail_after(billing, SIZE_MAX);

    char prefix[96];
    const char suffix[] = "=ignored";
    size_t prefix_length = (size_t)key_length + 1;
    memcpy(prefix, key, prefix_length);
    memcpy(prefix + prefix_length, suffix, sizeof(suffix) - 1);
    CHECK(SLOT_INTO(frame, PREFIX, xrt_string_backing_create(&backings, prefix,
        prefix_length + sizeof(suffix) - 1, 0, &slot_out)) == XRT_MANAGED_OK);
    got = host_environment_into(frame, RESULT, billing, &backings, host_environment_slot(frame, PREFIX));
    CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OK && got.present);
    prior = host_environment_slot(frame, RESULT);
    host_environment_fixture_set(key, "");
    host_environment_value(prior, sample);
    got = host_environment_into(frame, RESULT, billing, &backings, name);
    CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OK && got.present);
    prior = host_environment_slot(frame, RESULT);
    host_environment_value(prior, "");
    host_environment_fixture_set(key, NULL);
    got = host_environment_into(frame, RESULT, billing, &backings, name);
    CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OK && !got.present);
    CHECK(host_environment_slot(frame, RESULT) == prior);

    const char *invalid[] = {"", "invalid=name"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        CHECK(SLOT_INTO(frame, INVALID, xrt_string_backing_create(&backings, invalid[i], strlen(invalid[i]), 0, &slot_out)) == XRT_MANAGED_OK);
        got = host_environment_into(frame, RESULT, billing, &backings, host_environment_slot(frame, INVALID));
        CHECK(got.managed == XRT_MANAGED_OK && got.host == XR_OS_IO_OK && !got.present);
        CHECK(host_environment_slot(frame, RESULT) == prior);
    }
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(xrt_managed_root_destroy(&root) == XRT_MANAGED_OK);
    xrt_backing_types_drop(&backings);
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    managed_host_environment_edit(key, billing);
    managed_host_environment_snapshot(key, billing);
    managed_host_environment_retirement(key);
    xrt_billing_owner_drop(billing);
    XrtLocationOwner *owner = locations("host-environment.xr");
    XrtValueRoot execution = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, host_environment_publication, key, &execution) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&execution));
    for (unsigned allowed = 0; allowed < 2; ++allowed) {
        HostLookupControl lookup = {.allowed=allowed};
        const XrtHostExecutionControl control = {host_lookup_current, &lookup};
        CHECK(xrt_run_embedded_owned_controlled(owner, &failure, host_environment_publication,
            key, &execution, &control) == XRT_EXECUTION_COMPLETED);
        CHECK(lookup.polls == allowed + 1 && xrt_value_root_empty(&execution));
    }
    xrt_locations_release(owner);
}

/* An allocation sweep stops at the first completed operation. Each budget
 * runs in its own child so a resource failure can never resume the caller.
 * A success requires the child's explicit postconditions, or the exact
 * diagnostic from the guest operation once all allocations succeeded. */
typedef enum BudgetTrial { TRIAL_SKIP, TRIAL_RUN, TRIAL_DONE } BudgetTrial;
static BudgetTrial budget_trial(const char *name, int line, unsigned sample, size_t budget,
    const char *resource, const char *terminal, size_t length) {
    char site[64];
    snprintf(site, sizeof(site), "%d-%u-%zu", line, sample, budget);
    if (vm_death_name)
        return !strcmp(name, vm_death_name) && !strcmp(site, vm_death_site) ? TRIAL_RUN : TRIAL_SKIP;
    VmDeathReport report;
    vm_death_capture(name, site, "-", &report);
    if (!report.written && report.status == 1 && report.length == strlen(resource) &&
        !memcmp(report.error, resource, report.length)) return TRIAL_SKIP;
    if (!report.written && (!terminal ? !report.status && !report.length :
        report.status == 1 && report.length == length && !memcmp(report.error, terminal, length))) return TRIAL_DONE;
    fprintf(stderr, "%s:%s exit %d\n", name, site, report.status);
    fwrite(report.error, 1, report.length, stderr);
    exit(2);
}
#define BUDGET_TRIAL(allowance, path) budget_trial(__func__, __LINE__, 0, allowance, VALUE_AT(3, path), NULL, 0)
static void managed_root(void *context) {
    ManagedCall *call = context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    if (!root) return;
    CHECK(root != call->outer && xrt_value_root_current(1) == call->owner);
    XrtManagedFrame *frame = NULL; if (!managed_ok(xrt_managed_frame_enter(root,3,&frame))) return;
    if (!slot_text(frame, 0, "ab\0\xc3\xa9",5)) return;
    XrtManagedHeader *text = NULL; if (!managed_ok(xrt_managed_slot_borrow(frame,0,&text))) return;
    XrtExec *exec = xrt_exec_boundary();
    XrtManagedHeader *concatenated = xrt_native_string_concat_create(exec,text,text,1);
    if (exec->status != XRT_STATUS_OK) return;
    slot_keep(frame, 1, concatenated);
    XrtManagedHeader *joined = NULL; if (!managed_ok(xrt_managed_slot_borrow(frame,1,&joined))) return;
    const XrtStringBacking *bytes = (const XrtStringBacking *)joined;
    CHECK(bytes->length == 10 && bytes->runes == 8 && !memcmp(bytes->bytes,"ab\0\xc3\xa9" "ab\0\xc3\xa9",10));
    if (!managed_ok(xrt_place_copy_replace((XrtPlace){.frame=frame,.slot=2,.nulls=XRT_PLACE_NONNULL},
        (XrtPlace){.frame=frame,.slot=1,.nulls=XRT_PLACE_NONNULL},NULL))) return;
    if (call->mode == 1) {
        (void)xrt_native_string_create("\xff",1,1);
        CHECK(false);
    }
    if (call->mode == 2) {
        xrt_fatal_typed(xrt_exec_current(), 422,1);
    }
    if (call->mode == 3 && !managed_ok(xrt_managed_slot_take(frame,2,&call->escaped))) return;
    if (call->mode == 5) xrt_print_line(&(XrtPrintPiece){bytes->bytes,bytes->length},1,1);
    if (call->mode == 4 || call->mode >= 6) {
        XrtValueRoot inner_owner = {0}; XrtExecutionFailure failure = {0};
        ManagedCall inner = {.owner=&inner_owner,.locations=call->locations,.outer=root,
            .mode=call->mode == 6 ? 1u : call->mode == 7 ? 2u : call->mode == 8 ? 5u : 0u};
        XrtExecutionStatus status = xrt_run_embedded_owned(call->locations,&failure,
            managed_root,&inner,&inner_owner);
        CHECK(call->mode == 4 && status == XRT_EXECUTION_COMPLETED && inner.after == 1);
        CHECK(xrt_value_root_empty(&inner_owner) && xrt_value_root_current(1) == call->owner &&
            test_root() == root);
        XrtManagedHeader *preserved = NULL;
        if (!managed_ok(xrt_managed_slot_borrow(frame,1,&preserved))) return;
        CHECK(preserved == joined && ((const XrtStringBacking *)preserved)->length == 10);
        if (!managed_ok(xrt_managed_slot_drop(frame,0))) return;
        if (!slot_text(frame, 0, "continued",9)) return;
    }
    if (!managed_ok(xrt_managed_frame_leave(root,frame))) return;
    ++call->after;
}
static void managed_scopes(void) {
    XrtLocationOwner *map = locations("fixed-execution.xr");
    for (unsigned mode = 0; mode < 9; ++mode) {
        XrtValueRoot owner = {0}; XrtExecutionFailure failure = {0};
        ManagedCall call = {.owner=&owner,.locations=map,.mode=mode};
        if (mode == 1 || mode == 6) {
            VM_FATAL(xrt_run_embedded_owned(map,&failure,managed_root,&call,&owner), VALUE_AT(2,"fixed-execution.xr"));
            continue;
        }
        if (mode == 2 || mode == 7) {
            VM_FATAL(xrt_run_embedded_owned(map,&failure,managed_root,&call,&owner), VM_OUT_OF_RANGE);
            continue;
        }
        if (mode == 5 || mode == 8) {
            EXPECT_OUTPUT(xrt_run_embedded_owned(map,&failure,managed_root,&call,&owner), "fixed-execution.xr");
            continue;
        }
        CHECK(xrt_run_embedded_owned(map,&failure,managed_root,&call,&owner) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&owner) && !xrt_value_root_active() && call.after == 1);
        if (call.escaped) {
            const XrtStringBacking *value = (const XrtStringBacking *)call.escaped;
            CHECK(value->length == 10 && !memcmp(value->bytes,"ab\0\xc3\xa9" "ab\0\xc3\xa9",10));
            XrtManagedHeader *retired = call.escaped; call.escaped = NULL; xrt_managed_drop(retired);
        }
    }
    for (uint64_t limit = 1; limit <= 16384; limit *= 4) {
        if (budget_trial(__func__, __LINE__, 0, (size_t)limit, VALUE_AT(8,"fixed-execution.xr"), NULL, 0)
            != TRIAL_RUN) continue;
        XrtValueRoot owner = {.byte_limit=limit}; XrtExecutionFailure failure = {0};
        ManagedCall call = {.owner=&owner,.locations=map};
        XrtExecutionStatus status = xrt_run_embedded_owned(map,&failure,managed_root,&call,&owner);
        CHECK(xrt_value_root_empty(&owner) && owner.byte_limit == limit);
        CHECK(status == XRT_EXECUTION_COMPLETED && call.after == 1);
        exit(0);
    }
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    size_t allowance = 0;
    for (; allowance < 64; ++allowance) {
        BudgetTrial trial = BUDGET_TRIAL(allowance, "fixed-execution.xr");
        if (trial == TRIAL_DONE) break;
        if (trial == TRIAL_SKIP) continue;
        XrtValueRoot owner = {0}; XrtBillingOwner *billing = NULL; XrtExecutionFailure failure = {0};
        CHECK(xrt_native_values_prepare(&owner,&billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
        xrt_billing_owner_fail_after(billing,allowance);
        ManagedCall call = {.owner=&owner,.locations=map};
        XrtExecutionStatus status = xrt_run_embedded_owned(map,&failure,managed_root,&call,&owner);
        CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks == 1);
        xrt_billing_owner_drop(billing);
        CHECK(status == XRT_EXECUTION_COMPLETED && call.after == 1);
        exit(0);
    }
    CHECK(vm_death_name || (allowance && allowance < 64));
#endif
    xrt_locations_release(map);
}
/* One execution makes each literal once: every keeper in every later frame
 * and every borrow share that String, which stays immortal and uncounted
 * until the execution drains, and a literal that cannot be made fails the
 * execution and leaves nothing behind. */
static const XrtLiteralSet literal_set = {2};
typedef struct LiteralCall {
    XrtValueRoot *owner;
    const XrtManagedHeader *first;
    unsigned after, mode;
} LiteralCall;
static void literal_root(void *context) {
    LiteralCall *call = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtBillingStats held = {0};
    for (unsigned round = 0; round < 2; ++round) {
        XrtManagedFrame *frame = NULL; if (!managed_ok(xrt_managed_frame_enter(root,3,&frame))) return;
        if (call->mode) {
            if (call->mode == 1) (void)xrt_native_literal_keep(&literal_set,2,"\xff",1,1);
            else (void)xrt_native_literal_borrow(&literal_set,2,"\xff",1,1);
            CHECK(false);
        }
        for (size_t slot = 0; slot < 3; ++slot) {
            XrtManagedHeader *made = slot == 2 ? xrt_native_literal_keep(&literal_set,2,"",0,1) :
                xrt_native_literal_keep(&literal_set,1,"key\xc3\xa9",5,1);
            CHECK(made);
            slot_keep(frame, slot, made);
        }
        XrtManagedHeader *first = NULL, *second = NULL, *empty = NULL;
        if (!managed_ok(xrt_managed_slot_borrow(frame,0,&first))) return;
        if (!managed_ok(xrt_managed_slot_borrow(frame,1,&second))) return;
        if (!managed_ok(xrt_managed_slot_borrow(frame,2,&empty))) return;
        const XrtStringBacking *text = (const XrtStringBacking *)first;
        CHECK(first == second && first != empty && text->length == 5 && text->runes == 4 &&
            !memcmp(text->bytes,"key\xc3\xa9",5) && !((const XrtStringBacking *)empty)->length);
        CHECK(xr_signed_rc_immortal(&first->references) && xr_signed_rc_immortal(&empty->references));
        /* Borrowing names the same String. */
        CHECK(xrt_native_literal_borrow(&literal_set,1,"key\xc3\xa9",5,1) == first &&
            xr_signed_rc_immortal(&first->references));
        if (!round) {
            call->first = first;
            held = xrt_native_values_literal_stats(call->owner);
            CHECK(held.bytes && held.blocks >= 2);
        } else {
            XrtBillingStats again = xrt_native_values_literal_stats(call->owner);
            CHECK(first == call->first && again.bytes == held.bytes && again.blocks == held.blocks);
        }
        if (!managed_ok(xrt_managed_frame_leave(root,frame))) return;
        CHECK(xr_signed_rc_immortal(&first->references));
    }
    ++call->after;
}
static void managed_literals(void) {
    XrtLocationOwner *map = locations("literal-execution.xr");
    for (unsigned mode = 0; mode < 3; ++mode) {
        XrtValueRoot owner = {0}; XrtExecutionFailure failure = {0};
        LiteralCall call = {.owner=&owner,.mode=mode};
        if (mode) {
            VM_FATAL(xrt_run_embedded_owned(map,&failure,literal_root,&call,&owner), VALUE_AT(2,"literal-execution.xr"));
            continue;
        }
        XrtExecutionStatus status = xrt_run_embedded_owned(map,&failure,literal_root,&call,&owner);
        CHECK(xrt_value_root_empty(&owner) && !xrt_native_values_literal_stats(&owner).bytes);
        CHECK(status == XRT_EXECUTION_COMPLETED && call.after == 1);
    }
    for (uint64_t limit = 1; limit <= 16384; limit *= 4) {
        if (budget_trial(__func__, __LINE__, 0, (size_t)limit, VALUE_AT(8,"literal-execution.xr"), NULL, 0)
            != TRIAL_RUN) continue;
        XrtValueRoot owner = {.byte_limit=limit}; XrtExecutionFailure failure = {0};
        LiteralCall call = {.owner=&owner};
        XrtExecutionStatus status = xrt_run_embedded_owned(map,&failure,literal_root,&call,&owner);
        CHECK(xrt_value_root_empty(&owner));
        CHECK(status == XRT_EXECUTION_COMPLETED && call.after == 1);
        exit(0);
    }
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    size_t allowance = 0;
    for (; allowance < 64; ++allowance) {
        BudgetTrial trial = BUDGET_TRIAL(allowance, "literal-execution.xr");
        if (trial == TRIAL_DONE) break;
        if (trial == TRIAL_SKIP) continue;
        XrtValueRoot owner = {0}; XrtBillingOwner *billing = NULL; XrtExecutionFailure failure = {0};
        CHECK(xrt_native_values_prepare(&owner,&billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
        xrt_billing_owner_fail_after(billing,allowance);
        LiteralCall call = {.owner=&owner};
        XrtExecutionStatus status = xrt_run_embedded_owned(map,&failure,literal_root,&call,&owner);
        CHECK(xrt_value_root_empty(&owner) && xrt_billing_owner_stats(billing).blocks == 1);
        xrt_billing_owner_drop(billing);
        CHECK(status == XRT_EXECUTION_COMPLETED && call.after == 1);
        exit(0);
    }
    CHECK(vm_death_name || (allowance && allowance < 64));
#endif
    xrt_locations_release(map);
}
typedef struct MessageCall {
    XrtManagedHeader *taken;
} MessageCall;
static void message_root(void *context) {
    MessageCall *call = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &frame))) return;
    if (!slot_text(frame, 0, "owned\0\xc3\xa9", 8)) return;
    if (!managed_ok(xrt_managed_slot_take(frame, 0, &call->taken))) return;
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
    const XrtStringBacking *message = (const XrtStringBacking *)call->taken;
    CHECK(message && message->length == 8 && message->runes == 7 &&
        !memcmp(message->bytes, "owned\0\xc3\xa9", 8) && xr_signed_rc_read(&message->managed.references) == 1);
    xrt_fatal_message_take(xrt_exec_current(), &call->taken, 434, 1);
}
static void managed_message_owner(void) {
    XrtLocationOwner *map = locations("message-owner.xr");
    for (size_t allowance = 0; allowance < 64; ++allowance) {
        static const char expected[] = "[Uncaught Panic] E0434: owned\0\xc3\xa9\n";
        BudgetTrial trial = budget_trial(__func__, __LINE__, 0, allowance, VALUE_AT(3,"message-owner.xr"),
            expected, sizeof(expected)-1);
        if (trial == TRIAL_DONE) break;
        if (trial == TRIAL_SKIP) { CHECK(vm_death_name || allowance + 1 < 64); continue; }
        XrtValueRoot owner = {0}; XrtBillingOwner *billing = NULL;
        XrtExecutionFailure failure = {0}; MessageCall call = {0};
        CHECK(xrt_native_values_prepare(&owner, &billing) == XRT_MANAGED_OK);
        CHECK(xrt_billing_owner_retain(billing));
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
        xrt_billing_owner_fail_after(billing, allowance);
#else
        (void)allowance;
#endif
        (void)xrt_run_embedded_owned(map, &failure, message_root, &call, &owner);
        CHECK(false);
    }
    xrt_locations_release(map);
}
#include "execution_map_literals.inc.c"
#include "execution_environments.inc.c"
#include "execution_assertions.inc.c"
#include "execution_replaced_error.inc.c"
typedef struct StringBindingCall {
    XrtValueRoot *owner;
    XrtBillingOwner *billing;
    size_t allowance, preparation_allocations;
    unsigned projections, completed;
    bool scan, reject;
} StringBindingCall;
static void string_binding_root(void *context) {
    StringBindingCall *call = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 4, &frame))) return;
    size_t before = xrt_billing_owner_stats(call->billing).allocations;
    const XrtBackingTypes *types = NULL;
    if (call->scan) xrt_billing_owner_fail_after(call->billing, call->allowance);
    xrt_native_string_binding_prepare(1);
    call->preparation_allocations = xrt_billing_owner_stats(call->billing).allocations - before;
    CHECK(call->preparation_allocations);
    xrt_billing_owner_fail_after(call->billing, SIZE_MAX);
    if (!managed_ok(xrt_native_values_backings(call->owner, &types))) return;
    if (!managed_ok(SLOT_INTO(frame, 0, xrt_string_backing_create(types, "ab", 2, 64, &slot_out)))) return;
    if (!managed_ok(SLOT_INTO(frame, 3, xrt_string_backing_create(types, "z", 1, 0, &slot_out)))) return;
    before = xrt_billing_owner_stats(call->billing).allocations;
    xrt_billing_owner_fail_after(call->billing, 0);
    const XrtManagedHeader *left = NULL, *suffix = NULL;
    XrtPlace binding = {.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    if (!managed_ok(xrt_place_borrow(binding, &left))) return;
    if (!managed_ok(xrt_place_borrow((XrtPlace){.frame=frame,.slot=3,.nulls=XRT_PLACE_NONNULL}, &suffix))) return;
    ++call->projections;
    if (!managed_ok(xrt_native_string_append_place(binding, (const XrtStringBacking *)suffix, 1))) return;
    if (!managed_ok(xrt_native_string_append_place(binding, (const XrtStringBacking *)left, 1))) return;
    const XrtManagedHeader *after = NULL;
    if (!managed_ok(xrt_place_borrow(binding, &after))) return;
    const XrtStringBacking *text = (const XrtStringBacking *)after;
    CHECK(after == left && text->length == 6 && !memcmp(text->bytes, "abzabz", 6) &&
        xr_signed_rc_read(&after->references) == 1);
    if (!call->reject) {
        CHECK(xrt_billing_owner_stats(call->billing).allocations == before);
        if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
        ++call->completed;
        return;
    }
    /* The append consumes its input on failure. The original binding and
     * suffix are still owned, and nothing was published in the result. */
    if (!managed_ok(xrt_place_copy_replace((XrtPlace){.frame=frame,.slot=1,.nulls=XRT_PLACE_NULLABLE},
        binding,NULL))) return;
    XrtManagedSlotLocation input, result;
    if (!managed_ok(xrt_managed_slot_location(frame,1,&input))) return;
    if (!managed_ok(xrt_managed_slot_location(frame,2,&result))) return;
    XrtExec *exec = xrt_exec_current();
    VM_FATAL(xrt_native_string_append_owned(exec, input.owner, (const XrtStringBacking *)suffix, 1),
        VALUE_AT(3,"string-binding.xr"));
    XrtManagedHeader *made = NULL;
    CHECK(xrt_string_backing_append_owned(types, input.owner,
        (const XrtStringBacking *)suffix, &made) == XRT_MANAGED_OOM && !made);
    xrt_managed_home_finish_move(result.owner,input.owner,made);
    XrtManagedHeader *retired = NULL, *unpublished = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame,1,&retired))) return;
    if (!managed_ok(xrt_managed_slot_borrow(frame,2,&unpublished))) return;
    CHECK(!retired && !unpublished && xr_signed_rc_read(&after->references) == 1 &&
        xr_signed_rc_read(&suffix->references) == 1 && !memcmp(text->bytes, "abzabz", 6));
    XrtBillingStats stats = xrt_billing_owner_stats(call->billing);
    CHECK(stats.allocations == before && !stats.fail_after);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
    ++call->completed;
}
static void arithmetic_without_allocation(void *context) {
    XrtBillingOwner *billing = context;
    xrt_billing_owner_fail_after(billing, 0);
    xrt_fatal_arithmetic(xrt_exec_current(), 420, 1);
}

static void allocation_free_diagnostic(void) {
    XrtLocationOwner *map = locations("diagnostic.xr");
    XrtValueRoot owner = {0};
    XrtExecutionFailure failure = {0};
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(&owner, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    VM_FATAL(xrt_run_embedded_owned(map, &failure, arithmetic_without_allocation, billing, &owner), VM_DIV_ZERO);
    CHECK(xrt_value_root_drain(&owner) == XR_OS_IO_OK && xrt_value_root_empty(&owner));
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(map);
}

static void managed_string_bindings(void) {
    XrtLocationOwner *map = locations("string-binding.xr");
    for (unsigned reject = 0; reject < 2; ++reject) {
        XrtValueRoot owner = {0}; XrtBillingOwner *billing = NULL; XrtExecutionFailure failure = {0};
        CHECK(xrt_native_values_prepare(&owner, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
        StringBindingCall call = {.owner=&owner,.billing=billing,.reject=reject != 0};
        XrtExecutionStatus status = xrt_run_embedded_owned(map, &failure, string_binding_root, &call, &owner);
        CHECK(xrt_value_root_empty(&owner) && !xrt_value_root_active());
        CHECK(call.completed == 1 && call.preparation_allocations);
        CHECK(status == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_billing_owner_stats(billing).blocks == 1); xrt_billing_owner_drop(billing);
    }
#if defined(XR_NATIVE_VALUE_ALLOCATIONS)
    for (size_t allowance = 0; allowance < 64; ++allowance) {
        BudgetTrial trial = BUDGET_TRIAL(allowance, "string-binding.xr");
        if (trial == TRIAL_DONE) { CHECK(allowance); break; }
        if (trial == TRIAL_SKIP) { CHECK(vm_death_name || allowance + 1 < 64); continue; }
        XrtValueRoot owner = {0}; XrtBillingOwner *billing = NULL; XrtExecutionFailure failure = {0};
        CHECK(xrt_native_values_prepare(&owner, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
        StringBindingCall call = {.owner=&owner,.billing=billing,.allowance=allowance,.scan=true};
        XrtExecutionStatus status = xrt_run_embedded_owned(map, &failure, string_binding_root, &call, &owner);
        CHECK(xrt_value_root_empty(&owner) && !xrt_value_root_active() && xrt_billing_owner_stats(billing).blocks == 1);
        xrt_billing_owner_drop(billing);
        CHECK(status == XRT_EXECUTION_COMPLETED && allowance && call.completed == 1);
        exit(0);
    }
#endif
    xrt_locations_release(map);
}
static void state_string_root(void *context, XrtModuleState *state) {
    unsigned *completed = context;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root,4,&frame))) return;
    xrt_native_string_binding_prepare(1);
    const XrtBackingTypes *types = NULL;
    if (!managed_ok(xrt_native_values_backings(xrt_value_root_current(1), &types))) return;
    if (!slot_text(frame, 0, "state",5)) return;
    XrtManagedHeader *first = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame,0,&first))) return;
    if (!managed_ok(xrt_module_begin(state,0))) return;
    XrtModuleRef *reference = NULL;
    if (!managed_ok(xrt_module_construct(state,0,&first,&reference))) return;
    if (!managed_ok(xrt_module_publish(reference))) return;
    if (!managed_ok(xrt_module_ready(state,0))) return;
    XrtExternalOwner source; if (!managed_ok(xrt_module_external_owner(reference,0,&source))) return;
    if (!managed_ok(xrt_place_copy_replace((XrtPlace){.frame=frame,.slot=1,.nulls=XRT_PLACE_NONNULL},
        (XrtPlace){.external=&source,.nulls=XRT_PLACE_NONNULL},NULL))) return;
    if (!managed_ok(xrt_managed_slot_drop(frame,0))) return;
    if (!slot_text(frame, 0, "new",3)) return;
    XrtManagedHeader *replacement = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame,0,&replacement))) return;
    if (!managed_ok(xrt_module_replace(reference,&replacement))) return;
    XrtManagedHeader *snapshot = NULL; if (!managed_ok(xrt_managed_slot_borrow(frame,1,&snapshot))) return;
    const XrtStringBacking *old = (const XrtStringBacking *)snapshot;
    CHECK(old->length == 5 && !memcmp(old->bytes,"state",5));
    const void *binding = NULL; if (!managed_ok(xrt_module_borrow(reference,&binding))) return;
    CHECK(*(XrtManagedHeader *const *)binding == replacement);
    if (!slot_text(frame, 2, "!",1)) return;
    XrtManagedHeader *suffix = NULL; if (!managed_ok(xrt_managed_slot_borrow(frame,2,&suffix))) return;
    XrtPlace place = {.external=&source,.nulls=XRT_PLACE_NONNULL};
    if (!managed_ok(xrt_native_string_append_place(place,(const XrtStringBacking *)suffix,1))) return;
    const XrtManagedHeader *current = NULL; if (!managed_ok(xrt_place_borrow(place,&current))) return;
    CHECK(current != replacement && ((const XrtStringBacking *)current)->length == 4 &&
        !memcmp(((const XrtStringBacking *)current)->bytes,"new!",4));
    CHECK(((const XrtStringBacking *)replacement)->length == 3 && !memcmp(old->bytes,"state",5));
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(xrt_value_root_current(1),&billing))) return;
    xrt_billing_owner_fail_after(billing,0);
    size_t allocations = xrt_billing_owner_stats(billing).allocations;
    if (!managed_ok(xrt_native_string_append_place(place,(const XrtStringBacking *)current,1))) return;
    const XrtManagedHeader *doubled = NULL; if (!managed_ok(xrt_place_borrow(place,&doubled))) return;
    CHECK(doubled == current && ((const XrtStringBacking *)doubled)->length == 8 &&
        !memcmp(((const XrtStringBacking *)doubled)->bytes,"new!new!",8) &&
        xrt_billing_owner_stats(billing).allocations == allocations);
    if (!managed_ok(xrt_place_copy_replace((XrtPlace){.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL},place,NULL))) return;
    CHECK(xrt_string_backing_append_place(place,types,(const XrtStringBacking *)suffix) == XRT_MANAGED_OOM);
    CHECK(xrt_native_string_append_place(place,(const XrtStringBacking *)suffix,1) == XRT_MANAGED_OOM);
    const XrtManagedHeader *preserved = NULL; if (!managed_ok(xrt_place_borrow(place,&preserved))) return;
    CHECK(preserved == doubled && ((const XrtStringBacking *)preserved)->length == 8);
    XrtManagedHeader *escaped = NULL; if (!managed_ok(xrt_managed_slot_take(frame,0,&escaped))) return;
    if (!managed_ok(xrt_managed_frame_leave(root,frame))) return;
    xrt_module_state_clear(state);
    CHECK(((const XrtStringBacking *)escaped)->length == 8 &&
        !memcmp(((const XrtStringBacking *)escaped)->bytes,"new!new!",8) &&
        xr_signed_rc_read(&escaped->references) == 1);
    xrt_managed_drop(escaped); ++*completed;
}
static void synchronous_call(void *data) {
    XrtBlockingCall call = {.operation="synchronous host call", .source_id=1};
    xrt_blocking_enter(&call);
    CHECK(!call.core && !call.runner);
    xrt_blocking_leave(&call);
    if (!data) xrt_fatal_typed(xrt_exec_current(), 420, 1);
    else ++*(unsigned *)data;
}

static void synchronous_root(void *data) {
    XrtScheduler *tasks = xrt_execution_tasks();
    CHECK(tasks && !tasks->core);
    XrtExecutionFailure failure = {0};
    VM_FATAL(xrt_execution_task_guard(synchronous_call, NULL, &failure), VM_DIV_ZERO);
    CHECK(xrt_execution_task_guard(synchronous_call, data, &failure));
    CHECK(xrt_execution_tasks() == tasks && !tasks->core && !failure.kind);
}

static void synchronous_guards(void) {
    XrtSourceLocation location = {"sync.xr",7,1,1,0,0};
    XrtSourceMap map = {&location,1,NULL,0};
    unsigned completed = 0;
    xrt_run_standalone(&map, synchronous_root, &completed, 0, NULL);
    CHECK(completed == 1 && !xrt_value_root_active());
}

static void standalone_state_string(void) {
    size_t owned = 0;
    XrtValueImageType type = {.kind=XRT_VALUE_STRING,.size=8,.alignment=8,.owned_count=1};
    XrtValueImage image = {.types=&type,.type_count=1,.owned_offsets=&owned,.owned_count=1};
    XrtModuleSpec module = {0}; XrtModuleSlotSpec slot = {0,1,XRT_MODULE_SLOT_MUTABLE,0,8,8};
    XrtModuleLayoutSpec spec = {&image,&module,1,NULL,0,&slot,1,8,8};
    XrtSourceLocation location = {"standalone-state.xr",19,1,1,0,0}; XrtSourceMap map = {&location,1,NULL,0};
    unsigned completed = 0;
    xrt_run_standalone_state(&map,state_string_root,&completed,&spec,0, NULL);
    CHECK(completed == 1 && !xrt_value_root_active());
}

typedef struct LiteralAllocationRace {
    size_t table_slots_bytes, string_bytes;
    _Atomic(unsigned) table_ready, string_ready;
} LiteralAllocationRace;

typedef struct ReentrantLiteralAllocator {
    XrtValueRoot *peer;
    const void *key;
    size_t allocation_size, length;
    const char *text;
    uint32_t ordinal;
    XrtManagedHeader *published;
    LiteralAllocationRace *race;
} ReentrantLiteralAllocator;

static void *allocate_with_literal_lookup(void *context, size_t bytes) {
    ReentrantLiteralAllocator *call = context;
    if (call->peer && (!call->allocation_size || call->allocation_size == bytes)) {
        XrtValueRoot *peer = call->peer;
        call->peer = NULL;
        CHECK(xrt_native_literal_find(peer,call->key,2,call->ordinal,call->text,call->length,
            &call->published) == XRT_MANAGED_OK);
    }
    if (call->race) {
        LiteralAllocationRace *race = call->race;
        _Atomic(unsigned) *ready = bytes == race->table_slots_bytes ? &race->table_ready :
            bytes == race->string_bytes ? &race->string_ready : NULL;
        if (ready) {
            CHECK(atomic_fetch_add_explicit(ready, 1, memory_order_release) < 2);
            while (atomic_load_explicit(ready, memory_order_acquire) != 2) xr_thread_yield();
        }
    }
    return xr_malloc(bytes);
}

static void free_literal_lookup_allocation(void *context, void *memory, size_t bytes) {
    (void)context; (void)bytes;
    xr_free(memory);
}
static bool retain_literal_provider(void *context) { return context != NULL; }
static void drop_literal_provider(void *context) { (void)context; }

static void reentrant_state_literals(XrtBillingOwner *billing, XrtModuleState *state,
    const XrtValueImage *image, ReentrantLiteralAllocator *allocator) {
    static const uint8_t keys[2] = {0};
    static const char text[] = "reentrant literal";
    XrtValueRoot outer = {0}, peer = {0};
    if (!managed_ok(xrt_native_values_prepare_shared_billing(&outer,billing))) return;
    if (!managed_ok(xrt_native_values_prepare_shared_billing(&peer,billing))) return;
    xrt_native_values_use_state(&outer,state,image);
    xrt_native_values_use_state(&peer,state,image);

    XrtManagedHeader *value = NULL;
    if (!managed_ok(xrt_native_literal_find(&outer,&keys[0],1,1,"warm",4,&value))) return;
    XrtBillingStats before = xrt_native_values_literal_stats(&outer);
    *allocator = (ReentrantLiteralAllocator){.peer=&peer,.key=&keys[1],.length=sizeof(text)-1,
        .text=text,.ordinal=1};
    if (!managed_ok(xrt_native_literal_find(&outer,&keys[1],2,1,text,sizeof(text)-1,&value))) return;
    CHECK(!allocator->peer && allocator->published == value);
    XrtBillingStats after = xrt_native_values_literal_stats(&outer);
    CHECK(after.blocks == before.blocks + 3);

    *allocator = (ReentrantLiteralAllocator){.peer=&peer,.key=&keys[1],.length=sizeof(text)-1,
        .allocation_size=sizeof(XrtStringBacking)+sizeof(text),.text=text,.ordinal=2};
    if (!managed_ok(xrt_native_literal_find(&outer,&keys[1],2,2,text,sizeof(text)-1,&value))) return;
    CHECK(!allocator->peer && allocator->published == value);
    XrtBillingStats final = xrt_native_values_literal_stats(&outer);
    CHECK(final.blocks == after.blocks + 1 && final.bytes - after.bytes == allocator->allocation_size);
    CHECK(xrt_value_root_drain(&peer) == XR_OS_IO_OK && xrt_value_root_drain(&outer) == XR_OS_IO_OK);
}

enum { RACING_LITERAL_SLOTS = 37 };
static const char racing_literal[] = "concurrent literal kept by the shared execution";
static const uint8_t racing_literal_key = 0;

typedef struct LiteralPublisher {
    XrtValueRoot root;
    XrtManagedHeader *received;
} LiteralPublisher;

static void *publish_literal(void *context) {
    LiteralPublisher *publisher = context;
    if (!managed_ok(xrt_native_literal_find(&publisher->root,&racing_literal_key,RACING_LITERAL_SLOTS,1,
        racing_literal,sizeof(racing_literal)-1,&publisher->received))) return NULL;
    XrtManagedRoot *root = xrt_native_values_existing_root(&publisher->root);
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root,1,&frame))) return NULL;
    for (unsigned i = 0; i < 64; ++i)
        if (!managed_ok(SLOT_INTO(frame,0,xrt_native_literal_acquire(&publisher->root,&racing_literal_key,
            RACING_LITERAL_SLOTS,1,racing_literal,sizeof(racing_literal)-1,&slot_out)))) return NULL;
    if (!managed_ok(xrt_managed_frame_leave(root,frame))) return NULL;
    return NULL;
}

static void parallel_state_literals(XrtBillingOwner *billing, XrtModuleState *state,
    const XrtValueImage *image, ReentrantLiteralAllocator *allocator) {
    static const uint8_t warm_keys[2] = {0};
    LiteralPublisher publishers[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        XrtValueRoot *root = &publishers[i].root;
        if (!managed_ok(xrt_native_values_prepare_shared_billing(root,billing))) return;
        xrt_native_values_use_state(root,state,image);
        XrtManagedHeader *warm = NULL;
        if (!managed_ok(xrt_native_literal_find(root,&warm_keys[i],1,1,"warm",4,&warm))) return;
    }
    const XrtBillingStats before = xrt_native_values_literal_stats(&publishers[0].root);
    LiteralAllocationRace race = {.table_slots_bytes=RACING_LITERAL_SLOTS * sizeof(_Atomic(XrtManagedHeader *)),
        .string_bytes=sizeof(XrtStringBacking) + sizeof(racing_literal)};
    atomic_init(&race.table_ready,0);
    atomic_init(&race.string_ready,0);
    *allocator = (ReentrantLiteralAllocator){.race=&race};
    xr_thread_t threads[2];
    for (unsigned i = 0; i < 2; ++i) CHECK(xr_thread_create(threads+i,publish_literal,publishers+i));
    for (unsigned i = 0; i < 2; ++i) CHECK(xr_thread_join(threads[i],NULL) == 0);
    allocator->race = NULL;
    XrtManagedHeader *received = publishers[0].received;
    CHECK(received == publishers[1].received && xr_signed_rc_immortal(&received->references));
    const XrtStringBacking *text = (const XrtStringBacking *)received;
    CHECK(text->length == sizeof(racing_literal)-1 && !memcmp(text->bytes,racing_literal,sizeof(racing_literal)-1));
    const XrtBillingStats after = xrt_native_values_literal_stats(&publishers[0].root);
    CHECK(after.blocks == before.blocks + 3);
    for (unsigned i = 0; i < 2; ++i) CHECK(xrt_value_root_drain(&publishers[i].root) == XR_OS_IO_OK);
}

static void state_literals_across_native_roots(void) {
    static const uint8_t literal_set_key = 0;
    size_t owned = 0;
    XrtValueImageType type = {.kind=XRT_VALUE_STRING,.size=8,.alignment=8,.owned_count=1};
    XrtValueImage image = {.types=&type,.type_count=1,.owned_offsets=&owned,.owned_count=1};
    XrtModuleSpec module = {0};
    XrtModuleSlotSpec slot = {0,1,0,0,8,8};
    XrtModuleLayoutSpec spec = {&image,&module,1,NULL,0,&slot,1,8,8};
    XrtBillingOwner *billing = NULL;
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    ReentrantLiteralAllocator provider = {0};
    const XrtManagedAllocator allocator = {
        &provider,allocate_with_literal_lookup,free_literal_lookup_allocation,
        {&provider,retain_literal_provider,drop_literal_provider}};
    CHECK(xrt_billing_owner_new(&allocator,SIZE_MAX,&billing) == XRT_MANAGED_OK);
    const XrtBillingStats empty = xrt_billing_owner_stats(billing);
    if (!managed_ok(xrt_module_layout_new(billing,&spec,(XrtManagedLease){0},&layout))) return;
    if (!managed_ok(xrt_module_state_new(layout,billing,&state))) return;
    XrtManagedHeader *first = NULL;
    XrtBillingStats literals = {0};
    for (unsigned pass = 0; pass < 2; ++pass) {
        XrtValueRoot root = {0};
        if (!managed_ok(xrt_native_values_prepare_shared_billing(&root,billing))) return;
        xrt_native_values_use_state(&root,state,&image);
        XrtManagedHeader *value = NULL;
        if (!pass) {
            CHECK(xrt_native_literal_find(&root,&literal_set_key,1,1,"\xff",1,&value) ==
                XRT_MANAGED_BAD_UTF8 && !value);
            CHECK(xrt_native_values_literal_stats(&root).blocks == 2);
        }
        if (!managed_ok(xrt_native_literal_find(&root,&literal_set_key,1,1,"root",4,&value))) return;
        XrtBillingStats held = xrt_native_values_literal_stats(&root);
        if (!pass) {
            first = value;
            literals = held;
            CHECK(held.blocks == 3 && held.bytes);
            if (!managed_ok(xrt_module_begin(state,0))) return;
            if (!managed_ok(xrt_module_initialize(state,0,&value))) return;
            if (!managed_ok(xrt_module_ready(state,0))) return;
        } else {
            CHECK(value == first && held.blocks == literals.blocks && held.bytes == literals.bytes);
        }
        CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK && xrt_value_root_empty(&root));
        XrtModuleRef *reference = NULL;
        const void *binding = NULL;
        if (!managed_ok(xrt_module_reference(state,0,&reference))) return;
        if (!managed_ok(xrt_module_borrow(reference,&binding))) return;
        CHECK(*(XrtManagedHeader *const *)binding == first && xr_signed_rc_immortal(&first->references));
    }
    reentrant_state_literals(billing,state,&image,&provider);
    parallel_state_literals(billing,state,&image,&provider);
    xrt_module_state_drop(&state);
    xrt_module_layout_drop(&layout);
    const XrtBillingStats retired = xrt_billing_owner_stats(billing);
    CHECK(retired.bytes == empty.bytes && retired.blocks == empty.blocks);
    xrt_billing_owner_drop(billing);
}

static void checked_directory_name_append(XrtManagedRoot *root, XrtBillingOwner *billing,
    const XrtBackingTypes *backings) {
    enum { NAMES, NAME, SLOT_COUNT };
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, SLOT_COUNT, &frame))) return;
    if (!managed_ok(SLOT_INTO(frame, NAMES, xrt_native_array_empty_checked(XRT_BACKING_ARRAY_STRING, &slot_out)))) return;
    if (!managed_ok(SLOT_INTO(frame, NAME, xrt_string_backing_create(backings, "entry", 5, 0, &slot_out)))) return;
    XrtManagedHeader *before = NULL, *borrowed_name = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, NAMES, &before))) return;
    if (!managed_ok(xrt_managed_slot_borrow(frame, NAME, &borrowed_name))) return;
    XrtPlace binding = {.frame=frame,.slot=NAMES,.nulls=XRT_PLACE_NONNULL};
    XrtArrayUpdate push = {.operation=XRT_ARRAY_UPDATE_PUSH,
        .item={.kind=XRT_BACKING_ARRAY_STRING,.value.string=(XrtStringBacking *)borrowed_name}};
    XrtBillingStats bill = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_native_array_update_place_checked(binding, XRT_BACKING_ARRAY_STRING, &push) ==
        XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    XrtManagedHeader *same = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, NAMES, &same))) return;
    CHECK(same == before && !((const XrtArrayBacking *)same)->length);
    CHECK(xrt_billing_owner_stats(billing).bytes == bill.bytes);
    if (!managed_ok(xrt_native_array_update_place_checked(binding, XRT_BACKING_ARRAY_STRING, &push))) return;
    XrtManagedHeader *array = NULL;
    if (!managed_ok(xrt_managed_slot_borrow(frame, NAMES, &array))) return;
    CHECK(((const XrtArrayBacking *)array)->length == 1);
    XrtArrayItem item = {0};
    xrt_native_array_get(array, XRT_BACKING_ARRAY_STRING, 0, &item, 1);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK((XrtManagedHeader *)item.value.string == borrowed_name);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void checked_array_equal_scratch(XrtBillingOwner *billing) {
    static const size_t offsets[] = {0};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_ARRAY_I64,.size=8,.alignment=8,.owned_count=1},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=1},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=2},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=3},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=4},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=5},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=6},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=7},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=8}
    };
    static const XrtValueImage image = {.types=types,.type_count=9,.owned_offsets=offsets,.owned_count=1};
    XrtManagedHeader *owner = NULL;
    if (!managed_ok(xrt_native_array_inline_empty_checked(&image, 9, &owner))) return;
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    bool equal = false;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_native_array_equal(&image, 9, owner, owner, &equal, 1) == XRT_MANAGED_OOM && !equal);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_native_array_equal(&image, 9, owner, owner, &equal, 1) == XRT_MANAGED_OK && equal);
    CHECK(xrt_native_array_equal(&image, 0, owner, owner, &equal, 1) == XRT_MANAGED_ARGUMENT && equal);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(before.blocks == after.blocks && before.bytes == after.bytes);
    xrt_managed_drop(owner);
}

static void checked_empty_array_root(void *context) {
    XrtBillingOwner *billing = context;
    XrtManagedRoot *root = NULL;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_native_managed_root_checked(&root) == XRT_MANAGED_OOM && !root);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    if (!managed_ok(xrt_native_managed_root_checked(&root))) return;
    CHECK(root && root == test_root());

    const XrtBackingTypes *backings = NULL;
    if (!managed_ok(xrt_native_values_backings(xrt_value_root_active(), &backings))) return;
    CHECK(backings);
    for (unsigned k = 0; k < XRT_BACKING_ARRAY_COUNT; ++k) {
        XrtBackingArrayKind kind = (XrtBackingArrayKind)k;
        XrtBillingStats before = xrt_billing_owner_stats(billing);
        XrtManagedHeader *owner = NULL;
        xrt_billing_owner_fail_after(billing, 0);
        CHECK(xrt_native_array_empty_checked(kind, &owner) == XRT_MANAGED_OOM);
        CHECK(!owner && xrt_billing_owner_stats(billing).bytes == before.bytes);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        if (!managed_ok(xrt_native_array_empty_checked(kind, &owner))) return;
        CHECK(xrt_backing_array_matches(owner, kind));
        const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
        CHECK(!array->length && !array->capacity);
        xrt_managed_drop(owner);
        CHECK(xrt_billing_owner_stats(billing).bytes == before.bytes);
    }

    static const size_t offsets[] = {0};
    static const XrtValueImageSlot fields[] = {{.type=1}};
    static const XrtValueImageType types[] = {
        {.kind=XRT_VALUE_STRING,.size=8,.alignment=8,.owned_count=1},
        {.kind=XRT_VALUE_TUPLE,.size=8,.alignment=8,.owned_count=1,.field_count=1},
        {.kind=XRT_VALUE_ARRAY_INLINE,.size=8,.alignment=8,.owned_count=1,.element=2}
    };
    static const XrtValueImage image = {.types=types,.type_count=3,.slots=fields,.slot_count=1,
        .owned_offsets=offsets,.owned_count=1};
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    xrt_billing_owner_fail_after(billing, 1);
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_native_array_inline_empty_checked(&image, 3, &owner) == XRT_MANAGED_OOM);
    CHECK(!owner && xrt_billing_owner_stats(billing).bytes == before.bytes);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    if (!managed_ok(xrt_native_array_inline_empty_checked(&image, 3, &owner))) return;
    CHECK(owner);
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    CHECK(!array->length && !array->capacity);
    bool equal = true;
    CHECK(xrt_native_array_equal(&image, 3, owner, owner, &equal, 1) == XRT_MANAGED_ARGUMENT && equal);
    xrt_managed_drop(owner);
    checked_array_equal_scratch(billing);
    checked_directory_name_append(root, billing, backings);
}

static void managed_checked_empty_arrays(void) {
    XrtLocationOwner *source = locations("array-empty.xr");
    XrtExecutionFailure failure = {0};
    XrtValueRoot value_root = {0};
    XrtBillingOwner *billing = NULL;
    if (!managed_ok(xrt_native_values_prepare(&value_root, &billing))) return;
    CHECK(xrt_billing_owner_retain(billing));
    CHECK(xrt_run_embedded_owned(source, &failure, checked_empty_array_root, billing, &value_root) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&value_root) && !xrt_value_root_active());
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(source);
}
static void managed_directory_allocation_failure(void *context) {
    const bool fail_close = *(const bool *)context;
    XrtNativeDirectoryStatus closed = fail_close ? xrt_native_host_directory_cleanup_close_checked(0, 2) : 0;
    CHECK((closed != 0) == fail_close);
    xrt_fatal_managed_with_directory(xrt_exec_current(), XRT_MANAGED_OOM, 1, closed);
}

static void managed_directory_allocation_cleanup(void) {
    const XrtSourceLocation positions[] = {
        {"allocation.xr", sizeof("allocation.xr") - 1, 4, 9, 4, 28},
        {"allocation.xr", sizeof("allocation.xr") - 1, 3, 13, 3, 13},
    };
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(positions, 2, &owner) == XRT_LOCATION_OK);
    for (unsigned trial = 0; trial < 2; ++trial) {
        bool fail_close = trial != 0;
        XrtValueRoot root = {0};
        XrtExecutionFailure failure = {0};
        VM_FATAL(xrt_run_embedded_owned(owner, &failure, managed_directory_allocation_failure,
            &fail_close, &root), fail_close ? VM_VALUE_FAILURE(3,"allocation.xr:4:9-4:28")
            "note: directory cleanup rejected its token at allocation.xr:3:13-3:13\n" :
            VM_VALUE_FAILURE(3,"allocation.xr:4:9-4:28"));
    }
    xrt_locations_release(owner);
}

static void managed_host_pipe(void) {
    XrtValueRoot first = {0}, peer = {0};
    XrtValueBinding caller = xrt_value_root_bind((XrtValueBinding){.root=&first});
    int64_t read = -7, write = -9;
    CHECK(xrt_native_pipe_open(&read, &write, 0) && read > 0 && write > 0 && read != write);
    CHECK(xrt_native_pipe_close(read, 0) && !xrt_native_pipe_close(read, 0));

    (void)xrt_value_root_bind((XrtValueBinding){.root=&peer});
    int64_t peer_read = 0, peer_write = 0;
    CHECK(xrt_native_pipe_open(&peer_read, &peer_write, 0));
    CHECK(!xrt_native_pipe_close(write, 0));
    (void)xrt_value_root_bind(caller);
    CHECK(xrt_value_root_drain(&first) == XR_OS_IO_OK && xrt_value_root_empty(&first));
    CHECK(xrt_value_root_drain(&peer) == XR_OS_IO_OK && xrt_value_root_empty(&peer));
}

static const size_t bound_pipe_read_offsets[] = {offsetof(XrtHostNullableOwner, owner),
    sizeof(XrtHostNullableOwner) + offsetof(XrtHostNullableOwner, owner)};
static const XrtManagedFrameSpec bound_pipe_read_frame = {.slot_count=2,
    .payload_size=2 * sizeof(XrtHostNullableOwner), .payload_alignment=_Alignof(XrtHostNullableOwner),
    .owned_offsets=bound_pipe_read_offsets};

static void await_pipe_transfer(XrtPipeWait *wait) {
    XrtTaskResult wake = {0};
    CHECK(xrt_sched_await(xrt_execution_tasks(), wait->ready, &wake) == XRT_MANAGED_OK);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    xrt_native_pipe_resume(wait, wake);
    while (wait->ready) {
        xr_thread_yield();
        xrt_native_pipe_resume(wait, wake);
    }
}

static void bound_pipe_read(void *context) {
    unsigned scenario = *(unsigned *)context;
    bool fail_allocation = scenario == 1;
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &bound_pipe_read_frame, &frame, &payload))) return;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    if (!managed_ok(xrt_native_values_prepare(xrt_value_root_current(1), &billing))) return;
    if (!managed_ok(xrt_native_values_backings(xrt_value_root_current(1), &types))) return;

    int64_t reader = 0, writer = 0;
    CHECK(xrt_native_pipe_open(&reader, &writer, 1));
    XrtPipeWait wait = {0};
    if (!managed_ok(xrt_native_pipe_read_begin(&wait, writer, 8, 1))) return;
    CHECK(!wait.request && !wait.ready);
    nullable_land(payload, xrt_native_pipe_read_finish(&wait, 1));
    CHECK(!*(uint8_t *)payload && !host_file_borrow(frame, 0));

    if (scenario != 2) CHECK(xrt_native_pipe_close(writer, 1));
    if (!managed_ok(xrt_native_pipe_read_begin(&wait, reader, scenario == 2 ? 0 : 8, 1))) return;
    CHECK(wait.request && wait.ready == XRT_TASK_PARKED && !xrt_native_pipe_close(reader, 1));
    await_pipe_transfer(&wait);
    if (fail_allocation) xrt_billing_owner_fail_after(billing, 0);
    XrtManagedHeader *made = xrt_native_pipe_read_finish(&wait, 1);
    CHECK(!fail_allocation && !wait.request && !wait.ready);
    nullable_land(payload, made);
    CHECK(*(uint8_t *)payload && !host_file_borrow(frame, 1));
    check_file_read_bytes(frame, 0, NULL, 0, 0);
    if (scenario == 2) CHECK(xrt_native_pipe_close(writer, 1));
    CHECK(xrt_native_pipe_close(reader, 1));
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

typedef struct BoundPipeReadCancel {
    XrtPipeWait wait;
    XrtTaskHandle started;
    XrtManagedRoot *root;
    XrtManagedFrame *parked;
    int64_t reader;
} BoundPipeReadCancel;

static void drop_bound_pipe_read(void *context) {
    BoundPipeReadCancel *operation = context;
    xrt_native_pipe_drop(&operation->wait);
    if (operation->parked) if (!managed_ok(xrt_managed_frame_discard(&operation->parked))) return;
}

static XrtTaskStep resume_bound_pipe_read(void *context, XrtTaskResult wake) {
    BoundPipeReadCancel *operation = context;
    xrt_native_pipe_resume(&operation->wait, wake);
    if (operation->wait.ready) return (XrtTaskStep){.wait_for=operation->wait.ready,
        .resume=resume_bound_pipe_read, .frame=operation, .drop_frame=drop_bound_pipe_read};
    XrtManagedFrameLocations locations = {0};
    xrt_managed_frame_resume(operation->root, &operation->parked, &locations);
    CHECK(!xrt_native_pipe_read_finish(&operation->wait, 1));
    CHECK(xrt_exec_current()->status != XRT_STATUS_OK && !operation->wait.request &&
        !operation->wait.ready && !*(uint8_t *)locations.payload);
    return (XrtTaskStep){0};
}

static XrtTaskStep start_bound_pipe_read(void *context, uint32_t worker,
    const int64_t *arguments, uint32_t count) {
    (void)worker;
    (void)arguments;
    CHECK(!count);
    BoundPipeReadCancel *operation = context;
    operation->root = test_root();
    if (!operation->root) return (XrtTaskStep){.failed=true};
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter_layout(operation->root, &bound_pipe_read_frame, &frame))) return (XrtTaskStep){.failed=true};
    if (!managed_ok(xrt_native_pipe_read_begin(&operation->wait, operation->reader, 8, 1))) return (XrtTaskStep){.failed=true};
    CHECK(operation->wait.ready == XRT_TASK_PARKED);
    if (!managed_ok(xrt_managed_frame_park(operation->root, frame, &operation->parked))) return (XrtTaskStep){.failed=true};
    if (!managed_ok(xrt_sched_resolve(xrt_execution_tasks(), operation->started, (XrtTaskResult){0}))) return (XrtTaskStep){.failed=true};
    return (XrtTaskStep){.wait_for=operation->wait.ready, .resume=resume_bound_pipe_read,
        .frame=operation, .drop_frame=drop_bound_pipe_read};
}

static void cancel_bound_pipe_read(void *context) {
    BoundPipeReadCancel *operation = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    int64_t writer = 0;
    CHECK(xrt_native_pipe_open(&operation->reader, &writer, 1));
    XrtTaskHandle read_task = NULL;
    if (!managed_ok(xrt_sched_promise(scheduler, &operation->started))) return;
    if (!managed_ok(xrt_sched_spawn(scheduler, start_bound_pipe_read, operation, 0, NULL, 0, &read_task))) return;
    XrtTaskResult result = {0};
    if (!managed_ok(xrt_sched_await(scheduler, operation->started, &result))) return;
    if (!managed_ok(xrt_sched_release(scheduler, operation->started))) return;
    CHECK(!xrt_native_pipe_close(operation->reader, 1));
    if (!managed_ok(xrt_sched_cancel(scheduler, read_task, 1))) return;
    if (!managed_ok(xrt_sched_await(scheduler, read_task, &result))) return;
    CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1);
    CHECK(xrt_native_pipe_close(operation->reader, 1) && xrt_native_pipe_close(writer, 1));
    if (!managed_ok(xrt_sched_release(scheduler, read_task))) return;
}

static void managed_bound_pipe_read(void) {
    XrtLocationOwner *owner = locations("pipe-read-owner.xr");
    for (unsigned stage = 0; stage < 3; ++stage) {
        XrtValueRoot root = {0};
        XrtExecutionFailure failure = {0};
        if (stage == 1) {
            VM_FATAL(xrt_run_embedded_owned(owner, &failure, bound_pipe_read, &stage, &root),
                VALUE_AT(3,"pipe-read-owner.xr"));
        } else CHECK(xrt_run_embedded_owned(owner, &failure, bound_pipe_read, &stage, &root) == XRT_EXECUTION_COMPLETED);
        CHECK(xrt_value_root_empty(&root));
        xrt_execution_failure_drop(&failure);
    }
    BoundPipeReadCancel cancelled = {0};
    XrtValueRoot root = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, cancel_bound_pipe_read, &cancelled,
        &root) == XRT_EXECUTION_COMPLETED);
    CHECK(!cancelled.wait.request && !cancelled.parked && xrt_value_root_empty(&root));
    xrt_locations_release(owner);
}

typedef struct PipeWriteFailure {
    bool first_drive, observed;
} PipeWriteFailure;

static void bound_pipe_write_failure(void *context) {
    PipeWriteFailure *probe = context;
    XrtValueRoot *value_root = xrt_value_root_current(1);
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    if (!managed_ok(xrt_managed_frame_enter_layout(root, &bound_pipe_read_frame, &frame))) return;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    if (!managed_ok(xrt_native_values_prepare(value_root, &billing))) return;
    if (!managed_ok(xrt_native_values_backings(value_root, &types))) return;
    const uint8_t bytes[] = {0, 128, 255};
    if (!managed_ok(SLOT_INTO(frame, 0, xrt_array_backing_u8_create(types, bytes, sizeof(bytes), sizeof(bytes), &slot_out)))) return;
    int64_t reader, writer;
    CHECK(xrt_native_pipe_open(&reader, &writer, 1));
    XrtScheduler *tasks = xrt_execution_tasks();
    if (!probe->first_drive) {
        /* Charge the scheduler's shared plans before injecting the worker
         * snapshot failure. A separate cold drive exercises their failure. */
        CHECK(xrt_sched_drain(tasks) == XRT_MANAGED_OK && xrt_exec_current()->status == XRT_STATUS_OK);
    }
    /* The transfer record and the raw operation allocate before the worker
     * can acquire its independent snapshot. Fail that snapshot allocation. */
    if (!probe->first_drive) xrt_billing_owner_fail_after(billing, 2);
    XrtPipeWait wait = {0};
    if (!managed_ok(xrt_native_pipe_write_begin(&wait, writer, host_file_borrow(frame, 0), 1))) return;
    CHECK(wait.ready == XRT_TASK_PARKED && wait.request);
    if (probe->first_drive) {
        CHECK(tasks->requested_workers > 1 && !tasks->values_shared);
        xrt_billing_owner_fail_after(billing, 0);
        XrtTaskResult wake = {0};
        XrtManagedStatus status = xrt_sched_await(tasks, wait.ready, &wake);
        CHECK(status == XRT_MANAGED_OOM && !tasks->values_shared && xrt_exec_current()->status == XRT_STATUS_OK);
        if (vm_death_name) xrt_fatal_managed(xrt_exec_current(), status, 1);
        xrt_billing_owner_fail_after(billing, SIZE_MAX);
        /* A failed drive has no completion to publish. Release the caller's
         * reference and let shutdown retire the external wait. */
        xrt_native_pipe_drop(&wait);
        CHECK(!wait.request && !wait.ready);
        probe->observed = true;
        return;
    }
    await_pipe_transfer(&wait);
    (void)xrt_native_pipe_write_finish(&wait, 1);
    CHECK(false);
}

static void managed_bound_pipe_write(bool first_drive) {
    XrtLocationOwner *owner = locations("pipe-write-owner.xr");
    XrtValueRoot root = {0};
    XrtExecutionFailure failure = {0};
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(&root, &billing) == XRT_MANAGED_OK && xrt_billing_owner_retain(billing));
    PipeWriteFailure probe = {.first_drive=first_drive};
    VM_FATAL_ARG(xrt_run_embedded_owned(owner, &failure, bound_pipe_write_failure, &probe, &root),
        VALUE_AT(3,"pipe-write-owner.xr"), first_drive ? "1" : "0");
    if (first_drive) {
        CHECK(xrt_run_embedded_owned(owner, &failure, bound_pipe_write_failure, &probe, &root)
            == XRT_EXECUTION_COMPLETED && probe.observed);
    } else CHECK(xrt_value_root_drain(&root) == XR_OS_IO_OK);
    CHECK(xrt_value_root_empty(&root));
    CHECK(xrt_billing_owner_stats(billing).blocks == 1);
    xrt_billing_owner_drop(billing);
    xrt_locations_release(owner);
}

typedef struct PipeStdioProbe {
    const XrtLocationOwner *locations;
    const char *executable;
    XrtHostPipeStdioRequest request;
} PipeStdioProbe;

static void foreign_pipe_stdio(void *context) {
    PipeStdioProbe *probe = context;
    int64_t reader, writer;
    CHECK(xrt_native_pipe_open(&reader, &writer, 1));
    XrtHostPipeStdio output = {0};
    bool attached = true;
    CHECK(xrt_host_pipe_stdio_copy(&probe->request, &output, &attached, 1) == XR_OS_IO_OK && !attached);
    for (size_t index = 0; index < 3; ++index) CHECK(!output.streams[index].anchor);
    CHECK(xrt_native_pipe_close(reader, 1) && xrt_native_pipe_close(writer, 1));
}

#if !defined(XR_OS_WINDOWS)
static const uint8_t pipe_stdio_input[] = {0, 128, 255};
static const uint8_t pipe_stdio_output[] = {255, 0, 128};
static const uint8_t pipe_stdio_error[] = {128, 255, 0};

static int pipe_stdio_child(void) {
    uint8_t input[sizeof(pipe_stdio_input)];
    CHECK(fread(input, 1, sizeof(input), stdin) == sizeof(input));
    CHECK(!memcmp(input, pipe_stdio_input, sizeof(input)) && fgetc(stdin) == EOF && feof(stdin));
    CHECK(fwrite(pipe_stdio_output, 1, sizeof(pipe_stdio_output), stdout) == sizeof(pipe_stdio_output));
    CHECK(fwrite(pipe_stdio_error, 1, sizeof(pipe_stdio_error), stderr) == sizeof(pipe_stdio_error));
    CHECK(!fflush(stdout) && !fflush(stderr));
    return 23;
}

static void check_pipe_stdio_copy_failure(const XrtHostPipeStdioRequest *request) {
    struct rlimit original;
    CHECK(getrlimit(RLIMIT_NOFILE, &original) == 0);
    struct rlimit limited = original;
    int descriptors[128], descriptor;
    if (limited.rlim_cur > sizeof(descriptors) / sizeof(descriptors[0]))
        limited.rlim_cur = sizeof(descriptors) / sizeof(descriptors[0]);
    CHECK(setrlimit(RLIMIT_NOFILE, &limited) == 0);
    size_t count = 0;
    while ((descriptor = open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0) {
        CHECK(count < sizeof(descriptors) / sizeof(descriptors[0]));
        descriptors[count++] = descriptor;
    }
    CHECK(errno == EMFILE && count > 0);
    int available = descriptors[--count];
    CHECK(close(available) == 0);

    XrtHostPipeStdio copies = {0};
    bool attached = true;
    XrOsIoStatus status = xrt_host_pipe_stdio_copy(request, &copies, &attached, 1);
    /* The second duplicate exhausts the descriptors. The first must have
     * retired, leaving the same available slot and preserving the output. */
    CHECK(open("/dev/null", O_RDONLY | O_CLOEXEC) == available && close(available) == 0);
    CHECK(setrlimit(RLIMIT_NOFILE, &original) == 0);
    while (count) CHECK(close(descriptors[--count]) == 0);
    CHECK(status == XR_OS_IO_IO && attached &&
        !copies.streams[0].anchor && !copies.streams[1].anchor && !copies.streams[2].anchor);
}

static pid_t start_pipe_stdio_child(const char *executable, const XrtHostPipeStdio *stdio) {
    posix_spawn_file_actions_t actions;
    CHECK(!posix_spawn_file_actions_init(&actions));
    for (int stream = 0; stream < 3; ++stream) {
        int descriptor = (int)stdio->streams[stream].handle;
        int flags = fcntl(descriptor, F_GETFD);
        CHECK(descriptor >= 3 && flags >= 0 && (flags & FD_CLOEXEC));
        CHECK(!posix_spawn_file_actions_adddup2(&actions, descriptor, stream));
        CHECK(!posix_spawn_file_actions_addclose(&actions, descriptor));
    }
    char mode[] = "--owned-stdio-child";
    char *arguments[] = {(char *)executable, mode, NULL};
    /* Keep the sanitizer and symbolizer settings used by the test runner. */
    extern char **environ;
    pid_t child = 0;
    int started = posix_spawn(&child, executable, &actions, NULL, arguments, environ);
    CHECK(!posix_spawn_file_actions_destroy(&actions) && !started && child > 0);
    return child;
}

static void read_pipe_stdio(XrtManagedFrame *frame, void *payload, int64_t token, const uint8_t *expected, size_t length) {
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        XrtPipeWait wait = {0};
        if (!managed_ok(xrt_native_pipe_read_begin(&wait, token, 8, 1))) return;
        await_pipe_transfer(&wait);
        nullable_land(payload, xrt_native_pipe_read_finish(&wait, 1));
        check_file_read_bytes(frame, 0, expected, attempt ? 0 : length, attempt ? 0 : length);
    }
}

static void exchange_pipe_stdio(pid_t child, int64_t input, int64_t output, int64_t error) {
    XrtValueRoot *value_root = xrt_value_root_current(1);
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    const XrtBackingTypes *types = NULL;
    void *payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &bound_pipe_read_frame, &frame, &payload))) return;
    if (!managed_ok(xrt_native_values_backings(value_root, &types))) return;
    if (!managed_ok(SLOT_INTO(frame, 1, xrt_array_backing_u8_create(types, pipe_stdio_input,
        sizeof(pipe_stdio_input), sizeof(pipe_stdio_input), &slot_out)))) return;
    XrtPipeWait writing = {0};
    if (!managed_ok(xrt_native_pipe_write_begin(&writing, input, host_file_borrow(frame, 1), 1))) return;
    if (!managed_ok(xrt_managed_slot_drop(frame, 1))) return;
    await_pipe_transfer(&writing);
    CHECK(xrt_native_pipe_write_finish(&writing, 1) == sizeof(pipe_stdio_input));
    CHECK(xrt_native_pipe_close(input, 1));
    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 23);
    read_pipe_stdio(frame, payload, output, pipe_stdio_output, sizeof(pipe_stdio_output));
    read_pipe_stdio(frame, payload, error, pipe_stdio_error, sizeof(pipe_stdio_error));
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}
#endif

static void bound_pipe_stdio(void *context) {
    PipeStdioProbe *probe = context;
    int64_t input[2], output[2], error[2];
    CHECK(xrt_native_pipe_open(input, input + 1, 1));
    CHECK(xrt_native_pipe_open(output, output + 1, 1));
    CHECK(xrt_native_pipe_open(error, error + 1, 1));
    XrtHostPipeStdio copies = {0};
    XrtHostPipeStdioRequest invalid = {.tokens={input[0], output[0], error[1]}, .redirected={true, true, true}};
    bool attached = true;
    CHECK(xrt_host_pipe_stdio_copy(&invalid, &copies, &attached, 1) == XR_OS_IO_OK && !attached);
    CHECK(!copies.streams[0].anchor && !copies.streams[1].anchor && !copies.streams[2].anchor);

    probe->request = (XrtHostPipeStdioRequest){
        .tokens={input[0], output[1], error[1]}, .redirected={true, true, true}};
    XrtExecutionFailure failure = {0};
    XrtValueRoot foreign = {0};
    CHECK(xrt_run_embedded_owned(probe->locations, &failure, foreign_pipe_stdio, probe, &foreign) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&foreign));
#if !defined(XR_OS_WINDOWS)
    check_pipe_stdio_copy_failure(&probe->request);
#endif
    CHECK(xrt_host_pipe_stdio_copy(&probe->request, &copies, &attached, 1) == XR_OS_IO_OK && attached);
    XrtHostPipeStdio cloned = copies;
    CHECK(xrt_host_pipe_stdio_close(&cloned) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xrt_host_pipe_stdio_copy(&probe->request, &copies, &attached, 1) == XR_OS_IO_BAD_ARGUMENT);
    CHECK(xrt_native_pipe_close(input[0], 1) && xrt_native_pipe_close(output[1], 1) &&
        xrt_native_pipe_close(error[1], 1));
    XrtHostPipeStdio stale = {0};
    CHECK(xrt_host_pipe_stdio_copy(&probe->request, &stale, &attached, 1) == XR_OS_IO_OK && !attached);
#if defined(XR_OS_WINDOWS)
    for (size_t index = 0; index < 3; ++index) {
        DWORD flags;
        HANDLE handle = (HANDLE)copies.streams[index].handle;
        CHECK(GetHandleInformation(handle, &flags) && !(flags & HANDLE_FLAG_INHERIT));
        CHECK(GetFileType(handle) == FILE_TYPE_PIPE);
    }
#else
    pid_t child = start_pipe_stdio_child(probe->executable, &copies);
#endif
    CHECK(xrt_host_pipe_stdio_close(&copies) == XR_OS_IO_OK);
    CHECK(xrt_host_pipe_stdio_close(&copies) == XR_OS_IO_OK);
#if defined(XR_OS_WINDOWS)
    CHECK(xrt_native_pipe_close(input[1], 1));
#else
    exchange_pipe_stdio(child, input[1], output[0], error[0]);
#endif
    CHECK(xrt_native_pipe_close(output[0], 1) && xrt_native_pipe_close(error[0], 1));
}

static void managed_bound_pipe_stdio(const char *executable) {
    XrtLocationOwner *owner = locations("pipe-stdio-owner.xr");
    PipeStdioProbe probe = {.locations=owner, .executable=executable};
    XrtValueRoot root = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, bound_pipe_stdio, &probe, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
    xrt_locations_release(owner);
}

static void receive_nullable_bytes(void *context) {
    (void)context;
    XrtValueRoot *value_root = xrt_value_root_current(1);
    XrtManagedRoot *root = test_root();
    if (!root) return;
    XrtManagedFrame *frame = NULL;
    void *payload = NULL;
    if (!managed_ok(xrt_managed_frame_enter_payload(root, &bound_pipe_read_frame, &frame, &payload))) return;
    XrtHostNullableOwner *optional = payload;
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    if (!managed_ok(xrt_native_values_prepare(value_root, &billing))) return;
    if (!managed_ok(xrt_native_values_backings(value_root, &types))) return;
    XrtBillingStats empty = xrt_billing_owner_stats(billing);

    static const uint8_t bytes[] = {0, 128, 255};
    if (!managed_ok(SLOT_INTO(frame, 1, xrt_array_backing_u8_create(types, bytes, sizeof(bytes), sizeof(bytes), &slot_out)))) return;
    XrtTaskResult some = {.kind=XRT_TASK_NULLABLE_ARRAY_U8};
    if (!managed_ok(xrt_managed_slot_take(frame, 1, &some.managed))) return;
    nullable_land(optional, xrt_native_task_receive_nullable_bytes(some, false, 1));
    CHECK(optional->present == 1 && optional->owner == some.managed);
    check_file_read_bytes(frame, 0, bytes, sizeof(bytes), sizeof(bytes));
    CHECK(!host_file_borrow(frame, 1));

    /* A cancelled read is not a successful None. It must leave the old
     * home in place and carry the source to the caller. */
    XrtTaskResult cancelled = {.kind=XRT_TASK_CANCELLED, .source_id=1};
    CHECK(!xrt_native_task_receive_nullable_bytes(cancelled, true, 0));
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    XrtExecutionFailure pending = {0};
    xrt_exec_take(xrt_exec_current(), &pending);
    CHECK(pending.kind == XRT_FAILURE_VALUE && pending.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        pending.detail.value.source_id == 1);
    xrt_execution_failure_drop(&pending);
    CHECK(optional->present == 1 && optional->owner == some.managed);
    check_file_read_bytes(frame, 0, bytes, sizeof(bytes), sizeof(bytes));

    if (!managed_ok(SLOT_INTO(frame, 1, xrt_array_backing_u8_create(types, NULL, 0, 0, &slot_out)))) return;
    XrtTaskResult borrowed_empty = {.kind=XRT_TASK_NULLABLE_ARRAY_U8};
    if (!managed_ok(xrt_managed_slot_take(frame, 1, &borrowed_empty.managed))) return;
    nullable_land(optional, xrt_native_task_receive_nullable_bytes(borrowed_empty, true, 1));
    xrt_managed_drop(borrowed_empty.managed);
    CHECK(optional->present == 1 && optional->owner == borrowed_empty.managed);
    check_file_read_bytes(frame, 0, NULL, 0, 0);

    nullable_land(optional, xrt_native_task_receive_nullable_bytes((XrtTaskResult){.kind=XRT_TASK_NULLABLE_ARRAY_U8},
        true, 1));
    CHECK(!optional->present && !optional->owner && !host_file_borrow(frame, 1));
    XrtBillingStats released = xrt_billing_owner_stats(billing);
    CHECK(released.bytes == empty.bytes && released.blocks == empty.blocks);
    if (!managed_ok(xrt_managed_frame_leave(root, frame))) return;
}

static void managed_nullable_bytes_result(void) {
    XrtLocationOwner *owner = locations("nullable-continuation-result.xr");
    XrtValueRoot root = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded_owned(owner, &failure, receive_nullable_bytes, NULL, &root) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&root));
    xrt_locations_release(owner);
}

typedef enum PipeOpenCheck { PIPE_OPEN_DIRECT, PIPE_OPEN_NATIVE, PIPE_OPEN_CLEANUP } PipeOpenCheck;

typedef struct PipeOpenRequest {
    unsigned polls, cancel_at;
    XrXirValueStatus expected;
    size_t allocations;
    bool retire_prior, retired_prior;
    PipeOpenCheck check;
    int64_t read, write;
    XrtBillingOwner *billing;
    void *reserved;
    size_t reserved_bytes;
} PipeOpenRequest;

static bool pipe_open_current(void *context) {
    PipeOpenRequest *request = context;
    return !request->cancel_at || ++request->polls < request->cancel_at;
}

static void controlled_pipe_open(void *context) {
    PipeOpenRequest *request = context;
    XrtBillingOwner *prior_billing = NULL;
    XrtBillingStats before = {0};
    int64_t prior_read = 0, prior_write = 0;
    if (request->retire_prior) {
        if (!managed_ok(xrt_native_values_prepare(xrt_value_root_current(1), &prior_billing))) return;
        before = xrt_billing_owner_stats(prior_billing);
        const unsigned cancel_at = request->cancel_at;
        request->cancel_at = 0;
        CHECK(xrt_native_pipe_open(&prior_read, &prior_write, 0));
        request->cancel_at = cancel_at;
    }
    if (request->expected != XR_XIR_VALUE_CANCELLED) {
        XrtValueRoot *root = xrt_value_root_current(1);
        XrtBillingOwner *billing = NULL;
        if (!managed_ok(xrt_native_values_prepare(root, &billing))) return;
        if (request->expected == XR_XIR_VALUE_OOM) {
            xrt_billing_owner_fail_after(billing, request->allocations);
        } else {
            const size_t used = xrt_billing_owner_stats(billing).bytes;
            CHECK(used < root->byte_limit && xrt_billing_owner_retain(billing));
            request->billing = billing;
            request->reserved_bytes = (size_t)root->byte_limit - used;
            if (!managed_ok(xrt_managed_metadata_allocate(billing, request->reserved_bytes, &request->reserved))) return;
        }
    }
    if (!request->retire_prior) {
        (void)xrt_native_pipe_open(&request->read, &request->write, 1);
        return;
    }
    if (request->check == PIPE_OPEN_DIRECT) {
        const XrtHostPipeOpenResult result = xrt_host_pipe_open(1);
        CHECK(!result.read_token && !result.write_token && result.source == 1);
        CHECK(xrt_host_pipe_open_failed(&result));
    } else CHECK(!xrt_native_pipe_open(&request->read, &request->write, 1));
    XrtExec *exec = xrt_exec_current();
    CHECK(exec->status == XRT_STATUS_CANCEL);
    CHECK(xrt_unwind_begin(exec));
    if (request->check == PIPE_OPEN_CLEANUP) {
        xrt_native_exec_pipe_cleanup_close(-1, -1, 0);
        xrt_native_exec_pipe_cleanup_close(prior_read, prior_write, 0);
        CHECK(!xrt_native_exec_pipe_close(prior_read, -1, 0));
        CHECK(!xrt_native_exec_pipe_close_write(prior_write, 0));
    } else {
        CHECK(xrt_native_exec_pipe_close(prior_read, prior_write, 0));
        CHECK(!xrt_native_exec_pipe_close(prior_read, prior_write, 0));
    }
    const XrtBillingStats after = xrt_billing_owner_stats(prior_billing);
    CHECK(after.bytes == before.bytes + request->reserved_bytes &&
        after.blocks == before.blocks + (request->reserved != NULL));
    request->retired_prior = true;
    xrt_unwind_end(exec);
    CHECK(exec->status == XRT_STATUS_CANCEL);
}

static void managed_host_pipe_open_failure(bool retire_prior, PipeOpenCheck check) {
    XrtLocationOwner *owner = locations("pipe-open.xr");
    static const struct {
        unsigned cancel_at;
        size_t allocations;
        XrXirValueStatus status;
    } stages[] = {
        {1, 0, XR_XIR_VALUE_CANCELLED}, {4, 0, XR_XIR_VALUE_CANCELLED},
        {0, 0, XR_XIR_VALUE_OOM}, {0, 1, XR_XIR_VALUE_OOM},
        {0, 0, XR_XIR_VALUE_MEMORY_LIMIT}
    };
    for (size_t stage = 0; stage < sizeof(stages) / sizeof(*stages); ++stage) {
        PipeOpenRequest request = {.cancel_at=stages[stage].cancel_at, .expected=stages[stage].status,
            .allocations=stages[stage].allocations, .retire_prior=retire_prior, .check=check, .read=-13, .write=-17};
        XrtHostExecutionControl control = {.context=&request, .current=pipe_open_current};
        XrtValueRoot root = {.byte_limit=request.expected == XR_XIR_VALUE_MEMORY_LIMIT ? 8u * 1024u * 1024u : 0};
        XrtExecutionFailure failure = {0};
        if (!request.cancel_at) {
            char argument[8];
            snprintf(argument, sizeof(argument), "%u%u%u", retire_prior ? 1u : 0u, (unsigned)check, (unsigned)stage);
            if (!vm_death_name || !strcmp(vm_death_argument, argument)) {
                VM_FATAL_ARG(xrt_run_embedded_owned_controlled(owner, &failure, controlled_pipe_open,
                    &request, &root, NULL), request.expected == XR_XIR_VALUE_OOM ?
                    VALUE_AT(3,"pipe-open.xr") : VALUE_AT(8,"pipe-open.xr"), argument);
            }
            continue;
        }
        CHECK(xrt_run_embedded_owned_controlled(owner, &failure, controlled_pipe_open,
            &request, &root, request.cancel_at ? &control : NULL) == XRT_EXECUTION_FAILURE);
        CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.source_id == 1 &&
            failure.detail.value.status == stages[stage].status);
        CHECK(request.read == -13 && request.write == -17 && request.polls == stages[stage].cancel_at);
        CHECK(request.retired_prior == retire_prior);
        CHECK(xrt_value_root_empty(&root));
        CHECK(!request.billing);
        xrt_execution_failure_drop(&failure);
    }
    xrt_locations_release(owner);
}

typedef struct PipeWrapperRun {
    XrtLocationOwner *locations;
    bool oom, double_fault, nested;
    unsigned cleanups;
    int64_t read_token, write_token;
} PipeWrapperRun;

static void pipe_wrapper_open(void *context) {
    PipeWrapperRun *run = context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *child = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &child))) return;
    if (run->double_fault) {
        CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
        return;
    }
    if (run->oom) {
        XrtBillingOwner *billing = NULL;
        if (!managed_ok(xrt_native_values_prepare(xrt_execution_resource_root(1), &billing))) return;
        xrt_billing_owner_fail_after(billing, 0);
    }
    bool opened = xrt_native_pipe_open(&run->read_token, &run->write_token, 1);
    CHECK(opened && xrt_exec_current()->status == XRT_STATUS_OK);
    if (!managed_ok(xrt_managed_frame_leave(root, child))) return;
}

static void pipe_wrapper_root(void *context) {
    PipeWrapperRun *run = context;
    XrtManagedRoot *root = xrt_native_managed_root(2);
    XrtManagedFrame *caller = NULL;
    if (!managed_ok(xrt_managed_frame_enter(root, 1, &caller))) return;
    bool opened = xrt_native_pipe_call_checked(pipe_wrapper_open, run, 2);
    CHECK(xrt_managed_frame_boundary(root) == caller);
    ++run->cleanups;
    if (opened) {
        CHECK(xrt_native_exec_pipe_close(run->read_token, run->write_token, 2));
        if (!managed_ok(xrt_managed_frame_leave(root, caller))) return;
        return;
    }
    CHECK(run->double_fault && run->cleanups == 1);
    if (run->nested) {
        PipeWrapperRun inner = {.oom=true};
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        (void)xrt_run_embedded_owned(run->locations, &failure, pipe_wrapper_root, &inner, &values);
        CHECK(false);
    }
    xrt_fatal_static(xrt_exec_current(), 420, "cleanup failed", 2);
}

static void managed_pipe_wrapper_failures(void) {
    const XrtSourceLocation locations[] = {{"sys.xr",6,243,20,243,20},{"cleanup.xr",10,3,13,3,13}};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(locations, 2, &owner) == XRT_LOCATION_OK);
    for (unsigned turn = 0; turn < 5; ++turn) {
        PipeWrapperRun run = {.locations=owner,.oom=turn == 2,.double_fault=turn == 0 || turn == 4,.nested=turn == 4};
        XrtValueRoot values = {0};
        XrtExecutionFailure failure = {0};
        if (run.nested || run.oom) {
            VM_FATAL(xrt_run_embedded_owned(owner, &failure, pipe_wrapper_root, &run, &values),
                VM_VALUE_FAILURE(3,"sys.xr:243:20-243:20"));
        } else if (run.double_fault) {
            const char *expected = "xray: double fault in cleanup\nOriginal failure:\n"
                "[Uncaught Cancellation] at sys.xr:243:20-243:20\n" "Cleanup failure:\n"
                "[Uncaught Panic] E0420: cleanup failed\n    at cleanup.xr:3:13\n";
            if (vm_death_enter_report(__func__, __LINE__, 1, "-", expected, strlen(expected), 70, "")) {
                (void)xrt_run_embedded_owned(owner, &failure, pipe_wrapper_root, &run, &values);
                exit(2);
            }
        } else {
            CHECK(xrt_run_embedded_owned(owner, &failure, pipe_wrapper_root, &run, &values) == XRT_EXECUTION_COMPLETED);
            CHECK(run.cleanups == 1 && xrt_value_root_empty(&values));
        }
    }
    xrt_locations_release(owner);
}

typedef struct PipeCleanupRun {
    unsigned mode, completed_closes;
} PipeCleanupRun;

static void pipe_cleanup_body_failure(void *context) {
    (void)context;
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

static void pipe_cleanup_run(void *context) {
    PipeCleanupRun *run = context;
    int64_t outer_read = -1, outer_write = -1, inner_read = -1, inner_write = -1;
    CHECK(xrt_native_pipe_open(&outer_read, &outer_write, 1));
    CHECK(xrt_native_pipe_open(&inner_read, &inner_write, 1));
    OrdinalProbe probe = {0};
    if (run->mode == 1 || run->mode == 3)
        CHECK(!xrt_native_pipe_call_checked(pipe_cleanup_body_failure, NULL, 1));
    if (run->mode == 4 || run->mode == 5)
        CHECK(!xrt_native_pipe_call_checked(pipe_business_error, &probe, 1));
    xrt_native_exec_pipe_cleanup_close(inner_read, inner_write, 2);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    ++run->completed_closes;
    if (run->mode == 1 || run->mode == 2) {
        CHECK(run->completed_closes == 1);
        xrt_fatal_status(xrt_exec_current(), XR_XIR_VALUE_IO, 2);
    }
    xrt_native_exec_pipe_cleanup_close(outer_read, outer_write, 3);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    ++run->completed_closes;
    CHECK(!xrt_native_exec_pipe_close(outer_read, outer_write, 3));
    CHECK(!xrt_native_exec_pipe_close(inner_read, inner_write, 2));
    if (run->mode == 3) {
        CHECK(run->completed_closes == 2);
        xrt_fatal_status(xrt_exec_current(), XR_XIR_VALUE_BAD_ARGUMENT, 3);
    }
    if (run->mode == 5) xrt_fatal_static(xrt_exec_current(), 420, "cleanup failed", 3);
    CHECK(xrt_native_exec_pipe_cleanup_finish() == (run->mode == 4 ? XRT_STATUS_ERROR : XRT_STATUS_OK));
}

static void managed_pipe_cleanup_failures(void) {
    const XrtSourceLocation locations[] = {{"body.xr",7,1,1,1,1},
        {"stderr.xr",9,2,1,2,1},{"stdout.xr",9,3,1,3,1}};
    XrtLocationOwner *owner = NULL;
    CHECK(xrt_locations_create(locations, 3, &owner) == XRT_LOCATION_OK);
    for (unsigned mode = 0; mode < 6; ++mode) {
        PipeCleanupRun run = {.mode=mode};
        XrtExecutionFailure failure = {0};
        XrtValueRoot values = {0};
        if (mode == 1 || mode == 3) {
            const char *expected = mode == 1 ?
                "xray: double fault in cleanup\nOriginal failure:\n" "[Uncaught Cancellation] at body.xr:1:1-1:1\n"
                "Cleanup failure:\n" VM_VALUE_FAILURE(10,"stderr.xr:2:1-2:1") :
                "xray: double fault in cleanup\nOriginal failure:\n[Uncaught Cancellation] at body.xr:1:1-1:1\n"
                "Cleanup failure:\n" VM_VALUE_FAILURE(1,"stdout.xr:3:1-3:1");
            if (vm_death_enter_report(__func__, __LINE__, mode, "-", expected, strlen(expected), 70, "")) {
                (void)xrt_run_embedded_owned(owner, &failure, pipe_cleanup_run, &run, &values);
                exit(2);
            }
        } else if (mode == 2) {
            VM_FATAL(xrt_run_embedded_owned(owner, &failure, pipe_cleanup_run, &run, &values),
                VM_VALUE_FAILURE(10,"stderr.xr:2:1-2:1"));
        } else if (mode == 5) {
            VM_FATAL(xrt_run_embedded_owned(owner, &failure, pipe_cleanup_run, &run, &values),
                "[Uncaught Panic] E0420: cleanup failed\n[Replaced Error] E.B\n");
        } else if (mode == 4) {
            CHECK(xrt_run_embedded_owned(owner, &failure, pipe_cleanup_run, &run, &values) == XRT_EXECUTION_FAILURE);
            CHECK(xrt_value_root_empty(&values) && run.completed_closes == 2 && failure.kind == XRT_FAILURE_UNCAUGHT_ERROR);
            xrt_execution_failure_drop(&failure);
        } else {
            CHECK(xrt_run_embedded_owned(owner, &failure, pipe_cleanup_run, &run, &values) == XRT_EXECUTION_COMPLETED);
            CHECK(xrt_value_root_empty(&values) && run.completed_closes == 2);
        }
    }
    xrt_locations_release(owner);
}

typedef struct PipeCancelObservation {
    bool native, retired;
} PipeCancelObservation;

static XrtTaskStep cancel_pipe_open_after_prior_pair(void *context, uint32_t worker,
    const int64_t *arguments, uint32_t count) {
    (void)worker;
    (void)arguments;
    CHECK(!count);
    int64_t reader = 0, writer = 0;
    CHECK(xrt_native_pipe_open(&reader, &writer, 0));
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskHandle running = xrt_task_current(scheduler);
    CHECK(running);
    if (!managed_ok(xrt_sched_cancel(scheduler, running, 1))) return (XrtTaskStep){.failed=true};
    PipeCancelObservation *observation = context;
    /* Synchronous open may be revoked by its host. A task request remains
     * pending across both publication and retirement until the checkpoint. */
    int64_t read = -13, write = -17;
    if (observation->native) {
        CHECK(xrt_native_pipe_open(&read, &write, 0));
    } else {
        const XrtHostPipeOpenResult result = xrt_host_pipe_open(0);
        CHECK(!xrt_host_pipe_open_failed(&result));
        read = result.read_token;
        write = result.write_token;
    }
    CHECK(read > 0 && write == read + 1 && read != reader);
    CHECK(xrt_native_exec_pipe_close(read, write, 0));
    CHECK(xrt_native_exec_pipe_close(reader, writer, 0));
    CHECK(!xrt_native_exec_pipe_close(reader, writer, 0));
    observation->retired = true;
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK(xrt_native_task_checkpoint_status(0) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){0};
}

static void wait_for_cancelled_pipe_open(void *context) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskHandle task = NULL;
    if (!managed_ok(xrt_sched_spawn(scheduler, cancel_pipe_open_after_prior_pair, context, 0, NULL, 0, &task))) return;
    XrtTaskResult cancelled = {0};
    if (!managed_ok(xrt_sched_await(scheduler, task, &cancelled))) return;
    CHECK(cancelled.kind == XRT_TASK_CANCELLED && cancelled.source_id == 1);
    if (!managed_ok(xrt_sched_release(scheduler, task))) return;
}

static void managed_host_pipe_task_cancellation(bool native) {
    XrtLocationOwner *owner = locations("pipe-open-task-cancellation.xr");
    XrtExecutionFailure failure = {0};
    XrtValueRoot root = {0};
    PipeCancelObservation observation = {.native=native};
    CHECK(xrt_run_embedded_owned(owner, &failure, wait_for_cancelled_pipe_open, &observation, &root) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(observation.retired && xrt_value_root_empty(&root));
    xrt_locations_release(owner);
}

typedef struct FormatBuffer { char bytes[160]; size_t length; } FormatBuffer;
static int format_append(void *context, const void *bytes, size_t size) {
    FormatBuffer *buffer = context;
    if (size >= sizeof(buffer->bytes) - buffer->length) return 0;
    memcpy(buffer->bytes + buffer->length, bytes, size);
    buffer->length += size;
    buffer->bytes[buffer->length] = 0;
    return 1;
}
/* A missing receiving binding is a host protocol failure: it ends the
 * execution and names itself. An uninitialized module read is a panic. */
static void failure_classes(void) {
    Context invalid = {.panic_code=XR_ERR_MOD_UNINITIALIZED, .source_id=1};
    XrtLocationOwner *owner = locations("host.xr");
    VM_FATAL(xrt_run_embedded(owner, &invalid.failure, panic_root, &invalid), VM_UNINITIALIZED);
    xrt_locations_release(owner);
    const XrtSourceLocation site = {.path="host.xr",.path_length=7,.line=3,.column=5};
    FormatBuffer text = {0};
    CHECK(xrt_value_failure_format(XR_XIR_VALUE_UNSUPPORTED, &site, NULL, &(XrValueFormatSink){&text, format_append}));
    CHECK(!strcmp(text.bytes, "XR_RUN_6021: this execution has no receiving binding at host.xr:3:5\n"));
    text = (FormatBuffer){0};
    CHECK(xrt_value_failure_format(XR_XIR_VALUE_BAD_ARGUMENT, &site, NULL, &(XrValueFormatSink){&text, format_append}));
    CHECK(!strcmp(text.bytes, "XR_RUN_6002: value operation rejected (status 1) at host.xr:3:5\n"));
}
#if defined(XR_OS_WINDOWS)
#include "execution_host_links.inc.c"
#endif

static void nested_failures(void);

int main(int argc, char **argv) {
#if defined(XR_OS_WINDOWS)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
    if (vm_death_child(argc, argv)) {
        if (!strcmp(vm_death_name, "boundary_root")) frame_boundary_guard();
        if (!strcmp(vm_death_name, "once_gate_runtime_root")) once_gate_runtime();
        if (!strcmp(vm_death_name, "guarded_slot_snapshot") || !strcmp(vm_death_name, "native_unit_guard_root") ||
            !strcmp(vm_death_name, "native_guarded_caller_checks") || !strcmp(vm_death_name, "native_guarded_steps"))
            native_unit_guard_resource_failure();
        if (!strcmp(vm_death_name, "synchronous_root")) synchronous_guards();
        if (!strcmp(vm_death_name, "host_environment_publication") ||
            !strcmp(vm_death_name, "managed_host_environment_edit")) managed_host_environment();
        if (!strcmp(vm_death_name, "host_file_read_native_abi")) {
            XrtExecutionFailure failure = {0};
            XrtValueRoot root = {0};
            const uint8_t sample[] = {0, 127, 128, 255, 10};
            HostFileReadPublicationCall publication = {vm_death_argument, sample, sizeof(sample)};
            (void)xrt_run_embedded_owned(locations("host-file-read.xr"), &failure, host_file_read_native_abi,
                &publication, &root);
        }
        if (!strcmp(vm_death_name, "string_binding_root")) managed_string_bindings();
        VM_REPLAY(failure_classes());
        VM_REPLAY(managed_host_path_scratch());
        if (!strcmp(vm_death_name, "nested_metadata_control")) managed_host_stat_control();
        VM_REPLAY(managed_host_chdir());
        VM_REPLAY(managed_host_load_average());
        VM_REPLAY(managed_host_file());
        VM_REPLAY(managed_scopes());
        VM_REPLAY(managed_literals());
        VM_REPLAY(managed_directory_allocation_cleanup());
        VM_REPLAY(managed_bound_pipe_read());
        VM_REPLAY(managed_bound_pipe_write(vm_death_argument[0] == '1'));
        VM_REPLAY(managed_host_pipe_open_failure(vm_death_argument[0] == '1',
            (PipeOpenCheck)(vm_death_argument[1] - '0')));
        VM_REPLAY(managed_pipe_wrapper_failures());
        VM_REPLAY(managed_pipe_cleanup_failures());
        VM_REPLAY(managed_message_owner());
        VM_REPLAY(managed_assertion_owner());
        VM_REPLAY(managed_replaced_error());
        VM_REPLAY(managed_map_literals());
        VM_REPLAY(managed_environments());
        VM_REPLAY(managed_cells());
        VM_REPLAY(allocation_free_diagnostic());
        VM_REPLAY(managed_string_bindings());
        VM_REPLAY(nested_failures());
#if defined(XR_OS_WINDOWS)
        VM_REPLAY(managed_realpath_projection());
#endif
        return 2;
    }
    if (argc == 2 && !strcmp(argv[1], "--pipe-workers")) {
        managed_bound_pipe_write(true);
        managed_bound_pipe_write(false);
        return 0;
    }
#if !defined(XR_OS_WINDOWS)
    if (argc == 2 && !strcmp(argv[1], "--owned-stdio-child")) return pipe_stdio_child();
#else
    if (argc == 2 && !strcmp(argv[1], "--realpath-projection")) {
        managed_realpath_projection();
        return 0;
    }
#endif
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        native_unit_guard_resource_failure();
        REJECT_PROVEN("a process launch uses String paths and arrays of String",
            xrt_native_process_spawn(&(XrtNativeProcessArguments){0}, 1));
        REJECT_PROVEN("a shell command is a String", xrt_native_exec_shell_spawn(NULL, 0, 0, 1));
        REJECT_PROVEN("a temporary creation has both output addresses",
            xrt_host_temp_publish(NULL, false, NULL, NULL, NULL, 1, NULL, NULL));
        REJECT_PROVEN("a guarded String receive has a result",
            xrt_native_channel_string_recv_guard(NULL, NULL, NULL, NULL, 1));
        REJECT_PROVEN("a guarded String receive has a result",
            xrt_native_channel_string_recv_guard_resume(NULL, (XrtTaskResult){0}, NULL, NULL, 1));
        REJECT_PROVEN("a guarded String receive has a result",
            xrt_native_channel_string_recv_timeout_guard(NULL, 0, NULL, NULL, NULL, 1));
        REJECT_PROVEN("a guarded String receive has a result",
            xrt_native_channel_string_recv_timeout_guard_resume(NULL, (XrtTaskResult){0}, NULL, NULL, 1));
        REJECT_PROVEN("a local class loan names a plain class and its destination",
            xrt_native_local_class_ref(NULL, 0, (XrtPlace){0}, &(XrtScopedFrameSlot){0}));
        REJECT_PROVEN("a local class loan has binding and place addresses",
            xrt_native_local_class_ref_place(NULL, NULL, NULL));
        REJECT_PROVEN("a capture constructor has a Capture or ExecResult class",
            xrt_native_capture_class_create_checked(NULL, 0, NULL, 1));
        REJECT_PROVEN("a class operation has its field descriptor and destination",
            xrt_native_class_atomic_i64_rmw(NULL, 1, false, XR_ORDER_SEQ_CST, 1));
        REJECT_PROVEN("a parallel range has its callbacks",
            xrt_native_parallel_plan_i64(NULL, 0, 0, 0, 0, 0, NULL, 0, 1));
        REJECT_PROVEN("a captured byte has a destination", xrt_native_capture_byte_get(NULL, 0, NULL));
        XrtManagedHeader *made = NULL;
        REJECT_PROVEN("a standard stream has an empty File destination",
            xrt_host_file_standard((XrtBoundClass){0}, 1, &made));
        REJECT_PROVEN("the compiler pairs a standard stream with its callable",
            xrt_native_host_file_standard(XR_NATIVE_CALLABLE_IO_FILE_OPEN, &file_read_abi_image, READ_ABI_FILE, 0, 1));
        XrtBillingOwner *billing = NULL;
        XrtValueImagePlans *plans = NULL;
        XrtBoundClass binding = {0};
        CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing) == XRT_MANAGED_OK);
        CHECK(xrt_value_image_bind(billing, &file_read_abi_image, (XrtManagedLease){0}, &plans) == XRT_MANAGED_OK);
        CHECK(xrt_value_image_class(plans, READ_ABI_FILE, &binding) == XRT_MANAGED_OK);
        CHECK(xrt_host_file_standard(binding, 0, &made) == XRT_MANAGED_OK);
        REJECT_PROVEN("the compiler pairs a flush with its callable",
            xrt_native_host_file_flush(XR_NATIVE_CALLABLE_IO_FILE_CLOSE, &file_read_abi_image, READ_ABI_FILE, made, 1));
        REJECT_PROVEN("a standard stream has an empty File destination",
            xrt_host_file_standard(binding, 1, &made));
        xrt_managed_drop(made);
        xrt_value_image_drop(&plans);
        xrt_billing_owner_drop(billing);
        return 1;
    }
#endif
    frame_boundary_guard();
    native_unit_guard_resource_failure();
    once_gate_runtime();
    test_action_deadline();
    failure_classes();
    managed_scopes();
    managed_literals();
    managed_checked_empty_arrays();
    managed_directory_allocation_cleanup();
    managed_host_path_scratch();
    managed_metadata_retirement();
    managed_test_session_close_only();
    managed_host_stat_control();
    managed_host_chdir();
    managed_host_system_query(xrt_os_free_memory, false);
    managed_host_system_query(xrt_os_ppid, true);
    managed_host_process_probe();
    managed_host_load_average();
    managed_host_file();
    managed_host_file_read();
    managed_host_environment();
    managed_host_link_revocation();
#if !defined(XR_OS_WINDOWS)
    posix_environment_mutation();
#endif
    managed_host_pipe();
    managed_host_pipe_open_failure(false, PIPE_OPEN_DIRECT);
    managed_host_pipe_open_failure(true, PIPE_OPEN_DIRECT);
    managed_host_pipe_open_failure(true, PIPE_OPEN_NATIVE);
    managed_host_pipe_open_failure(true, PIPE_OPEN_CLEANUP);
    managed_pipe_wrapper_failures();
    managed_pipe_cleanup_failures();
    managed_host_pipe_task_cancellation(false);
    managed_host_pipe_task_cancellation(true);
    managed_bound_pipe_read();
    managed_bound_pipe_write(false);
    managed_bound_pipe_stdio(argv[0]);
    managed_nullable_bytes_result();
    managed_message_owner();
    managed_assertion_owner();
    managed_replaced_error();
    managed_map_literals();
    managed_environments();
    managed_cells();
    allocation_free_diagnostic();
    managed_string_bindings();
    synchronous_guards();
    standalone_state_string();
    state_literals_across_native_roots();
    nested_failures();
    fputs("Synchronous runtime scope passed\n", stderr);
    return 0;
}

static void nested_failures(void) {
    Context *outer = xr_calloc(1, sizeof(*outer));
    Context *inner = xr_calloc(1, sizeof(*inner));
    CHECK(outer && inner);
    outer->owner = locations("outer-source.xr");
    inner->owner = locations("inner-source.xr");
    outer->inner = inner;
    memset(&outer->failure, 0xa5, sizeof(outer->failure));
    unsigned char prior[sizeof(outer->failure)];
    memcpy(prior, &outer->failure, sizeof(prior));
    CHECK(xrt_run_embedded(NULL, &outer->failure, normal_root, outer) == XRT_EXECUTION_INVALID);
    CHECK(!outer->visits && !memcmp(prior, &outer->failure, sizeof(prior)));
    CHECK(xrt_run_embedded(outer->owner, NULL, normal_root, outer) == XRT_EXECUTION_INVALID);
    CHECK(xrt_run_embedded(outer->owner, &outer->failure, NULL, outer) == XRT_EXECUTION_INVALID);
    CHECK(!outer->visits && !memcmp(prior, &outer->failure, sizeof(prior)));
    CHECK(xrt_run_embedded(outer->owner, &outer->failure, normal_root, outer) == XRT_EXECUTION_COMPLETED);
    CHECK(outer->visits == 1 && !memcmp(prior, &outer->failure, sizeof(prior)));
    Context exit_request = {0};
    VM_FATAL(xrt_run_embedded(outer->owner, &exit_request.failure, process_exit_root, &exit_request),
        "XR_RUN_6021: this execution has no receiving binding at unknown source\n");
    for (unsigned failure = 0; failure < 2; ++failure) {
        outer->after = inner->after = 0;
        outer->fail_inner = failure != 0;
        memset(&inner->failure, 0xa5, sizeof(inner->failure));
        if (failure) {
            EXPECT_OUTPUT(xrt_run_embedded(outer->owner, &outer->failure, nested_root, outer), "inner-source.xr");
        } else {
            EXPECT_OUTPUT(xrt_run_embedded(outer->owner, &outer->failure, nested_root, outer), "outer-source.xr");
        }
        CHECK(xrt_run_embedded(outer->owner, &outer->failure, normal_root, outer) == XRT_EXECUTION_COMPLETED);
    }
    if (!vm_death_name) {
        CHECK(xrt_run_embedded(outer->owner, &outer->failure, output_root, outer) == XRT_EXECUTION_COMPLETED);
        CHECK(outer->after == 1);
        outer->after = 0;
    }
    EXPECT_OUTPUT(xrt_run_embedded(outer->owner, &outer->failure, string_root, outer), "outer-source.xr");
    const XrtSourceLocation *string_location = xrt_locations_get(outer->owner, 1);
    CHECK(string_location && string_location->line == 7 && string_location->column == 9);
    memcpy(prior, &outer->failure, sizeof(prior));
    CHECK(xrt_run_embedded(outer->owner, &outer->failure, normal_root, outer) == XRT_EXECUTION_COMPLETED);
    CHECK(!memcmp(prior, &outer->failure, sizeof(prior)));
    for (uint32_t code = 420; code <= 421; ++code) {
        for (uint32_t id = 0; id <= 1; ++id) {
            outer->panic_code = code;
            outer->source_id = id;
            VM_FATAL(xrt_run_embedded(outer->owner, &outer->failure, panic_root, outer),
                code == 420 ? VM_DIV_ZERO : VM_REM_ZERO);
            memcpy(prior, &outer->failure, sizeof(prior));
            CHECK(xrt_run_embedded(outer->owner, &outer->failure, normal_root, outer) == XRT_EXECUTION_COMPLETED);
            CHECK(!memcmp(prior, &outer->failure, sizeof(prior)));
        }
    }
    inner->panic_code = 420;
    inner->source_id = 1;
    VM_FATAL(xrt_run_embedded(outer->owner, &outer->failure, nested_root, outer), VM_DIV_ZERO);
    outer->panic_code = 0;
    VM_FATAL(xrt_run_embedded(outer->owner, &outer->failure, nested_root, outer), VM_DIV_ZERO);
    xrt_locations_release(inner->owner);
    xrt_locations_release(outer->owner);
    xr_free(inner);
    xr_free(outer);
}
