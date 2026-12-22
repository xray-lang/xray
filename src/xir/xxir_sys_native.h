/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_sys_native.h - Governed OS-thread signatures and module authority
 *
 * KEY CONCEPT:
 *   The private syscall belongs to the actual standard sys module, not to a
 *   same-named function or to the task scheduler.
 */
#ifndef XXIR_SYS_NATIVE_H
#define XXIR_SYS_NATIVE_H
#include "xxir_declarations.h"
#include "xxir_types.h"
#include "../shared/xnative_declaration.h"
#include "xxir_sys_dylib_native.h"
#include <string.h>

static inline bool xir_sys_thread_token_id(uint32_t id) {
    return id==XR_NATIVE_CALLABLE_SYS_THREAD_LOCAL_ID || id==XR_NATIVE_CALLABLE_SYS_THREAD_LOCAL_ALIVE;
}
static inline bool xir_sys_direct_native_id(uint32_t id) {
    return id==XR_NATIVE_CALLABLE_SYS_ON_SIGNAL || id==XR_NATIVE_CALLABLE_SYS_SWAP_HELD_LOCK ||
        xir_sys_thread_token_id(id) || xir_sys_dylib_id(id);
}
static inline bool xir_sys_native_id(uint32_t id) {
    return id==XR_NATIVE_CALLABLE_SYS_THREAD_PAUSE || id==XR_NATIVE_CALLABLE_SYS_PIN_TO_CPU ||
        xir_sys_direct_native_id(id);
}
static const uint32_t xir_sys_native_ids[]={XR_NATIVE_CALLABLE_SYS_THREAD_PAUSE,
    XR_NATIVE_CALLABLE_SYS_PIN_TO_CPU,XR_NATIVE_CALLABLE_SYS_ON_SIGNAL,
    XR_NATIVE_CALLABLE_SYS_THREAD_LOCAL_ID,XR_NATIVE_CALLABLE_SYS_THREAD_LOCAL_ALIVE,
    XR_NATIVE_CALLABLE_SYS_SWAP_HELD_LOCK,
    XR_NATIVE_CALLABLE_SYS_DYLIB_OPEN,XR_NATIVE_CALLABLE_SYS_DYLIB_SYMBOL,XR_NATIVE_CALLABLE_SYS_DYLIB_CLOSE,
    XR_NATIVE_CALLABLE_SYS_DYLIB_LAST_ERROR};
/* The declared text of a leaf that is not a dynamic-library operation, and the
 * name of its one i64 parameter where it has one. */
