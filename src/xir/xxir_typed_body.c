/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_body.c - Owned typed uses consumed during their real pool lifetime
 *
 * KEY CONCEPT:
 *   Stable use indices survive growth; closing a construction ends pool access.
 */
#include "xxir_typed_body.h"
#include "xxir_typed_tuple.h"
#include "xxir_typed_nominal.h"
#include "xxir_typed_nominal_source.h"
#include "xxir_construction.h"
#include "../types/xty_pool.h"
#include "xxir_operand_roles.h"
#include "xxir_map.h"
#include "../types/xty_json_domain.h"
#include "../types/xty_interface.h"
#include "../types/xty_class_hierarchy_internal.h"
#include "../types/xcompile_memory.h"
#include "../base/xchecks.h"
#include "../base/xhash.h"
#include "../shared/xnative_declaration.h"
#include "../shared/xnative_registry.h"
#include <string.h>
typedef struct HirBodyUse {
    XrXirTypedBodyOrigin origin,definition;
    XrXirTypedBodyAction action;
    uint32_t source_value,selector,field,next_argument,source_operand;
    uint32_t default_value,default_call;
    uint32_t capture_function;
    XrXirOp default_conversion;
    XrXirTypedBodySignature signature;
    XrXirTypedBodyBinding binding;
    XrXirTypedBindingUseKind binding_kind;
    XrXirTypedBodyPlace place;
    XrXirTypedTupleShape tuple;
    uint32_t *tuple_arguments;
    uint32_t tuple_argument_count;
    bool tuple_construct;
    struct HirBodyCollection *collection;
    XrXirTypedNominalShape nominal;
    XrXirTypedNominalValue *nominal_values;
    uint32_t nominal_count,nominal_variant,nominal_field,nominal_function;
    uint32_t nominal_result,nominal_call;
    XrXirOp nominal_call_operation;
    bool nominal_construct,nominal_helper,nominal_field_none,nominal_get,nominal_has_result,nominal_has_call,nominal_emitted;
    bool initializes,index_group;
    bool lent; /* the source value or operand is a place that this loan gives */
    bool has_second_operand,has_immediate;
    uint32_t second_operand;
    int64_t expected_immediate;
    uint32_t expected_arguments[3];
    bool consumed,projected,retired,has_source,has_selector,has_field,required_instruction,foreign_slot,is_call,has_operand,defaulted;
} HirBodyUse;
typedef struct HirBodyBinding {
    XrXirTypedBindingInput declaration;
    char *name;
    uint32_t location;
    bool materialized,is_declaration;
    uint32_t declared_function;
    uint32_t next_at_node;
    XrXirTypedBodyBinding capture_source;
} HirBodyBinding;
typedef struct HirBodyScope {XrXirTypedBodyScope parent;XrXirTypedBodyOrigin origin;uint32_t nominal_owner;} HirBodyScope;
typedef struct HirBodyPlace {
    XrXirTypedBodyBinding root;
    XrXirTypedBodyPlace parent;
    XrXirTypedBodyScope scope;
    XrXirTypedBodyOrigin origin;
    XrXirType type,key;
    uint32_t selector,field;
    bool object_root,materialized,terminal,writable,identity,constructor,field_mutable,initializing,has_field;
    uint32_t value;
} HirBodyPlace;
typedef struct HirBodySignature {
    XrXirTypedSignatureInput declaration;
    XrXirCallableParameter *parameters;
    XrXirType *default_types;
    XrXirLiteral *parameter_names;
    uint32_t *argument_formals, *formal_arguments;
    uint32_t binding_count, binding_capacity, next_positional;
    bool binding_open, binding_sealed, named_seen;
    uint32_t default_type_count, default_owner, default_parameter_offset;
    uint32_t native_member,native_owner;
    unsigned char *accesses;
    unsigned char *native_optional;
    XrXirTypedScopeArgument group;
    uint32_t first_argument,last_argument,argument_count,access_count;
    bool finished,default_types_ready;
} HirBodySignature;
typedef struct HirBodyVector {void *items;uint32_t count,capacity;} HirBodyVector;
typedef struct HirBodyTuple {
    XrXirType type;
    XrXirTypedTupleField *fields;
    uint32_t *physical_fields;
    uint32_t count,physical_count;
} HirBodyTuple;
typedef struct HirBodyTupleContext {
    XrXirTypedTupleExpected *fields;
    uint32_t count;
    XrXirTypedTupleContextKind kind;
} HirBodyTupleContext;
typedef struct HirBodyNominalDeclaration {
    XrXirTypedNominalField *fields;
    XrXirNominalVariant *variants;
    uint32_t *field_origins,*field_functions,*field_producers,*field_sources,*foreign_fields;
    uint32_t module,source_declaration,count,variant_count,constructor,foreign_constructor,source_capacity;
    XrXirNominalKind kind;
    uint32_t flags;
    bool explicit_initializer,imported,available,received;
} HirBodyNominalDeclaration;
typedef struct HirBodyNominal {
    XrXirType type;
    XrXirType *arguments;
    XrXirTypedNominalField *fields;
    uint32_t declaration,count,argument_count;
} HirBodyNominal;
typedef struct HirBodyNominalPlan {
    XrXirTypedNominalPlanInput input;
    XrXirTypedNominalValue *values;
    unsigned char *present;
    XrXirTypedNominalSupplier *suppliers;
    uint32_t count,begin,selected;
    bool complete,applied,composed;
} HirBodyNominalPlan;
typedef struct HirBodyNominalFunctionSource {uint32_t function,declaration,field,origin;} HirBodyNominalFunctionSource;
struct XrXirTypedBody {
    XrCompileResources *resources;
    /* owned: The surrounding Source construction owns both this body and this
     * stable descriptor, and closes the body before replacing its pool view. */
    const XrXirTypes *types;
    HirBodyUse *uses;
    uint32_t count,capacity;
    HirBodyBinding *bindings;
    uint32_t binding_count,binding_capacity;
    /* Two slots per binding for declaration lookup, then one bucket per
     * binding for the chains of uses at a module-local syntax node. */
    uint32_t *binding_map;
    HirBodyVector scopes,places,signatures;
    uint32_t *scope_index,scope_index_capacity;
    HirBodyVector tuples,tuple_contexts;
    uint32_t *tuple_map;
    uint32_t tuple_map_capacity;
    XrXirSourceModule *const *nominal_modules;
    XrXirGeneric *const *nominal_generics;
    HirBodyVector nominal_declarations,nominals,nominal_plans,nominal_functions;
    uint32_t *nominal_map;
    uint32_t nominal_map_capacity;
    unsigned char *nominal_available;
    uint32_t nominal_available_count;
    XrXirTypedBodyDeclarations declarations;
    bool ended,nominal_sealed,nominal_shape_only;
};
static void body_nominal_free(XrXirTypedBody *);
static XrXirStatus body_poll(XrCompileRequestControl *control) {
    return control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
}
static XrXirStatus body_bytes(void *to,const void *from,size_t bytes,XrCompileRequestControl *control) {
    for(size_t at=0;at<bytes;) {
        XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;
        size_t count=bytes-at<4096?bytes-at:4096;
        if(from)memcpy((unsigned char *)to+at,(const unsigned char *)from+at,count);
        else memset((unsigned char *)to+at,0,count);
        at+=count;
    }
    return body_poll(control);
}
static XrXirStatus body_vector_stage(XrXirTypedBody *body,HirBodyVector original,size_t element,
    XrCompileRequestControl *control,HirBodyVector *staged) {
    *staged=original;
    if(!element||original.count>original.capacity||(original.capacity&&!original.items))return XR_XIR_BAD_STRUCTURE;
    if(original.count<original.capacity)return body_poll(control);
    if(original.count==UINT32_MAX)return XR_XIR_OVERFLOW;
    uint32_t capacity=original.capacity?original.capacity>UINT32_MAX/2?UINT32_MAX:original.capacity*2:16;
    if(capacity>SIZE_MAX/element)return XR_XIR_OVERFLOW;
    void *items=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_resources_alloc(body->resources,(size_t)capacity*element,&items));
    if(status!=XR_XIR_OK)return status;
    /* Copy every byte of the live records, including padding. Only the fresh
     * tail needs zeroing. Both writes finish before the old vector retires. */
    size_t prefix=(size_t)original.count*element;
    status=body_bytes(items,original.items,prefix,control);
    if(status==XR_XIR_OK)status=body_bytes((unsigned char *)items+prefix,NULL,(size_t)capacity*element-prefix,control);
    if(status!=XR_XIR_OK){xr_compile_resources_free(items);return status;}
    *staged=(HirBodyVector){items,original.count,capacity};return XR_XIR_OK;
}
static void body_vector_commit(HirBodyVector *original,HirBodyVector staged) {
    if (original->items != staged.items)
        xr_compile_resources_free(original->items);
    *original = staged;
}
static XrXirStatus body_vector_reserve(XrXirTypedBody *body,HirBodyVector *vector,size_t element,XrCompileRequestControl *control) {
    HirBodyVector staged={0};XrXirStatus status=body_vector_stage(body,*vector,element,control,&staged);
    if (status == XR_XIR_OK)
        body_vector_commit(vector, staged);
    return status;
}
static XrXirStatus body_grow(XrXirTypedBody *body,XrCompileRequestControl *control) {
    if(body->count<body->capacity)return XR_XIR_OK;
    HirBodyVector uses={body->uses,body->count,body->capacity};
    XrXirStatus status=body_vector_reserve(body,&uses,sizeof(*body->uses),control);
    if(status==XR_XIR_OK){body->uses=uses.items;body->capacity=uses.capacity;}
    return status;
}
static XrXirStatus body_place_reserve(XrXirTypedBody *body,XrCompileRequestControl *control) {
    HirBodyVector uses={body->uses,body->count,body->capacity},new_uses=uses,new_places=body->places;
    XrXirStatus status=body_vector_stage(body,body->places,sizeof(HirBodyPlace),control,&new_places);
    if(status==XR_XIR_OK)status=body_vector_stage(body,uses,sizeof(HirBodyUse),control,&new_uses);
    if(status==XR_XIR_OK)status=body_poll(control);
    if(status!=XR_XIR_OK) {
        if(new_places.items!=body->places.items)xr_compile_resources_free(new_places.items);
        if(new_uses.items!=uses.items)xr_compile_resources_free(new_uses.items);
        return status;
    }
    body_vector_commit(&body->places,new_places);body_vector_commit(&uses,new_uses);
    body->uses=uses.items;body->capacity=uses.capacity;return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_body_new(XrCompileResources *resources,const XrXirTypes *types,XrXirTypedBody **output) {
    if(!resources||!types||!output||*output)return XR_XIR_BAD_STRUCTURE;
    XrXirTypedBody *body=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_resources_calloc(resources,1,sizeof(*body),(void **)&body));
    if(status!=XR_XIR_OK)return status;
    body->resources=resources;body->types=types;*output=body;return XR_XIR_OK;
}
XR_FUNC void xr_xir_typed_body_free(XrXirTypedBody *body) {
    if(!body)return;
    body_nominal_free(body);
    for(uint32_t i=0;i<body->count;++i)xr_compile_resources_free(body->uses[i].tuple_arguments);
    for(uint32_t i=0;i<body->count;++i)xr_compile_resources_free(body->uses[i].collection);
    for(uint32_t i=0;i<body->tuples.count;++i)xr_compile_resources_free(((HirBodyTuple *)body->tuples.items)[i].fields);
    for(uint32_t i=0;i<body->tuple_contexts.count;++i)xr_compile_resources_free(((HirBodyTupleContext *)body->tuple_contexts.items)[i].fields);
    xr_compile_resources_free(body->tuples.items);xr_compile_resources_free(body->tuple_contexts.items);xr_compile_resources_free(body->tuple_map);
    for(uint32_t i=0;i<body->binding_count;++i)if(body->bindings[i].is_declaration)xr_compile_resources_free(body->bindings[i].name);
    for(uint32_t i=0;i<body->signatures.count;++i) {
        xr_compile_resources_free(((HirBodySignature *)body->signatures.items)[i].parameters);
        xr_compile_resources_free(((HirBodySignature *)body->signatures.items)[i].default_types);
        xr_compile_resources_free(((HirBodySignature *)body->signatures.items)[i].parameter_names);
        xr_compile_resources_free(((HirBodySignature *)body->signatures.items)[i].argument_formals);
        xr_compile_resources_free(((HirBodySignature *)body->signatures.items)[i].formal_arguments);
    }
    xr_compile_resources_free(body->signatures.items);
    xr_compile_resources_free(body->scope_index);
    xr_compile_resources_free(body->places.items);xr_compile_resources_free(body->scopes.items);xr_compile_resources_free(body->binding_map);xr_compile_resources_free(body->bindings);
    xr_compile_resources_free(body->uses);xr_compile_resources_free(body);
}
/* Return eligibility and inference stay with their existing owner. This use
 * projects the real declaration result and its mechanical RETURN operand. */
