/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_runtime.h - Native output under a controlled execution root
 *
 * KEY CONCEPT:
 *   A standalone root borrows its immutable image while invoking typed code.
 *   The shared output leaf ends the active execution on host output failure.
 */
#ifndef XRAY_NATIVE_RUNTIME_H
#define XRAY_NATIVE_RUNTIME_H

#include "xray_export.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XrtSourceLocation {
    const char *path;
    size_t path_length;
    // A missing end uses two zero fields; it does not erase the real start.
    uint32_t line, column, end_line, end_column;
} XrtSourceLocation;

/* A generated function and its Xray name, for the stack overflow report. */
typedef struct XrtFunctionName {
    void (*function)(void);
    const char *name;
    size_t name_length;
} XrtFunctionName;

typedef struct XrtSourceMap {
    const XrtSourceLocation *locations;
    size_t count;
    const XrtFunctionName *functions;
    size_t function_count;
} XrtSourceMap;
typedef struct XrtStringBacking XrtStringBacking;

/* A fallible operation reports failure by writing the failure record of the
 * execution context it was given, setting the context's status and returning
 * the empty value of its result type. The caller tests the status after each
 * fallible call. The status is one byte so its width never depends on how a
 * compiler sizes an enum. */
typedef uint8_t XrtStatus;
#define XRT_STATUS_OK ((XrtStatus)0)
/* A business error: E is in the caller's error slot. */
#define XRT_STATUS_ERROR ((XrtStatus)1)
/* A panic inside a recovery boundary: its PanicInfo material is in the
 * failure record. Outside every boundary a panic never returns. */
#define XRT_STATUS_PANIC ((XrtStatus)2)
/* Cancellation is unwinding: defer runs, catch panic does not take it. */
#define XRT_STATUS_CANCEL ((XrtStatus)3)
/* Physical, host or double fault: only owners are released, no Xray code runs. */
#define XRT_STATUS_FATAL ((XrtStatus)4)
/* The visible prefix of an execution context. Only the runtime writes it.
 * recovery counts the recovery boundaries around the running code. At zero
 * a panic ends the program where it happens: no defer runs and nothing
 * unwinds. The count belongs to the running task and moves with it.
 * replaced lists, innermost first, the business errors whose propagation
 * is running cleanup code: a panic there replaces the first of them.
 * unwinding lists, innermost first, the failures whose landings are running
 * cleanup code, each with the count it started at: a failure that would
 * leave that cleanup code is a double fault. */
typedef struct XrtExec {
    XrtStatus status;
    uint32_t recovery;
    struct XrtReplacedError *replaced;
    struct XrtUnwind *unwinding;
} XrtExec;
/* The context of the activation running on this thread, NULL outside one. */
XRAY_API XrtExec *xrt_exec_current(void);
/* The context a generated entry passes down: the current one, or outside
 * every activation this thread's own context, whose status is OK except
 * while a business error returns to that entry. A failure recorded there is
 * a checked fault, as a failure outside an activation always was. */
XRAY_API XrtExec *xrt_exec_boundary(void);
/* Code compiled to run only outside every recovery boundary checks, in
 * revalidating builds, that it does: the process aborts when a boundary is
 * active around it. */
XRAY_API void xrt_exec_check_outside(void);

/* Read-only queries over the same Unicode data as the compiler. The name's
 * owning String remains live for this synchronous borrow. */
XRAY_API int64_t xrt_native_unicode_property_id(const XrtStringBacking *name, uint32_t source_id);
XRAY_API bool xrt_native_unicode_has_property(int64_t codepoint, int64_t property);
/* Arguments have already been evaluated, including the message on success.
 * Failure retains its own exact String before execution-owned values drain. */
XRAY_API void xrt_assert_condition(uint8_t condition, const XrtStringBacking *message, uint32_t source_id);

/* The bridge has exactly the verified package scalar ABI. */
XRAY_API int64_t xrt_package_call_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id);
XRAY_API int64_t xrt_package_call_blocking_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id);

typedef void (*XrtSynchronousRoot)(void *context);

typedef struct XrtHostLoop {
    void (*post)(void *context);
    void (*quit)(void *context);
    void *ctx;
} XrtHostLoop;

/* The execution root installs before entering its foreign loop and uninstalls
 * after it returns. The descriptor is copied. The context lives through
 * uninstall, which waits for all in-flight posts. The host owns any events
 * already queued past that point. post schedules a future main-thread drain
 * from any thread, quit requests that the loop return on the main thread.
 * Both callbacks return normally and do not reenter the adapter. Uninstall
 * delivers any pending execution failure after the driver strand is restored. */
