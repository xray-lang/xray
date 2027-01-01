/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_native_callable.h - Canonical bodies with ordinary throwing signatures
 */
#ifndef XXIR_NATIVE_CALLABLE_H
#define XXIR_NATIVE_CALLABLE_H
#include "../types/xty_pool.h"
#include <string.h>
#include "../types/xty_nominal.h"
#include "../types/xty_json_domain.h"
#include "xxir_buffer_storage_auth.h"
#include "xxir_mem_native.h"
#include "xxir_task_aggregate_auth.h"
#include "../shared/xnative_declaration.h"
#include "../shared/xnative_registry.h"

static inline bool xir_native_nominal_identity(const XrXirTypes *types,XrXirType type,uint32_t id) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if (!node || node->kind!=XR_XIR_TYPE_NOMINAL || node->nominal.argument_count ||
        !types->nominals || node->nominal.declaration>=types->nominals->count) return false;
    const XrXirNominalTable *table=types->nominals;
    const XrXirNominalNativeRecord *native=table->declarations ?
        &table->declarations[node->nominal.declaration].native :
        table->identities ? &table->identities[node->nominal.declaration].native : NULL;
    const XrNativeTypeDeclaration *canonical=xr_native_declaration_by_id(id);
    return native && canonical && native->native_id==id &&
        !memcmp(native->source_fingerprint,canonical->source_fingerprint.bytes,32);
}

static inline bool xir_native_suspends(uint32_t id) {
    const XrNativeEntry *entry = xr_native_entry(id);
    return entry && (entry->flags & XR_NATIVE_ENTRY_SUSPENDS);
}

/* The declaration behind a callee, or NULL when it is not one of the registry. */
static inline const XrNativeEntry *xir_native_callee(const XrXirModule *module, int64_t function) {
    return function >= 0 && (uint64_t)function < module->function_count && module->declarations &&
        module->declarations->functions ? xr_native_entry(module->declarations->functions[function].native_callable) : NULL;
}
/* A mutable view exists only for the callback of a scope that the compiler checks. */
static inline bool xir_native_opens_window(const XrNativeEntry *entry) {
    return entry && entry->result == XR_NATIVE_VALUE_MUT_BYTE_VIEW;
}
static inline bool xir_native_makes_storage(const XrNativeEntry *entry) {
    return entry && xr_native_value_storage(entry->result) == XR_NATIVE_DECLARATION_BUFFER_STORAGE;
}

