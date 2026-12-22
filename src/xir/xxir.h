/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir.h - Stage-aware typed control flow and owned compiler artifacts
 *
 * KEY CONCEPT:
 *   Borrowed construction views never become executable by changing a tag.
 *   Checked and lowered artifacts own their metadata and validate transitions.
 */

#ifndef XXIR_H
#define XXIR_H

#include "xxir_scalar.h"
#include "xxir_compile_context.h"
#include "xxir_target.h"
#include "xxir_declarations.h"
#include "../base/xcompile_request.h"

typedef enum XrXirStage {
    XR_XIR_BUILT = 1,
    XR_XIR_CHECKED = 2,
    XR_XIR_LOWERED = 4
} XrXirStage;

typedef enum XrXirOp {
    XR_XIR_INVALID,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) XR_XIR_##name,
#include "xxir_ops.def"
#undef XR_XIR_OP
    XR_XIR_OP_COUNT
} XrXirOp;

typedef enum XrXirStatus {
    XR_XIR_OK,
    XR_XIR_BAD_STRUCTURE,
    XR_XIR_BAD_STAGE,
    XR_XIR_BAD_TYPE,
    XR_XIR_BAD_VALUE,
    XR_XIR_BAD_DOMINANCE,
    XR_XIR_BUDGET,
    XR_XIR_OUT_OF_MEMORY,
    XR_XIR_BAD_LAYOUT,
    XR_XIR_IO,
    XR_XIR_UNRESOLVED,
    XR_XIR_UNSUPPORTED,
    XR_XIR_MEMORY_LIMIT,
    XR_XIR_OVERFLOW,
    XR_XIR_CANCELLED,
    XR_XIR_DEADLINE,
    XR_XIR_CLOCK_FAILURE
} XrXirStatus;

/* SSA value transport within one function. The receiving analysis owns the
 * array; synchronous consumers retain only ordinal dependencies. */
typedef struct XrXirValueFlow { uint32_t source, target; } XrXirValueFlow;

typedef enum XrXirLayoutContext {
    XR_XIR_LAYOUT_STORAGE = 1,
    XR_XIR_LAYOUT_SSA,
    XR_XIR_LAYOUT_PARAMETER,
    XR_XIR_LAYOUT_RESULT,
    XR_XIR_LAYOUT_BOXED,
    XR_XIR_LAYOUT_FRAME
} XrXirLayoutContext;

typedef struct XrXirLayout {
    uint32_t size;
    uint32_t alignment;
} XrXirLayout;

/* PHI offsets name the result followed by a private eight-byte snapshot slot.
 * Owned snapshot offsets participate in the same exhaustive cleanup list. */
typedef struct XrXirFunctionLayout {
    uint32_t slot_count;
    uint32_t frame_bytes;
    const uint32_t *offsets;
    const XrXirLayout *parameters;
    XrXirLayout result;
    uint32_t owned_count;
    const uint32_t *owned_offsets;
    uint32_t outgoing_count;
    uint32_t path_count;
} XrXirFunctionLayout;

/* The immediate of an integer operation that can leave its type's range says
 * who wrote it. The source's own operators can be checked for overflow; the
 * arithmetic the compiler adds around them is exact or wraps on purpose. A
 * constant initializer keeps an operator that overflowed beside the value it
 * was evaluated to: only a checked build looks at it, nothing uses its result. */
enum {
    XR_XIR_WRITTEN_NONE, XR_XIR_WRITTEN_OPERATOR, XR_XIR_WRITTEN_NEGATION, XR_XIR_WRITTEN_KINDS = 3,
    XR_XIR_WRITTEN_EVALUATED
};
static inline bool xr_xir_op_can_overflow(XrXirOp op) {
    return op == XR_XIR_ADD_INT || op == XR_XIR_SUB_INT || op == XR_XIR_MUL_INT || op == XR_XIR_DIV_INT ||
        op == XR_XIR_SHL_INT || op == XR_XIR_SHR_INT || op == XR_XIR_CONVERT_NUMBER;
}

