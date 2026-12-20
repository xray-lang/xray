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
#include "../shared/xnative_declaration.h"
#include <string.h>

enum { XIR_OS_PARAMETERS = 9 };
typedef struct XirOsParameter {
    const char *name;
    XrNativeTypeTerm type;
} XirOsParameter;
/* One row per leaf. Its signature text follows from the names and terms. */
typedef struct XirOsContract {
    uint32_t id;
    const char *name;
    XrNativeTypeTerm result;
    uint32_t parameter_count;
    XirOsParameter parameters[XIR_OS_PARAMETERS];
} XirOsContract;

#define XIR_OS_LEAF(id, name, term, ...) \
    {XR_NATIVE_CALLABLE_OS_##id, name, XR_NATIVE_TERM_##term, \
        sizeof((const XirOsParameter[]){__VA_ARGS__}) / sizeof(XirOsParameter), {__VA_ARGS__}}
#define XIR_OS_QUERY(id, name, term) {XR_NATIVE_CALLABLE_OS_##id, name, XR_NATIVE_TERM_##term, 0, {{NULL, XR_NATIVE_TERM_UNIT}}}
#define XIR_OS_PARAMETER(name, term) {name, XR_NATIVE_TERM_##term}
static const XirOsContract xir_os_contracts[] = {
    XIR_OS_QUERY(PLATFORM, "__platform", STRING),
    XIR_OS_QUERY(ARCH, "__arch", STRING),
    XIR_OS_LEAF(ENV_VALUE, "__envValue", NULLABLE_ARRAY_U8, XIR_OS_PARAMETER("name", STRING)),
    XIR_OS_LEAF(SETENV, "__setenv", BOOL, XIR_OS_PARAMETER("name", STRING), XIR_OS_PARAMETER("value", STRING)),
    XIR_OS_LEAF(UNSETENV, "__unsetenv", BOOL, XIR_OS_PARAMETER("name", STRING)),
    XIR_OS_QUERY(ENVIRONMENT_BLOCK, "__environmentBlock", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(ARGUMENT_BLOCK, "__argumentBlock", NULLABLE_ARRAY_U8),
    XIR_OS_LEAF(EXIT, "__exit", UNIT, XIR_OS_PARAMETER("code", I64)),
    XIR_OS_QUERY(GETPID, "__getpid", I64),
    XIR_OS_QUERY(WORKING_DIRECTORY, "__workingDirectory", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(HOSTNAME, "__hostname", STRING),
    XIR_OS_QUERY(ACCOUNT_NAME, "__accountName", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(ACCOUNT_HOME, "__accountHome", NULLABLE_ARRAY_U8),
    XIR_OS_QUERY(CPU_COUNT, "__cpuCount", I64),
    XIR_OS_QUERY(UID, "__uid", NULLABLE_I64),
    XIR_OS_QUERY(GID, "__gid", NULLABLE_I64),
    XIR_OS_QUERY(PPID, "__ppid", I64),
    XIR_OS_LEAF(KILL, "__kill", BOOL, XIR_OS_PARAMETER("pid", I64), XIR_OS_PARAMETER("signal", I64)),
    XIR_OS_QUERY(TOTAL_MEMORY, "__totalMemory", I64),
    XIR_OS_QUERY(FREE_MEMORY, "__freeMemory", I64),
    XIR_OS_QUERY(UPTIME, "__uptime", F64),
    XIR_OS_QUERY(LOADAVG, "__loadavg", NULLABLE_ARRAY_F64),
    XIR_OS_QUERY(PIPE_OPEN, "__pipeOpen", NULLABLE_I64_PAIR),
    XIR_OS_LEAF(PIPE_READ, "__pipeRead", NULLABLE_ARRAY_U8, XIR_OS_PARAMETER("handle", I64),
        XIR_OS_PARAMETER("maxBytes", I64)),
    XIR_OS_LEAF(PIPE_WRITE, "__pipeWrite", I64, XIR_OS_PARAMETER("handle", I64), XIR_OS_PARAMETER("data", ARRAY_U8)),
    XIR_OS_LEAF(PIPE_CLOSE, "__pipeClose", BOOL, XIR_OS_PARAMETER("handle", I64)),
    XIR_OS_LEAF(PROCESS_SPAWN, "__processSpawn", I64, XIR_OS_PARAMETER("program", STRING),
        XIR_OS_PARAMETER("args", ARRAY_STRING), XIR_OS_PARAMETER("cwd", NULLABLE_STRING),
        XIR_OS_PARAMETER("envKeys", NULLABLE_ARRAY_STRING), XIR_OS_PARAMETER("envValues", NULLABLE_ARRAY_STRING),
        XIR_OS_PARAMETER("stdinRead", NULLABLE_I64), XIR_OS_PARAMETER("stdoutWrite", NULLABLE_I64),
        XIR_OS_PARAMETER("stderrWrite", NULLABLE_I64), XIR_OS_PARAMETER("mode", I64)),
    XIR_OS_LEAF(PROCESS_POLL, "__processPoll", NULLABLE_I64, XIR_OS_PARAMETER("id", I64)),
    XIR_OS_LEAF(PROCESS_SIGNAL, "__processSignal", BOOL, XIR_OS_PARAMETER("id", I64), XIR_OS_PARAMETER("signal", I64)),
    XIR_OS_LEAF(PROCESS_ABANDON, "__processAbandon", BOOL, XIR_OS_PARAMETER("id", I64))
};
#undef XIR_OS_PARAMETER
#undef XIR_OS_QUERY
#undef XIR_OS_LEAF

enum { XIR_OS_NATIVES = sizeof(xir_os_contracts) / sizeof(*xir_os_contracts) };
static inline const XirOsContract *xir_os_contract(uint32_t id) {
    for (uint32_t i = 0; i < XIR_OS_NATIVES; ++i)
        if (xir_os_contracts[i].id == id) return xir_os_contracts + i;
    return NULL;
}
static inline bool xir_os_native_id(uint32_t id) { return xir_os_contract(id) != NULL; }
/* A leaf whose tokens only the os module itself may name. */
static inline bool xir_os_process_id(uint32_t id) {
    return (id >= XR_NATIVE_CALLABLE_OS_PIPE_OPEN && id <= XR_NATIVE_CALLABLE_OS_PROCESS_SIGNAL) ||
        id == XR_NATIVE_CALLABLE_OS_PROCESS_ABANDON;
}
/* A pipe transfer parks the calling task until the other end is ready. */
static inline bool xir_os_native_suspends(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_OS_PIPE_READ || id == XR_NATIVE_CALLABLE_OS_PIPE_WRITE;
}
/* The spelling of TERM in a declaration, or NULL for one no leaf uses. */
static inline const char *xir_os_term_text(XrNativeTypeTerm term) {
    switch (term) {
    case XR_NATIVE_TERM_UNIT: return "()";
    case XR_NATIVE_TERM_BOOL: return "bool";
    case XR_NATIVE_TERM_I64: return "i64";
    case XR_NATIVE_TERM_F64: return "f64";
    case XR_NATIVE_TERM_STRING: return "string";
    case XR_NATIVE_TERM_ARRAY_U8: return "Array<u8>";
    case XR_NATIVE_TERM_ARRAY_STRING: return "Array<string>";
    case XR_NATIVE_TERM_NULLABLE_I64: return "i64?";
    case XR_NATIVE_TERM_NULLABLE_STRING: return "string?";
    case XR_NATIVE_TERM_NULLABLE_ARRAY_U8: return "Array<u8>?";
    case XR_NATIVE_TERM_NULLABLE_ARRAY_F64: return "Array<f64>?";
    case XR_NATIVE_TERM_NULLABLE_ARRAY_STRING: return "Array<string>?";
    case XR_NATIVE_TERM_NULLABLE_I64_PAIR: return "(i64, i64)?";
    default: return NULL;
    }
}
static inline bool xir_os_text(const char **at, const char *piece) {
    const size_t length = piece ? strlen(piece) : 0;
    if (!length || strncmp(*at, piece, length)) return false;
    *at += length;
    return true;
}
static inline bool xir_os_signature_text(const XirOsContract *contract, const char *text) {
    if (!text || !xir_os_text(&text, "(")) return false;
    for (uint32_t i = 0; i < contract->parameter_count; ++i)
        if ((i && !xir_os_text(&text, ", ")) || !xir_os_text(&text, contract->parameters[i].name) ||
            !xir_os_text(&text, ": ") || !xir_os_text(&text, xir_os_term_text(contract->parameters[i].type))) return false;
    return xir_os_text(&text, "): ") && xir_os_text(&text, xir_os_term_text(contract->result)) && !*text;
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
static inline bool xir_os_i64_pair(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *pair = xr_xir_type_node(types, type);
    return pair && pair->kind == XR_XIR_TYPE_TUPLE && !pair->parameter_span && pair->parameter_count == 2 &&
        pair->parameters && pair->parameters[0].type == XR_XIR_I64 && !pair->parameters[0].mode &&
        pair->parameters[1].type == XR_XIR_I64 && !pair->parameters[1].mode;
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
    case XR_NATIVE_TERM_ARRAY_U8: return xir_os_array(types, type, XR_XIR_U8);
    case XR_NATIVE_TERM_ARRAY_STRING: return xir_os_array(types, type, XR_XIR_STRING);
    case XR_NATIVE_TERM_NULLABLE_I64: return xir_os_nullable(types, type, &inner) && inner == XR_XIR_I64;
    case XR_NATIVE_TERM_NULLABLE_STRING: return xir_os_nullable(types, type, &inner) && inner == XR_XIR_STRING;
    case XR_NATIVE_TERM_NULLABLE_ARRAY_U8:
        return xir_os_nullable(types, type, &inner) && xir_os_array(types, inner, XR_XIR_U8);
    case XR_NATIVE_TERM_NULLABLE_ARRAY_F64:
        return xir_os_nullable(types, type, &inner) && xir_os_array(types, inner, XR_XIR_F64);
    case XR_NATIVE_TERM_NULLABLE_ARRAY_STRING:
        return xir_os_nullable(types, type, &inner) && xir_os_array(types, inner, XR_XIR_STRING);
    case XR_NATIVE_TERM_NULLABLE_I64_PAIR:
        return xir_os_nullable(types, type, &inner) && xir_os_i64_pair(types, inner);
    default: return false;
    }
}
static inline bool xir_os_native_signature(uint32_t id, const XrXirTypes *types, const XrXirType *parameters,
    uint32_t count, XrXirType result, XrXirType error) {
    const XirOsContract *contract = xir_os_contract(id);
    const XrNativeCallableDeclaration *native = xr_native_callable_by_id(id);
    if (!contract || !native || native->owner || native->error_e_type || native->ctfe || !native->namespace_id ||
        strcmp(native->namespace_id, "os") || !native->source_path ||
        strcmp(native->source_path, "stdlib/defs/core.def") || !native->member) return false;
    const XrNativeMemberDeclaration *member = native->member;
    const bool no_heap = id == XR_NATIVE_CALLABLE_OS_GETPID;
    if (!member->name || strcmp(member->name, contract->name) ||
        !xir_os_signature_text(contract, member->signature) ||
        !member->result_text || strcmp(member->result_text, xir_os_term_text(contract->result)) ||
        member->is_public || member->is_method || member->is_static || member->lowered ||
        member->receiver != XR_NATIVE_RECEIVER_READ || member->operation != XR_NATIVE_OPERATION_NONE ||
        member->allocation != (no_heap ? XR_NATIVE_ALLOCATION_NO_HEAP : XR_NATIVE_ALLOCATION_UNKNOWN) ||
        !member->failures || strcmp(member->failures, no_heap ? "none" : "") ||
        member->ownership != XR_NATIVE_RESULT_OWNERSHIP_OWNED || member->result != contract->result ||
        member->parameter_count != contract->parameter_count || count != contract->parameter_count ||
        !!parameters != !!count || !!member->parameters != !!count || error != XR_XIR_NEVER) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrNativeParameter *parameter = member->parameters + i;
        const XirOsParameter *wanted = contract->parameters + i;
        if (!parameter->name || strcmp(parameter->name, wanted->name) || !parameter->type_text ||
            strcmp(parameter->type_text, xir_os_term_text(wanted->type)) || parameter->type != wanted->type ||
            parameter->optional || parameter->variadic || !xir_os_type(types, wanted->type, parameters[i])) return false;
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
