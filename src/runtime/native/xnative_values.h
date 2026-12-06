/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_values.h - Execution-owned fixed-value context retirement
 */
#ifndef XNATIVE_VALUES_H
#define XNATIVE_VALUES_H
#include "xnative_value.h"
#include "xnative_managed.h"
#include "xnative_backing_types.h"
#include "xnative_channel.h"
#include "os/os_file_metadata.h"
#include "xray_native_state.h"

typedef struct NativeLiteralTable NativeLiteralTable;
/* One execution's String literals. Each String is immortal from its first
 * use until the registry is disposed, so every root that makes or borrows a
 * literal through it retires before its owner does. The owner's bill pays
 * for the tables, whichever root adds one. */
typedef struct XrtLiteralRegistry {
    _Atomic(NativeLiteralTable *) tables;
    XrtBillingOwner *billing;
} XrtLiteralRegistry;
XR_FUNC void xrt_literal_registry_init(XrtLiteralRegistry *, XrtBillingOwner *);
XR_FUNC void xrt_literal_registry_dispose(XrtLiteralRegistry *);

/* Cold execution setup can precede the active source-map/recovery binding.
 * Success lends the one actual billing owner while this outer root is live;
 * no managed frame, backing setup or guest value is created. Failure leaves
 * *empty unchanged. The caller drains this root if later setup fails. */
XR_FUNC XrtManagedStatus xrt_native_values_prepare(XrtValueRoot *, XrtBillingOwner **empty);
/* Open a private value context billed to the submitting execution. */
XR_FUNC XrtManagedStatus xrt_native_values_prepare_shared_billing(XrtValueRoot *, XrtBillingOwner *);
/* Borrow the same pair of descriptors for native and bytecode operations in this root. */
XR_FUNC XrtManagedStatus xrt_native_values_channel_i64(XrtValueRoot *, const XrtChannelTypes **, XrtValuePlan **);
/* The execution has already created any frame presented for publication. */
XR_FUNC XrtManagedRoot *xrt_native_values_existing_root(const XrtValueRoot *);
/* Borrow the one cold setup owned by this execution context. All values keep
 * their own Ops leases; the context remains the caller's actual outer owner.
 * Failure preserves output and no frame or guest value is created here. */
XR_FUNC XrtManagedStatus xrt_native_values_backings(XrtValueRoot *, const XrtBackingTypes **empty);
struct XrtExecutionFailure;
struct XrtPlanI64Dispatch;
/* Each lane writes [begin, end) in the unpublished tail. Only the caller
 * may publish it after the batch joins. */
typedef void (*XrtParallelMapLane)(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output);
XR_FUNC XrtManagedStatus xrt_parallel_map_scalar(XrtManagedFrame *, size_t, const XrtBackingTypes *,
    XrtBackingArrayKind, int64_t start, int64_t count, int64_t workers, XrtParallelMapLane, void *context,
    struct XrtExecutionFailure *empty_failure);
/* Workers move owned Strings into disjoint, initially empty pending rows. */
XR_FUNC XrtManagedStatus xrt_parallel_map_string(XrtManagedFrame *, size_t, const XrtBackingTypes *,
    int64_t start, int64_t count, int64_t workers, XrtParallelMapLane, void *context,
    struct XrtExecutionFailure *empty_failure);
typedef void (*XrtParallelPlanMapLane)(void *context, uint32_t lane, int64_t state,
    int64_t start, uint64_t begin, uint64_t end, unsigned char *output);
XR_FUNC XrtManagedStatus xrt_parallel_plan_map_scalar(XrtManagedFrame *, size_t, const XrtBackingTypes *,
    XrtBackingArrayKind, const struct XrtPlanI64Dispatch *, int64_t start, XrtParallelPlanMapLane, void *context,
    struct XrtExecutionFailure *empty_failure);
typedef struct XrtParallelMapRequest {
    int64_t start, count, workers;
    XrtParallelMapLane callback;
    void *context;
} XrtParallelMapRequest;
struct XrtPlace;
/* The caller reserves output and its scratch before dispatch. Each lane
 * writes only its interval of unpublished scalar storage. On a failure,
 * both the old initialized prefix and the binding remain unchanged. */
XR_FUNC XrtManagedStatus xrt_parallel_map_into_scalar(const struct XrtPlace *, XrtManagedFrame *,
    size_t temporary, const XrtBackingTypes *, XrtBackingArrayKind, const XrtParallelMapRequest *,
    struct XrtExecutionFailure *empty_failure);