typedef struct XrXirInstruction {
    XrXirOp op;
    XrXirType type;
    uint32_t args[2];
    uint32_t targets[2];
    int64_t immediate;
    uint32_t type_arguments[2];
} XrXirInstruction;

typedef struct XrXirBlock {
    uint32_t first;
    uint32_t count;
    /* Zero or one plus the active CLEANUP_REGISTER instruction index. */
    uint32_t frontier;
} XrXirBlock;

/* Value IDs are parameters followed by instruction indices. Terminators occupy
 * indices but never define usable values. All unused instruction fields are zero. */
typedef struct XrXirFunction {
    const char *name;
    uint32_t name_length;
    const XrXirType *parameters;
    uint32_t parameter_count;
    XrXirType result;
    const XrXirBlock *blocks;
    uint32_t block_count;
    const XrXirInstruction *instructions;
    uint32_t instruction_count;
    const uint32_t *operands;
    uint32_t operand_count;
    /* Required declaration metadata. Unit is missing, never implicit Never. */
    XrXirType error_type;
    /* Sorted parameter ordinals declared to consume an owned argument. */
    uint32_t consume_parameter_count;
    const uint32_t *consume_parameters;
    /* Sorted ordinals whose function values may outlive the current invocation. */
    uint32_t escaping_parameter_count;
    const uint32_t *escaping_parameters;
} XrXirFunction;

#define XR_XIR_CONSTRAINT_SENDABLE 1u
#define XR_XIR_CONSTRAINT_ERROR 2u
#define XR_XIR_CONSTRAINT_EQUAL 4u
#define XR_XIR_CONSTRAINT_ATOMIC_VALUE 8u
#define XR_XIR_CONSTRAINT_ATOMIC_NUMBER 16u
#define XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN 32u
#define XR_XIR_CONSTRAINT_HASHABLE 64u
#define XR_XIR_CONSTRAINT_JSON_ENCODABLE 128u
#define XR_XIR_CONSTRAINT_JSON_DECODABLE 256u
#define XR_XIR_CONSTRAINT_MASK (XR_XIR_CONSTRAINT_SENDABLE | XR_XIR_CONSTRAINT_ERROR | XR_XIR_CONSTRAINT_EQUAL | \
    XR_XIR_CONSTRAINT_ATOMIC_VALUE | XR_XIR_CONSTRAINT_ATOMIC_NUMBER | XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN | XR_XIR_CONSTRAINT_HASHABLE | \
    XR_XIR_CONSTRAINT_JSON_ENCODABLE | XR_XIR_CONSTRAINT_JSON_DECODABLE)
typedef struct XrXirInterfaceApplication XrXirInterfaceApplication;
typedef struct XrXirConstraint {
    uint32_t markers;
    const XrXirInterfaceApplication *interfaces;
    uint32_t interface_count;
} XrXirConstraint;

typedef enum XrXirTypeBinderKind {
    XR_XIR_BINDER_TYPE = 0,
    XR_XIR_BINDER_RESULT_VARIABLE = 1
} XrXirTypeBinderKind;
typedef struct XrXirGeneric {
    const XrXirConstraint *constraints;
    uint32_t parameter_count;
    const XrXirType *arguments;
    uint32_t argument_count;
    const uint32_t *parameter_kinds;
} XrXirGeneric;
static inline uint32_t xr_xir_binder_kind(const XrXirGeneric *record, uint32_t parameter) {
    return record && record->parameter_kinds && parameter < record->parameter_count ?
        record->parameter_kinds[parameter] : XR_XIR_BINDER_TYPE;
}

typedef struct XrXirCallableParameter {
    XrXirType type;
    uint32_t mode;
    uint32_t escaping;
} XrXirCallableParameter;

static inline bool xr_xir_parameter_escaping(const uint32_t *ordinals, uint32_t count, uint32_t parameter) {
    uint32_t low = 0, high = count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (ordinals[middle] < parameter) low = middle + 1;
        else high = middle;
    }
    return low < count && ordinals[low] == parameter;
}