static inline bool xir_native_bytes_are(const XrXirTypes *types, XrXirType type, uint32_t kind) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == kind && node->element == XR_XIR_U8 && !node->parameter_span;
}
/* A pointer into bytes shares the numbering of the native classes. */
static inline bool xir_native_storage_is(const XrXirTypes *types, uint32_t storage, XrXirType type) {
    if (storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE) return type == XR_XIR_BUFFER_STORAGE;
    if (storage == XR_NATIVE_DECLARATION_BUFFER_PTR) return xir_native_bytes_are(types, type, XR_XIR_TYPE_PTR);
    if (storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR) return xir_native_bytes_are(types, type, XR_XIR_TYPE_MUT_PTR);
    return xir_native_nominal_identity(types, type, storage);
}
static inline bool xir_native_handler_is(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_CALLABLE && !node->parameter_count && node->result == XR_XIR_UNIT &&
        node->element == XR_XIR_NEVER && node->flags == XR_XIR_CALLABLE_NO_SUSPEND;
}
static inline bool xir_native_value_is(const XrXirTypes *types, XrNativeValue value, XrXirType type) {
    const uint32_t storage = xr_native_value_storage(value);
    if (storage) return xir_native_storage_is(types, storage, type);
    if (value == XR_NATIVE_VALUE_HANDLER) return xir_native_handler_is(types, type);
    if (value == XR_NATIVE_VALUE_BYTE_VIEW) return xir_native_bytes_are(types, type, XR_XIR_TYPE_SLICE);
    if (value == XR_NATIVE_VALUE_MUT_BYTE_VIEW) return xir_native_bytes_are(types, type, XR_XIR_TYPE_MUT_SLICE);
    if (value == XR_NATIVE_VALUE_BUFFER_REF) return xir_mem_buffer_ref(types, type);
    if (value == XR_NATIVE_VALUE_JSON) return type == XR_XIR_JSON_VALUE;
    if (value == XR_NATIVE_VALUE_JSON_ARRAY) return xr_xir_json_array_type(types, type);
    if (value == XR_NATIVE_VALUE_JSON_OBJECT) return xr_xir_json_object_type(types, type);
    if (value > XR_NATIVE_VALUE_STRING)
        return xr_xir_type_is_array(types, type) && xr_xir_array_element(types, type) ==
            (value == XR_NATIVE_VALUE_BYTES ? XR_XIR_U8 : value == XR_NATIVE_VALUE_STRINGS ? XR_XIR_STRING :
                value == XR_NATIVE_VALUE_INTS ? XR_XIR_I64 : XR_XIR_F64);
    return type == (value == XR_NATIVE_VALUE_UNIT ? XR_XIR_UNIT : value == XR_NATIVE_VALUE_BOOL ? XR_XIR_BOOL :
        value == XR_NATIVE_VALUE_I64 ? XR_XIR_I64 : value == XR_NATIVE_VALUE_F64 ? XR_XIR_F64 : XR_XIR_STRING);
}
static inline bool xir_native_entry_types(const XrNativeEntry *entry, const XrXirTypes *types,
    const XrXirType *parameters, uint32_t count, XrXirType result, XrXirType error) {
    if (count != entry->parameter_count || (count && !parameters) || error != XR_XIR_NEVER ||
        entry->nullable != xr_xir_type_is_nullable(types, result) ||
        !xir_native_value_is(types, entry->result,
            entry->nullable ? xr_xir_nullable_element(types, result) : result)) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (!xir_native_value_is(types, entry->parameters[p], parameters[p])) return false;
    return true;
}
/* Only the module and the function that carry the declaration own its number. */
static inline bool xir_native_entry_declared(const XrXirModule *module, uint32_t index, const XrNativeEntry *entry) {
    const XrXirDeclarations *declarations = module->declarations;
    uint32_t owner = declarations->functions[index].module;
    if (!declarations->modules || owner >= declarations->module_count) return false;
    const XrXirSourceModule *source = &declarations->modules[owner];
    const XrXirFunction *function = &module->functions[index];
    return source->name && !source->lexical_scope && source->name_length == strlen(entry->module) &&
        !memcmp(source->name, entry->module, source->name_length) &&
        function->name && function->name_length == strlen(entry->name) &&
        !memcmp(function->name, entry->name, function->name_length);
}
/* The operations of a built-in type that a call reaches as a function without a
 * body. Every other callee without one is an entry of the registry or C code of
 * the project. */
