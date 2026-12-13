/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_values.h - Fixed values under the active execution boundary
 *
 * KEY CONCEPT:
 *   Generated code borrows the execution's stable root. Nonlocal failure never
 *   depends on owners in an abandoned C activation.
 */
#ifndef XRAY_NATIVE_VALUES_H
#define XRAY_NATIVE_VALUES_H
#include "xray_native_runtime.h"
#include "xray_native_managed_root.h"
#include "xray_native_place.h"
#include "xray_native_string_value.h"
#include "xray_native_function.h"
#include "xray_native_value_image.h"
#include "xray_native_map.h"
#include "xray_native_array.h"

#ifdef __cplusplus
extern "C" {
#endif

XRAY_API XrtManagedHeader *xrt_native_buffer_storage_allocate(const XrtValueImage *, uint32_t type,
    uint32_t callable, int64_t length, int64_t alignment, uint32_t source);
XRAY_API XrtManagedHeader *xrt_native_buffer_storage_borrow_pointer(const XrtValueImage *, uint32_t pointer_type,
    const XrtManagedHeader *, uint32_t storage_type, uint32_t source);
XRAY_API XrtManagedHeader *xrt_native_buffer_pointer_readonly(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source_type, uint32_t source);
XRAY_API XrtManagedHeader *xrt_native_buffer_pointer_offset(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, int64_t offset, uint32_t source);
XRAY_API uint8_t xrt_native_buffer_pointer_load(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, int64_t offset, uint32_t source);
XRAY_API void xrt_native_buffer_pointer_store(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, int64_t offset, uint8_t value, uint32_t source);
XRAY_API void xrt_native_buffer_pointer_copy(const XrtValueImage *, uint32_t destination_type,
    const XrtManagedHeader *destination, uint32_t source_type, const XrtManagedHeader *source_pointer,
    int64_t length, bool overlapping, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_buffer_readonly_window(const XrtValueImage *, const XrtInlineValueHome *,
    const XrtManagedHeader *, uint32_t storage_type, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_buffer_mutable_window(const XrtValueImage *, const XrtInlineValueHome *,
    const XrtManagedHeader *, uint32_t storage_type, const XrtManagedHeader *, uint32_t pointer_type,
    int64_t length, uint32_t source);
XRAY_API int64_t xrt_native_buffer_storage_length(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source);
XRAY_API uint8_t xrt_native_buffer_storage_resize(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, int64_t length, uint32_t source);

/* Requires an active synchronous execution and a source id from its source map.
 * The borrowed root lives until that execution exits. Initialization is lazy;
 * scalar and POD-only code does not call this function or allocate a root.
 * The execution owns all frames before entering fallible generated code. */
/* NULL when the Root cannot be prepared; the failure stays pending. */
XRAY_API XrtManagedRoot *xrt_native_managed_root(uint32_t source_id);
/* The caller lends one live local class slot until its synchronous or parked
 * child activation finishes. Its registered frame owns the slot throughout.
 * This descriptor can be copied within that activation, never to another task. */
XRAY_API XrtManagedStatus xrt_native_local_class_ref(const XrtValueImage *, uint32_t type, XrtPlace, XrtScopedFrameSlot *empty);
XRAY_API XrtManagedStatus xrt_native_local_class_ref_place(const XrtScopedFrameSlot *, XrtExternalOwner *turn, XrtPlace *output);
/* Borrow the root of the active, explicit execution. Failure preserves the
 * null receiver and returns the original preparation status to its caller. */
XRAY_API XrtManagedStatus xrt_native_managed_root_checked(XrtManagedRoot **empty);
/* Call only after the failing kernel operation has returned and released its
 * exclusive guard. Status must be a non-OK managed status, never a diagnostic
 * enum cast. Recovery aborts pending allocations before committed owners.
 * Allocator, lease and payload-cleanup callbacks must return normally instead. */
/* Records a managed kernel failure in the context and returns its status:
 * cancellation, a panic, or a fatal physical failure. */
XRAY_API XrtStatus xrt_fail_managed(XrtExec *exec, XrtManagedStatus, uint32_t source_id);
#ifdef __cplusplus
[[noreturn]] XRAY_API void xrt_native_managed_failure(XrtManagedStatus, uint32_t source_id);
#else
_Noreturn XRAY_API void xrt_native_managed_failure(XrtManagedStatus, uint32_t source_id);
#endif
/* Private synchronous call result: zero is success. A preparation failure
 * has source zero and is attributed to the caller's actual call site. */
static inline uint64_t xrt_native_managed_call_status(XrtManagedStatus status, uint32_t source) {
    return status == XRT_MANAGED_OK ? 0 : ((uint64_t)source << 32) | (uint32_t)status;
}
XRAY_API XrtStatus xrt_fail_managed_call(XrtExec *, uint64_t, uint32_t call_site);
/* Generated callers supply an exact type id from their own receiving image.
 * The constructor row is complete and borrowed until the call returns. A
 * field read is a synchronous borrow under the caller's live class owner. */
XRAY_API void xrt_native_protected_owner_create(XrtManagedFrame *, size_t slot, const XrtValueImage *,
    uint32_t type, XrtValueKind, XrtManagedHeader *initial, uint32_t source_id);
XRAY_API void xrt_native_protected_owner_read(XrtManagedFrame *, size_t slot, XrtManagedHeader *,
    XrtValueKind, uint32_t source_id);
XRAY_API int64_t xrt_native_protected_i64_read(XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_protected_i64_create(XrtManagedFrame *, size_t slot, const XrtValueImage *,
    uint32_t type, int64_t initial, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_class_create(const XrtValueImage *, uint32_t type, const void *row,
    uint32_t source_id);
XRAY_API bool xrt_native_capture_class_create_checked(XrtManagedFrame *, size_t staged, size_t result,
    const XrtValueImage *, uint32_t type, const void *row, uint32_t source);
XRAY_API void xrt_native_pipe_managed_pending(XrtManagedStatus, uint32_t source);
XRAY_API const void *xrt_native_class_field(const XrtManagedHeader *, const XrtValueImage *,
    uint32_t type, uint32_t field, uint32_t source_id);
/* Uses the already-bound image and live receiver. A nonzero nested field
 * is one-based. The Atomic field is always zero-based. */
XRAY_API void xrt_native_cleanup_class_bool_clear(const XrtManagedHeader *, const XrtValueImage *,
    uint32_t type, uint32_t nested, uint32_t field, uint32_t source_id);
XRAY_API void xrt_native_cleanup_class_read_release(const XrtManagedHeader *, const XrtValueImage *,
    uint32_t type, uint32_t nested, uint32_t field, uint32_t source_id);
/* Tests one live class handle against the nominal identity named by `type` and
 * its Class ancestors. Identity is the header's immutable per-class Ops, not a
 * compiler type id or a stored tag byte. */
XRAY_API bool xrt_native_class_is(const XrtManagedHeader *, const XrtValueImage *,
    uint32_t type, uint32_t source_id);
typedef struct XrtNativeClassField {
    XrtManagedHeader *instance;
    const XrtValueImage *image;
    uint32_t type, field;
} XrtNativeClassField;
/* The verified synchronous entry borrows its environment. If it fails, the
 * registered atomic Boolean is cleared or the integer reader count is
 * decremented; the unit call then returns true with the original failure
 * pending. The normal exit runs its ordinary lexical cleanup. */
XRAY_API void xrt_native_guarded_slot_owner_read(XrtManagedFrame *, size_t destination, XrtValueKind,
    const XrtNativeClassField *, uint32_t release_field, uint32_t nested, bool counted, uint32_t source);
XRAY_API int64_t xrt_native_guarded_slot_read(const XrtNativeClassField *, uint32_t release_field,
    uint32_t nested, bool counted, uint32_t source);
XRAY_API int64_t xrt_native_guarded_i64_call(int64_t (*entry)(uintptr_t, int64_t), uintptr_t environment,
    int64_t argument, const XrtNativeClassField *release, uint32_t nested, uint32_t source_id, bool counted);
XRAY_API bool xrt_native_guarded_unit_call(void (*entry)(uintptr_t), uintptr_t environment,
    const XrtNativeClassField *release, uint32_t nested, uint32_t source_id);
XRAY_API int64_t xrt_native_class_atomic_i64_rmw(const XrtNativeClassField *,
    int64_t operand, bool subtract, uint32_t order, uint32_t source);
/* Returns 0 on completion, 1 for a closed plan, and 2 for an active plan.
 * Callback failures propagate only after the active dispatch is retired. */
XRAY_API int64_t xrt_native_parallel_plan_i64(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers,
    void (*body)(uintptr_t, int64_t lane_state, int64_t index), uintptr_t environment, uint32_t source_id);
typedef union XrtNativePlanScalarMapper {
    int64_t (*i64)(uintptr_t, int64_t lane_state, int64_t index);
    uint8_t (*u8)(uintptr_t, int64_t lane_state, int64_t index);
    uint64_t (*u64)(uintptr_t, int64_t lane_state, int64_t index);
    double (*f64)(uintptr_t, int64_t lane_state, int64_t index);
} XrtNativePlanScalarMapper;
XRAY_API XrtManagedHeader *xrt_native_parallel_plan_map_scalar(XrtBackingArrayKind,
    const XrtNativeClassField *lifecycle, uint32_t lanes_field, uint32_t empty_field,
    int64_t start, int64_t count, int64_t workers, XrtNativePlanScalarMapper,
    uintptr_t environment, uint32_t source_id);
/* The source call has checked for a closed or active Plan. */
XRAY_API int64_t xrt_native_parallel_plan_reduce_i64(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers, int64_t initial,
    int64_t (*body)(uintptr_t, int64_t lane_state, int64_t index), uintptr_t body_environment,
    int64_t (*combine)(uintptr_t, int64_t, int64_t), uintptr_t combine_environment, uint32_t source_id);
XRAY_API uint8_t xrt_native_parallel_plan_reduce_u8(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers, uint8_t initial,
    uint8_t (*body)(uintptr_t, int64_t lane_state, int64_t index), uintptr_t body_environment,
    uint8_t (*combine)(uintptr_t, uint8_t, uint8_t), uintptr_t combine_environment, uint32_t source_id);
XRAY_API uint64_t xrt_native_parallel_plan_reduce_u64(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers, uint64_t initial,
    uint64_t (*body)(uintptr_t, int64_t lane_state, int64_t index), uintptr_t body_environment,
    uint64_t (*combine)(uintptr_t, uint64_t, uint64_t), uintptr_t combine_environment, uint32_t source_id);
XRAY_API double xrt_native_parallel_plan_reduce_f64(const XrtNativeClassField *lifecycle,
    uint32_t lanes_field, uint32_t empty_field, int64_t start, int64_t count, int64_t workers, double initial,
    double (*body)(uintptr_t, int64_t lane_state, int64_t index), uintptr_t body_environment,
    double (*combine)(uintptr_t, double, double), uintptr_t combine_environment, uint32_t source_id);
XRAY_API void xrt_native_parallel_plan_map_into_scalar(const struct XrtPlace *,
    XrtBackingArrayKind, const XrtNativeClassField *lifecycle, uint32_t lanes_field,
    uint32_t empty_field, int64_t start, int64_t count, int64_t workers, XrtNativePlanScalarMapper,
    uintptr_t environment, uint32_t source_id);
XRAY_API void xrt_native_class_scalar_field_write(const XrtNativeClassField *,
    const void *bytes, size_t size, uint32_t source_id);
/* Copies an independently owned field snapshot into a slot in the active
 * frame root. SIZE_MAX selects String. Otherwise offset names the start of
 * the canonical Nullable containing that slot's owner. */
XRAY_API void xrt_native_class_optional_reference_copy(const XrtNativeClassField *,
    XrtManagedFrame *, size_t destination, size_t offset, uint32_t source_id);
XRAY_API void xrt_native_class_reference_field_clear(const XrtNativeClassField *, uint32_t source_id);
/* Returns a new reference to the field's String for the caller to store. A
 * NULL present selects String; otherwise the field is Nullable<String>,
 * *present receives its tag and an absent value returns NULL. */
XRAY_API XrtManagedHeader *xrt_native_class_string_field_copy(const XrtNativeClassField *,
    uint8_t *present, uint32_t source_id);
/* String uses present=1 and nullable=false. Nullable<String> supplies its
 * original byte tag and matching owner. The incoming owner is borrowed. */
XRAY_API void xrt_native_class_string_field_replace(const XrtNativeClassField *,
    const XrtManagedHeader *incoming, uint8_t present, bool nullable, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_class_array_field_copy(const XrtNativeClassField *, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_replace(const XrtNativeClassField *,
    const XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_push(const XrtNativeClassField *,
    int64_t item, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_repeat_bytes(const XrtNativeClassField *,
    int64_t distance, int64_t count, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_class_array_field_shift_i64_checked(const XrtNativeClassField *,
    XrtArrayI64Shift *, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_class_array_field_push_checked(const XrtNativeClassField *, int64_t item);
XRAY_API void xrt_native_class_array_field_push_string(const XrtNativeClassField *,
    const XrtStringBacking *item, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_push_row(const XrtNativeClassField *,
    const void *item_row, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_set_record(const XrtNativeClassField *,
    int64_t index, const void *item_row, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_set_i64(const XrtNativeClassField *,
    int64_t index, int64_t item, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_set_f64(const XrtNativeClassField *,
    int64_t index, double item, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_push_f64(const XrtNativeClassField *,
    double item, uint32_t source_id);
XRAY_API void xrt_native_class_array_field_set_string(const XrtNativeClassField *,
    int64_t index, const XrtStringBacking *item, uint32_t source_id);
/* Executes a numbered synchronous path operation. The String is borrowed for
 * this call only. A host refusal returns false with OK status. A failure
 * records its status after releasing temporary state and returns false. */
XRAY_API bool xrt_native_host_path_bool(uint32_t callable, const XrtStringBacking *, uint32_t source_id);
/* Transitional result protocol of the hosted operations that still publish
 * through a frame slot pair: temporary stages the new owner, destination
 * receives it, offset names the value bytes. */
typedef struct XrtNativeFileResult {
    XrtManagedFrame *frame;
    size_t destination, temporary, offset;
} XrtNativeFileResult;
typedef struct XrtNativeFileOpen {
    const XrtValueImage *image;
    uint32_t type;
    const XrtStringBacking *path;
    bool append;
} XrtNativeFileOpen;
typedef struct XrtNativeFileOpenRead {
    const XrtValueImage *image;
    uint32_t type, result_type;
    const XrtManagedHeader *path;
} XrtNativeFileOpenRead;
typedef struct XrtNativeFileRead {
    const XrtValueImage *image;
    uint32_t type, result_type;
    const XrtManagedHeader *file;
    int64_t max_bytes;
} XrtNativeFileRead;
/* Types are the exact file class and Nullable result ids in the same image.
 * Inputs are borrowed until return. Each call returns its owned result, or
 * NULL for None when the host refuses; EOF yields an owned empty byte Array.
 * The caller stores the result in its Nullable home. Typed faults retire the
 * active execution and leave the home alone. */
XRAY_API XrtManagedHeader *xrt_native_host_file_open_write(uint32_t callable, const XrtNativeFileOpen *,
    uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_host_file_open_read(uint32_t callable, const XrtNativeFileOpenRead *,
    uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_host_file_read(uint32_t callable, const XrtNativeFileRead *,
    uint32_t source_id);
/* Standard streams return a new wrapper or record a fault and return NULL. */
XRAY_API XrtManagedHeader *xrt_native_host_file_standard(uint32_t callable, const XrtValueImage *, uint32_t type,
    int64_t stream, uint32_t source_id);
XRAY_API bool xrt_native_host_file_flush(uint32_t callable, const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source_id);
XRAY_API bool xrt_native_host_file_close(uint32_t callable, const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, uint32_t source_id);
typedef struct XrtNativeFileWrite {
    const XrtValueImage *image;
    uint32_t type;
    const XrtManagedHeader *file, *data;
    int64_t offset;
} XrtNativeFileWrite;
/* Borrows data through one synchronous host transfer. A refusal returns -1,
 * and a short transfer returns its actual byte count. */
XRAY_API int64_t xrt_native_host_file_write(uint32_t callable, const XrtNativeFileWrite *, uint32_t source_id);
typedef struct XrtNativeHostStringLookup {
    const XrtValueImage *image;
    uint32_t result_type;
    const XrtManagedHeader *name;
} XrtNativeHostStringLookup;
/* Environment lookup borrows a name. Account queries have no name operand.
 * A query returns an owned String, including an empty value, or NULL for
 * None. A host fault leaves a pending failure and returns NULL. Check the
 * status before replacing the caller's Nullable home. */
XRAY_API XrtManagedHeader *xrt_native_host_optional_string_query(uint32_t callable,
    const XrtNativeHostStringLookup *, uint32_t source_id);
/* Borrow whole Strings synchronously. An unset supplies no value backing.
 * Check the execution status before using the result of a host operation. */
XRAY_API bool xrt_native_host_environment_edit(uint32_t callable, const XrtManagedHeader *name,
    const XrtManagedHeader *value, uint32_t source_id);
/* Publish an owned Array<String> after releasing the process snapshot.
 * Failure returns NULL and publishes no owner. */
XRAY_API XrtManagedHeader *xrt_native_host_environment_snapshot(uint32_t source_id);
/* The admitted Path home must match the canonical type in its receiving image. */
XRAY_API bool xrt_native_host_chdir(const XrtManagedHeader *, const XrtValueImage *, uint32_t type, uint32_t source_id);
XRAY_API bool xrt_native_host_chmod(const XrtManagedHeader *, const XrtValueImage *, uint32_t type, int64_t mode,
    uint32_t source_id);
/* The provider's three f64 values, or NULL when it reports none. */
XRAY_API XrtManagedHeader *xrt_native_os_loadavg(const XrtValueImage *, uint32_t result_type, uint32_t source_id);
typedef struct XrtNativeHostTextResult {
    const XrtValueImage *image;
    uint32_t result_type;
    const XrtManagedHeader *operand;
} XrtNativeHostTextResult;
/* A textual host leaf returns the owned text it produced, or NULL for None
 * when the host refuses; the caller stores it in its Nullable home. A missing receiving binding or a transport allocation failure
 * ends the execution instead, because neither can promise the empty optional.
 * The callable decides which primitive runs; the operand is the borrowed text
 * argument that primitive consumes. */
XRAY_API XrtManagedHeader *xrt_native_host_text_result(uint32_t callable, const XrtNativeHostTextResult *,
    uint32_t source_id);
typedef struct XrtNativeDirectoryNext {
    const XrtValueImage *image;
    uint32_t result_type;
    int64_t token;
} XrtNativeDirectoryNext;
/* The directory token belongs to the current execution root. Next returns
 * the owned name for the caller's Nullable home; only actual end-of-stream
 * returns NULL for None. */
XRAY_API int64_t xrt_native_host_directory_open(const XrtManagedHeader *path, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_host_directory_next(const XrtNativeDirectoryNext *, uint32_t source_id);
XRAY_API bool xrt_native_host_directory_close(int64_t token, uint32_t source_id);
XRAY_API void xrt_native_host_directory_cleanup_close(int64_t token, uint32_t source_id);
XRAY_API void xrt_native_host_directory_cleanup_poll(uint32_t source_id);
/* Generated cleanup paths transport these statuses without inspecting them.
 * Zero means success. Checked next requires a frame entered before cleanup
 * registration. Only success stores the name, or NULL at end-of-stream, in
 * the true-empty *empty; the caller then stores it in its Nullable home. */
typedef uint64_t XrtNativeDirectoryStatus;
XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_next_checked(const XrtNativeDirectoryNext *,
    uint32_t source_id, XrtManagedHeader **empty);
XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_cleanup_close_checked(int64_t token, uint32_t source_id);
XRAY_API XrtNativeDirectoryStatus xrt_native_host_directory_cleanup_poll_checked(uint32_t source_id);
/* Close is secondary only when next was already failing. The caller has
 * retired any unreturned name before publishing a close or poll failure. */
XRAY_API void xrt_native_host_directory_cleanup_fail(XrtNativeDirectoryStatus primary,
    XrtNativeDirectoryStatus secondary);
XRAY_API XrtStatus xrt_fail_managed_with_directory(XrtExec *, XrtManagedStatus, uint32_t source_id,
    XrtNativeDirectoryStatus close);
/* String producers return one new complete owner that the caller stores. A
 * failure records the original status and source id on the execution and
 * returns NULL. Inputs are borrowed until return only. */
XRAY_API XrtManagedHeader *xrt_native_string_create(const char *bytes, size_t length, uint32_t source_id);
/* One program's or module's String literals. The set's address names it in
 * an execution; count bounds the one-based literal ordinals. */
typedef struct XrtLiteralSet { uint32_t count; } XrtLiteralSet;
/* An execution keeps one String per literal of a set, made from the given
 * bytes the first time the execution uses that literal and released when it
 * drains; strings are immutable and carry no identity, so every use may
 * share it. Borrowing returns that String, valid until the execution drains.
 * Keeping returns one more reference to it for the caller to store. Failure
 * records the original status and source id on the execution. */
XRAY_API XrtManagedHeader *xrt_native_literal_borrow(const XrtLiteralSet *set, uint32_t ordinal,
    const char *bytes, size_t length, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_literal_keep(const XrtLiteralSet *set, uint32_t ordinal,
    const char *bytes, size_t length, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_host_string_create(uint32_t callable, uint32_t source);
/* The String entries below take the execution context and leave a failure
 * in its status, returning NULL or zero; the caller tests the status. */
/* Format the admitted scalar with the shared integer text kernel. */
XRAY_API XrtManagedHeader *xrt_native_string_i64_create(XrtExec *, int64_t value, uint32_t source_id);
/* Format the exact binary64 payload with the shared integer-only decimal
 * kernel. No floating-point arithmetic or host formatting is performed. */
XRAY_API XrtManagedHeader *xrt_native_string_rune_create(XrtExec *, uint64_t value, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_string_f64_create(XrtExec *, uint64_t bits, uint32_t source_id);
/* Parse the complete UTF-8 byte span of a live admitted String borrow.
 * Success writes the scalar. Invalid syntax or range leaves output unchanged. */
XRAY_API bool xrt_native_string_try_parse_i64(const XrtStringBacking *, int64_t *output);
XRAY_API bool xrt_native_string_try_parse_f64(const XrtStringBacking *, double *output);
XRAY_API bool xrt_native_string_try_parse_bool(const XrtStringBacking *, bool *output);
/* Search live String borrows from a rune ordinal and return a rune ordinal or -1. */
XRAY_API int64_t xrt_native_string_index_of(XrtExec *, const XrtStringBacking *, const XrtStringBacking *,
    int64_t start, uint32_t source_id);
/* Lexicographic order of two live String borrows: -1, 0 or 1. */
XRAY_API int32_t xrt_native_string_order(XrtExec *, const XrtStringBacking *, const XrtStringBacking *,
    uint32_t source_id);
/* Last occurrence of one live String borrow inside another, or -1. */
XRAY_API int64_t xrt_native_string_last_index_of(XrtExec *, const XrtStringBacking *, const XrtStringBacking *,
    uint32_t source_id);
/* Test one live String borrow against another. The selector is the runtime test
 * ordinal: 0 contains, 1 starts with, 2 ends with. */
XRAY_API bool xrt_native_string_test(XrtExec *, const XrtStringBacking *, const XrtStringBacking *,
    uint32_t test, uint32_t source_id);
/* Inputs are live admitted String borrows, including aliases; the caller
 * keeps them alive until the result is stored. */
XRAY_API XrtManagedHeader *xrt_native_string_concat_create(XrtExec *, const XrtManagedHeader *left,
    const XrtManagedHeader *right, uint32_t source_id);
/* Replaces occurrences of one live String borrow inside another into a new
 * String backing; an empty search or no match copies the receiver. */
XRAY_API XrtManagedHeader *xrt_native_string_replace_create(XrtExec *, const XrtStringBacking *,
    const XrtStringBacking *, const XrtStringBacking *, bool all, uint32_t source_id);
/* Copies the admitted half-open rune range into its own String backing. */
XRAY_API XrtManagedHeader *xrt_native_string_slice_create(XrtExec *, const XrtManagedHeader *receiver,
    int64_t start, int64_t end, uint32_t source_id);
/* The generated image and all its vectors are immutable static storage. The
 * exact admitted Tuple bytes and their backing owners are live until return. */
XRAY_API XrtManagedHeader *xrt_native_tuple_display_create(const XrtValueImage *, uint32_t type,
    const void *bytes, uint32_t source_id);
/* Consume the admitted MOVE input into the result with no extra retain. All
 * rejecting work precedes publication; callbacks observe complete owner fields
 * and cannot retire the participating Frame while this transaction is active.
 * On failure the consumed input is retired and no result is published. */
XRAY_API XrtManagedStatus xrt_native_string_append_owned(XrtManagedFrame *,
    const XrtStringAppendOwned *, uint32_t source_id);
/* Cold preparation only: initialize this execution's existing backing setup
 * before taking any checked String binding or suffix projection. This grants
 * no access permission and creates no Cell or managed Frame. */
/* True when preparing failed and left its failure pending. */
XRAY_API bool xrt_native_string_binding_prepare(uint32_t source_id);
/* Requires the preceding cold preparation. This receiver never performs lazy
 * setup; the actual binding is not consumed. Failure releases the guard
 * before returning the status and preserves the original binding. */
XRAY_API XrtManagedStatus xrt_native_string_append_place(XrtPlace,
    const XrtStringBacking *suffix, uint32_t source_id);

typedef struct XrtModuleState XrtModuleState;
typedef struct XrtNativeEnvironmentInput {
    const XrtValueImage *image;
    XrtModuleState *state;
    XrtManagedLease code;
    const void *entry, *captures;
    uint32_t type;
} XrtNativeEnvironmentInput;
/* Entry is the admitted immutable backend entry object for this exact Env row,
 * not a function-pointer cast. Code pins that object and the raw image through
 * this execution; an empty Code lease selects permanent immutable entry/image
 * storage. With
 * State, type belongs to its bound image and no second image is bound here.
 * The caller holds Code or State and every input owner throughout this whole
 * synchronous call, including callbacks. Captures are complete admitted values
 * borrowed until return. Success returns a full Function whose owner is the
 * one new Env reference; the caller stores that owner in its home, and copying
 * the result does not retain. A failure records its status on the execution.
 * Frame environments do not call this factory. Cold setup is execution-owned,
 * while every produced Env independently keeps its Plan and code alive. */
XRAY_API XrtFunction xrt_native_environment_create(const XrtNativeEnvironmentInput *, uint32_t source_id);

typedef struct XrtNativeCellInput {
    const XrtValueImage *image;
    XrtModuleState *state;
    XrtManagedLease code;
    uint32_t type;
    union { int64_t i64; const XrtManagedHeader *map; } initial;
} XrtNativeCellInput;
/* Type is this image's admitted Cell<I64> or Cell<Map<String,I64>> row. The
 * caller keeps Code or State and every input owner alive throughout this call,
 * including callbacks. An empty Code lease requires permanent immutable image
 * storage. State reuses its bound plan. Returns the new Cell owner for the
 * caller to store, or NULL after recording a failure on the execution. */
XRAY_API XrtManagedHeader *xrt_native_cell_create(const XrtNativeCellInput *, uint32_t source_id);
/* These operations consume already admitted exact Cell kinds and borrowing or
 * exclusive-write facts. The caller holds a real Cell/Env owner through the
 * entire synchronous operation, including callbacks; RC and the Header guard
 * confer no language authority. Shared-band Cells reject writes. */
XRAY_API int64_t xrt_native_cell_i64_read(const XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_cell_i64_write(XrtManagedHeader *, int64_t, uint32_t source_id);
/* Returns a new reference to the Cell's current Map for the caller to store. */
XRAY_API XrtManagedHeader *xrt_native_cell_map_read_copy(const XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_cell_map_write(XrtManagedHeader *, const XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_cell_map_update(XrtManagedHeader *,
    const XrtMapUpdate *, bool *removed, uint32_t source_id);
/* The returned binding borrows its actual Cell guard and child field. Keep the
 * real Cell/Env owner alive for the complete descriptor lifetime. */
XRAY_API XrtExternalOwner xrt_native_cell_map_binding(XrtManagedHeader *, uint32_t source_id);

/* Binary64 travels as IEEE bits; reads, exchange and CAS preserve NaN payloads and signed zeros. */
XRAY_API XrtManagedHeader *xrt_native_atomic_f64_new(uint64_t bits, uint32_t source_id);
XRAY_API uint64_t xrt_native_atomic_f64_load(XrtManagedHeader *, uint32_t ordering, uint32_t source_id);
XRAY_API void xrt_native_atomic_f64_store(XrtManagedHeader *, uint64_t, uint32_t ordering, uint32_t source_id);
XRAY_API uint64_t xrt_native_atomic_f64_swap(XrtManagedHeader *, uint64_t, uint32_t ordering, uint32_t source_id);
/* Try one add/sub CAS against *observed. A mismatch updates it to the next input
 * and checks pending cancellation. Only a successful attempt modifies the cell. */
XRAY_API bool xrt_native_atomic_f64_attempt(XrtManagedHeader *, uint64_t *observed, uint64_t operand, bool subtract,
    uint32_t ordering, uint32_t source_id);

XRAY_API XrtManagedHeader *xrt_native_atomic_bool_new(bool value, uint32_t source_id);
XRAY_API bool xrt_native_atomic_bool_load(XrtManagedHeader *, uint32_t ordering, uint32_t source_id);
XRAY_API void xrt_native_atomic_bool_store(XrtManagedHeader *, bool value, uint32_t ordering, uint32_t source_id);
XRAY_API bool xrt_native_atomic_bool_swap(XrtManagedHeader *, bool value, uint32_t ordering, uint32_t source_id);
XRAY_API bool xrt_native_atomic_bool_toggle(XrtManagedHeader *, uint32_t ordering, uint32_t source_id);
/* The caller prepares its scalar result destination before invoking CAS.
 * On a mismatch expected receives the observed value without changing the cell. */
XRAY_API bool xrt_native_atomic_compare_exchange(XrtManagedHeader *, XrtValueKind, uint64_t *expected,
    uint64_t desired, uint32_t ordering, uint32_t source_id);

typedef enum XrtAtomicI64Rmw {
    XRT_ATOMIC_I64_ADD, XRT_ATOMIC_I64_SUB, XRT_ATOMIC_I64_EXCHANGE
} XrtAtomicI64Rmw;
XRAY_API int64_t xrt_native_atomic_i64_rmw(XrtManagedHeader *, int64_t operand, XrtAtomicI64Rmw,
    uint32_t ordering, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_atomic_i64_new(int64_t value, uint32_t source_id);
XRAY_API int64_t xrt_native_atomic_i64_load(XrtManagedHeader *, uint32_t ordering, uint32_t source_id);
XRAY_API void xrt_native_atomic_i64_store(XrtManagedHeader *, int64_t value, uint32_t ordering, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_VALUES_H