static inline bool xr_xir_function_parameter_escaping(const XrXirFunction *function, uint32_t parameter) {
    return xr_xir_parameter_escaping(function->escaping_parameters, function->escaping_parameter_count, parameter);
}

#define XR_XIR_CALLABLE_NO_SUSPEND 1u
#define XR_XIR_CALLABLE_REST 16u
#define XR_XIR_CALLABLE_C_ABI 32u
/* A value guarantee on the bound environment, independent of its execution effects. */
#define XR_XIR_CALLABLE_SENDABLE 128u
#define XR_XIR_CALLABLE_ROOT_NONE 2u
#define XR_XIR_CALLABLE_ROOT_REQUIRED 4u
#define XR_XIR_CALLABLE_ROOT_UNRESOLVED 8u
/* Needs a thread of its own: a pinned task, the root or a main task. The
 * root execution implies it, so REQUIRED never carries it as well. */
#define XR_XIR_CALLABLE_ROOT_PINNED 64u
#define XR_XIR_CALLABLE_ROOT_MASK 78u
/* The facts a body publishes, without the explicit NONE marker. */
#define XR_XIR_CALLABLE_ROOT_FACTS 76u
/* A Task node with this flag is Thread<T>, the handle of an OS thread: the
 * same runtime record as a task, observed with join, done and detach instead
 * of the Task members. Its error type is always Never. */
#define XR_XIR_TASK_THREAD 1u
typedef enum XrXirTypeKind {
    XR_XIR_TYPE_CALLABLE = 1,
    XR_XIR_TYPE_ARRAY = 2,
    XR_XIR_TYPE_CELL = 3,
    XR_XIR_TYPE_NOMINAL = 4,
    XR_XIR_TYPE_NULLABLE = 5,
    XR_XIR_TYPE_TUPLE = 6,
    XR_XIR_TYPE_ATOMIC = 7,
    XR_XIR_TYPE_TASK = 8,
    XR_XIR_TYPE_MAP = 9,
    XR_XIR_TYPE_SET = 10,
    XR_XIR_TYPE_SLICE = 11,
    XR_XIR_TYPE_MUT_SLICE = 12,
    XR_XIR_TYPE_ITERATOR = 13,
    /* Reserved legacy single-handle encoding. Checked input rejects it. */
    XR_XIR_TYPE_CHANNEL = 14,
    XR_XIR_TYPE_UNION = 15,
    XR_XIR_TYPE_PTR = 16,
    XR_XIR_TYPE_MUT_PTR = 17,
    XR_XIR_TYPE_FIXED_ARRAY = 18,
    /* Finite ordinary values; XR_XIR_TYPE_UNION remains Error metadata only. */
    XR_XIR_TYPE_DATA_UNION = 19,
    XR_XIR_TYPE_SENDER = 20,
    XR_XIR_TYPE_RECEIVER = 21
} XrXirTypeKind;

static inline bool xr_xir_type_kind_is_channel_endpoint(uint32_t kind) {
    return kind == XR_XIR_TYPE_SENDER || kind == XR_XIR_TYPE_RECEIVER;
}

typedef struct XrXirNominalType {
    uint32_t declaration;
    const XrXirType *arguments;
    uint32_t argument_count;
    const XrXirType *fields;
    uint32_t field_count;
} XrXirNominalType;
typedef struct XrXirTypeNode {
    uint32_t kind;
    XrXirType element;
    const XrXirCallableParameter *parameters;
    /* FIXED_ARRAY owns a scalar length here and has no parameters vector. */
    uint32_t parameter_count;
    /* Callable return, Map value, or required Task/Iterator error type. */
    XrXirType result;
    uint32_t flags;
    uint32_t parameter_span;
    XrXirNominalType nominal;
} XrXirTypeNode;
typedef struct XrXirNominalTable XrXirNominalTable;
typedef struct XrXirInterfaceTable XrXirInterfaceTable;

typedef struct XrXirTypes {
    const XrXirTypeNode *nodes;
    uint32_t count;
    const XrXirNominalTable *nominals;
    const XrXirInterfaceTable *interfaces;
} XrXirTypes;

