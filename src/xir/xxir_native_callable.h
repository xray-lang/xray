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
#include "xxir_types.h"
#include <string.h>
#include "xxir_nominal.h"
#include "xxir_buffer_storage_auth.h"
#include "xxir_crypto_auth.h"
#include "xxir_mem_native.h"
#include "xxir_task_aggregate_auth.h"
#include "xxir_sys_native.h"
#include "xxir_os_native.h"
#include "xxir_io_native.h"
#include "xxir_path_native.h"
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
static inline bool xir_net_owned_read(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_TCP_READ_OWNED || id == XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED ||
        id == XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED;
}
static inline bool xir_net_write(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_TCP_WRITE || id == XR_NATIVE_CALLABLE_NET_STREAM_WRITE;
}
static inline bool xir_net_udp_send(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_UDP_SEND;
}
static inline bool xir_net_read_into(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_READ_INTO || id == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE;
}
static inline bool xir_net_tls_context_create(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_TLS_CLIENT_CONTEXT || id == XR_NATIVE_CALLABLE_NET_TLS_SERVER_CONTEXT;
}
static inline bool xir_net_tls_context_handshake(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_TLS_CLIENT_HANDSHAKE_CONTEXT ||
        id == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT;
}
static const uint32_t xir_net_native_ids[] = {
    XR_NATIVE_CALLABLE_NET_RESOLVE_ALL, XR_NATIVE_CALLABLE_NET_CONNECT_FD,
    XR_NATIVE_CALLABLE_NET_CONN_LAST_CODE, XR_NATIVE_CALLABLE_NET_CONN_CLOSE,
    XR_NATIVE_CALLABLE_NET_LISTEN_FD, XR_NATIVE_CALLABLE_NET_LISTENER_PORT,
    XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE, XR_NATIVE_CALLABLE_NET_ACCEPT,
    XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE, XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE,
    XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED, XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE,
    XR_NATIVE_CALLABLE_NET_HAS_TLS, XR_NATIVE_CALLABLE_NET_TCP_READ_OWNED,
    XR_NATIVE_CALLABLE_NET_CONN_IS_TLS, XR_NATIVE_CALLABLE_NET_CONN_IO_CODE,
    XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE, XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED,
    XR_NATIVE_CALLABLE_NET_TCP_WRITE, XR_NATIVE_CALLABLE_NET_STREAM_WRITE,
    XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN, XR_NATIVE_CALLABLE_NET_READ_INTO,
    XR_NATIVE_CALLABLE_NET_CONN_FD, XR_NATIVE_CALLABLE_NET_LISTENER_FD,
    XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL, XR_NATIVE_CALLABLE_NET_CONN_ERRNO,
    XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO, XR_NATIVE_CALLABLE_NET_UDP_BIND,
    XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND, XR_NATIVE_CALLABLE_NET_UDP_SEND,
    XR_NATIVE_CALLABLE_NET_UDP_RECEIVE, XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST, XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT,
    XR_NATIVE_CALLABLE_NET_TLS_CLIENT_CONTEXT, XR_NATIVE_CALLABLE_NET_TLS_SERVER_CONTEXT,
    XR_NATIVE_CALLABLE_NET_TLS_CLIENT_HANDSHAKE_CONTEXT, XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT
};