XRAY_API XrtStatus xrt_main_install(const XrtHostLoop *loop);
XRAY_API XrtStatus xrt_main_uninstall(void);
/* A turn completes a step that has started, even at a zero budget. Returns
 * whether another turn is needed. Calls off the installed owner do no work. */
XRAY_API bool xrt_main_drain(uint64_t budget_ns);

/* Enter a C call declared reentrant by its binding. The outermost call
 * delivers a pending main-domain failure after C returns. The C thunk and
 * its context stay live until the call returns normally. */
XRAY_API XrtStatus xrt_main_reentrant_call(XrtSynchronousRoot foreign_call, void *context);
/* Run a synchronous main-domain callback under a reentrant C call or a host
 * loop. The thunk borrows context only through this call. False asks the
 * thunk to return its binding's default result. A thread contract violation
 * terminates the process and identifies the callback. */
XRAY_API bool xrt_main_callback_run(const char *name, XrtSynchronousRoot body, void *context);

// Binary64 leaves consume and return object bits without allocation or an active
// execution. The caller supplies nearest-even rounding and gradual underflow.
// Control modes stay unchanged; exception flags and arithmetic NaN sign/payload
// are unspecified. Observable text/bit-string/hash/atomic boundaries normalize
// NaNs, without changing ordinary copies, storage or floating comparisons.
// Division by zero follows IEEE rules without an integer panic.
XRAY_API uint64_t xrt_f64_add(uint64_t left, uint64_t right);
XRAY_API uint64_t xrt_f64_subtract(uint64_t left, uint64_t right);
XRAY_API uint64_t xrt_f64_multiply(uint64_t left, uint64_t right);
XRAY_API uint64_t xrt_f64_divide(uint64_t left, uint64_t right);
// Return -1/0/1 for less/equal/greater and 2 for unordered. Both zeros compare
// equal; any quiet or signaling NaN operand is unordered.
XRAY_API int32_t xrt_f64_compare(uint64_t left, uint64_t right);
// Integer conversion uses that same default environment. Conversion to binary64
// rounds to nearest with ties to even. Conversion to integer truncates toward
// zero. NaN, infinity and out-of-range inputs require an active execution,
// record numeric conversion panic 422 and leave the destination untouched.
XRAY_API uint64_t xrt_i64_to_f64(int64_t value);
XRAY_API XrtStatus xrt_f64_to_i64(XrtExec *exec, uint64_t bits, uint32_t source_id, int64_t *out);
XRAY_API double xrt_f64_sin(double value, uint32_t source_id);
XRAY_API double xrt_f64_cos(double value, uint32_t source_id);
XRAY_API double xrt_f64_sqrt(double value, uint32_t source_id);
XRAY_API double xrt_f64_hypot(double left, double right, uint32_t source_id);
XRAY_API double xrt_f64_pow(double left, double right, uint32_t source_id);
XRAY_API double xrt_f64_tan(double value, uint32_t source_id);
XRAY_API double xrt_f64_asin(double value, uint32_t source_id);
XRAY_API double xrt_f64_acos(double value, uint32_t source_id);
XRAY_API double xrt_f64_atan(double value, uint32_t source_id);
XRAY_API double xrt_f64_atan2(double left, double right, uint32_t source_id);
XRAY_API double xrt_f64_log(double value, uint32_t source_id);
XRAY_API double xrt_f64_log10(double value, uint32_t source_id);
XRAY_API double xrt_f64_log2(double value, uint32_t source_id);
XRAY_API double xrt_f64_exp(double value, uint32_t source_id);
XRAY_API double xrt_f64_sinh(double value, uint32_t source_id);
XRAY_API double xrt_f64_cosh(double value, uint32_t source_id);
XRAY_API double xrt_f64_tanh(double value, uint32_t source_id);
XRAY_API double xrt_math_random(uint32_t source_id);
XRAY_API int64_t xrt_math_random_int(int64_t minimum, int64_t maximum, uint32_t source_id);
XRAY_API double xrt_f64_cbrt(double value, uint32_t source_id);
XRAY_API double xrt_f64_fmod(double left, double right, uint32_t source_id);
XRAY_API double xrt_f64_log1p(double value, uint32_t source_id);
XRAY_API double xrt_f64_expm1(double value, uint32_t source_id);

// Define this strong external symbol once in the standalone program. The
// descriptor, locations and path bytes remain immutable and image-owned.
// Empty maps use {NULL, 0}; nonempty maps have at most UINT32_MAX entries.
XRAY_API const XrtSourceMap xrt_standalone_source_map;

