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
/* All failure snapshots use one immutable type per execution. */
XR_FUNC XrtManagedStatus xrt_native_failure_prepare(XrtValueRoot *, const XrtRuntimeTypeSpec *,
    XrtManagedPayloadOwners, XrtManagedPending *);
/* A non-allocating check for services shared with other task roots. */
XR_FUNC bool xrt_native_values_has_billing(const XrtValueRoot *, const XrtBillingOwner *);
/* Open a fresh budget attached to an existing live value domain. */
XR_FUNC XrtManagedStatus xrt_native_values_prepare_in_domain(XrtValueRoot *, const XrtBillingOwner *);
/* A monitored child opens a fresh budget but contributes to the same domain.
 * An unmonitored parent leaves the child's budget on its usual lazy path. */
XR_FUNC XrtManagedStatus xrt_native_values_prepare_child(XrtValueRoot *, const XrtValueRoot *parent);
/* Open a private value context billed to the submitting execution. */
XR_FUNC XrtManagedStatus xrt_native_values_prepare_shared_billing(XrtValueRoot *, XrtBillingOwner *);
/* Reads the real owning domain, including a worker borrowing the same bill.
 * A missing or untracked owner leaves the output untouched. */
XR_FUNC bool xrt_native_values_live_counters(const XrtValueRoot *, XrtManagedLiveValues *);
/* Borrow the same pair of descriptors for native and bytecode operations in this root. */
XR_FUNC XrtManagedStatus xrt_native_values_channel_i64(XrtValueRoot *, const XrtChannelTypes **, XrtValuePlan **);
/* Prepare both endpoints atomically. Only the runtime entry reports physical failure. */
XR_FUNC XrtManagedStatus xrt_native_values_channel_new(XrtValueRoot *, XrtValueKind, int64_t capacity,
    uint32_t source, XrtManagedHeader **sender, XrtManagedHeader **receiver);
/* The execution has already created any frame presented for publication. */
XR_FUNC XrtManagedRoot *xrt_native_values_existing_root(const XrtValueRoot *);
/* Borrow the one cold setup owned by this execution context. All values keep
 * their own Ops leases; the context remains the caller's actual outer owner.
 * Failure preserves output and no frame or guest value is created here. */
XR_FUNC XrtManagedStatus xrt_native_values_backings(XrtValueRoot *, const XrtBackingTypes **empty);
/* A replacement preserves an independent copy of its active enum. */
XR_FUNC XrtManagedStatus xrt_native_error_sum_plan(const void *, uint32_t, const XrtValuePlan **);
/* An error snapshot borrows an already bound class plan while its frame is
 * live. This path does not allocate or leave the current recovery target. */
XR_FUNC XrtManagedStatus xrt_native_values_bound_class_plan(const XrtValueRoot *,
    const XrtValueImage *, uint32_t type, const XrtValuePlan **empty);
XR_FUNC XrtManagedStatus xrt_native_values_optional_element(const XrtValueRoot *,
    const XrtValueImage *, uint32_t type, const XrtValuePlan **empty);
/* Resolve the TLS context result without publishing a partial binding. */
struct XrtBoundClass;
XR_FUNC XrtManagedStatus xrt_native_tls_context_result_binding(const XrtValueImage *, uint32_t, struct XrtBoundClass *);
XR_FUNC XrtManagedStatus xrt_native_tls_context_plan(const XrtValueImage *, uint32_t, const XrtManagedHeader *,
    const XrtValuePlan **);
XR_FUNC XrtManagedStatus xrt_native_net_conn_plan(const XrtValueImage *, uint32_t type, const XrtManagedHeader *,
    const XrtValuePlan **empty);
