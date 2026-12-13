/*
 * Task362 test object. Only the matrix CLI and its generated guests link
 * this object. No flag, probe or alternate path is compiled into xray.
 *
 * The default billing provider has no context. Use that slot to distinguish
 * the owner from the blocks it bills. Keep the production allocation
 * function and its identity checks for in-place growth. The last owner
 * deallocation follows the runtime's exact ledger checks.
 */
#include "runtime/native/xnative_values.h"
#include "runtime/native/xnative_execution.h"
#include "os/os_native_output.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if (defined(XR_OS_LINUX) || defined(XR_OS_MACOS)) && defined(XR_BUILD_ASAN)
#include <sanitizer/lsan_interface.h>
#endif

#define xrt_billing_owner_new matrix_owner_create
#define xrt_managed_retain matrix_real_retain
#include "runtime/native/xnative_managed.c"
#undef xrt_managed_retain
#undef xrt_billing_owner_new

static _Atomic(size_t) owners_created, owners_retired, physical_blocks, physical_bytes;
static _Atomic(bool) observer_active;
static XR_THREAD_LOCAL bool overflow_armed;

static FILE *open_record(const char *path) {
    FILE *file = NULL;
#if defined(XR_OS_WINDOWS)
    if (fopen_s(&file, path, "wb")) return NULL;
#else
    file = fopen(path, "wb");
#endif
    return file;
}

/* Only returning executions can retire their owners before this sample.
 * The parent verifies that fatal exits bypass this callback. */
static void report_balance(void) {
#if (defined(XR_OS_LINUX) || defined(XR_OS_MACOS)) && defined(XR_BUILD_ASAN)
    int leaks = __lsan_do_recoverable_leak_check();
#endif
    FILE *file = open_record("matrix.checks");
    if (file) {
#ifdef XR_BUILD_ASAN
        fputs("ASan\n", file);
#endif
#ifdef XR_BUILD_UBSAN
        fputs("UBSan\n", file);
#endif
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
        fputs("paranoid\n", file);
#endif
#if (defined(XR_OS_LINUX) || defined(XR_OS_MACOS)) && defined(XR_BUILD_ASAN)
        fprintf(file, "LSan=%d\n", leaks);
#endif
        (void)fclose(file);
    }
    file = open_record("matrix.balance");
    if (!file) return;
    fprintf(file, "%zu %zu %zu %zu\n", atomic_load(&owners_created), atomic_load(&owners_retired),
            atomic_load(&physical_blocks), atomic_load(&physical_bytes));
    (void)fclose(file);
}

static void record_fault(const char *name) {
    FILE *file = open_record("matrix.fault");
    if (!file) return;
    fprintf(file, "%s\n", name);
    (void)fclose(file);
}

static void observe_deallocate(void *context, void *memory, size_t bytes) {
    if (context == memory) {
        XrtBillingOwner *owner = memory;
        /* Only the owner's own physical block is left. Check before free,
         * while the bookkeeping is live and no other lease can use it. */
        XR_CHECK(bytes == sizeof(*owner), "a billing owner has its original physical extent");
        atomic_fetch_add(&physical_blocks, atomic_load(&owner->blocks) - 1);
        atomic_fetch_add(&physical_bytes, atomic_load(&owner->bytes) - sizeof(*owner));
        atomic_fetch_add(&owners_retired, 1);
    }
    default_deallocate(context, memory, bytes);
}

XRAY_API XrtManagedStatus xrt_billing_owner_new(const XrtManagedAllocator *input,
    size_t limit, XrtBillingOwner **output) {
    XrtManagedStatus status = matrix_owner_create(input, limit, output);
    /* The compiler's private metadata allocator is not a guest budget. */
    if (input || status != XRT_MANAGED_OK) return status;
    if (!atomic_exchange(&observer_active, true)) {
        XR_CHECK(!atexit(report_balance), "matrix accounting observer registered");
    }
    XrtBillingOwner *owner = *output;
    owner->allocator.context = owner;
    owner->allocator.deallocate = observe_deallocate;
    atomic_fetch_add(&owners_created, 1);
    return status;
}

XRAY_API bool xrt_managed_retain(XrtManagedHeader *value) {
    if (overflow_armed && value) {
        /* Exercise the saturated path without corrupting a shared owner. */
        _Atomic(int32_t) saturated;
        atomic_init(&saturated, INT32_MAX);
        overflow_armed = false;
        record_fault("refcount");
        return xr_signed_rc_retain(&saturated);
    }
    return matrix_real_retain(value);
}

static bool marker(const char *bytes, size_t length, const char *word) {
    return length == strlen(word) && !memcmp(bytes, word, length);
}

/* Inject below the print lock and stdout guard. The normal path still
 * restores both before consuming the output failure. */