typedef struct XirSysContract {
    const char *name, *signature, *parameter, *result_text;
    XrNativeTypeTerm term;
    XrXirType result;
} XirSysContract;
static inline XirSysContract xir_sys_contract(uint32_t id) {
    switch(id) {
    case XR_NATIVE_CALLABLE_SYS_THREAD_PAUSE:return (XirSysContract){"__threadPause",
        "(microseconds: i64): ()","microseconds","()",XR_NATIVE_TERM_UNIT,XR_XIR_UNIT};
    case XR_NATIVE_CALLABLE_SYS_PIN_TO_CPU:return (XirSysContract){"__pinToCpu",
        "(cpu: i64): bool","cpu","bool",XR_NATIVE_TERM_BOOL,XR_XIR_BOOL};
    case XR_NATIVE_CALLABLE_SYS_ON_SIGNAL:return (XirSysContract){"__onSignal",
        "(signal: i64, handler: escaping fn(): ()): bool",NULL,"bool",XR_NATIVE_TERM_BOOL,XR_XIR_BOOL};
    case XR_NATIVE_CALLABLE_SYS_THREAD_LOCAL_ID:return (XirSysContract){"__threadLocalId",
        "(): i64",NULL,"i64",XR_NATIVE_TERM_I64,XR_XIR_I64};
    case XR_NATIVE_CALLABLE_SYS_THREAD_LOCAL_ALIVE:return (XirSysContract){"__threadLocalAlive",
        "(id: i64): bool","id","bool",XR_NATIVE_TERM_BOOL,XR_XIR_BOOL};
    case XR_NATIVE_CALLABLE_SYS_SWAP_HELD_LOCK:return (XirSysContract){"__swapHeldLock",
        "(lock: i64): i64","lock","i64",XR_NATIVE_TERM_I64,XR_XIR_I64};
    default:return (XirSysContract){0};
    }
}
static inline bool xir_sys_native_signature(uint32_t id,const XrXirTypes *types,const XrXirType *parameters,
    uint32_t count,XrXirType result,XrXirType error) {
    if(xir_sys_dylib_id(id))return xir_sys_dylib_signature(id,types,parameters,count,result,error);
    const XrNativeCallableDeclaration *native=xr_native_callable_by_id(id);
    const XirSysContract contract=xir_sys_contract(id);
    if(!contract.name || !native || native->owner || native->error_e_type || native->ctfe || !native->namespace_id ||
        strcmp(native->namespace_id,"sys") || !native->source_path ||
        strcmp(native->source_path,"stdlib/defs/core.def") || !native->member) return false;
    const XrNativeMemberDeclaration *member=native->member;
    if(!member->name || strcmp(member->name,contract.name) || !member->signature ||
        strcmp(member->signature,contract.signature) || !member->result_text ||
        strcmp(member->result_text,contract.result_text) || member->result!=contract.term ||
        result!=contract.result || member->is_public || member->is_method ||
        member->is_static || member->lowered ||
        member->receiver!=XR_NATIVE_RECEIVER_READ || member->operation!=XR_NATIVE_OPERATION_NONE ||
        member->allocation!=XR_NATIVE_ALLOCATION_UNKNOWN || !member->failures || *member->failures ||
        member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED || error!=XR_XIR_NEVER) return false;
    if(id==XR_NATIVE_CALLABLE_SYS_ON_SIGNAL) {
        if(!member->parameters || member->parameter_count!=2 || count!=2 || !parameters ||
            parameters[0]!=XR_XIR_I64) return false;
        const XrNativeParameter *a=member->parameters,*b=a+1;
        if(!a->name || strcmp(a->name,"signal") || !a->type_text || strcmp(a->type_text,"i64") ||
            a->type!=XR_NATIVE_TERM_I64 || a->optional || a->variadic ||
            !b->name || strcmp(b->name,"handler") || !b->type_text || strcmp(b->type_text,"escaping fn(): ()") ||
            b->type!=XR_NATIVE_TERM_UNIT_CALLBACK || b->optional || b->variadic) return false;
        const XrXirTypeNode *handler=xr_xir_type_node(types,parameters[1]);
        return handler && handler->kind==XR_XIR_TYPE_CALLABLE && !handler->parameter_span && !handler->parameter_count && !handler->parameters &&
            handler->result==XR_XIR_UNIT && handler->element==XR_XIR_NEVER &&
            handler->flags==XR_XIR_CALLABLE_ROOT_UNRESOLVED;
    }
    if(!contract.parameter)return !member->parameters && !member->parameter_count && !parameters && !count;
    const XrNativeParameter *parameter=member->parameters;
    return parameter && member->parameter_count==1 && count==1 && parameters && parameters[0]==XR_XIR_I64 &&
        parameter->name && !strcmp(parameter->name,contract.parameter) &&
        parameter->type_text && !strcmp(parameter->type_text,"i64") &&
        parameter->type==XR_NATIVE_TERM_I64 && !parameter->optional && !parameter->variadic;
}
static inline bool xir_sys_native_scope(const XrXirDeclarations *declarations,
    uint32_t function,uint32_t count) {
    static const char identity[]="stdlib-module-v1:module=3:sys:path=10:sys/sys.xr";
    if(!declarations || !declarations->functions || !declarations->modules || function>=count) return false;
    uint32_t owner=declarations->functions[function].module;
    if(owner>=declarations->module_count) return false;
    const XrXirSourceModule *module=declarations->modules+owner;
    return module->name && module->name_length==sizeof(identity)-1 && !module->lexical_scope &&
        !memcmp(module->name,identity,sizeof(identity)-1);
}
#endif // XXIR_SYS_NATIVE_H
