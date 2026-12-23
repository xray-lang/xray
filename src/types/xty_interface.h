/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_interface.h - Interface requirement identities and owned applications
 *
 * KEY CONCEPT:
 *   Abstract requirements carry signatures, never executable function bodies.
 */
#ifndef XTY_INTERFACE_H
#define XTY_INTERFACE_H
#include "xcompile_context.h"
#include "xcompile_status.h"
#include "xty_node.h"
#include "../base/xcompile_request.h"

typedef struct XrXirInterfaceApplication {
    uint32_t declaration;
    const XrXirType *arguments;
    uint32_t argument_count;
} XrXirInterfaceApplication;

typedef struct XrXirInterfaceMethod {
    XrXirLiteral name;
    XrXirType signature;
    /* Zero denotes the ordinary read receiver. */
    uint32_t receiver;
    /* Only method-owned constraints; expressions use the parent-plus-own scope. */
    uint32_t own_parameter_count;
    const XrXirConstraint *constraints;
} XrXirInterfaceMethod;

typedef struct XrXirInterfaceDeclaration {
    XrXirLiteral module, name;
    uint32_t exported;
    const XrXirConstraint *constraints;
    uint32_t parameter_count;
    const XrXirInterfaceApplication *parents;
    uint32_t parent_count;
    const XrXirInterfaceMethod *methods;
    uint32_t method_count;
} XrXirInterfaceDeclaration;

typedef struct XrXirInterfaceTable {
    const XrXirInterfaceDeclaration *declarations;
    uint32_t count;
} XrXirInterfaceTable;

/* Structural validation alone grants no member lookup, conformance or execution.
 * Outputs publish only after successful complete validation; work is never refunded. */
XR_FUNC XrXirStatus xr_xir_compile_interfaces_verify_structure(const XrXirCompileContext *compile_context, const XrXirInterfaceTable *table, const XrXirTypes *types);
XR_FUNC XrXirStatus xr_xir_compile_interfaces_clone(const XrXirCompileContext *compile_context, const XrXirInterfaceTable *table, const XrXirTypes *types, XrXirInterfaceTable **output);
XR_FUNC void xr_xir_compile_interfaces_free(XrXirInterfaceTable *table);
/* Requires a previously verified table; copies no external type-pool owner.
 * Optional control is synchronously borrowed through all copied children. */
XR_FUNC XrXirStatus xr_xir_compile_interfaces_copy_verified(const XrXirCompileContext *compile_context, const XrXirInterfaceTable *table, XrCompileRequestControl *control, XrXirInterfaceTable **output);
#endif // XTY_INTERFACE_H
