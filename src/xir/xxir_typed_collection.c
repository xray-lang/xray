/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_collection.c - One exact type and duplicate-key check before emission
 */
#include "xxir_typed_collection.h"
#include "../types/xty_pool.h"
#include "../types/xty_nominal.h"
#include "xxir_implementation.h"
#include "../types/xty_declarations.h"
#include "xxir_key.h"
#include "xxir_constant_key.h"
#include "../types/xcompile_memory.h"
#include "../base/xhash.h"
#include "../shared/xr_utf8_core.h"
#include <string.h>
static XrXirStatus collection_poll(XrCompileRequestControl *control) {
    return control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
}
XR_FUNC void xr_xir_typed_array_interface_free(XrXirTypedArrayInterface *result) {
    if(!result)return;
    xr_compile_resources_free(result->implementations);
    *result=(XrXirTypedArrayInterface){0};
}
/* Verified implementations are unique per nominal and interface application.
 * Count declarations, not occurrences: repeated values cannot compensate for
 * a missing witness, and a third class may disambiguate the first pair. */
XR_FUNC XrXirStatus xr_xir_typed_array_shared_interface(const XrXirCompileContext *compile,const XrXirTypes *types,
    const struct XrXirImplementationTable *implementations,const XrXirTypedCollectionInput *input,
    XrCompileRequestControl *control,XrXirTypedArrayInterface *output) {
    if(!xir_compile_context_valid(compile) || !types || (types->count && !types->nodes) ||
        !input || input->kind!=XR_XIR_TYPED_COLLECTION_ARRAY || input->has_expected ||
        input->count<2 || !input->entries || !implementations || !output)return XR_XIR_BAD_STRUCTURE;
    if(input->count>65536 || input->count>compile->limits.parameters)return XR_XIR_BUDGET;
    XrXirStatus status=collection_poll(control);
    if(status!=XR_XIR_OK)return status;
    XrXirTypedArrayInterface result={0};
    if(!implementations->count){*output=result;return XR_XIR_OK;}
    if(!implementations->records || !types->nominals || !types->nominals->count ||
        !types->interfaces || !types->interfaces->count || !types->interfaces->declarations)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t distinct=0,shared=0;
    uint32_t *seen=xir_compile_calloc(compile,types->nominals->count,sizeof(*seen),&status);
    uint32_t *counts=xir_compile_calloc(compile,types->interfaces->count,sizeof(*counts),&status);
    if(!seen || !counts)goto done;
    for(uint32_t i=0;i<input->count;++i) {
        status=collection_poll(control);
        if(status!=XR_XIR_OK)goto done;
        XrXirType type=input->entries[i].value;
        if(input->entries[i].spread || !xr_xir_type_is_class(types,type))goto done;
        const XrXirTypeNode *node=xr_xir_type_node(types,type);
        if(node->nominal.argument_count)goto done;
        uint32_t owner=node->nominal.declaration;
        if(!seen[owner]){seen[owner]=UINT32_MAX;++distinct;}
    }
    if(distinct<2)goto done;
    for(uint32_t i=0;i<implementations->count;++i) {
        status=collection_poll(control);
        if(status!=XR_XIR_OK)goto done;
        const XrXirImplementation *record=&implementations->records[i];
        uint32_t id=record->application.declaration;
        if(record->nominal_declaration>=types->nominals->count || id>=types->interfaces->count) {
            status=XR_XIR_BAD_STRUCTURE;
            goto done;
        }
        if(!seen[record->nominal_declaration] || record->application.argument_count ||
            types->interfaces->declarations[id].parameter_count)continue;
        if(++counts[id]==distinct) {
            if(shared)goto done;
            shared=id+1;
        }
    }
    if(!shared)goto done;
    /* A direct witness needs an exact dynamic receiver. A class admitting
     * descendants needs an additional virtual dispatch proof. */
    /* Local conversions alone cannot prove a closed set for a public interface. */
    const XrXirInterfaceDeclaration *requirement=&types->interfaces->declarations[shared-1];
    if(requirement->exported || requirement->parent_count){status=XR_XIR_UNSUPPORTED;goto done;}
    for(uint32_t d=0;d<types->nominals->count;++d) {
        status=collection_poll(control);
        if(status!=XR_XIR_OK)goto done;
        const XrXirNominalTable *table=types->nominals;
        uint32_t parent=table->declarations?table->declarations[d].parent:table->identities[d].parent;
        bool exported=table->declarations?table->declarations[d].exported:table->identities[d].exported;
        if(parent>table->count){status=XR_XIR_BAD_STRUCTURE;goto done;}
        if((parent && seen[parent-1]) || (seen[d] && exported)){status=XR_XIR_UNSUPPORTED;goto done;}
    }
    result.declaration=shared;
    result.implementations=xir_compile_calloc(compile,distinct+input->count,sizeof(uint32_t),&status);
    if(!result.implementations)goto done;
    result.ordinals=result.implementations+distinct;
    for(uint32_t i=0;i<implementations->count;++i) {
        status=collection_poll(control);
        if(status!=XR_XIR_OK)goto done;
        const XrXirImplementation *record=&implementations->records[i];
        uint32_t owner=record->nominal_declaration;
        if(record->application.declaration!=shared-1 || !seen[owner])continue;
        if(result.count>=distinct || seen[owner]!=UINT32_MAX || record->application.argument_count) {
            status=XR_XIR_BAD_STRUCTURE;
            goto done;
        }
        result.implementations[result.count]=i;
        seen[owner]=++result.count;
    }
    if(result.count!=distinct){status=XR_XIR_BAD_STRUCTURE;goto done;}
    for(uint32_t i=0;i<input->count;++i) {
        status=collection_poll(control);
        if(status!=XR_XIR_OK)goto done;
        result.ordinals[i]=seen[xr_xir_type_node(types,input->entries[i].value)->nominal.declaration]-1;
    }
done:
    xr_compile_resources_free(counts);
    xr_compile_resources_free(seen);
    if(status==XR_XIR_OK)status=collection_poll(control);
    if(status==XR_XIR_OK)*output=result;
    else xr_xir_typed_array_interface_free(&result);
    return status;
}
/* Select a requirement at the interface declaration. Implementations can
 * only provide the already verified member, never an extra concrete method. */