// The compiler-owned standalone root explicitly passes its strong descriptor.
// Map and context are borrowed only for this synchronous invocation; a valid
// static map needs no allocation or path copy. Normal return guarantees exactly
// one completed root call. Invalid map/root violates a host precondition and
// aborts before guest execution, without a specified guest configuration code.
// XRT_EXECUTION_HOST_BOUNDARY marks a root whose host outlives the run, such
// as a host main loop: the execution starts inside a recovery boundary, so a
// panic is delivered to the host instead of ending the process where it
// happens.
enum { XRT_EXECUTION_TRACK_LIVE_VALUES = 1u, XRT_EXECUTION_HOST_BOUNDARY = 2u };
XRAY_API void xrt_run_standalone(const XrtSourceMap *map, XrtSynchronousRoot root, void *context, uint32_t flags);
/* Generated roots register one empty managed result slot before taking
 * ownership. The slot stays live through execution. A successful runner
 * leaves the caller owning the result. On failure, including retirement
 * failure, the runner clears the slot and drops its owner. */
struct XrtManagedHeader;
XRAY_API void xrt_standalone_guard_result(struct XrtManagedHeader **empty);
/* A program whose admitted code contains a nullable-text host leaf runs under
 * this entry: the process owns the receiving binding that leaf publishes into
 * and reports an unresolved rollback instead of returning it. */
XRAY_API void xrt_run_standalone_receiving_temp(const XrtSourceMap *map, XrtSynchronousRoot root,
    void *context, uint32_t flags);
/* One line per unresolved rollback obligation; the process still owns it. */
XRAY_API void xrt_temp_failure_report(const XrtSourceLocation *source);

// One argument's text in a printed line, borrowed for the synchronous call.
// The bytes are preserved exactly, including embedded NUL, and need no
// terminator. NULL is valid only for an empty piece.
typedef struct XrtPrintPiece {
    const char *bytes;
    size_t length;
} XrtPrintPiece;

// Write one line: the pieces joined by single spaces, then exactly one LF.
// Zero pieces write the LF alone. A line shorter than 256 bytes is joined on
// the stack and written with one write; a longer one with one gathered write
// per 32 pieces. Either happens while holding the process print lock, so lines
// from different threads never interleave. Zero means unknown source; ids
// 1..count select locations[id - 1]. Returns true when the write or flush
// failed: the failure, which no recovery boundary catches, is then pending on
// the active supported execution, and the caller returns to it without guest
// cleanup. Under xrt_run_standalone the process exits with 74 instead, without
// exit callbacks; a broken pipe emits no diagnostic. Raw unbound leaf calls
// are unsupported.
XRAY_API bool xrt_print_line(const XrtPrintPiece *pieces, uint32_t count, uint32_t source_location_id);

// Room for the text of any i64, f64 or rune print argument.
#define XRT_PRINT_TEXT_MAX 32u
// Each writes an argument's print text into out, which has XRT_PRINT_TEXT_MAX
// bytes, and returns its length. Integers use signed decimal and f64 the
// shortest round-trip decimal, the same text as their String conversion.
// The rune is a Unicode scalar value, as every Rune is.
XRAY_API size_t xrt_print_text_i64(char *out, int64_t value);
XRAY_API size_t xrt_print_text_f64(char *out, uint64_t bits);
XRAY_API size_t xrt_print_text_rune(char *out, uint64_t rune, uint32_t source_location_id);