XR_FUNC XrXirStatus xr_xir_typed_body_return(XrXirTypedBody *body,XrXirTypedBodyOrigin origin,uint32_t value,
    XrCompileRequestControl *control,XrXirTypedBodyUse *use,XrXirTypedBodyAction *output) {
    if(!body||body->ended||!use||!output||!body->declarations.functions||!*body->declarations.functions||
        origin.function>=*body->declarations.function_count)return XR_XIR_BAD_STRUCTURE;
    XrXirType result=(*body->declarations.functions)[origin.function].result;
    XrXirTypedBodyInput input={.origin=origin,.rule=XR_XIR_TYPED_BODY_PROJECTION,.source=result,.target=XR_XIR_UNIT};
    XrXirStatus status=xr_xir_typed_body_check(body,body->types,&input,control,use,NULL);if(status!=XR_XIR_OK)return status;
    HirBodyUse *record=&body->uses[use->index];record->action.operation=XR_XIR_RETURN;
    record->required_instruction=true;record->has_operand=result!=XR_XIR_UNIT;record->source_operand=value;
    *output=record->action;return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_body_emit(XrXirTypedBody *body,XrXirTypedBodyUse handle,XrXirType type,uint32_t value) {
    if(!body||body->ended||handle.owner!=body||handle.index>=body->count)return XR_XIR_BAD_STRUCTURE;
    HirBodyUse *use=&body->uses[handle.index];
    if(!use->consumed||use->retired||use->projected||use->action.target!=type)return XR_XIR_BAD_STRUCTURE;
    if(use->nominal_helper || use->nominal_field_none || use->nominal_get) {
        if (use->nominal_emitted)
            return XR_XIR_BAD_STRUCTURE;
        use->nominal_emitted = true;
        if(type!=XR_XIR_UNIT){use->nominal_result=value;use->nominal_has_result=true;}
    }
    if(use->binding.owner&&use->initializes) {
        if(use->binding.owner!=body||use->binding.index>=body->binding_count)return XR_XIR_BAD_STRUCTURE;
        HirBodyBinding *binding=&body->bindings[use->binding.index];
        bool slot=binding->declaration.storage==XR_XIR_TYPED_BODY_SLOT||binding->declaration.storage==XR_XIR_TYPED_BODY_UNIT_SLOT;
        if(binding->materialized&&!slot)return XR_XIR_BAD_STRUCTURE;
        if(slot) {
            if(!body->declarations.slots||!body->declarations.slot_count||!*body->declarations.slots||
                binding->location>=*body->declarations.slot_count)return XR_XIR_BAD_STRUCTURE;
            XrXirSlot declaration=(*body->declarations.slots)[binding->location];
            if(declaration.type!=binding->declaration.physical||declaration.module!=binding->declaration.origin.module||
                !!declaration.mutable!=binding->declaration.rebindable)return XR_XIR_BAD_STRUCTURE;
        } else binding->location=value;
        binding->materialized=true;
    }
    if(use->place.owner) {
        if(use->place.owner!=body||use->place.index>=body->places.count)return XR_XIR_BAD_STRUCTURE;
        HirBodyPlace *place=&((HirBodyPlace *)body->places.items)[use->place.index];
        if(place->materialized)return XR_XIR_BAD_STRUCTURE;
        place->value=value;place->materialized=true;
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_body_finish(XrXirTypedBody *body,XrCompileRequestControl *control) {
    if(!body||body->ended)return XR_XIR_BAD_STRUCTURE;
    for(uint32_t i=0;i<body->count;++i) {
        if(!(i%64)){XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;}
        const HirBodyUse *use=&body->uses[i];
        if(!use->consumed||(!use->projected&&!use->retired))return XR_XIR_BAD_STRUCTURE;
    }
    for(uint32_t i=0;i<body->signatures.count;++i) {
        if(!(i%64)){XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;}
        if(!((HirBodySignature *)body->signatures.items)[i].finished)return XR_XIR_BAD_STRUCTURE;
    }
    for(uint32_t i=0;i<body->nominal_plans.count;++i) {
        if(!(i%64)){XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;}
        if(!((HirBodyNominalPlan *)body->nominal_plans.items)[i].complete)return XR_XIR_BAD_STRUCTURE;
    }
    XrXirStatus status=body_poll(control);if(status==XR_XIR_OK)body->nominal_sealed=true;return status;
}
XR_FUNC XrXirStatus xr_xir_typed_body_retire(XrXirTypedBody *body,XrXirTypedBodyUse handle) {
    if(!body||body->ended||handle.owner!=body||handle.index>=body->count)return XR_XIR_BAD_STRUCTURE;
    HirBodyUse *use=&body->uses[handle.index];
    if(!use->consumed||use->projected||use->retired)return XR_XIR_BAD_STRUCTURE;
    use->retired=true;return XR_XIR_OK;
}
XR_FUNC void xr_xir_typed_body_end(XrXirTypedBody *body) {
    if (!body)
        return;
    body->types = NULL;
    body->declarations = (XrXirTypedBodyDeclarations) {0};
    body->nominal_modules = NULL;
    body->nominal_generics = NULL;
    body->ended = true;
}
XR_FUNC bool xr_xir_typed_body_live(const XrXirTypedBody *body){return body&&!body->ended;}
static uint32_t body_scope_hash(XrXirTypedBodyScope parent,XrXirTypedBodyOrigin origin) {
    uint32_t key[] = {parent.owner!=NULL,parent.index,origin.function,origin.module,origin.node};
    return xr_hash_bytes(key,sizeof(key));
}
static XrXirStatus body_scope_position(const XrXirTypedBody *body,XrXirTypedBodyScope parent,
    XrXirTypedBodyOrigin origin,XrCompileRequestControl *control,uint32_t *slot,uint32_t *found) {
    *found=UINT32_MAX;
    *slot=0;
    XrXirStatus status=body_poll(control);
    if(status!=XR_XIR_OK||!body->scope_index_capacity)return status;
    uint32_t capacity=body->scope_index_capacity;
    *slot=body_scope_hash(parent,origin)%capacity;
    for(uint32_t probe=0;probe<capacity;++probe) {
        if(!(probe%64)){status=body_poll(control);if(status!=XR_XIR_OK)return status;}
        uint32_t index=body->scope_index[*slot];
        if(!index)return XR_XIR_OK;
        XR_DCHECK(index<=body->scopes.count,"scope index refers to an admitted row");
        HirBodyScope previous=((HirBodyScope *)body->scopes.items)[index-1];
        if(previous.parent.owner==parent.owner&&previous.parent.index==parent.index&&
            previous.origin.function==origin.function&&previous.origin.module==origin.module&&previous.origin.node==origin.node) {
            *found=index-1;
            return XR_XIR_OK;
        }
        *slot=*slot+1==capacity?0:*slot+1;
    }
    return XR_XIR_OVERFLOW;
}
static XrXirStatus body_scope_index_reserve(XrXirTypedBody *body,XrXirTypedBodyScope parent,
    XrXirTypedBodyOrigin origin,XrCompileRequestControl *control,uint32_t *position) {
    if(body->scopes.count<body->scope_index_capacity/2||body->scope_index_capacity==UINT32_MAX)
        return body_poll(control);
    uint32_t capacity=body->scope_index_capacity?
        (body->scope_index_capacity>UINT32_MAX/2?UINT32_MAX:body->scope_index_capacity*2):16;
    uint32_t *index=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_resources_calloc(body->resources,
        capacity,sizeof(*index),(void **)&index));
    if(status!=XR_XIR_OK)return status;
    for(uint32_t i=0;i<body->scopes.count&&status==XR_XIR_OK;++i) {
        HirBodyScope row=((HirBodyScope *)body->scopes.items)[i];
        uint32_t slot=body_scope_hash(row.parent,row.origin)%capacity;
        status=body_poll(control);
        while(index[slot]&&status==XR_XIR_OK) {
            status=body_poll(control);
            slot=slot+1==capacity?0:slot+1;
        }
        if(status==XR_XIR_OK)index[slot]=i+1;
    }
    uint32_t slot=body_scope_hash(parent,origin)%capacity;
    while(index[slot]&&status==XR_XIR_OK) {
        status=body_poll(control);
        slot=slot+1==capacity?0:slot+1;
    }
    if(status==XR_XIR_OK)status=body_poll(control);
    if(status!=XR_XIR_OK){xr_compile_resources_free(index);return status;}
    xr_compile_resources_free(body->scope_index);
    body->scope_index=index;
    body->scope_index_capacity=capacity;
    *position=slot;
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_body_scope(XrXirTypedBody *body,XrXirTypedBodyScope parent,
    XrXirTypedBodyOrigin origin,XrCompileRequestControl *control,XrXirTypedBodyScope *out) {
    if(!body||body->ended||!out||(parent.owner&&(parent.owner!=body||parent.index>=body->scopes.count)))return XR_XIR_BAD_STRUCTURE;
    if(parent.owner) {
        HirBodyScope previous=((HirBodyScope *)body->scopes.items)[parent.index];
        if(previous.origin.function!=origin.function||previous.origin.module!=origin.module)return XR_XIR_BAD_STRUCTURE;
    }
    uint32_t position=0,found=UINT32_MAX;
    XrXirStatus status=body_scope_position(body,parent,origin,control,&position,&found);
    if(status!=XR_XIR_OK)return status;
    if(found!=UINT32_MAX){*out=(XrXirTypedBodyScope){body,found};return XR_XIR_OK;}
    uint32_t nominal=0;
    if(parent.owner)nominal=((HirBodyScope *)body->scopes.items)[parent.index].nominal_owner;
    else if(body->declarations.function_count) {
        if(origin.module>=*body->declarations.module_count)return XR_XIR_BAD_STRUCTURE;
        if(origin.function!=UINT32_MAX) {
            if(origin.function>=*body->declarations.function_count||!*body->declarations.identities||
                (*body->declarations.identities)[origin.function].module!=origin.module)return XR_XIR_BAD_STRUCTURE;
            nominal=(*body->declarations.identities)[origin.function].nominal_owner;
        }
    }
    HirBodyVector staged={0};
    status=body_vector_stage(body,body->scopes,sizeof(HirBodyScope),control,&staged);
    if(status!=XR_XIR_OK)return status;
    status=body_scope_index_reserve(body,parent,origin,control,&position);
    if(status!=XR_XIR_OK) {
        if(staged.items!=body->scopes.items)xr_compile_resources_free(staged.items);
        return status;
    }
    body_vector_commit(&body->scopes,staged);
    ((HirBodyScope *)body->scopes.items)[body->scopes.count]=(HirBodyScope){parent,origin,nominal};
    body->scope_index[position]=body->scopes.count+1;
    *out=(XrXirTypedBodyScope){body,body->scopes.count++};return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_body_declarations(XrXirTypedBody *body,const XrXirTypedBodyDeclarations *input) {
    if(!body||body->ended||body->declarations.functions||!input||!input->functions||
        !input->identities||!input->function_count||!input->module_count)return XR_XIR_BAD_STRUCTURE;
    body->declarations=*input;return XR_XIR_OK;
}
static XrXirStatus body_scope_contains(const XrXirTypedBody *body,XrXirTypedBodyScope ancestor,
    XrXirTypedBodyScope descendant,XrCompileRequestControl *control) {
    if(ancestor.owner!=body||descendant.owner!=body||ancestor.index>=body->scopes.count||descendant.index>=body->scopes.count)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t steps=0;
    for(;;) {
        if(!(steps++%64)){XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;}
        if(descendant.index==ancestor.index)return XR_XIR_OK;
        XrXirTypedBodyScope parent=((HirBodyScope *)body->scopes.items)[descendant.index].parent;
        if(parent.owner!=body||parent.index>=descendant.index)return XR_XIR_BAD_STRUCTURE;
        descendant=parent;
    }
}
static XrXirStatus body_substitution(XrXirTypedBody *body,const XrXirType *arguments,uint32_t count,
    XrXirType expected,XrXirType actual,XrCompileRequestControl *control) {
    XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;
    XrXirCompileContext context={body->resources,xr_xir_compile_default_limits()};
    status=xr_xir_compile_type_substitution_matches(&context,body->types,arguments,count,expected,actual);
    return status==XR_XIR_OK?body_poll(control):status;
}
static XrXirStatus body_narrowing(const XrXirTypedBody *body,XrXirType original,XrXirType actual,XrCompileRequestControl *control) {
    while(original!=actual&&xr_xir_type_is_nullable(body->types,original)) {
        XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;
        original=xr_xir_nullable_element(body->types,original);
    }
    return original==actual?XR_XIR_OK:XR_XIR_BAD_TYPE;
}
#include "xxir_typed_body_binding.inc.c"
#include "xxir_typed_body_declared_function.inc.c"
#include "xxir_typed_body_place.inc.c"
#include "xxir_typed_body_default.inc.c"
#include "xxir_typed_body_tuple.inc.c"
#include "xxir_typed_body_collection.inc.c"
#include "xxir_typed_body_nominal.inc.c"
#include "xxir_typed_body_call_declaration.inc.c"
#include "xxir_typed_body_call_binding.inc.c"
#include "xxir_typed_body_call.inc.c"
XR_FUNC XrXirStatus xr_xir_typed_body_check(XrXirTypedBody *body,const XrXirTypes *types,
    const XrXirTypedBodyInput *input,XrCompileRequestControl *control,XrXirTypedBodyUse *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!body||body->ended||types!=body->types||!input||!output)return XR_XIR_BAD_STRUCTURE;
    XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;
    XrXirTypedBodyAction action={.source=input->source,.target=input->target,.key=input->key,
        .formal=input->formal,.receiver_count=input->receiver_count};
    switch(input->rule) {
    case XR_XIR_TYPED_BODY_IDENTITY:break;
    case XR_XIR_TYPED_BODY_EQUAL:
        if (input->source != input->target)
            status = XR_XIR_BAD_TYPE;
        break;
    case XR_XIR_TYPED_BODY_PROJECTION:break;
    default:status=XR_XIR_BAD_STRUCTURE;break;
    }
    if(status!=XR_XIR_OK){if(reason)*reason=input->failure;return status;}
    status=body_grow(body,control);if(status!=XR_XIR_OK)return status;
    HirBodyUse use={.origin=input->origin,.definition=input->definition,.action=action};
    body->uses[body->count]=use;*output=(XrXirTypedBodyUse){body,body->count++};return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_body_consume(XrXirTypedBody *body,XrXirTypedBodyUse handle,XrXirTypedBodyAction *output) {
    uint32_t use=handle.index;
    if(handle.owner!=body)return XR_XIR_BAD_STRUCTURE;

    if(!body||body->ended||use>=body->count||!output)return XR_XIR_BAD_STRUCTURE;
    body->uses[use].consumed=true;*output=body->uses[use].action;return XR_XIR_OK;
}
static XrXirStatus body_projection_failure(const char **reason,const char *message) {
    if (reason)
        *reason = message;
    return XR_XIR_BAD_STRUCTURE;
}
XR_FUNC XrXirStatus xr_xir_typed_body_project(XrXirTypedBody *body,XrXirTypedBodyUse handle,const XrXirTypedBodyProjection *projection,XrCompileRequestControl *control,const char **reason) {
    if(reason)*reason="typed projection does not match its owned use";
    uint32_t use=handle.index;
    if(handle.owner!=body)return XR_XIR_BAD_STRUCTURE;

    if(!body||body->ended||use>=body->count||!projection||!body->uses[use].consumed||
        projection->function!=body->uses[use].origin.function||
        projection->type!=body->uses[use].action.target)return XR_XIR_BAD_STRUCTURE;
    HirBodyUse *row=&body->uses[use];
    if(row->collection) {
        XrXirStatus status=body_collection_project(body,row,projection,control);if(status!=XR_XIR_OK)return status;
    }
    if(row->capture_function) {
        XrXirStatus status=body_declared_capture_projection(body,row,projection,control);
        if(status!=XR_XIR_OK)return status;
    }
    if(row->tuple.owner) {
        XrXirStatus status=body_tuple_project(body,row,projection,control);if(status!=XR_XIR_OK)return status;
    }
    if(row->nominal.owner) {
        XrXirStatus status=body_nominal_project(body,row,projection,control);if(status!=XR_XIR_OK)return status;
    }
    if(row->projected||row->retired||row->action.formal!=projection->formal||row->action.argument!=projection->argument)
        return XR_XIR_BAD_STRUCTURE;
    if(row->has_source&&(row->lent?projection->source_storage:projection->source_value)!=row->source_value)return XR_XIR_BAD_STRUCTURE;
    if(row->required_instruction&&!projection->has_instruction)return XR_XIR_BAD_STRUCTURE;
    if(projection->has_instruction&&row->action.operation!=XR_XIR_INVALID&&projection->operation!=row->action.operation) {
        bool invoke=row->is_call&&((row->action.operation==XR_XIR_CALL&&projection->operation==XR_XIR_INVOKE)||
            (row->action.operation==XR_XIR_CALL_INDIRECT&&projection->operation==XR_XIR_INVOKE_INDIRECT)||
            (row->action.operation==XR_XIR_CALL_REQUIREMENT&&projection->operation==XR_XIR_INVOKE_REQUIREMENT));
        bool helper_invoke=row->nominal_helper&&(projection->operation==XR_XIR_INVOKE||projection->operation==XR_XIR_INVOKE_RESULT);
        if(!invoke&&!helper_invoke&&(!row->foreign_slot||(projection->operation!=XR_XIR_CALL&&projection->operation!=XR_XIR_INVOKE_RESULT&&
            projection->operation!=XR_XIR_INVOKE)))return XR_XIR_BAD_STRUCTURE;
    }
    if(row->is_call) {
        if(row->signature.owner!=body||row->signature.index>=body->signatures.count)return XR_XIR_BAD_STRUCTURE;
        HirBodySignature call=((HirBodySignature *)body->signatures.items)[row->signature.index];
        bool method=body_class_call_bound(&call);
        if(!projection->has_call||projection->call.op!=projection->operation)
            return body_projection_failure(reason,"typed call projection has no actual callee");
        if(call.declaration.family==XR_XIR_TYPED_CALL_REQUIREMENT) {
            if(projection->call.immediate!=xr_xir_requirement(call.declaration.interface_declaration,
                call.declaration.interface_member))return body_projection_failure(reason,"typed requirement projection changed its target");
        } else if(projection->call.immediate!=(int64_t)(call.declaration.family==XR_XIR_TYPED_CALL_INDIRECT||method?
            call.declaration.callee_value:call.declaration.function))return body_projection_failure(reason,"typed call projection changed its callee");
        uint32_t prefix=call.group.type!=XR_XIR_UNIT?1u:0u;
        uint32_t captured=method?1u:0u;
        if(!call.finished||call.argument_count>UINT32_MAX-prefix||
            call.argument_count<captured||call.argument_count+prefix-captured!=projection->source_argument_count||
            (projection->source_argument_count&&!projection->source_arguments))return XR_XIR_BAD_STRUCTURE;
        if(prefix&&(!xr_xir_op_is_scoped_spawn(projection->operation)||projection->source_arguments[0]!=call.group.value))
            return body_projection_failure(reason,"typed spawn changed its lexical group operand");
        if(method) {
            XrXirStatus status=body_class_call_project(body,&call,projection,control);
            if(status!=XR_XIR_OK)return status;
        }
        uint32_t argument=call.first_argument;
        for(uint32_t p=0;p<call.argument_count;++p) {
            if(!(p%64)){XrXirStatus status=body_poll(control);if(status!=XR_XIR_OK)return status;}
            if(argument>=body->count)return XR_XIR_BAD_STRUCTURE;
            HirBodyUse actual=body->uses[argument];
            if(actual.signature.owner!=body||actual.signature.index!=row->signature.index||
                (p>=captured&&projection->source_arguments[p+prefix-captured]!=actual.source_value))return XR_XIR_BAD_STRUCTURE;
            argument=actual.next_argument;
        }
        if(argument!=UINT32_MAX)return XR_XIR_BAD_STRUCTURE;
    }
    if(row->index_group) {
        if(projection->source_argument_count!=3||!projection->source_arguments)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t p=0;p<3;++p)if(projection->source_arguments[p]!=row->expected_arguments[p])return XR_XIR_BAD_STRUCTURE;
    }
    if(row->has_operand&&(row->lent?projection->operand_storage:projection->source_operands[0])!=row->source_operand)return body_projection_failure(reason,"typed storage projection changed its first operand");
    if(row->has_second_operand&&projection->source_operands[1]!=row->second_operand)return body_projection_failure(reason,"typed storage projection changed its written value");
    if(row->has_immediate&&projection->immediate!=row->expected_immediate)return body_projection_failure(reason,"typed slot projection changed its location");
    if(row->binding.owner&&projection->has_instruction&&!row->initializes) {
        HirBodyBinding binding=body->bindings[row->binding.index];
        bool slot=binding.declaration.storage==XR_XIR_TYPED_BODY_SLOT||binding.declaration.storage==XR_XIR_TYPED_BODY_UNIT_SLOT;
        if(row->foreign_slot&&(row->binding_kind==XR_XIR_TYPED_BINDING_READ||row->binding_kind==XR_XIR_TYPED_BINDING_WRITE)) {
            uint32_t accessor=row->binding_kind==XR_XIR_TYPED_BINDING_READ?binding.declaration.reader:binding.declaration.writer;
            if(!accessor||!projection->has_call||projection->call.immediate!=(int64_t)(accessor-1))
                return body_projection_failure(reason,"typed history projection changed its received accessor");
            uint32_t count=row->binding_kind==XR_XIR_TYPED_BINDING_WRITE&&binding.declaration.logical!=XR_XIR_UNIT?1u:0u;
            if(projection->source_argument_count!=count||(count&&(!projection->source_arguments||
                projection->source_arguments[0]!=row->second_operand)))return body_projection_failure(reason,"typed history projection changed its stored value");
        } else if(slot&&(row->action.operation==XR_XIR_PLACE_READ||row->action.operation==XR_XIR_PLACE_WRITE||
            row->action.operation==XR_XIR_PLACE_INIT)) {
            if(projection->operand_operation!=XR_XIR_SLOT_PLACE||projection->operand_immediate!=binding.location||
                projection->operand_type!=binding.declaration.physical)return body_projection_failure(reason,"typed storage projection lost its actual module binding");
        }
    }
    if(row->defaulted) {
        if(row->signature.owner!=body||row->signature.index>=body->signatures.count)return XR_XIR_BAD_STRUCTURE;
        HirBodySignature call=((HirBodySignature *)body->signatures.items)[row->signature.index];
        XrXirStatus status=body_default_project(&call,row,projection,control);
        if(status!=XR_XIR_OK)return status;
    }
    if(row->has_selector&&projection->source_operands[1]!=row->selector)return XR_XIR_BAD_STRUCTURE;
    if(row->has_field&&projection->immediate!=(int64_t)row->field)return XR_XIR_BAD_STRUCTURE;
    if(row->binding.owner&&row->initializes&&body->bindings[row->binding.index].declared_function&&
        row->binding_kind!=XR_XIR_TYPED_BINDING_CAPTURE) {
        uint32_t function=body->bindings[row->binding.index].declared_function-1;
        XrXirStatus capture_status=body_declared_capture_projection(body,row,projection,control);
        if(capture_status!=XR_XIR_OK)return capture_status;
        if(!projection->has_instruction||projection->operation!=XR_XIR_FUNCTION_REF||
            projection->immediate!=(int64_t)function||projection->source_argument_count!=
                (*body->declarations.identities)[function].capture_count)
            return body_projection_failure(reason,"named function binding lost its actual closure declaration");
    }
    /* The emission coordinates and borrowed operands are consumed above.
     * Finish only needs proof that this distinct use was projected once. */
    row->projected=true;if(reason)*reason=NULL;return XR_XIR_OK;
}
XR_FUNC uint32_t xr_xir_typed_body_use_count(const XrXirTypedBody *body){return body?body->count:0;}
XR_FUNC bool xr_xir_typed_body_origin(const XrXirTypedBody *body,uint32_t use,XrXirTypedBodyOrigin *out) {
    if (!body || use >= body->count || !out)
        return false;
    *out = body->uses[use].origin;
    return true;
}
XR_FUNC bool xr_xir_typed_body_scope_origin(const XrXirTypedBody *body, uint32_t scope,
    XrXirTypedBodyScope *parent, XrXirTypedBodyOrigin *origin) {
    if (!body || scope >= body->scopes.count || !parent || !origin) return false;
    const HirBodyScope row = ((const HirBodyScope *)body->scopes.items)[scope];
    *parent = row.parent;
    *origin = row.origin;
    return true;
}
XR_FUNC bool xr_xir_typed_body_declared_scope(const XrXirTypedBody *body, XrXirTypedBodyUse use, XrXirTypedBodyScope *scope) {
    if (!body || use.owner != body || use.index >= body->count || !scope) return false;
    const HirBodyUse *row = &body->uses[use.index];
    *scope = (XrXirTypedBodyScope){0};
    if (!row->binding.owner || !row->initializes) return true;
    if (row->binding.owner != body || row->binding.index >= body->binding_count) return false;
    const XrXirTypedBindingInput *declaration = &body->bindings[row->binding.index].declaration;
    if (declaration->origin.function != UINT32_MAX) *scope = declaration->scope;
    return true;
}
