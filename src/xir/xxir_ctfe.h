/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe.h - Bounded compiler execution of closed Lowered functions
 *
 * KEY CONCEPT:
 *   Authentic Lowered instructions share ordinary VM numeric semantics.
 *   This compiler boundary grants no runtime or source-language authority.
 */
#ifndef XXIR_CTFE_H
#define XXIR_CTFE_H
#include "xxir.h"
#include "../base/xcompile_request.h"

/* What a `comptime` of the program may run. */
#define XR_XIR_CTFE_MAX_STEPS UINT64_C(65536)
/* What a literal may run that a library function reads, such as a regular
 * expression. The text of the literal bounds the work, not a loop of the user. */
#define XR_XIR_CTFE_LITERAL_STEPS (UINT64_C(4)*1024*1024)
#define XR_XIR_CTFE_MAX_FRAME_BYTES UINT64_C(65536)
/* Persistent result keys must include this policy and all actual evaluation and memory limits.
 * A result accepted with a larger ceiling grants no smaller-budget cache hit. */
#define XR_XIR_CTFE_OUTPUT_POLICY_VERSION UINT32_C(2)
#define XR_XIR_CTFE_MAX_OUTPUT_BYTES (UINT64_C(8)*1024*1024)
#define XR_XIR_CTFE_MAX_CALL_DEPTH UINT32_C(128)
typedef enum XrXirCtfeStatus {
    XR_XIR_CTFE_OK, XR_XIR_CTFE_BAD_ARGUMENT, XR_XIR_CTFE_BAD_ARTIFACT,
    XR_XIR_CTFE_PROFILE, XR_XIR_CTFE_IDENTITY,
    XR_XIR_CTFE_COMPLEXITY_LIMIT, XR_XIR_CTFE_OUT_OF_MEMORY, XR_XIR_CTFE_STEP_LIMIT,
    XR_XIR_CTFE_FRAME_LIMIT, XR_XIR_CTFE_OUTPUT_LIMIT,
    XR_XIR_CTFE_DIVIDE_BY_ZERO, XR_XIR_CTFE_NUMERIC_RANGE,
    XR_XIR_CTFE_DEPTH_LIMIT, XR_XIR_CTFE_NOT_SUPPORTED, XR_XIR_CTFE_NULL_UNWRAP, XR_XIR_CTFE_BOUNDS, XR_XIR_CTFE_UNCAUGHT_ERROR,
    XR_XIR_CTFE_ASSERTION_FAILURE, XR_XIR_CTFE_MATCH_FAILURE,
    XR_XIR_CTFE_MEMORY_LIMIT, XR_XIR_CTFE_OVERFLOW, XR_XIR_CTFE_CANCELLED,
    XR_XIR_CTFE_DEADLINE, XR_XIR_CTFE_CLOCK_FAILURE, XR_XIR_CTFE_TRY_ASSERT_FAILURE
} XrXirCtfeStatus;
typedef struct XrXirCtfeLimits { uint64_t steps, frame_bytes, output_bytes; } XrXirCtfeLimits;
typedef struct XrXirCtfeRequest {
    const XrXirArtifact *artifact;
    uint32_t function;
    XrXirTarget target;
    /* Digest of the closed Checked packet from which this artifact was lowered. */
    uint8_t checked_identity[32];
    XrXirCtfeLimits limits;
    /* Borrowed only until this synchronous evaluation returns. Nested calls
     * share it; no Value, Domain, Artifact or retained result stores it. */
    XrCompileRequestControl *control;
} XrXirCtfeRequest;

/* Receive a closed compiler value family from its structurally verified pool.
 * This memory-owned iterative admission accepts primitive/String/Unit and
 * root fixed integer arrays, immutable Tuple/Nullable/Array and declared struct/enum data. Finite storage
 * handles may close recursive metadata; inline cycles, pure Array cycles and
 * authority-bearing fields refuse. Actual value graphs are admitted separately and
 * no execution permission follows. Failure preserves caller metadata. */
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_type_admit(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirType type);

/* One function of a Lowered artifact and the limits of the whole evaluation.
 * Evaluation runs only operations and value types that were admitted before it
 * starts, in unused code of the reachable functions too, and no effect flag
 * stands for that admission. Depth and the bytes of live frames bound the whole
 * stack; a call never resets the steps and a return never gives them back.
 * Inputs stay live during the synchronous call, and a failure leaves the output
 * empty. A fault stops evaluation at once. Error values travel through the
 * invoke and error continuations of the program; an error that nobody catches
 * ends it with UNCAUGHT_ERROR, and a resource failure of the compiler is never
 * caught. String results own their storage and count UTF-8 bytes. */
typedef struct XrXirCtfeCallRequest {
    XrXirCtfeRequest evaluation;
    uint32_t call_depth;
} XrXirCtfeCallRequest;
#endif // XXIR_CTFE_H