static inline bool xir_net_native_id(uint32_t id) {
    for (size_t i = 0; i < sizeof(xir_net_native_ids) / sizeof(*xir_net_native_ids); ++i)
        if (xir_net_native_ids[i] == id) return true;
    return false;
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

static inline bool xir_net_native_suspends(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_NET_RESOLVE_ALL || id == XR_NATIVE_CALLABLE_NET_CONNECT_FD ||
        id == XR_NATIVE_CALLABLE_NET_ACCEPT || id == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE ||
        xir_net_tls_context_handshake(id) || xir_net_owned_read(id) || xir_net_write(id) ||
        xir_net_udp_send(id) || xir_net_read_into(id);
}

static inline XrXirType xir_native_value_type(XrNativeValue value) {
    return value == XR_NATIVE_VALUE_UNIT ? XR_XIR_UNIT : value == XR_NATIVE_VALUE_BOOL ? XR_XIR_BOOL :
        value == XR_NATIVE_VALUE_I64 ? XR_XIR_I64 : XR_XIR_F64;
}
static inline bool xir_native_entry_types(const XrNativeEntry *entry, const XrXirType *parameters,
    uint32_t count, XrXirType result, XrXirType error) {
    if (count != entry->parameter_count || (count && !parameters) || error != XR_XIR_NEVER ||
        result != xir_native_value_type(entry->result)) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (parameters[p] != xir_native_value_type(entry->parameters[p])) return false;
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
    if (entry) return xir_native_entry_types(entry, parameters, count, result, error);
    const XrNativeCallableDeclaration *canonical=xr_native_callable_by_id(id);
    if (xir_net_native_id(id)) {
        if (!canonical || canonical->owner || canonical->error_e_type || canonical->ctfe ||
            !canonical->namespace_id || strcmp(canonical->namespace_id,"net") ||
            !canonical->source_path || strcmp(canonical->source_path,"stdlib/defs/core.def") ||
            !canonical->member || canonical->member->is_public || canonical->member->is_method ||
            canonical->member->is_static || (count ? (!parameters || !canonical->member->parameters) :
                (parameters || canonical->member->parameters)) ||
            canonical->member->parameter_count != count || error != XR_XIR_NEVER ||
            canonical->member->ownership != XR_NATIVE_RESULT_OWNERSHIP_OWNED) return false;
        for (uint32_t p = 0; p < count; ++p) {
            const XrNativeParameter *term = &canonical->member->parameters[p];
            if (term->optional || term->variadic || term->escaping) return false;
            if (term->type == XR_NATIVE_TERM_STRING && parameters[p] == XR_XIR_STRING) continue;
            if (term->type == XR_NATIVE_TERM_I64 && parameters[p] == XR_XIR_I64) continue;
            if (term->type == XR_NATIVE_TERM_BOOL && parameters[p] == XR_XIR_BOOL) continue;
            if (term->type == XR_NATIVE_TERM_ARRAY_U8) {
                XrXirType array = parameters[p];
                if (xir_net_read_into(id) && p == 1) {
                    if (!xr_xir_type_is_cell(types, array)) return false;
                    array = xr_xir_cell_element(types, array);
                }
                if (xr_xir_type_is_array(types, array) && xr_xir_array_element(types, array) == XR_XIR_U8) continue;
            }
            if ((term->type == XR_NATIVE_TERM_NET_CONN || term->type == XR_NATIVE_TERM_NET_LISTENER) &&
                xir_net_wrapper(types, parameters[p], term->type == XR_NATIVE_TERM_NET_LISTENER, false)) continue;
            if (term->type == XR_NATIVE_TERM_TLS_CONTEXT_STORAGE &&
                xir_native_nominal_identity(types, parameters[p], XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE)) continue;
            if (term->type != XR_NATIVE_TERM_NET_CONN_STORAGE ||
                !xir_native_nominal_identity(types, parameters[p], XR_NATIVE_DECLARATION_NET_CONN_STORAGE)) return false;
        }
        if (id == XR_NATIVE_CALLABLE_NET_HAS_TLS)
            return !count && result == XR_XIR_BOOL && canonical->member->result == XR_NATIVE_TERM_BOOL &&
                !strcmp(canonical->member->name, "__hasTLS") && !strcmp(canonical->member->signature, "(): bool");
        if (id == XR_NATIVE_CALLABLE_NET_CONN_IS_TLS)
            return count == 1 && canonical->member->result == XR_NATIVE_TERM_BOOL && result == XR_XIR_BOOL;
        if (id == XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL)
            return count == 1 && canonical->member->result == XR_NATIVE_TERM_NULLABLE_STRING &&
                xr_xir_type_is_nullable(types, result) && xr_xir_nullable_element(types, result) == XR_XIR_STRING;
        if (id == XR_NATIVE_CALLABLE_NET_RESOLVE_ALL)
            return count == 1 && canonical->member->result == XR_NATIVE_TERM_ARRAY_STRING &&
                xr_xir_type_is_array(types,result) && xr_xir_array_element(types,result) == XR_XIR_STRING;
        if (id == XR_NATIVE_CALLABLE_NET_CONNECT_FD)
            return count == 3 && canonical->member->result == XR_NATIVE_TERM_NET_CONN_STORAGE &&
                xir_native_nominal_identity(types, result, XR_NATIVE_DECLARATION_NET_CONN_STORAGE);
        if (id == XR_NATIVE_CALLABLE_NET_LISTEN_FD)
            return count == 3 && canonical->member->result == XR_NATIVE_TERM_NULLABLE_NET_LISTENER_STORAGE &&
                xr_xir_type_is_nullable(types, result) &&
                xir_native_nominal_identity(types, xr_xir_nullable_element(types, result),
                    XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE);
        if (xir_net_tls_context_create(id))
            return count == 5 && canonical->member->result == XR_NATIVE_TERM_NULLABLE_TLS_CONTEXT_STORAGE &&
                xr_xir_type_is_nullable(types, result) &&
                xir_native_nominal_identity(types, xr_xir_nullable_element(types, result),
                    XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE);
        if (xir_net_tls_context_handshake(id))
            return canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
        if (id == XR_NATIVE_CALLABLE_NET_ACCEPT || id == XR_NATIVE_CALLABLE_NET_UDP_BIND ||
            id == XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND)
            return canonical->member->result == XR_NATIVE_TERM_NULLABLE_NET_CONN_STORAGE &&
                xr_xir_type_is_nullable(types, result) &&
                xir_native_nominal_identity(types, xr_xir_nullable_element(types, result),
                    XR_NATIVE_DECLARATION_NET_CONN_STORAGE);
        if (id == XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE || id == XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE ||
            id == XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN)
            return count == (id == XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE ? 3u : 2u) &&
                canonical->member->result == XR_NATIVE_TERM_BOOL && result == XR_XIR_BOOL;
        if (id == XR_NATIVE_CALLABLE_NET_CONN_CLOSE || id == XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE)
            return count == 1 && canonical->member->result == XR_NATIVE_TERM_UNIT && result == XR_XIR_UNIT;
        if (id == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE)
            return count == 4 && canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
        if (id == XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST)
            return count == 1 && canonical->member->result == XR_NATIVE_TERM_STRING && result == XR_XIR_STRING;
        if (id == XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT)
            return count == 1 && canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
        if (xir_net_read_into(id))
            return count == 3 && canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
        if (xir_net_write(id))
            return count == 2 && canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
        if (xir_net_udp_send(id))
            return count == 5 && canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
        if (xir_net_owned_read(id))
            return count == 3 && canonical->member->result == XR_NATIVE_TERM_NULLABLE_ARRAY_U8 &&
                xr_xir_type_is_nullable(types, result) &&
                xr_xir_array_element(types, xr_xir_nullable_element(types, result)) == XR_XIR_U8;
        return count == 1 && canonical->member->result == XR_NATIVE_TERM_I64 && result == XR_XIR_I64;
    }
    if(xir_path_native_id(id))return xir_path_native_signature(id,parameters,count,result,error);
    if(xir_sys_native_id(id))return xir_sys_native_signature(id,types,parameters,count,result,error);
    if(xir_io_native_id(id))return xir_io_native_signature(id,types,parameters,count,result,error);
    if(xir_os_native_id(id))return xir_os_native_signature(id,types,parameters,count,result,error);
    if(xir_task_aggregate_native(id))return xir_task_aggregate_signature(id,types,parameters,count,result,error);
    if (xir_mem_native_id(id)) return xir_mem_native_signature(id,types,parameters,count,result,error);
    if (id==XR_NATIVE_CALLABLE_CRYPTO_FILL_RANDOM || id==XR_NATIVE_CALLABLE_CRYPTO_TIMING_EQUAL) {
        bool fill=id==XR_NATIVE_CALLABLE_CRYPTO_FILL_RANDOM;uint32_t required=fill?1u:2u;
        if (!canonical || canonical->owner || canonical->error_e_type || canonical->ctfe ||
            !canonical->namespace_id || strcmp(canonical->namespace_id,"crypto") ||
            !canonical->source_path || strcmp(canonical->source_path,"stdlib/defs/core.def") ||
            !canonical->member || strcmp(canonical->member->name,fill?"__fillRandomBytes":"__timingSafeEqualBytes") ||
            strcmp(canonical->member->signature,fill?"(bytes: ref Array<u8>): ()":"(a: Array<u8>, b: Array<u8>): bool") ||
            canonical->member->is_method || canonical->member->is_static || canonical->member->is_public ||
            canonical->member->parameter_count!=required || !canonical->member->parameters ||
            canonical->member->allocation!=(fill?XR_NATIVE_ALLOCATION_UNKNOWN:XR_NATIVE_ALLOCATION_NO_HEAP) ||
            canonical->member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
            strcmp(canonical->member->failures,"none") ||
            canonical->member->result!=(fill?XR_NATIVE_TERM_UNIT:XR_NATIVE_TERM_BOOL) ||
            count!=required || !parameters || result!=(fill?XR_XIR_UNIT:XR_XIR_BOOL) || error!=XR_XIR_NEVER) return false;
        for(uint32_t p=0;p<count;++p) {
            XrXirType type=parameters[p];
            if(fill) { if(!xr_xir_type_is_cell(types,type))return false;type=xr_xir_cell_element(types,type); }
            if(!xr_xir_type_is_array(types,type) || xr_xir_array_element(types,type)!=XR_XIR_U8 ||
                canonical->member->parameters[p].type!=XR_NATIVE_TERM_ARRAY_U8 ||
                canonical->member->parameters[p].optional || canonical->member->parameters[p].variadic) return false;
        }
        return true;
    }
    if (id==XR_NATIVE_CALLABLE_UNICODE_HAS_PROPERTY) {
        return canonical && !canonical->owner && !canonical->error_e_type && canonical->ctfe &&
            canonical->namespace_id && !strcmp(canonical->namespace_id,"regex") &&
            canonical->member && !canonical->member->is_method && !canonical->member->is_static &&
            canonical->member->parameter_count==2 && canonical->member->parameters &&
            canonical->member->parameters[0].type==XR_NATIVE_TERM_I64 &&
            canonical->member->parameters[1].type==XR_NATIVE_TERM_I64 &&
            canonical->member->result==XR_NATIVE_TERM_BOOL &&
            canonical->member->allocation==XR_NATIVE_ALLOCATION_NO_HEAP &&
            count==2 && parameters && parameters[0]==XR_XIR_I64 && parameters[1]==XR_XIR_I64 &&
            result==XR_XIR_BOOL && error==XR_XIR_NEVER;
    }
    if (id==XR_NATIVE_CALLABLE_UNICODE_PROPERTY_ID) {
        return canonical && !canonical->owner && !canonical->error_e_type && canonical->ctfe &&
            canonical->namespace_id && !strcmp(canonical->namespace_id,"regex") &&
            canonical->member && !canonical->member->is_method && !canonical->member->is_static &&
            canonical->member->parameter_count==1 && canonical->member->parameters &&
            canonical->member->parameters[0].type==XR_NATIVE_TERM_STRING &&
            canonical->member->result==XR_NATIVE_TERM_I64 &&
            canonical->member->allocation==XR_NATIVE_ALLOCATION_NO_HEAP &&
            count==1 && parameters && parameters[0]==XR_XIR_STRING && result==XR_XIR_I64 && error==XR_XIR_NEVER;
    }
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
        id->promises==((xir_os_native_suspends(id->native_callable) ||
            xir_net_native_suspends(id->native_callable))?0:XR_XIR_FUNCTION_NO_SUSPEND);
}
static inline bool xir_unicode_native_id(uint32_t id) {
    return id == XR_NATIVE_CALLABLE_UNICODE_PROPERTY_ID || id == XR_NATIVE_CALLABLE_UNICODE_HAS_PROPERTY;
}

static inline bool xir_unicode_native_scope(const XrXirDeclarations *declarations, uint32_t owner) {
    static const char identity[] = "stdlib-module-v1:module=5:regex:path=14:regex/regex.xr";
    if (!declarations->modules || owner >= declarations->module_count) return false;
    const XrXirSourceModule *module = &declarations->modules[owner];
    return module->name && module->name_length == sizeof(identity) - 1 && !module->lexical_scope &&
        !memcmp(module->name, identity, sizeof(identity) - 1);
}

static inline XrXirStatus xir_native_callable_verify(const XrXirModule *module,uint32_t index) {
    if (!module || !module->declarations || !module->declarations->functions ||
        index>=module->function_count || !module->functions) return XR_XIR_BAD_STRUCTURE;
    const XrXirFunctionIdentity *id=&module->declarations->functions[index];
    if (!id->native_callable) return XR_XIR_OK;
    if (xir_net_native_id(id->native_callable)) {
        static const char net[]="stdlib-module-v1:module=3:net:path=10:net/net.xr";
        const XrXirDeclarations *declarations=module->declarations;
        if(!declarations->modules || id->module>=declarations->module_count)return XR_XIR_BAD_TYPE;
        const XrXirSourceModule *owner=declarations->modules+id->module;
        if(!owner->name || owner->name_length!=sizeof(net)-1 || owner->lexical_scope ||
            memcmp(owner->name,net,sizeof(net)-1))return XR_XIR_BAD_TYPE;
    }
    const XrNativeEntry *entry = xr_native_entry(id->native_callable);
    if (entry && !xir_native_entry_declared(module, index, entry)) return XR_XIR_BAD_TYPE;
    if (xir_unicode_native_id(id->native_callable) && !xir_unicode_native_scope(module->declarations, id->module))
        return XR_XIR_BAD_TYPE;
    const XrXirFunction *function=&module->functions[index];
    if(xir_path_native_id(id->native_callable)&&
        !xir_path_native_scope(module->declarations,index,module->function_count))return XR_XIR_BAD_TYPE;
    if(xir_io_native_id(id->native_callable)) {
        const XirIoNativeContract *contract=xir_io_native_contract(id->native_callable);uint32_t field=0;
        if(function->parameter_count!=contract->count || (contract->count && !function->parameters) ||
            !xir_io_native_module_scope(module->declarations,index,module->function_count))return XR_XIR_BAD_TYPE;
        for(uint32_t p=0;p<contract->paths;++p)
            if(!xir_io_native_scope(module->declarations,module->types,index,module->function_count,
                function->parameters[p],&field))return XR_XIR_BAD_TYPE;
    }
    if(id->native_callable==XR_NATIVE_CALLABLE_SYS_DYLIB_OPEN) {
        uint32_t field=0;
        if(function->parameter_count!=1||!function->parameters||!xir_sys_dylib_path_scope(module->declarations,
            module->types,index,module->function_count,function->parameters[0],&field))return XR_XIR_BAD_TYPE;
    }
    if(xir_sys_native_id(id->native_callable) &&
        !xir_sys_native_scope(module->declarations,index,module->function_count))return XR_XIR_BAD_TYPE;
    if(xir_os_native_id(id->native_callable) &&
        !xir_os_native_scope(module->declarations,index,module->function_count))return XR_XIR_BAD_TYPE;
    if (xir_mem_native_id(id->native_callable) && !xir_buffer_storage_scope(module->declarations,index))
        return XR_XIR_BAD_TYPE;
    if (id->native_callable==XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN &&
        (function->parameter_count!=3 || !function->parameters ||
            !xir_mem_buffer_ref_scope(module,index,function->parameters[2]))) return XR_XIR_BAD_TYPE;
    if ((id->native_callable==XR_NATIVE_CALLABLE_CRYPTO_FILL_RANDOM || id->native_callable==XR_NATIVE_CALLABLE_CRYPTO_TIMING_EQUAL) &&
        !xir_crypto_scope(module->declarations,index)) return XR_XIR_BAD_TYPE;
    if (!xir_native_callable_identity(id) ||
        (module->generics && (module->generics[index].parameter_count || module->generics[index].argument_count)) || function->blocks ||
        function->block_count || function->instructions || function->instruction_count ||
        function->operands || function->operand_count || function->consume_parameter_count ||
        function->consume_parameters || index==module->declarations->entry_function)
        return XR_XIR_BAD_STRUCTURE;
    const XrNativeCallableDeclaration *native=entry ? NULL : xr_native_callable_by_id(id->native_callable);
    if(!entry && (!native || !native->member || (native->member->parameter_count && !native->member->parameters)))
        return XR_XIR_BAD_TYPE;
    if ((id->native_callable == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE ||
            xir_net_tls_context_create(id->native_callable) || xir_net_tls_context_handshake(id->native_callable) ||
            xir_net_owned_read(id->native_callable) || xir_net_write(id->native_callable) ||
            xir_net_udp_send(id->native_callable) ||
            xir_net_read_into(id->native_callable) || id->native_callable == XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_HAS_TLS ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_CONN_IO_CODE ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_CONN_FD ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_LISTENER_FD ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_CONN_ERRNO ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_UDP_BIND ||
            id->native_callable == XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND) &&
        (!function->name || function->name_length != strlen(native->member->name) ||
            memcmp(function->name, native->member->name, function->name_length))) return XR_XIR_BAD_TYPE;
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