typedef enum XrXirLinkageKind {
    XR_XIR_PROGRAM, XR_XIR_LIBRARY
} XrXirLinkageKind;

typedef enum XrXirDefaultOwnerKind {
    XR_XIR_DEFAULT_PARAMETER = 0
} XrXirDefaultOwnerKind;

typedef struct XrXirDefaultBinding {
    uint32_t owner_kind;
    uint32_t owner;
    uint32_t ordinal;
    uint32_t function;
} XrXirDefaultBinding;

typedef struct XrXirDefaultTable {
    const XrXirDefaultBinding *records;
    uint32_t count;
} XrXirDefaultTable;

typedef struct XrXirProvenance XrXirProvenance;
typedef struct XrXirModule {
    XrXirStage stage;
    const XrXirFunction *functions;
    uint32_t function_count;
    const XrXirDeclarations *declarations;
    const XrXirGeneric *generics;
    const XrXirTypes *types;
    const XrXirProvenance *provenance;
    XrXirLinkageKind linkage_kind;
    const XrXirDefaultTable *defaults;
} XrXirModule;


typedef enum XrXirDiagnosticReason {
    XR_XIR_DIAGNOSTIC_NONE, XR_XIR_DIAGNOSTIC_CLEANUP_THROW, XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND,
    XR_XIR_DIAGNOSTIC_UNINITIALIZED_READ, XR_XIR_DIAGNOSTIC_READONLY_WRITE,
    XR_XIR_DIAGNOSTIC_NO_SUSPEND,
    XR_XIR_DIAGNOSTIC_GO_ROOT_REQUIRED, XR_XIR_DIAGNOSTIC_GO_ROOT_UNRESOLVED,
    XR_XIR_DIAGNOSTIC_TASK_SENDABLE, XR_XIR_DIAGNOSTIC_TASK_CELL_CAPTURE,
    XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS, XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN,
    XR_XIR_DIAGNOSTIC_FIELD_BORROW, XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY,
    XR_XIR_DIAGNOSTIC_CAPTURED_ARRAY_VIEW, XR_XIR_DIAGNOSTIC_CAPTURED_ARRAY_TRANSPORT,
    XR_XIR_DIAGNOSTIC_CALLBACK_LOAN_UNRESOLVED,
    XR_XIR_DIAGNOSTIC_NO_SUSPEND_DISPATCH,
    XR_XIR_DIAGNOSTIC_CALLABLE_ROOT_BOUND,
    XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND,
    XR_XIR_DIAGNOSTIC_GO_PINNED_REQUIRED,
    XR_XIR_DIAGNOSTIC_THREAD_SUSPEND,
    XR_XIR_DIAGNOSTIC_VIEW_UNAVAILABLE,
    XR_XIR_DIAGNOSTIC_PARALLEL_DIRECT,
    XR_XIR_DIAGNOSTIC_PARALLEL_CALLBACK,
    XR_XIR_DIAGNOSTIC_PARALLEL_EFFECT,
    XR_XIR_DIAGNOSTIC_PARALLEL_CAPTURE,
    XR_XIR_DIAGNOSTIC_PARALLEL_COMBINE, XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE,
    XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE, XR_XIR_DIAGNOSTIC_MOVE_TWICE, XR_XIR_DIAGNOSTIC_MOVE_DEFER_CAPTURE,
    XR_XIR_DIAGNOSTIC_MOVE_CAPTURED
} XrXirDiagnosticReason;

typedef struct XrXirDiagnostic {
    XrXirStatus status;
    uint32_t function;
    uint32_t block;
    uint32_t instruction;
    XrXirDiagnosticReason reason;
    /* A second instruction of the same function the reason names, such as
     * the move a later use follows, plus one; zero when there is none. */
    uint32_t related;
} XrXirDiagnostic;

typedef struct XrXirArtifact XrXirArtifact;
typedef struct XrXirConstruction XrXirConstruction;


