/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_state.h - Typed module storage under one execution owner
 *
 * KEY CONCEPT:
 *   Immutable layouts own their complete type context. Execution state owns
 *   every constructed value independently of guest stack and String roots.
 */
#ifndef XRAY_NATIVE_STATE_H
#define XRAY_NATIVE_STATE_H
#include "xray_native_runtime.h"
#include "xray_native_place.h"
#include "xray_native_value_image.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XrtModuleLayout XrtModuleLayout;
typedef struct XrtModuleState XrtModuleState;
typedef struct XrtModuleRef XrtModuleRef;
typedef struct XrtNativeI64Ref {
    int64_t *address;
    const XrtModuleRef *module;
} XrtNativeI64Ref;
struct XrtNativeClassField;
XRAY_API int64_t xrt_native_call_i64_field(const struct XrtNativeClassField *,
    int64_t (*entry)(XrtNativeI64Ref), uint32_t source);
XRAY_API int64_t xrt_native_protected_i64_call(XrtManagedHeader *,
    int64_t (*entry)(uintptr_t, XrtNativeI64Ref), uintptr_t environment, uint32_t source);
XRAY_API int64_t xrt_native_guarded_slot_write(const struct XrtNativeClassField *,
    uint32_t release_field, uint32_t nested, int64_t (*entry)(uintptr_t, XrtNativeI64Ref),
    uintptr_t environment, uint32_t source);
typedef XrtManagedStatus XrtModuleStatus;
typedef struct XrtModuleSpec { uint32_t first_dependency, dependency_count; } XrtModuleSpec;
enum { XRT_MODULE_SLOT_MUTABLE = 1u };
typedef struct XrtModuleSlotSpec {
    uint32_t module, type, flags;
    size_t offset, size, alignment;
} XrtModuleSlotSpec;
typedef struct XrtModuleLayoutSpec {
    const XrtValueImage *values;
    const XrtModuleSpec *modules;
    uint32_t module_count;
    const uint32_t *dependencies;
    uint32_t dependency_count;
    const XrtModuleSlotSpec *slots;
    uint32_t slot_count;
    size_t payload_size, payload_alignment;
} XrtModuleLayoutSpec;
/* A bound view borrows owned metadata, never the raw receiving image. Type ids
 * remain one-based ordinals in that exact image. */
typedef struct XrtModuleLayoutView {
    uint32_t type_count;
    const XrtModuleSpec *modules;
    uint32_t module_count;
    const uint32_t *dependencies;
    uint32_t dependency_count;
    const XrtModuleSlotSpec *slots;
    uint32_t slot_count;
    size_t payload_size, payload_alignment;
} XrtModuleLayoutView;
/* Binding copies all input descriptions and names through the supplied billing
 * owner. Code pins the raw input throughout provider callbacks; only plans that
 * need executable code keep that lease afterwards. Layout never owns State.
 * All payload owner fields are declared XrtManagedHeader*. Function payloads
 * are complete caller-admitted values with factory-owned environments; the
 * caller also admits their exact signature and executable entry lifetime.
 * Environment and Cell rows are metadata context, not direct State payloads.
 * View payloads still require their complete target plans. */
XRAY_API XrtModuleStatus xrt_module_layout_new(XrtBillingOwner *, const XrtModuleLayoutSpec *,
    XrtManagedLease code, XrtModuleLayout **);
XRAY_API bool xrt_module_layout_retain(XrtModuleLayout *);
XRAY_API void xrt_module_layout_drop(XrtModuleLayout **);
XRAY_API XrtModuleStatus xrt_module_layout_view(const XrtModuleLayout *, XrtModuleLayoutView *);
/* State allocation and scratch are charged to this actual execution owner,
 * independently of the retained immutable layout's billing owner. */
XRAY_API XrtModuleStatus xrt_module_state_new(XrtModuleLayout *, XrtBillingOwner *, XrtModuleState **);
/* These borrows expire after the execution has drained all submitted tasks. */
XRAY_API XrtModuleState *xrt_module_worker_view(const XrtModuleState *);
XRAY_API XrtModuleState *xrt_native_worker_state(void);
XRAY_API void xrt_module_state_drop(XrtModuleState **);
XRAY_API XrtModuleStatus xrt_module_begin(XrtModuleState *, uint32_t module);
XRAY_API XrtModuleStatus xrt_module_ready(XrtModuleState *, uint32_t module);
XRAY_API XrtModuleStatus xrt_module_construct(XrtModuleState *, uint32_t slot,
    const void *value, XrtModuleRef **);
XRAY_API XrtModuleStatus xrt_module_publish(XrtModuleRef *);
XRAY_API XrtModuleStatus xrt_module_initialize(XrtModuleState *, uint32_t slot, const void *value);
/* Validate the complete contiguous I64 group before publishing any slot.
 * Mutable members must already be constructed by this initializer. The call
 * preserves their current payloads, including writes before publication.
 * Immutable members receive contiguous I64 object bytes through budgeted
 * scratch before the whole publication commits. The span must cover exactly
 * count values. Failure preserves prior construction. */
