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
#include "xxir_buffer_storage_auth.h"
#include "xxir_mem_native.h"
#include "xxir_task_aggregate_auth.h"
#include "xxir_sys_native.h"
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
/* Internal network leaves receive the canonical source wrapper with its
 * sole immutable private native storage field. */
static inline bool xir_net_wrapper(const XrXirTypes *types, XrXirType type, bool listener, bool require_sendable) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    uint32_t storage = listener ? XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE : XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
    const char *canonical_name = listener ? "NetListener" : "NetConn";
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.argument_count ||
        node->nominal.field_count != 1 || !node->nominal.fields || !types->nominals ||
        node->nominal.declaration >= types->nominals->count ||
        !xir_native_nominal_identity(types, node->nominal.fields[0], storage))
        return false;
    const XrXirNominalTable *table = types->nominals;
    uint32_t ordinal = node->nominal.declaration;
    const XrXirNominalDeclaration *full = table->declarations ? &table->declarations[ordinal] : NULL;
    const XrXirNominalIdentity *id = table->identities ? &table->identities[ordinal] : NULL;
    if (!full && !id) return false;
    static const char module[] = "stdlib-module-v1:module=3:net:path=10:net/net.xr";
    XrXirLiteral owner = full ? full->module : id->module;
    XrXirLiteral name = full ? full->name : id->name;
    uint32_t class_flags = full ? full->flags : id->flags;
    if ((full ? full->kind : id->kind) != XR_XIR_NOMINAL_CLASS ||
        (class_flags != (XR_XIR_NOMINAL_FINAL | XR_XIR_NOMINAL_SENDABLE) &&
            (require_sendable || class_flags != XR_XIR_NOMINAL_FINAL)) ||
        !(full ? full->exported : id->exported) || (full ? full->parent : id->parent) ||
        (full ? full->field_count : id->field_count) != 1 ||
        (full ? full->native.native_id : id->native.native_id) ||
        owner.length != sizeof(module) - 1 || !owner.bytes || memcmp(owner.bytes, module, owner.length) ||
        name.length != strlen(canonical_name) || !name.bytes || memcmp(name.bytes, canonical_name, name.length) ||
        (full ? !full->fields : !id->fields)) return false;
    XrXirLiteral field = full ? full->fields[0].name : id->fields[0].name;
    uint32_t flags = full ? full->fields[0].flags : id->fields[0].flags;
    return flags == XR_XIR_FIELD_PRIVATE &&
        field.length == 8 && field.bytes && !memcmp(field.bytes, "_storage", field.length);
}

static inline bool xir_native_suspends(uint32_t id) {
    const XrNativeEntry *entry = xr_native_entry(id);
    return entry && (entry->flags & XR_NATIVE_ENTRY_SUSPENDS);
}

