/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_conversion.c - Complete contextual conversion checking before emission
 */
#include "xhir_conversion.h"
#include "../types/xty_json_domain.h"
#include "../xir/xxir_generic.h"
#include "../types/xty_pool.h"
#include "../types/xty_data_union.h"
#include "../types/xty_class_hierarchy_internal.h"
#include "../xir/xxir_implementation.h"
#include "../xir/xxir_declarations.h"
#include "../xir/xxir_pointer.h"
#include "../types/xcompile_memory.h"
#include "../base/xchecks.h"

static XrXirStatus conversion_failure(const char **reason,XrXirStatus status,const char *message) {
    if (reason)
        *reason = message;
    return status;
}
static XrXirStatus conversion_poll(XrCompileRequestControl *control,const char **reason) {
    XrXirStatus status=control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
    return status==XR_XIR_OK?status:conversion_failure(reason,status,"source request interrupted");
}
static XrXirStatus conversion_contains(const XrXirTypes *types,XrXirType type,
    XrCompileRequestControl *control,uint32_t depth,bool *output,const char **reason) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if(!node) {*output=false;return XR_XIR_OK;}
    XrXirStatus status=conversion_poll(control,reason);if(status!=XR_XIR_OK)return status;
    if(depth>=128)return conversion_failure(reason,XR_XIR_BUDGET,"callable flow nesting exhausted");
    if(node->kind==XR_XIR_TYPE_CALLABLE) {*output=true;return XR_XIR_OK;}
    bool contains=false;
    status=conversion_contains(types,node->element,control,depth+1,&contains,reason);
    if(status!=XR_XIR_OK || contains) {*output=contains;return status;}
    for(uint32_t p=0;p<xr_xir_type_parameter_slots(node);++p) {
        status=conversion_contains(types,node->parameters[p].type,control,depth+1,&contains,reason);
        if(status!=XR_XIR_OK || contains) {*output=contains;return status;}
    }
    for(uint32_t a=0;a<node->nominal.argument_count;++a) {
        status=conversion_contains(types,node->nominal.arguments[a],control,depth+1,&contains,reason);
        if(status!=XR_XIR_OK || contains) {*output=contains;return status;}
    }
    *output=false;return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_hir_conversion_contains_callable(const XrXirTypes *types,XrXirType type,
    XrCompileRequestControl *control,bool *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!types || !output)return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"conversion type pool is missing");
    bool contains=false;XrXirStatus status=conversion_contains(types,type,control,0,&contains,reason);
    if (status == XR_XIR_OK)
        *output = contains;
    return status;
}
static XrXirStatus conversion_interface(const XrHirConversionContext *context,
    const XrHirInterfaceView *view,XrHirConversion *node,const char **reason) {
    const XrXirTypes *types=context->types;
    const XrXirTypeNode *target=xr_xir_type_node(types,node->target);
    const XrXirModule *module=context->proof?context->proof->module:NULL;
    const XrXirImplementationTable *table=module && module->declarations?module->declarations->implementations:NULL;
    if(!table || !table->records || module->types!=types || !xr_xir_type_is_enum(types,node->target) ||
        !types->nominals->declarations || !target || target->nominal.argument_count || view->type!=node->target ||
        !view->implementations || view->count<2 || !target->nominal.fields || target->nominal.field_count!=view->count ||
        !types->interfaces || !types->interfaces->declarations || view->requirement>=types->interfaces->count)
        return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"interface conversion has no closed witness set");
    const XrXirInterfaceDeclaration *owner=&types->interfaces->declarations[view->requirement];
    const XrXirNominalDeclaration *shape=&types->nominals->declarations[target->nominal.declaration];
    if(owner->exported || owner->parameter_count || owner->parent_count || shape->exported ||
        shape->variant_count!=view->count || !shape->variants || shape->field_count!=view->count || !shape->fields)
        return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"interface conversion lost its closed declaration");
    if(xr_xir_type_is_class(types,node->source))for(uint32_t v=0;v<view->count;++v) {
        XrXirStatus status=conversion_poll(context->control,reason);
        if(status!=XR_XIR_OK)return status;
        if(target->nominal.fields[v]!=node->source)continue;
        uint32_t index=view->implementations[v];
        const XrXirTypeNode *actual=xr_xir_type_node(types,node->source);
        if(shape->variants[v].field_begin!=v || shape->variants[v].field_count!=1 || shape->fields[v].type!=node->source ||
            index>=table->count || table->records[index].interface.declaration!=view->requirement ||
            table->records[index].interface.argument_count || actual->nominal.argument_count ||
            table->records[index].nominal_declaration!=actual->nominal.declaration)
            return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"interface conversion lost its witness");
        node->kind=XR_HIR_CONVERSION_INTERFACE;
        node->interface_variant=v;
        return XR_XIR_OK;
    }
    return conversion_failure(reason,XR_XIR_BAD_TYPE,"interface value requires a class already present in the inferred array");
}
XR_FUNC XrXirStatus xr_hir_conversion_check(const XrHirConversionContext *context,
    const XrHirConversionInput *input,XrHirConversion *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!context || !context->compile || !context->types || !input || !output)
        return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"contextual conversion input is missing");
    XrXirStatus status=conversion_poll(context->control,reason);if(status!=XR_XIR_OK)return status;
    XrHirConversion node={.origin=input->origin,.source=input->actual,.target=input->actual,
        .declared_bound=input->actual};
    XrXirType expected=input->expected;
    if(input->has_expected) {
        if(input->infer_result) {
            const XrXirTypeNode *wanted=xr_xir_callable_signature(context->types,expected);
            const XrXirTypeNode *provided=xr_xir_callable_signature(context->types,input->actual);
            if(!wanted || !provided)
                return conversion_failure(reason,XR_XIR_BAD_TYPE,"open callable result requires two callable types");
            XrXirTypeNode resolved=*wanted;resolved.result=provided->result;
            if(!context->intern)return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"conversion type interner is missing");
            status=context->intern(context->intern_owner,&resolved,&expected);
            if(status!=XR_XIR_OK)return conversion_failure(reason,status,"conversion result type could not be interned");
        }
        if(input->argument_bound && xr_xir_callable_signature(context->types,input->actual) &&
            xr_xir_callable_signature(context->types,expected)) {
            status=xr_xir_compile_callable_weakening(context->compile,context->types,input->actual,expected);
            if(status!=XR_XIR_OK)return conversion_failure(reason,status,"callback argument requires exact shape and an admitted advertised bound");
            node.kind=XR_HIR_CONVERSION_COPY;node.root=XR_HIR_CONVERSION_ROOT_ARGUMENT;node.declared_bound=expected;
        } else if(input->actual==expected) {
            if(!input->inferred && xr_xir_callable_signature(context->types,input->actual)) {
                status=xr_xir_compile_callable_weakening(context->compile,context->types,input->actual,expected);
                if(status!=XR_XIR_OK)return conversion_failure(reason,status,"fixed callable conversion requires its complete advertised shape");
                node.kind=XR_HIR_CONVERSION_CALLABLE;node.root=XR_HIR_CONVERSION_ROOT_FIXED;
            } else {
                bool contains=false;status=conversion_contains(context->types,input->actual,context->control,0,&contains,reason);
                if(status!=XR_XIR_OK)return status;
                if(contains) {node.kind=XR_HIR_CONVERSION_COPY;node.root=input->inferred?XR_HIR_CONVERSION_ROOT_INFERRED:XR_HIR_CONVERSION_ROOT_FIXED;}
            }
        } else {
            node.target=expected;
            const XrXirTypeNode *target=xr_xir_type_node(context->types,expected);
            if(input->interface_view) {
                status=conversion_interface(context,input->interface_view,&node,reason);
                if(status!=XR_XIR_OK)return status;
            } else if(expected==XR_XIR_JSON_VALUE) {
                if (input->explicit_json_value) {
                    if (xr_xir_json_inject_arm(context->types, input->actual) == XR_XIR_JSON_ARM_COUNT) {
                        uint32_t id = (uint32_t)input->actual;
                        if (id < XR_XIR_TYPE_PARAMETER_BASE || id >= XR_XIR_TYPE_PARAMETER_LIMIT)
                            return conversion_failure(reason, XR_XIR_UNSUPPORTED,
                                "JSON.value encoding for this argument type is not implemented");
                        const XrXirProofContext *proof = context->proof;
                        status = proof && proof->owner.kind == XR_XIR_CONTEXT_FUNCTION && !proof->owner.member ?
                            xr_xir_compile_json_encoding_bound(context->compile, proof->module,
                                proof->owner.declaration, input->actual) : XR_XIR_BAD_TYPE;
                        if (status != XR_XIR_OK)
                            return conversion_failure(reason, status,
                                "generic JSON encoding requires a declared JSON.Encodable bound");
                    }
                } else if (!xr_xir_json_implicit_scalar(input->actual)) {
                    return conversion_failure(reason, XR_XIR_BAD_TYPE, "JSON composite conversion requires explicit JSON.value");
                }
                node.kind=XR_HIR_CONVERSION_JSON;node.selected_member=input->actual;
            } else if(target && target->kind==XR_XIR_TYPE_DATA_UNION) {
                /* Two distinct union identities never convert, not even a
                 * subset into a superset: the hidden copy-and-retag would make
                 * cost depend on the spelling. `match` states the rebuild. */
                const XrXirTypeNode *source=xr_xir_type_node(context->types,input->actual);
                if(source && source->kind==XR_XIR_TYPE_DATA_UNION)
                    return conversion_failure(reason,XR_XIR_BAD_TYPE,
                        "E0329: a union value does not convert to another union implicitly; rebuild it with match, one arm per member");
                status=xr_xir_data_union_select(context->types,input->actual,expected,&node.selected_member);
                if(status!=XR_XIR_OK)return conversion_failure(reason,status,"E0352: expression type is not exactly an admitted data-union member");
                node.kind=XR_HIR_CONVERSION_DATA_UNION;
            } else if(xr_xir_class_is_subtype(context->types,input->actual,expected)) {
                if(input->move_expression)
                    return conversion_failure(reason,XR_XIR_UNSUPPORTED,"move conversion has no owned transfer recipe");
                node.kind=XR_HIR_CONVERSION_COPY;node.declared_bound=expected;
            } else if(xr_xir_type_is_nullable(context->types,expected)) {
                node.kind=XR_HIR_CONVERSION_NULLABLE;
                XrXirType element=xr_xir_nullable_element(context->types,expected);
                if(element!=input->actual) {
                    /* Only a named class ancestor view may precede injection.
                     * Never recurse into a second contextual conversion. */
                    if(!xr_xir_class_is_subtype(context->types,input->actual,element))
                        return conversion_failure(reason,XR_XIR_BAD_TYPE,"expression cannot satisfy its declared type");
                    if(input->move_expression)
                        return conversion_failure(reason,XR_XIR_UNSUPPORTED,"move conversion has no owned transfer recipe");
                    node.declared_bound=element;
                } else if(!input->inferred) {
                    status=conversion_contains(context->types,input->actual,context->control,0,&node.copy_nullable_element,reason);
                    if(status!=XR_XIR_OK)return status;
                }
            } else if(xr_xir_type_is_callable(context->types,expected) && xr_xir_type_is_callable(context->types,input->actual)) {
                const XrXirTypeNode *source = xr_xir_callable_signature(context->types, input->actual);
                uint32_t needs = xr_xir_callable_root_level(source->flags);
                if (needs > xr_xir_callable_root_level(target->flags))
                    return conversion_failure(reason, XR_XIR_BAD_TYPE, needs == 2 ?
                        "a main function value requires a main function type" :
                        "a pinned function value requires a pinned or main function type");
                status=xr_xir_compile_callable_weakening(context->compile,context->types,input->actual,expected);
                if(status!=XR_XIR_OK)return conversion_failure(reason,status,"callable conversion may only weaken its outer execution contract");
                node.kind=XR_HIR_CONVERSION_CALLABLE;node.root=input->inferred?XR_HIR_CONVERSION_ROOT_INFERRED:XR_HIR_CONVERSION_ROOT_FIXED;
            } else if(xr_xir_pointer_writable(context->types,input->actual) &&
                xr_xir_type_is_pointer(context->types,expected) && !xr_xir_pointer_writable(context->types,expected)) {
                node.kind=XR_HIR_CONVERSION_POINTER;
            } else if(expected==XR_XIR_ERROR) {
                if(!context->proof)return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"Error conversion declaration proof is missing");
                status=xr_xir_compile_type_markers_prove(context->compile,context->proof,input->actual,XR_XIR_CONSTRAINT_ERROR);
                if(status!=XR_XIR_OK)return conversion_failure(reason,status,"Error conversion requires an enum proof");
                node.kind=XR_HIR_CONVERSION_ERROR;
            } else {
                if(!(input->actual==XR_XIR_F32 && expected==XR_XIR_F64) &&
                    (!xr_xir_type_is_integer(input->actual) || !xr_xir_type_is_integer(expected) ||
                     xr_xir_integer_signed(input->actual)!=xr_xir_integer_signed(expected) ||
                     xr_xir_integer_bits(input->actual)>xr_xir_integer_bits(expected)))
                    return conversion_failure(reason,XR_XIR_BAD_TYPE,"expression cannot satisfy its declared type");
                node.kind=XR_HIR_CONVERSION_NUMBER;
            }
        }
    }
    status=conversion_poll(context->control,reason);if(status!=XR_XIR_OK)return status;
    *output=node;return XR_XIR_OK;
}
XR_FUNC XrXirInstruction xr_hir_conversion_instruction(const XrHirConversion *node,uint32_t operand) {
    XR_CHECK(node && node->kind>XR_HIR_CONVERSION_IDENTITY && node->kind<=XR_HIR_CONVERSION_JSON,
        "conversion HIR must be fully typed before lowering");
    static const XrXirOp operations[]={XR_XIR_INVALID,XR_XIR_COPY,XR_XIR_NULLABLE_SOME,
        XR_XIR_FUNCTION_WEAKEN,XR_XIR_ERROR_ERASE,XR_XIR_CONVERT_NUMBER,XR_XIR_PTR_READONLY,XR_XIR_DATA_UNION_INJECT,XR_XIR_JSON_VALUE_INJECT};
    uint32_t payload=node->kind==XR_HIR_CONVERSION_NULLABLE && node->source==XR_XIR_UNIT?0:operand;
    return (XrXirInstruction){operations[node->kind],node->target,{payload,0},{0},0,{0}};
}

XR_FUNC XrXirStatus xr_hir_json_null_check(XrHirConversionOrigin origin,bool expected,
    XrXirType type,XrCompileRequestControl *control,XrXirInstruction *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!output || !origin.node_id)return conversion_failure(reason,XR_XIR_BAD_STRUCTURE,"JSON null source identity is missing");
    XrXirStatus status=conversion_poll(control,reason);if(status!=XR_XIR_OK)return status;
    if(!expected || type!=XR_XIR_JSON_VALUE)return conversion_failure(reason,XR_XIR_BAD_TYPE,"JSON null requires its exact folded domain");
    *output=(XrXirInstruction){.op=XR_XIR_JSON_NULL,.type=XR_XIR_JSON_VALUE};return XR_XIR_OK;
}
