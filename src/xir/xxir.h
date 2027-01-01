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
#include "../types/xcompile_context.h"
#include "../types/xcompile_status.h"
#include "../types/xty_node.h"
#include "xxir_target.h"
#include "xxir_value.h"
#include "../types/xty_declarations.h"
#include "../base/xcompile_request.h"

typedef enum XrXirStage {
    XR_XIR_BUILT = 1,
    XR_XIR_CHECKED = 2,
    XR_XIR_LOWERED = 4
} XrXirStage;

typedef enum XrXirOp {
    XR_XIR_INVALID,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal, memory) XR_XIR_##name,
#include "xxir_ops.def"
#undef XR_XIR_OP
    XR_XIR_OP_COUNT
} XrXirOp;

/* What an operation asks the allocator for. The classes from TEXT on depend on
 * the types of the operands, on what a place leads through or on the callee. */
typedef enum XrXirOpMemory {
    XR_XIR_MEMORY_NONE, XR_XIR_MEMORY_STRING, XR_XIR_MEMORY_CONTAINER, XR_XIR_MEMORY_OBJECT, XR_XIR_MEMORY_ERROR,
    XR_XIR_MEMORY_ITERATOR, XR_XIR_MEMORY_TASK, XR_XIR_MEMORY_TEXT, XR_XIR_MEMORY_COPY, XR_XIR_MEMORY_SEND,
    XR_XIR_MEMORY_WRITE, XR_XIR_MEMORY_KEY, XR_XIR_MEMORY_CLOSURE, XR_XIR_MEMORY_CALL, XR_XIR_MEMORY_INTRINSIC
} XrXirOpMemory;

/* What the table of the operations says of one: the stages that may hold it, how
 * many of its arguments name values and how many of its targets name blocks. */
typedef struct XrXirOpShape {
    uint8_t stages, operands, edges;
    bool terminal;
    uint8_t memory; /* XrXirOpMemory */
} XrXirOpShape;
XR_DATA const XrXirOpShape xr_xir_op_shapes[XR_XIR_OP_COUNT];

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
/* The immediate of a COPY. The source's own `copy` makes a value whose containers
 * share nothing with the ones they came from, however deep they lie. Every
 * other copy is another owner of the same containers. */
enum { XR_XIR_COPY_SHARED, XR_XIR_COPY_SEPARATE };
/* The immediate of a LOCAL_NEW. A view of a path that keeps its value borrows
 * from a binding of that value. Such a binding stands for the path, so a view of
 * it may leave the function if the path starts at what the caller lent. */
enum { XR_XIR_LOCAL_VARIABLE, XR_XIR_LOCAL_PATH };
/* The immediate of a FUNCTION_WEAKEN. A type that the source wrote is all that
 * is known of the function from there on. The conversion that a call through a
 * function value makes of its argument still stands for that very function. */
enum { XR_XIR_WEAKEN_WRITTEN, XR_XIR_WEAKEN_ARGUMENT };
static inline bool xr_xir_weaken_forgets(XrXirOp op, int64_t immediate) {
    return op == XR_XIR_FUNCTION_WEAKEN && immediate != XR_XIR_WEAKEN_ARGUMENT;
}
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
    /* Zero, or one plus the block that a cancelled wait in this block enters. */
    uint32_t unwind;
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
    XR_XIR_DIAGNOSTIC_NONE, XR_XIR_DIAGNOSTIC_CLEANUP_SUSPEND,
    XR_XIR_DIAGNOSTIC_UNINITIALIZED_READ, XR_XIR_DIAGNOSTIC_READONLY_WRITE,
    XR_XIR_DIAGNOSTIC_NO_SUSPEND, XR_XIR_DIAGNOSTIC_NO_ALLOC,
    XR_XIR_DIAGNOSTIC_TASK_SENDABLE, XR_XIR_DIAGNOSTIC_TASK_CELL_CAPTURE,
    XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS, XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN,
    XR_XIR_DIAGNOSTIC_FIELD_BORROW, XR_XIR_DIAGNOSTIC_VIEW_BOUNDARY,
    XR_XIR_DIAGNOSTIC_CALLBACK_LOAN_UNRESOLVED,
    XR_XIR_DIAGNOSTIC_SHARED_LOAN_SUSPEND,
    XR_XIR_DIAGNOSTIC_THREAD_SUSPEND,
    XR_XIR_DIAGNOSTIC_VIEW_UNAVAILABLE,
    XR_XIR_DIAGNOSTIC_REDUCE_DIRECT, XR_XIR_DIAGNOSTIC_REDUCE_UNKNOWN,
    XR_XIR_DIAGNOSTIC_REDUCE_COMBINE, XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE,
    XR_XIR_DIAGNOSTIC_USE_AFTER_MOVE, XR_XIR_DIAGNOSTIC_MOVE_TWICE,
    XR_XIR_DIAGNOSTIC_MOVE_CAPTURED, XR_XIR_DIAGNOSTIC_MOVE_LENT,
    XR_XIR_DIAGNOSTIC_VIEW_MULTIPLE_SOURCES, XR_XIR_DIAGNOSTIC_VIEW_NO_SOURCE,
    XR_XIR_DIAGNOSTIC_POINTER_SOURCE, XR_XIR_DIAGNOSTIC_MOVE_VIEW_PARAMETER,
    XR_XIR_DIAGNOSTIC_LOAN_IN_USE, XR_XIR_DIAGNOSTIC_VIEW_OTHER_SOURCE,
    XR_XIR_DIAGNOSTIC_DRAIN_HOLDS_SENDER
} XrXirDiagnosticReason;

typedef struct XrXirDiagnostic {
    XrXirStatus status;
    uint32_t function;
    uint32_t block;
    uint32_t instruction;
    XrXirDiagnosticReason reason;
    /* A second instruction of the same function the reason names, such as
     * the move a later use follows, or the value that is lent there, plus one;
     * zero when there is none. */
    uint32_t related;
} XrXirDiagnostic;

typedef struct XrXirArtifact XrXirArtifact;
typedef struct XrXirConstruction XrXirConstruction;

XR_FUNC const char *xr_xir_op_name(XrXirOp op);
XR_FUNC XrXirType xr_xir_operand_type(const XrXirFunction *function, uint32_t value);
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
static inline bool xr_xir_imports_callee(const XrXirDeclarations *scope,uint32_t caller,
    const XrXirFunctionIdentity *target) {
    /* A subclass can reach its parent's field initializer and protected
     * members through the imported class. The call site still checks the
     * constructor pair or member access. */
    bool protected_method = target->member_access == XR_XIR_MEMBER_PROTECTED &&
        (target->method_kind == XR_XIR_READ_METHOD || target->method_kind == XR_XIR_STATIC_METHOD);
    if (!target->nominal_owner ||
        (!target->exported && target->method_kind != XR_XIR_CONSTRUCTOR_FIELDS && !protected_method))
        return xr_xir_module_imports(scope,caller,target->module);
    return xr_xir_imports_type(scope,caller,target->module,XR_XIR_BIND_NOMINAL,target->nominal_owner-1);
}

#endif // XXIR_H