static inline bool xir_native_value_is(const XrXirTypes *types, XrNativeValue value, XrXirType type) {
    const uint32_t storage = xr_native_value_storage(value);
    if (storage) return xir_native_nominal_identity(types, type, storage);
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
static inline bool xir_native_callable_types(uint32_t id,const XrXirTypes *types,
    const XrXirType *parameters,uint32_t count,XrXirType result,XrXirType error) {
    const XrNativeEntry *entry = xr_native_entry(id);
    if (entry) return xir_native_entry_types(entry, types, parameters, count, result, error);
    const XrNativeCallableDeclaration *canonical=xr_native_callable_by_id(id);
    if(xir_sys_native_id(id))return xir_sys_native_signature(id,types,parameters,count,result,error);
    if(xir_task_aggregate_native(id))return xir_task_aggregate_signature(id,types,parameters,count,result,error);
    if (xir_mem_native_id(id)) return xir_mem_native_signature(id,types,parameters,count,result,error);
    if (id==XR_NATIVE_CALLABLE_STRING_FROM_UTF8_LOSSY) {
        const XrXirTypeNode *bytes=count==1 && parameters ? xr_xir_type_node(types,parameters[0]) : NULL;
        return canonical && canonical->owner && canonical->owner->id==XR_NATIVE_DECLARATION_STRING &&
            !canonical->error_e_type && !canonical->ctfe && canonical->member &&
            canonical->member->name && !strcmp(canonical->member->name,"fromUtf8Lossy") &&
            canonical->member->operation==XR_NATIVE_OPERATION_NONE &&
            canonical->member->is_static && canonical->member->is_method &&
            canonical->member->parameter_count==1 && canonical->member->parameters &&
            canonical->member->parameters[0].type==XR_NATIVE_TERM_SLICE_U8 &&
            canonical->member->result==XR_NATIVE_TERM_STRING &&
            canonical->member->ownership==XR_NATIVE_RESULT_OWNERSHIP_OWNED &&
            bytes && bytes->kind==XR_XIR_TYPE_SLICE && bytes->element==XR_XIR_U8 &&
            count==1 && parameters && result==XR_XIR_STRING && error==XR_XIR_NEVER;
    }
    const XrXirTypeNode *slice=count==1 && parameters ? xr_xir_type_node(types,parameters[0]) : NULL;
    return canonical && canonical->owner && canonical->error_e_type && canonical->owner->id==XR_NATIVE_DECLARATION_STRING &&
        canonical->member->operation==XR_NATIVE_OPERATION_STRING_FROM_UTF8 &&
        canonical->member->is_static && canonical->member->is_method &&
        canonical->member->parameter_count==1 && canonical->member->parameters[0].type==XR_NATIVE_TERM_SLICE_U8 &&
        canonical->member->result==XR_NATIVE_TERM_STRING &&
        canonical->member->ownership==XR_NATIVE_RESULT_OWNERSHIP_OWNED &&
        slice && slice->kind==XR_XIR_TYPE_SLICE && slice->element==XR_XIR_U8 &&
        result==XR_XIR_STRING && xir_native_nominal_identity(types,error,canonical->error_e_type->id);
}
static inline XrXirType xir_native_callable_error(const XrXirTypes *types,uint32_t id) {
    const XrNativeCallableDeclaration *native=xr_native_callable_by_id(id);
    if (!native || !native->error_e_type || !types) return XR_XIR_NEVER;
    for (uint32_t i=0;i<types->count;++i) {
        XrXirType type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i);
        if (xir_native_nominal_identity(types,type,native->error_e_type->id)) return type;
    }
    return XR_XIR_NEVER;
}
static inline bool xir_native_callable_identity(const XrXirFunctionIdentity *id) {
    return id && id->native_callable && !id->exported && !id->nominal_owner && !id->member_access &&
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
    if(id->native_callable==XR_NATIVE_CALLABLE_SYS_DYLIB_OPEN) {
        uint32_t field=0;
        if(function->parameter_count!=1||!function->parameters||!xir_sys_dylib_path_scope(module->declarations,
            module->types,index,module->function_count,function->parameters[0],&field))return XR_XIR_BAD_TYPE;
    }
    if(xir_sys_native_id(id->native_callable) &&
        !xir_sys_native_scope(module->declarations,index,module->function_count))return XR_XIR_BAD_TYPE;
    if (xir_mem_native_id(id->native_callable) && !xir_buffer_storage_scope(module->declarations,index))
        return XR_XIR_BAD_TYPE;
    if (id->native_callable==XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN &&
        (function->parameter_count!=3 || !function->parameters ||
            !xir_mem_buffer_ref_scope(module,index,function->parameters[2]))) return XR_XIR_BAD_TYPE;
    if (!xir_native_callable_identity(id) ||
        (module->generics && (module->generics[index].parameter_count || module->generics[index].argument_count)) || function->blocks ||
        function->block_count || function->instructions || function->instruction_count ||
        function->operands || function->operand_count || function->consume_parameter_count ||
        function->consume_parameters || index==module->declarations->entry_function)
        return XR_XIR_BAD_STRUCTURE;
    const XrNativeCallableDeclaration *native=entry ? NULL : xr_native_callable_by_id(id->native_callable);
    if(!entry && (!native || !native->member || (native->member->parameter_count && !native->member->parameters)))
        return XR_XIR_BAD_TYPE;
    uint32_t escaping_count=0;
    for(uint32_t p=0;native && p<native->member->parameter_count;++p) {
        if(!native->member->parameters[p].escaping)continue;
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
/* The strictly decoding prelude member is the only bodyless direct
 * throwing definition admitted by the target execution backends. */
static inline bool xir_strict_utf8_callable(const XrXirModule *module, uint32_t index) {
    if (!module || !module->declarations || !module->declarations->functions ||
        index >= module->function_count) return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[index];
    return identity->native_callable == XR_NATIVE_CALLABLE_STRING_FROM_UTF8 &&
        !identity->capture_owner && !identity->capture_count &&
        xir_native_callable_verify(module, index) == XR_XIR_OK;
}
static inline bool xir_lossy_utf8_callable(const XrXirModule *module, uint32_t index) {
    if (!module || !module->declarations || !module->declarations->functions ||
        index >= module->function_count) return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[index];
    return identity->native_callable == XR_NATIVE_CALLABLE_STRING_FROM_UTF8_LOSSY &&
        !identity->capture_owner && !identity->capture_count &&
        xir_native_callable_verify(module, index) == XR_XIR_OK;
}
#endif