XR_FUNC XrtManagedStatus xrt_parallel_plan_map_into_scalar(const struct XrtPlace *, XrtManagedFrame *,
    size_t temporary, const XrtBackingTypes *, XrtBackingArrayKind, const struct XrtPlanI64Dispatch *, int64_t start,
    XrtParallelPlanMapLane, void *context, struct XrtExecutionFailure *empty_failure);
/* Builds the descriptor families every runner reads before a second runner starts. */
XR_FUNC XrtManagedStatus xrt_native_values_share(XrtValueRoot *);
/* Lend the metadata handle slot of this thread's runner, which is the
 * Root's own on the entry thread, and the Root's billing together. Both
 * outputs stay empty on failure. The caller stops execution if a query retains
 * a handle. A local implicit execution cannot borrow this owner. */
XR_FUNC XrtManagedStatus xrt_native_values_stat_prepare(XrtValueRoot *, XrtBillingOwner **empty_billing,
    XrOsFileMetadataOwner **empty_owner);
/* A runner leaving its execution hands the Root a handle its own slot still
 * retains; the Root retries closing it when it drains. */
XR_FUNC void xrt_native_values_adopt_metadata(XrtValueRoot *, XrOsFileMetadataOwner *slot);
/* The closer is borrowed during this retirement attempt. A failure retains
 * the same address and native handle for the next close-only attempt. */
XR_FUNC XrOsIoStatus xrt_value_root_drain_with(XrtValueRoot *, XrtMetadataCloser);
/* The native execution root has already bound this image to its State.
 * This synchronous association is shared by every helper in that root. */
XR_FUNC XrtModuleState *xrt_native_values_worker_state(const XrtValueRoot *);
XR_FUNC XrtModuleState *xrt_native_values_root_state(const XrtValueRoot *);
/* A root that executes against a State binds it here before running: the
 * root then makes its literals in the State's registry, because members of
 * the State keep them after the root retires. */
XR_FUNC void xrt_native_values_use_state(XrtValueRoot *, XrtModuleState *, const XrtValueImage *);
/* Retirement leaves this root's own literals allocated, because a value
 * that outlives it still refers to them. */
XR_FUNC void xrt_native_values_pin_literals(XrtValueRoot *);
/* The registry this root makes and finds literals through. */
XR_FUNC XrtLiteralRegistry *xrt_native_values_literals(const XrtValueRoot *);
/* Make and find literals through a longer-lived owner's registry instead of
 * this root's own, which must still be empty. NULL removes the association. */
XR_FUNC void xrt_native_values_borrow_literals(XrtValueRoot *, XrtLiteralRegistry *);
/* xrt_native_literal_borrow and xrt_native_literal_keep for an explicit
 * execution, reporting failure. key names the set for the lifetime of its
 * value root or of the State sharing its bill. count is the set's size. */
XR_FUNC XrtManagedStatus xrt_native_literal_find(XrtValueRoot *, const void *key, uint32_t count,
    uint32_t ordinal, const char *bytes, size_t length, XrtManagedHeader **borrowed);
XR_FUNC XrtManagedStatus xrt_native_literal_place(XrtValueRoot *, XrtManagedFrame *, size_t slot,
    const void *key, uint32_t count, uint32_t ordinal, const char *bytes, size_t length);
/* The billed bytes and blocks observed in the execution's literal tables.
 * The registry holds these owners until the execution drains. Quiescent
 * callers can use the totals to account for allocations kept between calls. */
XR_FUNC XrtBillingStats xrt_native_values_literal_stats(const XrtValueRoot *);
/* Generated C borrows the executing image until the String is published. */
XR_FUNC XrtManagedStatus xrt_json_display_create(XrtManagedFrame *, size_t,
    const XrtValueImage *, uint32_t, const XrtValuePlan *, const void *);
XR_FUNC void xrt_native_json_scalar_display_create(XrtManagedFrame *, size_t slot,
    const XrtValueImage *, uint32_t type, const void *bytes, uint32_t source_id);
XR_FUNC bool xrt_native_atomic_matches(const XrtManagedHeader *, XrtValueKind);
/* The scheduler calls this before publishing a retained scalar cell. */
XR_FUNC void xrt_native_atomic_i64_publish(XrtManagedHeader *);
#endif // XNATIVE_VALUES_H