XR_FUNC const char *xr_xir_op_name(XrXirOp op);
XR_FUNC XrXirStatus xr_xir_compile_defaults_verify(const XrXirCompileContext *compile_context, const XrXirModule *module);
XR_FUNC XrXirStatus xr_xir_compile_default_lookup(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t owner, uint32_t ordinal, const XrXirDefaultBinding **binding);
XR_FUNC XrXirStatus xr_xir_compile_verify_v2(const XrXirCompileContext *compile_context, const XrXirModule *module, const XrXirConstruction *construction, XrXirDiagnostic *diagnostic);
XR_FUNC XrXirStatus xr_xir_compile_check_v2(const XrXirCompileContext *compile_context, const XrXirModule *built, const XrXirConstruction *construction, XrXirArtifact **output, XrXirDiagnostic *diagnostic);
/* The optional control is borrowed only during this call; the output owns no request. */
XR_FUNC XrXirStatus xr_xir_compile_lower(const XrXirArtifact *checked, const XrXirTarget *target, XrCompileRequestControl *control, XrXirArtifact **output, XrXirDiagnostic *diagnostic);
XR_FUNC const XrXirCompileContext *xr_xir_compile_artifact_context(const XrXirArtifact *artifact);
XR_FUNC const XrXirModule *xr_xir_compile_artifact_module(const XrXirArtifact *artifact);
XR_FUNC const XrXirTarget *xr_xir_compile_artifact_target(const XrXirArtifact *artifact);
XR_FUNC const XrXirFunctionLayout *xr_xir_compile_artifact_layout(const XrXirArtifact *artifact, uint32_t function);
XR_FUNC XrXirStatus xr_xir_builtin_layout(XrXirType type, const XrXirTarget *target,
    XrXirLayoutContext context, XrXirLayout *layout);
XR_FUNC XrXirStatus xr_xir_compile_layout(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrXirType type, const XrXirTarget *target,
                                XrXirLayoutContext context, XrXirLayout *layout);
XR_FUNC XrXirStatus xr_xir_compile_artifact_verify(const XrXirArtifact *artifact, XrXirDiagnostic *diagnostic);
XR_FUNC void xr_xir_compile_artifact_free(XrXirArtifact *artifact);
XR_FUNC XrXirStatus xr_xir_compile_declarations_verify(const XrXirCompileContext *compile_context, const XrXirDeclarations *declarations, const XrXirTypes *types, uint32_t functions, XrXirLinkageKind kind, XrCompileRequestControl *control);
/* Module-owned signatures follow descriptor/identity structure admission. */
XR_FUNC XrXirStatus xr_xir_compile_method_signature_verify(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function);
/* Internal snapshot helpers require successful declaration verification first. */
XR_FUNC XrXirStatus xr_xir_compile_declarations_order(const XrXirCompileContext *compile_context, const XrXirDeclarations *declarations, uint32_t *order);
/* Scratch spans have module_count entries and active starts zeroed. Derives the
 * same root dependency closure used by Program initialization. Scratch outputs
 * may be partial on failure; no execution or storage authority is granted. */
XR_FUNC XrXirStatus xr_xir_compile_declarations_active(const XrXirCompileContext *,
    const XrXirDeclarations *, uint32_t *order, uint8_t *active, uint32_t *count);
XR_FUNC XrXirStatus xr_xir_compile_declarations_clone(const XrXirCompileContext *compile_context, const XrXirDeclarations *source, uint32_t functions, XrCompileRequestControl *control, XrXirDeclarations **output);
XR_FUNC void xr_xir_compile_declarations_free(XrXirDeclarations *declarations);
XR_FUNC bool xr_xir_module_imports(const XrXirDeclarations *declarations, uint32_t from, uint32_t target);
static inline bool xr_xir_imports_callee(const XrXirDeclarations *scope,uint32_t caller,
    const XrXirFunctionIdentity *target) {
    if (!target->nominal_owner || !target->exported)
        return xr_xir_module_imports(scope,caller,target->module);
    return xr_xir_imports_type(scope,caller,target->module,XR_XIR_BIND_NOMINAL,target->nominal_owner-1);
}
XR_FUNC bool xr_xir_module_same_scope(const XrXirDeclarations *declarations, uint32_t from, uint32_t target);

#endif // XXIR_H