/* Private generated-C and register entry points for a never-throwing String cursor. */
struct XrtStringBacking;
XRAY_API XrtManagedHeader *xrt_native_iterator_rune_new(const struct XrtStringBacking *, uint32_t);
XRAY_API bool xrt_native_iterator_rune_has_next(XrtManagedHeader *, uint32_t);
XRAY_API uint64_t xrt_native_iterator_rune_next(XrtManagedHeader *, uint32_t);
XRAY_API uint64_t xrt_native_iterator_rune_nth(XrtManagedHeader *, int64_t, uint32_t);
XRAY_API void xrt_native_iterator_rune_close(XrtManagedHeader *, uint32_t);
struct XrtExecutionFailure;
struct XrtPlanI64Dispatch;
/* Each lane writes [begin, end) in the unpublished tail. Only the caller
 * may publish it after the batch joins. */
typedef void (*XrtParallelMapLane)(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output);
XR_FUNC XrtManagedStatus xrt_parallel_map_scalar(XrtManagedHeader **empty, const XrtBackingTypes *,
    XrtBackingArrayKind, int64_t start, int64_t count, int64_t workers, XrtParallelMapLane, void *context,
    struct XrtExecutionFailure *empty_failure);
/* Workers move owned Strings into disjoint, initially empty pending rows. */
XR_FUNC XrtManagedStatus xrt_parallel_map_string(XrtManagedHeader **empty, const XrtBackingTypes *,
    int64_t start, int64_t count, int64_t workers, XrtParallelMapLane, void *context,
    struct XrtExecutionFailure *empty_failure);
typedef void (*XrtParallelPlanMapLane)(void *context, uint32_t lane, int64_t state,
    int64_t start, uint64_t begin, uint64_t end, unsigned char *output);
XR_FUNC XrtManagedStatus xrt_parallel_plan_map_scalar(XrtManagedHeader **empty, const XrtBackingTypes *,
    XrtBackingArrayKind, const struct XrtPlanI64Dispatch *, int64_t start, XrtParallelPlanMapLane, void *context,
    struct XrtExecutionFailure *empty_failure);
typedef struct XrtParallelMapRequest {
    int64_t start, count, workers;
    XrtParallelMapLane callback;
    void *context;
} XrtParallelMapRequest;
struct XrtPlace;
XR_FUNC XR_NORET void xrt_fatal_place_index(const struct XrtPlace *, uint32_t source, int64_t index);
/* The caller reserves output and its scratch before dispatch. Each lane
 * writes only its interval of unpublished scalar storage. On a failure,
 * both the old initialized prefix and the binding remain unchanged. */
XR_FUNC XrtManagedStatus xrt_parallel_map_into_scalar(const struct XrtPlace *,
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtParallelMapRequest *,
    struct XrtExecutionFailure *empty_failure);
XR_FUNC XrtManagedStatus xrt_parallel_plan_map_into_scalar(const struct XrtPlace *,
    const XrtBackingTypes *, XrtBackingArrayKind, const struct XrtPlanI64Dispatch *, int64_t start,
    XrtParallelPlanMapLane, void *context, struct XrtExecutionFailure *empty_failure);
/* Builds the descriptor families every runner reads before a second runner starts. */
XR_FUNC XrtManagedStatus xrt_native_values_share(XrtValueRoot *);
/* Lend the metadata handle slot of this thread's runner, which is the
 * Root's own on the entry thread, and the Root's billing together. Both
 * outputs stay empty on failure. The caller stops execution if a query retains
 * a handle. A local implicit execution cannot borrow this owner. */
XR_FUNC XrtManagedStatus xrt_native_values_stat_prepare(XrtValueRoot *, XrtBillingOwner **empty_billing,
    XrOsFileMetadataOwner **empty_owner);
/* Reserve the metadata slot before acquiring a handle. Finish either frees
 * the closed slot or keeps its exact address and handle for Root drain. */
XR_FUNC XrtManagedStatus xrt_native_values_metadata_reserve(XrtValueRoot *, XrtBillingOwner *,
    XrOsFileMetadataOwner **empty_owner);