// Read the selected system clock in nanoseconds under an active synchronous
// execution. Source zero is unknown; nonzero IDs belong to its prepared map.
// Realtime/monotonic read failures and any reading beyond INT64_MAX end the
// current execution as a host-clock failure, independently of output or panic.
// All four clock operations leave the failure on the current execution
// and return zero. Check the status before publishing the result. Process
// CPU time may legitimately be zero. These calls do not allocate or suspend.
XRAY_API int64_t xrt_clock_realtime_nanos(uint32_t source_id);
XRAY_API int64_t xrt_clock_process_cpu_nanos(uint32_t source_id);
XRAY_API int64_t xrt_clock_monotonic_nanos(uint32_t source_id);
// Minutes east of UTC at this exact Unix timestamp in seconds. A timestamp
// outside the host calendar range ends the execution as a host-clock failure.
XRAY_API int64_t xrt_clock_utc_offset_at(int64_t seconds, uint32_t source_id);
XRAY_API int64_t xrt_os_cpu_count(uint32_t source_id);
XRAY_API void xrt_native_mem_fence(int64_t ordering);
/* Query a governed real identity. The payload is zeroed when it is absent. */
XRAY_API bool xrt_os_identity(uint32_t callable, uint32_t source_id, int64_t *payload);
XRAY_API int64_t xrt_os_total_memory(uint32_t source_id);
XRAY_API int64_t xrt_os_free_memory(uint32_t source_id);
XRAY_API int64_t xrt_os_getpid(uint32_t source_id);
XRAY_API int64_t xrt_os_ppid(uint32_t source_id);
XRAY_API bool xrt_os_kill(int64_t pid, int64_t signal, uint32_t source_id);
XRAY_API double xrt_os_uptime(uint32_t source_id);
/* Relinquish the current OS thread without yielding its Xray task. */
XRAY_API void xrt_sys_thread_yield(uint32_t source_id);
/* Read actual registered host release obligations. */
XRAY_API int64_t xrt_runtime_finalizer_count(uint32_t source_id);
XRAY_API int64_t xrt_runtime_live_bytes(uint32_t source_id);
XRAY_API int64_t xrt_runtime_live_objects(uint32_t source_id);
/* Read process-wide live backing bytes owned by shared synchronization objects. */
XRAY_API int64_t xrt_runtime_shared_bytes(uint32_t source_id);

#ifdef __cplusplus
#define XRT_NORETURN [[noreturn]]
#else
#define XRT_NORETURN _Noreturn
#endif

/* Open both endpoints together. The active root owns their OS handles.
 * A false result leaves the two distinct token fields untouched. */
XRAY_API bool xrt_native_pipe_open(int64_t *read_token, int64_t *write_token, uint32_t source_id);
/* A checked open publishes endpoint tokens only on success. The caller
 * must run its registered cleanup before publishing a nonzero result. */
XRAY_API uint64_t xrt_native_pipe_open_checked(int64_t *read_token, int64_t *write_token,
    bool *opened, uint32_t source_id);
XRAY_API void xrt_native_pipe_open_failure(uint64_t failure);
/* The generated wrapper receives its exact caller-owned result through
 * context. On false, propagate an already pending status immediately.
 * Otherwise run the verified synchronous cleanup before consuming the
 * caller's failure witness. */
XRAY_API bool xrt_native_pipe_call_checked(XrtSynchronousRoot wrapper, void *context, uint32_t source_id);
XRAY_API XrtStatus xrt_fail_pipe_call(uint64_t witness);
XRAY_API bool xrt_native_pipe_close(int64_t token, uint32_t source_id);
XRAY_API int64_t xrt_native_exec_shell_spawn(const struct XrtManagedHeader *command, int64_t stdout_token,
    int64_t stderr_token, uint32_t source_id);
XRAY_API bool xrt_native_process_try_wait(int64_t token, int64_t *code, uint32_t source_id);
/* A verified Process call has one borrowed frame. Null optional owners and
 * the stream flags carry absence without widening authority to raw handles. */
typedef struct XrtNativeProcessArguments {
    const struct XrtManagedHeader *program, *arguments, *cwd, *environment_keys, *environment_values;
    int64_t tokens[3];
    bool redirected[3], detached;
} XrtNativeProcessArguments;
XRAY_API int64_t xrt_native_process_spawn(const XrtNativeProcessArguments *, uint32_t source_id);
XRAY_API bool xrt_native_exec_pipe_close(int64_t read_token, int64_t write_token, uint32_t source_id);
XRAY_API bool xrt_native_exec_pipe_close_write(int64_t write_token, uint32_t source_id);
XRAY_API uint64_t xrt_native_exec_pipe_open_checked(int64_t *read_token, int64_t *write_token,
    bool *opened, uint32_t source_id);
/* Only verified scalar capture callbacks use this pair of entries. The first
 * close failure replaces a normal exit. A second failure ends the unwind
 * with both diagnostics. Finish runs after the enclosing callbacks. */
XRAY_API XrtStatus xrt_native_exec_pipe_cleanup_close(int64_t read_token, int64_t write_token, uint32_t source_id);
XRAY_API XrtStatus xrt_native_exec_pipe_cleanup_finish(void);

// End the active synchronous execution with division (420) or modulo (421)
// by zero, or numeric conversion out of range (422). The source id must be zero
// or in the active image map. Invalid
// bindings, codes or ids violate host preconditions and abort. Embedded roots
// capture facts for the host; standalone roots render once and exit with 1,
// even if the diagnostic sink fails. No guest cleanup or exit callback runs.
/* Transitional: leaves generated code whose caller cannot yet test the
 * status. The context already holds the failure; its landing pad takes it. */
