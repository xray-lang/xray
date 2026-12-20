/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_os_native.h - Governed host-query signatures and module authority
 *
 * KEY CONCEPT:
 *   Each host fact belongs to the actual standard os module and returns
 *   an owned runtime value, independent of same-named lexical declarations.
 */
#ifndef XXIR_OS_NATIVE_H
#define XXIR_OS_NATIVE_H
#include "xxir_declarations.h"
#include "xxir_types.h"
#include "xxir_os_exec_native.h"
#include "../shared/xnative_declaration.h"
#include <string.h>

/* One row per leaf. Every parameter of a leaf has the same type. */
typedef struct XirOsContract {
    uint32_t id;
    const char *name, *signature, *result_text;
    XrNativeTypeTerm result;
    uint32_t parameter_count;
    XrNativeTypeTerm parameter;
    const char *parameters[2];
} XirOsContract;

#define XIR_OS_QUERY(id, name, result_text, term) \
    {XR_NATIVE_CALLABLE_OS_##id, name, "(): " result_text, result_text, XR_NATIVE_TERM_##term, 0, \
        XR_NATIVE_TERM_UNIT, {NULL, NULL}}
static const XirOsContract xir_os_contracts[] = {
    XIR_OS_QUERY(PLATFORM, "__platform", "string", STRING),
    XIR_OS_QUERY(ARCH, "__arch", "string", STRING),
    {XR_NATIVE_CALLABLE_OS_ENV_VALUE, "__envValue", "(name: string): Array<u8>?", "Array<u8>?",
        XR_NATIVE_TERM_NULLABLE_ARRAY_U8, 1, XR_NATIVE_TERM_STRING, {"name", NULL}},
    {XR_NATIVE_CALLABLE_OS_SETENV, "__setenv", "(name: string, value: string): bool", "bool",
        XR_NATIVE_TERM_BOOL, 2, XR_NATIVE_TERM_STRING, {"name", "value"}},
    {XR_NATIVE_CALLABLE_OS_UNSETENV, "__unsetenv", "(name: string): bool", "bool",
        XR_NATIVE_TERM_BOOL, 1, XR_NATIVE_TERM_STRING, {"name", NULL}},
    XIR_OS_QUERY(ENVIRONMENT_BLOCK, "__environmentBlock", "Array<u8>?", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(ARGUMENT_BLOCK, "__argumentBlock", "Array<u8>?", NULLABLE_ARRAY_U8),
    {XR_NATIVE_CALLABLE_OS_EXIT, "__exit", "(code: i64): ()", "()",
        XR_NATIVE_TERM_UNIT, 1, XR_NATIVE_TERM_I64, {"code", NULL}},
    XIR_OS_QUERY(GETPID, "__getpid", "i64", I64),
    XIR_OS_QUERY(WORKING_DIRECTORY, "__workingDirectory", "Array<u8>?", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(HOSTNAME, "__hostname", "string", STRING),
    XIR_OS_QUERY(ACCOUNT_NAME, "__accountName", "Array<u8>?", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(ACCOUNT_HOME, "__accountHome", "Array<u8>?", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(CPU_COUNT, "__cpuCount", "i64", I64),
    XIR_OS_QUERY(UID, "__uid", "i64?", NULLABLE_I64),
    XIR_OS_QUERY(GID, "__gid", "i64?", NULLABLE_I64),
    XIR_OS_QUERY(PPID, "__ppid", "i64", I64),
    {XR_NATIVE_CALLABLE_OS_KILL, "__kill", "(pid: i64, signal: i64): bool", "bool",
        XR_NATIVE_TERM_BOOL, 2, XR_NATIVE_TERM_I64, {"pid", "signal"}},
    XIR_OS_QUERY(TOTAL_MEMORY, "__totalMemory", "i64", I64),
    XIR_OS_QUERY(FREE_MEMORY, "__freeMemory", "i64", I64),
    XIR_OS_QUERY(UPTIME, "__uptime", "f64", F64),
    XIR_OS_QUERY(LOADAVG, "__loadavg", "Array<f64>?", NULLABLE_ARRAY_F64)
};
#undef XIR_OS_QUERY

static const uint32_t xir_os_exec_ids[] = {
    XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE, XR_NATIVE_CALLABLE_OS_EXEC_SHELL_SPAWN,
    XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE, XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN
};
enum {
    XIR_OS_CONTRACTS = sizeof(xir_os_contracts) / sizeof(*xir_os_contracts),
    XIR_OS_NATIVES = XIR_OS_CONTRACTS + sizeof(xir_os_exec_ids) / sizeof(*xir_os_exec_ids)
};
/* ITEM is below XIR_OS_NATIVES. */
static inline uint32_t xir_os_native_at(uint32_t item) {
    return item < XIR_OS_CONTRACTS ? xir_os_contracts[item].id : xir_os_exec_ids[item - XIR_OS_CONTRACTS];
}
static inline const XirOsContract *xir_os_contract(uint32_t id) {
    for (uint32_t i = 0; i < XIR_OS_CONTRACTS; ++i)
        if (xir_os_contracts[i].id == id) return xir_os_contracts + i;
    return NULL;
}
static inline bool xir_os_native_id(uint32_t id) {
    return xir_os_exec_native_id(id) || xir_os_contract(id) != NULL;
}
static inline bool xir_os_nullable(const XrXirTypes *types, XrXirType type, XrXirType *inner) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || node->kind != XR_XIR_TYPE_NULLABLE || node->parameter_span) return false;
    *inner = node->element;
    return true;
}
static inline bool xir_os_array(const XrXirTypes *types, XrXirType type, XrXirType element) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_ARRAY && !node->parameter_span && node->element == element;
}
/* Whether TYPE is exactly what TERM declares. */
static inline bool xir_os_type(const XrXirTypes *types, XrNativeTypeTerm term, XrXirType type) {
    XrXirType inner = XR_XIR_NEVER;
    switch (term) {
    case XR_NATIVE_TERM_UNIT: return type == XR_XIR_UNIT;
    case XR_NATIVE_TERM_BOOL: return type == XR_XIR_BOOL;
    case XR_NATIVE_TERM_I64: return type == XR_XIR_I64;
    case XR_NATIVE_TERM_F64: return type == XR_XIR_F64;
    case XR_NATIVE_TERM_STRING: return type == XR_XIR_STRING;
    case XR_NATIVE_TERM_NULLABLE_I64: return xir_os_nullable(types, type, &inner) && inner == XR_XIR_I64;
    case XR_NATIVE_TERM_NULLABLE_ARRAY_U8:
        return xir_os_nullable(types, type, &inner) && xir_os_array(types, inner, XR_XIR_U8);
    case XR_NATIVE_TERM_NULLABLE_ARRAY_F64:
        return xir_os_nullable(types, type, &inner) && xir_os_array(types, inner, XR_XIR_F64);
    default: return false;
    }
}
static inline bool xir_os_native_signature(uint32_t id, const XrXirTypes *types, const XrXirType *parameters,
    uint32_t count, XrXirType result, XrXirType error) {
    if (id == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN)
        return xir_os_exec_open_signature(types, parameters, count, result, error);
    if (xir_os_exec_native_id(id)) return xir_os_exec_native_signature(id, parameters, count, result, error);
    const XirOsContract *contract = xir_os_contract(id);
    const XrNativeCallableDeclaration *native = xr_native_callable_by_id(id);
    if (!contract || !native || native->owner || native->error_e_type || native->ctfe || !native->namespace_id ||
        strcmp(native->namespace_id, "os") || !native->source_path ||
        strcmp(native->source_path, "stdlib/defs/core.def") || !native->member) return false;
    const XrNativeMemberDeclaration *member = native->member;
    const bool no_heap = id == XR_NATIVE_CALLABLE_OS_GETPID;
    if (!member->name || strcmp(member->name, contract->name) ||
        !member->signature || strcmp(member->signature, contract->signature) ||
        !member->result_text || strcmp(member->result_text, contract->result_text) ||
        member->is_public || member->is_method || member->is_static || member->lowered ||
        member->receiver != XR_NATIVE_RECEIVER_READ || member->operation != XR_NATIVE_OPERATION_NONE ||
        member->allocation != (no_heap ? XR_NATIVE_ALLOCATION_NO_HEAP : XR_NATIVE_ALLOCATION_UNKNOWN) ||
        !member->failures || strcmp(member->failures, no_heap ? "none" : "") ||
        member->ownership != XR_NATIVE_RESULT_OWNERSHIP_OWNED || member->result != contract->result ||
        member->parameter_count != contract->parameter_count || count != contract->parameter_count ||
        !!parameters != !!count || !!member->parameters != !!count || error != XR_XIR_NEVER) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrNativeParameter *parameter = member->parameters + i;
        if (!parameter->name || strcmp(parameter->name, contract->parameters[i]) || !parameter->type_text ||
            strcmp(parameter->type_text, contract->parameter == XR_NATIVE_TERM_I64 ? "i64" : "string") ||
            parameter->type != contract->parameter || parameter->optional || parameter->variadic ||
            !xir_os_type(types, contract->parameter, parameters[i])) return false;
    }
    return xir_os_type(types, contract->result, result);
}
static inline bool xir_os_native_scope(const XrXirDeclarations *declarations,
    uint32_t function,uint32_t count) {
    static const char identity[]="stdlib-module-v1:module=2:os:path=8:os/os.xr";
    if(!declarations || !declarations->functions || !declarations->modules || function>=count) return false;
    uint32_t owner=declarations->functions[function].module;
    if(owner>=declarations->module_count) return false;
    const XrXirSourceModule *module=declarations->modules+owner;
    return module->name && module->name_length==sizeof(identity)-1 && !module->lexical_scope &&
        !memcmp(module->name,identity,sizeof(identity)-1);
}
#endif // XXIR_OS_NATIVE_H
