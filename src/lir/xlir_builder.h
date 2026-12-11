/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_builder.h - Copying construction of scalar SSA modules
 *
 * KEY CONCEPT:
 *   Every borrowed input is copied before return. The first construction
 *   failure prevents publication, so callers cannot execute partial modules.
 */
#ifndef XLIR_BUILDER_H
#define XLIR_BUILDER_H
#include "xlir.h"
#include "xlir_callable.h"

typedef struct XrLirRegistry {
    const XrLirIntrinsic *entries;
    uint32_t count;
} XrLirRegistry;
typedef struct XrLirFunctionSpec {
    const char *name;
    size_t name_length;
    const XrLirType *parameters;
    uint32_t parameter_count;
    XrLirType result;
    XrLirFunctionKind kind;
    XrLirExternKind extern_kind;
    /* Sorted invocation contracts for function-valued formals. NULL selects
     * readonly synchronous borrows. These rows never authorize code targets. */
    const XrLirFunctionCallableParameter *callable_parameters;
    uint32_t callable_parameter_count;
    /* Sorted String, Array or Map formals whose caller transfers one owned
     * reference. A direct CALL retires those operands; the body adopts each. */
    const uint32_t *consumed_parameters;
    uint32_t consumed_parameter_count;
    XrLirType error;
    uint32_t initializer_module; /* One-based module ordinal for a typed initializer. */
    uint32_t cleanup_owner; /* One-based function ID of the sole registering body. */
    /* Span of the source worker name within the owned symbol. */
    uint32_t task_name_offset, task_name_length;
    bool package_main_only, package_pinned, package_blocks;
    XrLirType generator; /* Element type of a generator body, or zero. */
    /* The function never leaves through a failure. A declaration without a
     * body states its summary; the verifier rejects a definition whose body
     * contradicts it. */
    bool cannot_fail;
    /* The function runs only outside every recovery boundary. A panic in it
     * ends the program where it happens, so it has no failure edges and
     * leaves no panic status for its caller. */
    bool fast;
    /* A panic handler of this module can be active while the function runs,
     * so every failure point takes a failure edge that reaches it. */
    bool recovered;
    /* The recovered function is entered only outside every recovery
     * boundary: where none of its own handlers is active it may call code
     * that runs outside every boundary. */
    bool rooted;
} XrLirFunctionSpec;
typedef struct XrLirEdge {
    XrLirBlock target;
    const XrLirValue *arguments;
    uint32_t argument_count;
} XrLirEdge;
typedef struct XrLirInstruction {
    XrLirOp op;
    XrLirType type;
    XrLirPredicate predicate;
    const XrLirValue *operands;
    uint32_t operand_count;
    uint64_t bits;
    XrLirFunction callee;
    uint32_t intrinsic;
    XrLirEdge edges[2];
    uint32_t edge_count;
    XrLirSource source;
} XrLirInstruction;

/* Creation requires an empty output. NULL registry means no intrinsics.
 * The module owns a snapshot of every supplied intrinsic signature. */
XR_FUNC XrLirStatus xr_lir_module_create(const XrLirRegistry *, XrLirModule **output);
/* Install an owned registry after importing types and before declaring any
 * functions. A module can receive only one nonempty registry. */
XR_FUNC XrLirStatus xr_lir_set_registry(XrLirModule *, const XrLirRegistry *);
XR_FUNC void xr_lir_module_destroy(XrLirModule *module);
/* Literal data is copied before publication. The address is usable only by
 * the exact String output call, paired with this record's explicit length. */
XR_FUNC XrLirStatus xr_lir_add_literal(XrLirModule *, const void *, size_t, XrLirLiteral *);
XR_FUNC XrLirStatus xr_lir_literal_address(XrLirModule *, XrLirBlock, XrLirLiteral, XrLirValue *);
XR_FUNC XrLirStatus xr_lir_declare_function(XrLirModule *, const XrLirFunctionSpec *,
                                            XrLirFunction *);
XR_FUNC XrLirStatus xr_lir_define_function(XrLirModule *, XrLirFunction);
XR_FUNC XrLirStatus xr_lir_function_parameter(XrLirModule *, XrLirFunction, uint32_t ordinal,
                                              XrLirValue *);
XR_FUNC XrLirStatus xr_lir_add_block(XrLirModule *, XrLirFunction, const XrLirType *,
                                     uint32_t count, XrLirBlock *);
XR_FUNC XrLirStatus xr_lir_block_parameter(XrLirModule *, XrLirBlock, uint32_t ordinal,
                                           XrLirValue *);
XR_FUNC XrLirStatus xr_lir_set_entry(XrLirModule *, XrLirFunction, XrLirBlock);
XR_FUNC XrLirStatus xr_lir_set_startup_entry(XrLirModule *, XrLirFunction, uint32_t module_count);
XR_FUNC XrLirStatus xr_lir_emit_value(XrLirModule *, XrLirBlock, const XrLirInstruction *,
                                      XrLirValue *);
XR_FUNC XrLirStatus xr_lir_emit_effect(XrLirModule *, XrLirBlock, const XrLirInstruction *);
XR_FUNC XrLirStatus xr_lir_set_terminator(XrLirModule *, XrLirBlock, const XrLirInstruction *);
/* Every return initializes the optional diagnostic. Failed modules preserve
 * their first error; diagnostic source paths borrow the module until destroy. */
XR_FUNC XrLirStatus xr_lir_module_finish(XrLirModule *, XrLirDiagnostic *);

#endif  // XLIR_BUILDER_H