static XrtIoResult observe_write(unsigned stream, const char *bytes, size_t length) {
    if (stream == 1 && marker(bytes, length, "matrix:write\n")) {
        record_fault("host_output");
        return (XrtIoResult){.failed=true, .domain=XRT_IO_ERRNO, .code=5};
    }
    XrtIoResult result = xrt_io_write(stream, bytes, length);
    if (!result.failed && stream == 1) {
        if (marker(bytes, length, "matrix:allocate\n")) {
            XrtBillingOwner *owner = NULL;
            XrtValueRoot *root = xrt_value_root_active();
            XR_CHECK(root && xrt_native_values_prepare(root, &owner) == XRT_MANAGED_OK && owner,
                     "a live guest owner precedes fault injection");
            xrt_billing_owner_fail_after(owner, 0);
            record_fault("allocation");
        } else if (marker(bytes, length, "matrix:retain\n")) {
            overflow_armed = true;
        }
    }
    return result;
}

#define xrt_io_write observe_write
#include "runtime/native/xnative_output.c"
#undef xrt_io_write

/* The callback route submits the actual guest root to the runtime's foreign
 * call trampoline. The embedded probe also terminates at a fatal exit. */
#define xrt_run_standalone_state matrix_standalone_state
#define xrt_run_standalone matrix_standalone
#define xrt_run_process_owned matrix_process
#define xrt_run_embedded_owned_controlled matrix_embedded
XR_FUNC XrtExecutionStatus matrix_embedded(const XrtLocationOwner *, XrtExecutionFailure *,
    XrtSynchronousRoot, void *, XrtValueRoot *, const XrtHostExecutionControl *);
#include "runtime/native/xnative_execution.c"
#undef xrt_run_embedded_owned_controlled
#undef xrt_run_process_owned
#undef xrt_run_standalone
#undef xrt_run_standalone_state

typedef struct MatrixGuest {
    XrtSynchronousRoot root;
    void *context;
} MatrixGuest;

static void matrix_callback(void *context) {
    MatrixGuest *guest = context;
    FILE *file = open_record("matrix.callback");
    if (file) {
        fputs("entered\n", file);
        (void)fclose(file);
    }
    guest->root(guest->context);
}

static void matrix_foreign(void *context) {
    (void)xrt_main_callback_run("matrixCallback", matrix_callback, context);
}

static void matrix_reentrant(void *context) {
    XrtStatus status = xrt_main_reentrant_call(matrix_foreign, context);
    FILE *file = open_record("matrix.return");
    if (file) {
        fprintf(file, "%u\n", (unsigned)status);
        (void)fclose(file);
    }
}

static void matrix_bind_callback(MatrixGuest *guest, XrtSynchronousRoot *root, void **context) {
    if (getenv("XR_MATRIX_CALLBACK")) {
        *root = matrix_reentrant;
        *context = guest;
    }
}

static void matrix_report_status(const XrtExecutionFailure *failure) {
    FILE *file = open_record("matrix.status");
    if (file) {
        XrtStatus status = failure->kind == XRT_FAILURE_UNCAUGHT_ERROR ? XRT_STATUS_ERROR : XRT_STATUS_CANCEL;
        XR_CHECK(failure->kind == XRT_FAILURE_UNCAUGHT_ERROR || failure->kind == XRT_FAILURE_TEST_TIMEOUT ||
            (failure->kind == XRT_FAILURE_VALUE && failure->detail.value.status == XR_XIR_VALUE_CANCELLED),
            "only a declared error or cancellation may return through the embedded boundary");
        fprintf(file, "%u\n", (unsigned)status);
        (void)fclose(file);
    }
}

XR_FUNC XrtExecutionStatus xrt_run_process_owned(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    bool host_text) {
    MatrixGuest guest = {root, context};
    matrix_bind_callback(&guest, &root, &context);
    if (root != matrix_reentrant) return matrix_process(locations, failure, root, context, strings, host_text);
    const XrtExecutionHooks hooks = {.runtime=xrt_task_runtime(), .close_metadata=xr_os_io_file_metadata_close, .host_text=host_text,
                                      .owns_process=true};
    return run_embedded_owned(locations, failure, root, context, strings, hooks);
}

XR_FUNC XrtExecutionStatus xrt_run_embedded_owned_controlled(const XrtLocationOwner *locations,
    XrtExecutionFailure *failure, XrtSynchronousRoot root, void *context, XrtValueRoot *strings,
    const XrtHostExecutionControl *control) {
    MatrixGuest guest = {root, context};
    matrix_bind_callback(&guest, &root, &context);
    XrtExecutionStatus status = matrix_embedded(locations, failure, root, context, strings, control);
    if (status == XRT_EXECUTION_FAILURE) matrix_report_status(failure);
    return status;
}