XR_FUNC void xrt_native_values_metadata_finish(XrtValueRoot *, XrOsFileMetadataOwner *);
/* A runner leaving its execution hands the Root a handle its own slot still
 * retains; the Root retries closing it when it drains. */
XR_FUNC void xrt_native_values_adopt_metadata(XrtValueRoot *, XrOsFileMetadataOwner *slot);
/* The closer is borrowed during this retirement attempt. A failure retains
 * the same address and native handle for the next close-only attempt. */
XR_FUNC XrOsIoStatus xrt_value_root_drain_with(XrtValueRoot *, XrtMetadataCloser);
XR_FUNC XrOsIoStatus xrt_value_root_drain_environment_with(XrtValueRoot *, XrtEnvironmentSnapshotCloser);
struct XrtHostEnvironmentRetry;
/* Allocates before acquisition, charges the calling domain and links a private
 * owner into the enclosing execution. Release accepts only a closed block. */
XR_FUNC XrtManagedStatus xrt_native_environment_snapshot_prepare(XrtValueRoot *, XrtBillingOwner *,
    struct XrtHostEnvironmentRetry **empty);
XR_FUNC void xrt_native_environment_snapshot_release(XrtValueRoot *, struct XrtHostEnvironmentRetry *);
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
/* Acquire one more real reference to the literal for a true-empty owner. */
XR_FUNC XrtManagedStatus xrt_native_literal_acquire(XrtValueRoot *, const void *key, uint32_t count,
    uint32_t ordinal, const char *bytes, size_t length, XrtManagedHeader **empty);
/* The billed bytes and blocks observed in the execution's literal tables.
 * The registry holds these owners until the execution drains. Quiescent
 * callers can use the totals to account for allocations kept between calls. */
XR_FUNC XrtBillingStats xrt_native_values_literal_stats(const XrtValueRoot *);
/* Generated C borrows the executing image until the String is published. */
XR_FUNC XrtManagedHeader *xrt_native_json_scalar_display_create(const XrtValueImage *, uint32_t type,
    const void *bytes, uint32_t source_id);
XR_FUNC XrtManagedStatus xrt_json_display_create(const XrtValueImage *, uint32_t, const XrtValuePlan *,
    const void *, XrtManagedHeader **empty);
/* The caller keeps the outer owner live. Both selected fields are immutable
 * class locations and no backing, owner slot or activation is allocated. */
XR_FUNC XrtManagedStatus xrt_class_atomic_i64_rmw(const XrtManagedHeader *, const XrtValuePlan *,
    uint32_t field, int64_t operand, bool subtract, uint32_t order, uint32_t source, int64_t *previous);
XR_FUNC XrtManagedStatus xrt_class_atomic_release_borrow(const XrtManagedHeader *,
    const XrtValuePlan *, uint32_t nested, uint32_t field, bool counted, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_class_atomic_release(const XrtManagedHeader *,
    const XrtValuePlan *, uint32_t nested, uint32_t field, bool counted, uint32_t source);
XR_FUNC XrtManagedStatus xrt_class_protected_slot_borrow(const XrtManagedHeader *, const XrtValuePlan *,
    uint32_t field, XrtManagedHeader **slot);
XR_FUNC XrtManagedStatus xrt_guarded_slot_owner_read(const XrtManagedHeader *, const XrtValuePlan *, uint32_t field, uint32_t release_field,
    uint32_t nested, bool counted, uint32_t source, XrtValueKind, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_guarded_slot_read(const XrtManagedHeader *, const XrtValuePlan *, uint32_t field,
    uint32_t release_field, uint32_t nested, bool counted, uint32_t source, int64_t *output);
XR_FUNC void xrt_atomic_guard_release(XrtManagedHeader *, uint32_t source);
XR_FUNC bool xrt_native_atomic_matches(const XrtManagedHeader *, XrtValueKind);
/* The scheduler calls this before publishing a retained scalar cell. */
XR_FUNC void xrt_native_atomic_i64_publish(XrtManagedHeader *);
#endif // XNATIVE_VALUES_H