static inline bool xir_native_member_callable(uint32_t id) {
    return id==XR_NATIVE_OPERATION_STRING_FROM_UTF8 || id==XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY ||
        xir_task_aggregate_native(id);
}
static inline bool xir_native_callable_types(uint32_t id,const XrXirTypes *types,
    const XrXirType *parameters,uint32_t count,XrXirType result,XrXirType error) {
    const XrNativeEntry *entry = xr_native_entry(id);
    if (entry) return xir_native_entry_types(entry, types, parameters, count, result, error);
    if(xir_task_aggregate_native(id))return xir_task_aggregate_signature(id,types,parameters,count,result,error);
    return xir_native_member_callable(id) && count==1 && parameters &&
        xir_native_bytes_are(types,parameters[0],XR_XIR_TYPE_SLICE) && result==XR_XIR_STRING &&
        (id==XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY ? error==XR_XIR_NEVER :
            xir_native_nominal_identity(types,error,XR_NATIVE_DECLARATION_UTF8_ERROR));
}
/* A builtin entry stands for an instruction, so exporting it exposes no runtime entry. */
static inline bool xir_native_callable_identity(const XrXirFunctionIdentity *id) {
    const XrNativeEntry *entry = id ? xr_native_entry(id->native_callable) : NULL;
    return id && id->native_callable && !id->nominal_owner && !id->member_access &&
        (!id->exported || (entry && (entry->flags & XR_NATIVE_ENTRY_BUILTIN))) &&
        !id->method_kind && !id->test_role && !id->test_timeout_milliseconds && !id->test_panic_code &&
        id->promises==(xir_native_suspends(id->native_callable)?0:XR_XIR_FUNCTION_NO_SUSPEND);
}
static inline XrXirStatus xir_native_callable_verify(const XrXirModule *module,uint32_t index) {
    if (!module || !module->declarations || !module->declarations->functions ||
        index>=module->function_count || !module->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *id=&module->declarations->functions[index];
    if (!id->native_callable) return XR_XIR_OK;
    const XrNativeEntry *entry = xr_native_entry(id->native_callable);
    if (entry && !xir_native_entry_declared(module, index, entry)) return XR_XIR_BAD_TYPE;
    const XrXirFunction *function=&module->functions[index];
    for (uint32_t p = 0; entry && p < entry->parameter_count; ++p)
        if (entry->parameters[p] == XR_NATIVE_VALUE_BUFFER_REF && (p >= function->parameter_count || !function->parameters ||
            !xir_mem_buffer_ref_scope(module, index, function->parameters[p]))) return XR_XIR_BAD_TYPE;
    if (!xir_native_callable_identity(id) ||
        (module->generics && (module->generics[index].parameter_count || module->generics[index].argument_count)) || function->blocks ||
        function->block_count || function->instructions || function->instruction_count ||
        function->operands || function->operand_count || function->consume_parameter_count ||
        function->consume_parameters || index==module->declarations->entry_function)
        return XR_XIR_BAD_STRUCTURE;
    if(!entry && !xir_native_member_callable(id->native_callable)) return XR_XIR_BAD_TYPE;
    uint32_t escaping_count=0;
    for(uint32_t p=0;entry && p<entry->parameter_count;++p) {
        if(entry->parameters[p]!=XR_NATIVE_VALUE_HANDLER)continue;
        if(!function->escaping_parameters || escaping_count>=function->escaping_parameter_count ||
            function->escaping_parameters[escaping_count]!=p)return XR_XIR_BAD_TYPE;
        ++escaping_count;
    }
    if(function->escaping_parameter_count!=escaping_count || (!escaping_count && function->escaping_parameters))
        return XR_XIR_BAD_TYPE;
    for (uint32_t m=0;m<module->declarations->module_count;++m)
        if (module->declarations->modules[m].initializer==index) return XR_XIR_BAD_STRUCTURE;
    return xir_native_callable_types(id->native_callable,module->types,function->parameters,
        function->parameter_count,function->result,function->error_type) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
/* A foreign function of the project itself: the C code of its native package is the body. */
static inline bool xir_package_callable(const XrXirModule *module, uint32_t index) {
    return module->declarations && module->declarations->functions &&
        (module->declarations->functions[index].promises & XR_XIR_FUNCTION_PACKAGE_C);
}
static inline XrXirStatus xir_package_callable_verify(const XrXirModule *module, uint32_t index) {
    const XrXirFunction *function = &module->functions[index];
    return function->block_count || function->blocks || function->instruction_count ||
        function->instructions || function->operand_count || function->operands ||
        function->error_type != XR_XIR_NEVER || function->consume_parameter_count ||
        function->escaping_parameter_count || function->parameter_count != 1 ||
        !function->parameters || function->parameters[0] != XR_XIR_I64 || function->result != XR_XIR_I64 ?
        XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
}
/* Every function that is only declared. Its code is elsewhere, so a check that
 * walks the bodies of a module verifies the declaration and passes over it. */
static inline bool xir_bodyless_callable(const XrXirModule *module, uint32_t index) {
    return xir_package_callable(module, index) || (module->declarations && module->declarations->functions &&
        module->declarations->functions[index].native_callable);
}
static inline XrXirStatus xir_bodyless_callable_verify(const XrXirModule *module, uint32_t index) {
    return xir_package_callable(module, index) ? xir_package_callable_verify(module, index) :
        xir_native_callable_verify(module, index);
}
/* The strictly decoding prelude member is the only bodyless direct
 * throwing definition admitted by the target execution backends. */
static inline bool xir_strict_utf8_callable(const XrXirModule *module, uint32_t index) {
    if (!module || !module->declarations || !module->declarations->functions ||
        index >= module->function_count) return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[index];
    return identity->native_callable == XR_NATIVE_OPERATION_STRING_FROM_UTF8 &&
        !identity->capture_owner && !identity->capture_count &&
        xir_native_callable_verify(module, index) == XR_XIR_OK;
}
static inline bool xir_lossy_utf8_callable(const XrXirModule *module, uint32_t index) {
    if (!module || !module->declarations || !module->declarations->functions ||
        index >= module->function_count) return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[index];
    return identity->native_callable == XR_NATIVE_OPERATION_STRING_FROM_UTF8_LOSSY &&
        !identity->capture_owner && !identity->capture_count &&
        xir_native_callable_verify(module, index) == XR_XIR_OK;
}
#endif