XRT_NORETURN XRAY_API void xrt_exec_leave(XrtExec *exec);
XRAY_API XrtStatus xrt_fail_arithmetic(XrtExec *exec, uint32_t code, uint32_t source_id);
XRAY_API XrtStatus xrt_native_rune_from_i64(XrtExec *exec, int64_t value, uint32_t source_id, uint64_t *out);
XRAY_API XrtStatus xrt_native_rune_validate(XrtExec *exec, uint64_t value, uint32_t source_id);
XRAY_API XrtStatus xrt_native_rune_is_whitespace(XrtExec *exec, uint64_t value, uint32_t source_id, bool *out);
XRAY_API XrtStatus xrt_native_rune_is_letter(XrtExec *exec, uint64_t value, uint32_t source_id, bool *out);
XRT_NORETURN XRAY_API void xrt_typed_panic(uint32_t code, uint32_t source_id);
XRAY_API void xrt_range_check(int64_t start, int64_t end, int64_t length, uint32_t source_id);
/* False when the range is out of bounds; the failure stays pending. */
XRAY_API bool xrt_range_valid(int64_t start, int64_t end, int64_t length, uint32_t source_id);
XRT_NORETURN XRAY_API void xrt_null_unwrap(uint32_t source_id);
/* C exit flushes streams and invokes atexit callbacks without unwinding
 * the guest stack. An embedded execution returns a fatal refusal instead. */
XRAY_API XrtStatus xrt_fail_process_exit(XrtExec *, int64_t code);
/* Error metadata names its field types by ids in the caller's own value
 * image, which resolves them; see the metadata layout in the shared value
 * formatter. Own the active fields and the checked source location before
 * the root exits. */
struct XrtValueImage;
XRT_NORETURN XRAY_API void xrt_try_assert_panic(const struct XrtValueImage *image, const uint8_t *metadata,
    size_t metadata_size, const void *error, size_t error_size, uint32_t source_id);
/* Capture a business error delivered at the verified startup boundary. */
XRT_NORETURN XRAY_API void xrt_uncaught_error(const struct XrtValueImage *image, const uint8_t *metadata,
    size_t metadata_size, const void *error, size_t error_size);
#undef XRT_NORETURN
/* A business error's propagation runs cleanup code between enter and
 * leave. A panic there, outside every recovery boundary, replaces it and
 * its report names it. */
XRAY_API void xrt_replaced_error_enter(const struct XrtValueImage *image, const uint8_t *metadata,
    size_t metadata_size, const void *error, size_t error_size);
XRAY_API void xrt_replaced_error_leave(void);
/* A cleanup's failure edge snapshots the business error it displaced
 * before the landing releases the error's owners. */
XRAY_API XrtStatus xrt_fail_replace_error(XrtExec *, const struct XrtValueImage *, const uint8_t *metadata,
    size_t metadata_size, const void *error, size_t error_size);
/* A failure landing runs the cleanup code between its point and its target
 * between begin and end. Begin is false for a fatal status, whose landing
 * runs no Xray code; otherwise it sets the failure aside, so the cleanup
 * code runs with an OK status, and end puts it back. */
XRAY_API bool xrt_unwind_begin(XrtExec *exec);
XRAY_API void xrt_unwind_end(XrtExec *exec);
/* A panic handler takes the pending panic: as its PanicInfo, or dropped
 * when the handler does not bind one. */
XRAY_API struct XrtManagedHeader *xrt_panic_take(XrtExec *exec);
XRAY_API void xrt_panic_discard(XrtExec *exec);
/* Status forms of the failures above. Each records its failure in the
 * context, sets its status and returns it; none of them leaves the caller. */
XRAY_API XrtStatus xrt_fail_typed(XrtExec *exec, uint32_t code, uint32_t source_id);
XRAY_API XrtStatus xrt_fail_bounds(XrtExec *exec, uint32_t source_id);
XRAY_API XrtStatus xrt_fail_null_unwrap(XrtExec *exec, uint32_t source_id);
XRAY_API XrtStatus xrt_fail_try_assert(XrtExec *exec, const struct XrtValueImage *image, const uint8_t *metadata,
    size_t metadata_size, const void *error, size_t error_size, uint32_t source_id);
XRAY_API XrtStatus xrt_fail_uncaught_error(XrtExec *exec, const struct XrtValueImage *image,
    const uint8_t *metadata, size_t metadata_size, const void *error, size_t error_size);
/* OK when the condition holds; otherwise the assertion panic's status. */
XRAY_API XrtStatus xrt_assert_check(XrtExec *exec, uint8_t condition, const XrtStringBacking *message,
    uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_RUNTIME_H
