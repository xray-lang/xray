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
typedef XrtManagedStatus XrtModuleStatus;
typedef struct XrtModuleSpec { uint32_t first_dependency, dependency_count; } XrtModuleSpec;
enum {
    XRT_MODULE_SLOT_MUTABLE = 1u,
    /* Its initializer gives the member up again. Keepers alone hold it then. */
    XRT_MODULE_SLOT_RELEASED = 2u
};
typedef struct XrtModuleSlotSpec {
    uint32_t module, type, flags;
    size_t offset, size, alignment;
} XrtModuleSlotSpec;
/* The released members that one keeper holds, a range of kept_slots. */
typedef struct XrtModuleKeeperSpec { uint32_t first_slot, slot_count; } XrtModuleKeeperSpec;
typedef struct XrtModuleLayoutSpec {
    const XrtValueImage *values;
    const XrtModuleSpec *modules;
    uint32_t module_count;
    const uint32_t *dependencies;
    uint32_t dependency_count;
    const XrtModuleSlotSpec *slots;
    uint32_t slot_count;
    size_t payload_size, payload_alignment;
    const XrtModuleKeeperSpec *keepers;
    uint32_t keeper_count;
    const uint32_t *kept_slots;
    uint32_t kept_slot_count;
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
    const XrtModuleKeeperSpec *keepers;
    uint32_t keeper_count;
    const uint32_t *kept_slots;
    uint32_t kept_slot_count;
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
/* Around code that takes a part out of an object or a member and puts it back.
 * A generator that is released in between runs its cleanups behind the end,
 * where they find every value whole. Edits nest. One that waits ends there,
 * since only its own task can reach the value. */
XRAY_API void xrt_native_edit_begin(void);
XRAY_API void xrt_native_edit_end(void);
XRAY_API void xrt_module_state_drop(XrtModuleState **);
XRAY_API XrtModuleStatus xrt_module_begin(XrtModuleState *, uint32_t module);
XRAY_API XrtModuleStatus xrt_module_ready(XrtModuleState *, uint32_t module);
/* Stores a copy of the first value of a member, which is ready from then on. */
XRAY_API XrtModuleStatus xrt_module_initialize(XrtModuleState *, uint32_t slot, const void *value);
/* The initializer of a released member gives it up at its end. The member then
 * ends with the last keeper that holds it, or with the State if it holds
 * itself. Every other member ends with the State. */
XRAY_API XrtModuleStatus xrt_module_release(XrtModuleState *, uint32_t slot);
/* The initializer has moved the value of a released member out. A variable can
 * take another value later and is still released at the end. A constant is given
 * up now, and the release at the end finds nothing to do. */
XRAY_API XrtModuleStatus xrt_module_give(XrtModuleState *, uint32_t slot);
/* A new object of kind KEEPER, for a task or a function that can outlive the
 * initializer. Whoever makes one is the initializer or has a keeper of these
 * members itself. Any thread may drop it. */
XRAY_API XrtManagedHeader *xrt_module_keeper_new(const XrtModuleState *, uint32_t keeper, uint32_t source_id);
/* A worker may test immutable reference readiness while the owner initializes
 * other bindings. A successful check acquires the member. Mutable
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
/* After worker borrows have drained, clear the members in the reverse order of
 * their first values. It allocates nothing and is valid after root String draining, normal return,
 * failure or cancellation. */
XRAY_API void xrt_module_state_clear(XrtModuleState *);
/* A rejected State access ends the process at the original source. */
XRAY_API void xrt_module_status(XrtModuleStatus, uint32_t source_id);

typedef void (*XrtSynchronousStateRoot)(void *context, XrtModuleState *state);
/* This entry owns setup and teardown around the synchronous callback.
 * Both setup failures and guest failures retire all owners before reporting.
 * The callback synchronously borrows state; retaining a capability is invalid. */
XRAY_API void xrt_run_standalone_state(const XrtSourceMap *, XrtSynchronousStateRoot,
    void *context, const XrtModuleLayoutSpec *, uint32_t flags, const XrtTaskRuntime *runtime);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_STATE_H