static void matrix_host_run(const XrtSourceMap *map, XrtSynchronousRoot root, void *context,
    XrtValueRoot *values, XrtModuleState **state, uint32_t flags, bool embedded) {
    MatrixGuest guest = {root, context};
    matrix_bind_callback(&guest, &root, &context);
    XrtExecutionFailure failure = {0};
    const XrtExecutionHooks hooks = {.runtime=xrt_task_runtime(), .close_metadata=xr_os_io_file_metadata_close,
                                    .host_text=(flags & XRT_EXECUTION_HOST_TEXT) != 0, .owns_process=!embedded};
    XrtExecutionStatus status = run_bound(map, &failure, root, context, values, hooks);
    if (state) xrt_module_state_drop(state);
    if (status == XRT_EXECUTION_COMPLETED) return;
    XR_CHECK(status == XRT_EXECUTION_FAILURE, "a valid matrix entry returns a classified failure");
    if (!embedded) native_failure_exit(map, &failure);
    matrix_report_status(&failure);
    XrValueFormatSink sink = {NULL, panic_write};
    panic_format(map, &failure, &sink);
    xrt_execution_failure_drop(&failure);
    exit(1);
}

XRAY_API void xrt_run_standalone(const XrtSourceMap *map, XrtSynchronousRoot root, void *context,
    uint32_t flags, const XrtTaskRuntime *runtime) {
    bool embed = getenv("XR_MATRIX_EMBED") != NULL;
    if (!embed && !getenv("XR_MATRIX_CALLBACK")) {
        matrix_standalone(map, root, context, flags, runtime);
        return;
    }
    XR_CHECK(root && source_map_valid(map), "a host root uses a valid source map");
    XrtValueRoot values = {.track_live_values=execution_tracks_live_values(flags)};
    matrix_host_run(map, root, context, &values, NULL, flags, embed);
}

XRAY_API void xrt_run_standalone_state(const XrtSourceMap *map, XrtSynchronousStateRoot root,
    void *context, const XrtModuleLayoutSpec *spec, uint32_t flags, const XrtTaskRuntime *runtime) {
    bool embed = getenv("XR_MATRIX_EMBED") != NULL;
    if (!embed && !getenv("XR_MATRIX_CALLBACK")) {
        matrix_standalone_state(map, root, context, spec, flags, runtime);
        return;
    }
    XR_CHECK(root && spec && source_map_valid(map), "a host root uses a valid source map and layout");
    XrtValueRoot values = {.track_live_values=execution_tracks_live_values(flags)};
    XrtBillingOwner *billing = NULL;
    XrtModuleLayout *layout = NULL;
    XrtModuleState *state = NULL;
    XrtModuleStatus status = xrt_native_values_prepare(&values, &billing);
    if (status == XRT_MANAGED_OK)
        status = xrt_module_layout_new(billing, spec, (XrtManagedLease){0}, &layout);
    if (status == XRT_MANAGED_OK) status = xrt_module_state_new(layout, billing, &state);
    xrt_module_layout_drop(&layout);
    if (status != XRT_MANAGED_OK) {
        xrt_module_state_drop(&state);
        (void)xrt_value_root_drain(&values);
        XR_CHECK(false, "matrix host setup failed before the guest started");
    }
    xrt_native_values_use_state(&values, state, spec->values);
    XrtStateInvocation invocation = {root, context, state};
    matrix_host_run(map, state_root_invoke, &invocation, &values, &state, flags, embed);
}

/* A native suspension checkpoint is the cancellation boundary. Install
 * the same cancelled wait used for a timer shutdown before any park. */
static bool matrix_wait_cancelled(uint32_t source) {
    const char *selection = getenv("XR_MATRIX_NATIVE");
    if (!selection || strcmp(selection, "cancel")) return false;
    FILE *file = open_record("matrix.stdlib");
    if (file) {
        fputs("cancel\n", file);
        (void)fclose(file);
    }
    return xrt_sched_fail_wait_cancelled(xrt_exec_current(), xrt_execution_tasks(), source);
}
static uint8_t matrix_checkpoint(uint32_t source) {
    if (matrix_wait_cancelled(source)) return XRT_STATUS_CANCEL;
    return xrt_native_task_checkpoint_status(source);
}
#define xrt_native_sleep_park_begin matrix_park_begin
#define xrt_native_task_checkpoint_status matrix_checkpoint
#include "runtime/native/xnative_sleep.c"
#undef xrt_native_task_checkpoint_status
#undef xrt_native_sleep_park_begin

XRAY_API bool xrt_native_sleep_park_begin(int64_t ms, XrtSleepWait *wait, uint32_t source) {
    return matrix_wait_cancelled(source) || matrix_park_begin(ms, wait, source);
}

#include "native_fault.inc.c"