XRAY_API XrtModuleStatus xrt_module_initialize_i64_group(XrtModuleState *, uint32_t first,
    uint32_t count, const void *values, size_t value_size);
/* Publish a tuple of i64, f64, bool and i64? slots with natural field and
 * trailing alignment. Every nullable tag is checked before any publication. */
XRAY_API XrtModuleStatus xrt_module_initialize_scalar_group(XrtModuleState *, uint32_t first,
    uint32_t count, const void *values, size_t value_size);
/* Snapshot the two endpoint owners and publish both immutable slots together.
 * The receiving slot types determine the required endpoint element type. */
XRAY_API XrtModuleStatus xrt_module_initialize_channel_pair(XrtModuleState *, uint32_t first,
    const void *values, size_t value_size);
/* Compatibility entry point restricted to Sender<i64>, Receiver<i64>. */
XRAY_API XrtModuleStatus xrt_module_initialize_channel_i64_pair(XrtModuleState *, uint32_t first,
    const void *values, size_t value_size);
XRAY_API XrtModuleStatus xrt_module_reference(XrtModuleState *, uint32_t slot, XrtModuleRef **);
/* A worker may test immutable reference readiness while the owner initializes
 * other bindings. A successful check acquires the whole group. Mutable
 * references remain exclusive to the state owner. */
XRAY_API bool xrt_module_reference_ready(const XrtModuleRef *);
XRAY_API XrtModuleStatus xrt_module_borrow(const XrtModuleRef *, const void **value);
/* The destination is stable registered owning storage, or an owner synchronously
 * retired before any nonlocal failure. Its leaves start NULL. Failure preserves
 * both payloads; success makes an independent snapshot without allocating. */
XRAY_API XrtModuleStatus xrt_module_copy(const XrtModuleRef *, void *empty_value);
/* A binding place does not grant mutation authority. Existing admission proves
 * the borrow; its guard only checks readiness/mutability and forbids MOVE_FROM. */
XRAY_API XrtModuleStatus xrt_module_external_owner(const XrtModuleRef *, size_t leaf,
    XrtExternalOwner *);
/* Inputs are admitted typed values and remain borrowed through this call; they
 * may alias the binding. Copy finishes in empty scratch before the old value is
 * changed. Failure leaves scratch empty and preserves the complete binding.
 * An initializer reference requires construction; an ordinary one publication.
 * Immutable replacement is rejected. Self-aliasing source values are valid. */
XRAY_API XrtModuleStatus xrt_module_replace(XrtModuleRef *, const void *value);
typedef struct XrtModuleAccess {
    XrtModuleRef *reference;
    void *payload;
    size_t size, alignment;
    uint32_t type;
    XrtValueKind kind;
    bool is_mutable;
} XrtModuleAccess;
/* Cache queries read metadata only. A scalar access checks reference readiness
 * at the actual guest instruction before dereferencing payload. Ordinary owned
 * reads use xrt_module_copy to obtain an independent snapshot.
 * Managed writes always use the transactional replace operation. */
XRAY_API XrtModuleStatus xrt_module_access(const XrtModuleState *, uint32_t slot, XrtModuleAccess *);
XRAY_API XrtModuleStatus xrt_module_reference_access(const XrtModuleRef *, XrtModuleAccess *);
/* After worker borrows have drained, clear pending construction in reverse
 * order, then successful publications in reverse publication order. It
 * allocates nothing and is valid after root String draining, normal return,
 * failure, cancellation or longjmp. */
XRAY_API void xrt_module_state_clear(XrtModuleState *);
XRAY_API void xrt_module_require(XrtModuleStatus, uint32_t source_id);
/* The status form of xrt_module_require: zero for success; otherwise records
 * the failure on the running execution and returns its status. */
XRAY_API uint8_t xrt_module_status(XrtModuleStatus, uint32_t source_id);
#ifdef __cplusplus
[[noreturn]] XRAY_API void xrt_module_uninitialized(uint32_t source_id);
#else
_Noreturn XRAY_API void xrt_module_uninitialized(uint32_t source_id);
#endif

typedef void (*XrtSynchronousStateRoot)(void *context, XrtModuleState *state);
/* This entry owns setup and teardown outside its existing recovery jump.
 * Both setup failures and guest failures retire all owners before reporting.
 * The callback synchronously borrows state; retaining a capability is invalid. */
XRAY_API void xrt_run_standalone_state(const XrtSourceMap *, XrtSynchronousStateRoot,
    void *context, const XrtModuleLayoutSpec *, uint32_t flags);
/* A program whose admitted code contains a nullable-text host leaf runs under
 * this entry: the process owns the receiving binding that leaf publishes into
 * and reports an unresolved rollback instead of returning it. */
XRAY_API void xrt_run_standalone_state_receiving_temp(const XrtSourceMap *, XrtSynchronousStateRoot,
    void *context, const XrtModuleLayoutSpec *, uint32_t flags);

#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_STATE_H