XR_FUNC XrXirStatus xr_xir_typed_interface_call(const XrXirTypes *types,uint32_t requirement,XrXirLiteral name,
    XrCompileRequestControl *control,XrXirTypedInterfaceCall *output) {
    if(!types || !types->interfaces || !types->interfaces->declarations ||
        requirement>=types->interfaces->count || !name.bytes || !name.length || !output)return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceDeclaration *declaration=&types->interfaces->declarations[requirement];
    if(declaration->parameter_count || declaration->parent_count)return XR_XIR_UNSUPPORTED;
    if(declaration->method_count && !declaration->methods)return XR_XIR_BAD_STRUCTURE;
    for(uint32_t m=0;m<declaration->method_count;++m) {
        XrXirStatus status=collection_poll(control);
        if(status!=XR_XIR_OK)return status;
        const XrXirInterfaceMethod *method=&declaration->methods[m];
        if(method->name.length!=name.length)continue;
        int order=0;
        status=xir_receive_compare(control,method->name.bytes,name.bytes,name.length,&order);
        if(status!=XR_XIR_OK)return status;
        if(order)continue;
        const XrXirTypeNode *signature=xr_xir_callable_signature(types,method->signature);
        if(!signature)return XR_XIR_BAD_STRUCTURE;
        if(method->own_parameter_count || method->receiver || (signature->flags&XR_XIR_CALLABLE_REST) ||
            (signature->element!=XR_XIR_UNIT && signature->element!=XR_XIR_NEVER))return XR_XIR_UNSUPPORTED;
        if(signature->parameter_count && !signature->parameters)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t p=0;p<signature->parameter_count;++p) {
            if((status=collection_poll(control))!=XR_XIR_OK)return status;
            XrXirCallableParameter formal=signature->parameters[p];
            if(formal.mode==XR_PARAM_REF || formal.escaping || xr_xir_callable_signature(types,formal.type))
                return XR_XIR_UNSUPPORTED;
        }
        *output=(XrXirTypedInterfaceCall){requirement,m,signature->result};
        return XR_XIR_OK;
    }
    return XR_XIR_BAD_TYPE;
}
XR_FUNC XrXirStatus xr_xir_typed_interface_target(const XrXirModule *module,const XrXirTypedInterfaceCall *call,
    uint32_t implementation,XrXirType actual,XrCompileRequestControl *control,uint32_t *output) {
    if(!module || !module->declarations || !module->types || !module->functions || !call || !output)
        return XR_XIR_BAD_STRUCTURE;
    const XrXirImplementationTable *table=module->declarations->implementations;
    if(!table || !table->records || implementation>=table->count)return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceTable *interfaces=module->types->interfaces;
    if(!interfaces || !interfaces->declarations || call->requirement>=interfaces->count)return XR_XIR_BAD_STRUCTURE;
    const XrXirInterfaceDeclaration *owner=&interfaces->declarations[call->requirement];
    if(!owner->methods || call->member>=owner->method_count)return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *signature=xr_xir_callable_signature(module->types,owner->methods[call->member].signature);
    if(!signature || signature->result!=call->result || signature->parameter_count==UINT32_MAX ||
        (signature->parameter_count && !signature->parameters))return XR_XIR_BAD_STRUCTURE;
    const XrXirImplementation *record=&table->records[implementation];
    const XrXirTypeNode *receiver=xr_xir_type_node(module->types,actual);
    if(!receiver || !xr_xir_type_is_class(module->types,actual) ||
        receiver->nominal.declaration!=record->nominal_declaration || record->application.argument_count ||
        record->application.declaration!=call->requirement || !record->bindings)return XR_XIR_BAD_STRUCTURE;
    for(uint32_t b=0;b<record->binding_count;++b) {
        XrXirStatus status=collection_poll(control);
        if(status!=XR_XIR_OK)return status;
        const XrXirImplementationBinding *binding=&record->bindings[b];
        if(binding->requirement.declaration!=call->requirement || binding->requirement.argument_count ||
            binding->member!=call->member)continue;
        if(binding->function>=module->function_count)return XR_XIR_BAD_STRUCTURE;
        const XrXirFunction *function=&module->functions[binding->function];
        if(function->parameter_count!=signature->parameter_count+1 || !function->parameters ||
            function->parameters[0]!=actual || function->result!=call->result)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t p=0;p<signature->parameter_count;++p) {
            if((status=collection_poll(control))!=XR_XIR_OK)return status;
            XrXirCallableParameter formal=signature->parameters[p];
            if(formal.mode!=(uint32_t)xr_xir_declared_parameter_mode(module->types,formal.type,
                    function->consume_parameters,function->consume_parameter_count,p+1) ||
                formal.type!=function->parameters[p+1] ||
                xr_xir_function_parameter_escaping(function,p+1) || xr_xir_type_is_cell(module->types,formal.type))
                return XR_XIR_BAD_STRUCTURE;
        }
        *output=binding->function;
        return XR_XIR_OK;
    }
    return XR_XIR_BAD_STRUCTURE;
}
static XrXirStatus collection_error(XrXirTypedCollectionError *out,XrXirTypedCollectionErrorKind kind,
    XrXirType expected,XrXirType actual,uint32_t first,uint32_t second) {
    *out=(XrXirTypedCollectionError){kind,expected,actual,first,second};return XR_XIR_BAD_TYPE;
}
static bool collection_storable(const XrXirTypes *types,XrXirType type) {
    if(type==XR_XIR_JSON_VALUE || type==XR_XIR_BOOL || type==XR_XIR_STRING || type==XR_XIR_RUNE || type==XR_XIR_ERROR ||
        xr_xir_type_is_number(type))return true;
    if((uint32_t)type>=XR_XIR_TYPE_PARAMETER_BASE && (uint32_t)type<XR_XIR_TYPE_PARAMETER_LIMIT)return true;
    return xr_xir_type_node(types,type) && !xr_xir_type_is_cell(types,type);
}
static uint64_t collection_key_bits(const XrXirTypedCollectionEntry *entry) {
    uint64_t bits=entry->constant.bits;
    if(entry->key==XR_XIR_F32) {
        uint32_t word=(uint32_t)bits;
        if(!(word&UINT32_C(0x7fffffff)))return 0;
        if((word&UINT32_C(0x7f800000))==UINT32_C(0x7f800000) && (word&UINT32_C(0x007fffff)))return UINT64_C(0x7fc00000);
    } else if(entry->key==XR_XIR_F64) {
        if(!(bits&UINT64_C(0x7fffffffffffffff)))return 0;
        if((bits&UINT64_C(0x7ff0000000000000))==UINT64_C(0x7ff0000000000000) &&
            (bits&UINT64_C(0x000fffffffffffff)))return UINT64_C(0x7ff8000000000000);
    }
    return bits;
}
static XrXirStatus collection_key_hash(const XrXirTypedCollectionEntry *entry,XrCompileRequestControl *control,uint32_t *output) {
    uint64_t words[]={entry->key,collection_key_bits(entry)};
    uint32_t hash=xr_hash_bytes(words,sizeof(words));
    if(entry->constant.kind==XR_XIR_KEY_STRING)for(size_t offset=0;offset<entry->constant.string.length;) {
        XrXirStatus status=collection_poll(control);if(status!=XR_XIR_OK)return status;
        size_t count=entry->constant.string.length-offset;if(count>4096)count=4096;
        hash=xr_hash_bytes_update(hash,entry->constant.string.bytes+offset,count);offset+=count;
    }
    *output=hash;return XR_XIR_OK;
}
static XrXirStatus collection_key_equal(const XrXirTypedCollectionEntry *a,const XrXirTypedCollectionEntry *b,XrCompileRequestControl *control,bool *output) {
    if(a->key!=b->key || a->constant.kind!=b->constant.kind){*output=false;return XR_XIR_OK;}
    if(a->constant.kind!=XR_XIR_KEY_STRING){*output=collection_key_bits(a)==collection_key_bits(b);return XR_XIR_OK;}
    XrXirLiteral x=a->constant.string,y=b->constant.string;
    if(x.length!=y.length){*output=false;return XR_XIR_OK;}
    int order=0;XrXirStatus status=xir_receive_compare(control,x.bytes,y.bytes,x.length,&order);
    if(status==XR_XIR_OK)*output=!order;
    return status;
}
XR_FUNC XrXirStatus xr_xir_typed_collection_entry_types(const XrXirTypes *types,XrXirTypedCollectionKind kind,
    const XrXirTypedCollectionEntry *input,XrXirTypedCollection *out,XrXirTypedCollectionError *error) {
    if(!types || (types->count&&!types->nodes) || !input || !out || !error ||
        (kind!=XR_XIR_TYPED_COLLECTION_MAP&&kind!=XR_XIR_TYPED_COLLECTION_ARRAY))return XR_XIR_BAD_STRUCTURE;
    bool map=kind==XR_XIR_TYPED_COLLECTION_MAP;XrXirTypedCollectionEntry entry=*input;
    XrXirType key=entry.key,value=entry.value;
    if(entry.spread) {
        const XrXirTypeNode *source=xr_xir_type_node(types,value);
        uint32_t expected=map?XR_XIR_TYPE_MAP:XR_XIR_TYPE_ARRAY;
        if(key!=XR_XIR_UNIT || !source || source->kind!=expected || entry.constant.kind!=XR_XIR_KEY_DYNAMIC)
            return collection_error(error,XR_XIR_TYPED_COLLECTION_SPREAD_SOURCE,XR_XIR_UNIT,value,0,0);
        key=map?source->element:XR_XIR_UNIT;value=map?source->result:source->element;
    } else if(!map && (key!=XR_XIR_UNIT || entry.constant.kind!=XR_XIR_KEY_DYNAMIC))return XR_XIR_BAD_STRUCTURE;
    if(!collection_storable(types,value) || (map&&!collection_storable(types,key)))
        return collection_error(error,XR_XIR_TYPED_COLLECTION_NONVALUE,XR_XIR_UNIT,value,0,0);
    *out=(XrXirTypedCollection){.kind=kind,.key=key,.value=value,.count=1,.operands=map&&!entry.spread?2u:1u};
    *error=(XrXirTypedCollectionError){0};return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_collection_check(const XrXirCompileContext *compile,const XrXirTypes *types,
    const XrXirTypedCollectionInput *input,XrCompileRequestControl *control,XrXirTypedCollection *out,XrXirTypedCollectionError *error) {
    if(!xir_compile_context_valid(compile) || !types || (types->count && !types->nodes) || !input || !out || !error || input->count>65536 ||
        (input->count && !input->entries) || (input->kind!=XR_XIR_TYPED_COLLECTION_ARRAY && input->kind!=XR_XIR_TYPED_COLLECTION_MAP))
        return XR_XIR_BAD_STRUCTURE;
    if(input->count>compile->limits.parameters)return XR_XIR_BUDGET;
    XrXirStatus status=collection_poll(control);if(status!=XR_XIR_OK)return status;
    XrXirTypedCollection result={.kind=input->kind,.count=input->count};bool map=input->kind==XR_XIR_TYPED_COLLECTION_MAP;
    bool known=false;uint32_t first_key=UINT32_MAX,first_value=UINT32_MAX,*slots=NULL,capacity=0;
    if(input->has_expected) {
        const XrXirTypeNode *node=xr_xir_type_node(types,input->expected);
        if(!node || node->kind!=(uint32_t)(map?XR_XIR_TYPE_MAP:XR_XIR_TYPE_ARRAY))
            return collection_error(error,XR_XIR_TYPED_COLLECTION_CONTEXT,XR_XIR_UNIT,input->expected,0,0);
        result.key=map?node->element:XR_XIR_UNIT;result.value=map?node->result:node->element;known=true;
        if(!collection_storable(types,result.value) || (map && !collection_storable(types,result.key)))
            return collection_error(error,XR_XIR_TYPED_COLLECTION_NONVALUE,XR_XIR_UNIT,result.value,0,0);
    }
    if(!input->count && !known)return collection_error(error,XR_XIR_TYPED_COLLECTION_EMPTY,XR_XIR_UNIT,XR_XIR_UNIT,0,0);
    for(uint32_t n=0;n<input->count;++n) {
        status=collection_poll(control);if(status!=XR_XIR_OK)break;
        XrXirTypedCollectionEntry entry=input->entries[n];XrXirType key=entry.key,value=entry.value;
        status=xir_constant_key_check(types,key,entry.constant,control);if(status!=XR_XIR_OK)break;
        XrXirTypedCollection projected={0};XrXirTypedCollectionError projected_error={0};
        status=xr_xir_typed_collection_entry_types(types,input->kind,&entry,&projected,&projected_error);
        if(status!=XR_XIR_OK) {
            if(status==XR_XIR_BAD_TYPE){*error=projected_error;error->first=n;error->second=n;}
            break;
        }
        key=projected.key;value=projected.value;
        if(!known){result.key=key;result.value=value;known=true;}
        if(first_key==UINT32_MAX)first_key=n;
        if(first_value==UINT32_MAX)first_value=n;
        if(map && key!=result.key){status=collection_error(error,XR_XIR_TYPED_COLLECTION_KEY_TYPE,result.key,key,first_key,n);break;}
        if(value!=result.value){status=collection_error(error,XR_XIR_TYPED_COLLECTION_VALUE_TYPE,result.value,value,first_value,n);break;}
        result.operands+=map && !entry.spread?2u:1u;
        if(!map || entry.spread || entry.constant.kind==XR_XIR_KEY_DYNAMIC)continue;
        if(!slots) {
            capacity=4;while(capacity/2<input->count)capacity*=2;
            slots=xir_compile_calloc(compile,capacity,sizeof(*slots),&status);if(!slots)break;
        }
        uint32_t hash=0;status=collection_key_hash(&entry,control,&hash);if(status!=XR_XIR_OK)break;
        uint32_t slot=hash&(capacity-1);
        while(slots[slot]) {
            status=collection_poll(control);if(status!=XR_XIR_OK)break;
            uint32_t first=slots[slot]-1;
            bool equal=false;status=collection_key_equal(&input->entries[first],&entry,control,&equal);if(status!=XR_XIR_OK)break;
            if(equal) {
                status=collection_error(error,XR_XIR_TYPED_COLLECTION_DUPLICATE,result.key,result.key,first,n);break;
            }
            slot=(slot+1)&(capacity-1);
        }
        if(status!=XR_XIR_OK)break;
        slots[slot]=n+1;
    }
    xr_compile_resources_free(slots);
    if(status==XR_XIR_OK)status=collection_poll(control);
    if(status==XR_XIR_OK){*out=result;*error=(XrXirTypedCollectionError){0};}
    return status;
}
