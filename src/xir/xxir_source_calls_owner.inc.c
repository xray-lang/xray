/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_calls_owner.inc.c - Own canonical call observations after producer death
 */
#include "xxir_source_integer_bit_contract.h"

static bool query_call_callable(const XrXirSourceSnapshot *snapshot,uint32_t declaration) {
    if(!declaration||declaration>snapshot->view.declaration_count)return false;
    const XrXirSourceDeclaration *decl=&snapshot->view.declarations[declaration-1];
    return decl->kind==XR_XIR_SOURCE_FUNCTION||(decl->kind==XR_XIR_SOURCE_MEMBER&&
        snapshot->syntax.declarations[declaration-1].role==XR_XIR_SOURCE_SYNTAX_METHOD);
}
static bool query_call_contains(XrXirSourceRange outer,XrXirSourceRange inner) {
    return outer.module==inner.module&&
        (inner.line>outer.line||(inner.line==outer.line&&inner.column>=outer.column))&&
        (inner.end_line<outer.end_line||(inner.end_line==outer.end_line&&inner.end_column<=outer.end_column));
}
static XrXirStatus query_call_functions(SourceQueryCopy *copy,const XrXirSourceCalls *calls,
    unsigned char *receivers) {
    const XrXirSourceView *view=&copy->snapshot->view;
    for(uint32_t i=0;i<calls->declaration_count;++i) {
        if(!((copy)->status == XR_XIR_OK))return copy->status;
        /* Syntax admission already proved the parent is a non-static method. */
        if(copy->snapshot->syntax.declarations[i].role==XR_XIR_SOURCE_SYNTAX_RECEIVER) {
            uint32_t parent=view->declarations[i].parent;
            if(receivers[parent-1])return XR_XIR_BAD_STRUCTURE;
            receivers[parent-1]=1;
        }
        const XrXirSourceFunctionRange *fact=&calls->functions[i];
        XrXirSourceRange range=fact->range;
        if(!fact->known) {
            if(range.module||range.line||range.column||range.end_line||range.end_column)return XR_XIR_BAD_STRUCTURE;
            continue;
        }
        if(!query_call_callable(copy->snapshot,i+1)||copy->snapshot->syntax.declarations[i].role==XR_XIR_SOURCE_SYNTAX_NONE||
            range.module>=view->module_count||
            range.module!=view->declarations[i].range.module||range.line<=0||range.column<=0||
            range.end_line<range.line||range.end_column<=0||
            (range.end_line==range.line&&range.end_column<=range.column))return XR_XIR_BAD_STRUCTURE;
        const XrXirSourceDeclarationSyntax *syntax=&copy->snapshot->syntax.declarations[i];
        if((syntax->role==XR_XIR_SOURCE_SYNTAX_NAME||syntax->role==XR_XIR_SOURCE_SYNTAX_METHOD)&&
            !query_call_contains(range,syntax->name))return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
static XrXirStatus query_call_signature_type(SourceQueryCopy *copy,XrXirSourceType type) {
    const XrXirSourceView *view=&copy->snapshot->view;
    if(!((copy)->status == XR_XIR_OK))return copy->status;
    if(!type.known||type.generic_owner>view->declaration_count)return XR_XIR_BAD_TYPE;
    uint32_t parameters=0;
    if(type.generic_owner) {
        const XrXirSourceDeclaration *owner=&view->declarations[type.generic_owner-1];
        if(owner->kind!=XR_XIR_SOURCE_TYPE&&!query_call_callable(copy->snapshot,type.generic_owner))return XR_XIR_BAD_TYPE;
        parameters=owner->generic_parameter_count;
        if(!parameters)return XR_XIR_BAD_TYPE;
    }
    XrXirTypes empty={0};
    return xr_xir_compile_type_expression_shape(&copy->snapshot->context,view->types?view->types:&empty,type.type,parameters);
}
static bool query_call_text_equal(SourceQueryCopy *copy,const char *a,const char *b) {
    if(!a||!b)return false;
    for(size_t i=0;;++i) {
        if(!((copy)->status == XR_XIR_OK)||a[i]!=b[i])return false;
        if(!a[i])return true;
    }
}
static const XrNativeMemberDeclaration *query_call_native(SourceQueryCopy *copy,uint32_t target) {
    const XrXirSourceView *view=&copy->snapshot->view;
    if(!target||target>view->declaration_count)return NULL;
    const XrXirSourceDeclaration *callee=&view->declarations[target-1];
    if(callee->kind!=XR_XIR_SOURCE_MEMBER||!callee->native_identity||!callee->parent||callee->parent>view->declaration_count)return NULL;
    const XrXirSourceDeclaration *owner=&view->declarations[callee->parent-1];
    if(owner->kind!=XR_XIR_SOURCE_TYPE||(owner->native_identity!=XR_NATIVE_DECLARATION_ARRAY&&
        owner->native_identity!=XR_NATIVE_DECLARATION_STRING&&owner->native_identity!=XR_NATIVE_DECLARATION_INTEGER)||
        owner->range.module>=view->module_count||callee->range.module!=owner->range.module)return NULL;
    const XrNativeTypeDeclaration *declaration=xr_native_declaration_by_id(owner->native_identity);
    if(!query_call_text_equal(copy,owner->name,declaration->name)||owner->range.line!=(int)declaration->line||
        owner->range.column!=(int)declaration->column||owner->generic_parameter_count!=declaration->parameter_count)return NULL;
    const XrNativeMemberDeclaration *member=xr_native_declaration_member(declaration,callee->name);
    if(
        !member||member->id!=callee->native_identity||!member->is_method||
        member->operation==XR_NATIVE_OPERATION_NONE||
        member->parameter_count!=callee->parameter_count||callee->range.line!=(int)member->line||
        callee->range.column!=(int)member->column)return NULL;
    size_t name_bytes=query_length(copy,member->name),owner_bytes=query_length(copy,declaration->name);
    if(!name_bytes||!owner_bytes||callee->range.end_line!=callee->range.line||owner->range.end_line!=owner->range.line||
        (uint64_t)callee->range.end_column!=(uint64_t)member->column+name_bytes-1||
        (uint64_t)owner->range.end_column!=(uint64_t)declaration->column+owner_bytes-1)return NULL;
    const XrXirSourceQueryModule *module=&view->modules[owner->range.module];
    if(!query_call_text_equal(copy,module->identity,declaration->identity)||
        !query_call_text_equal(copy,module->path,declaration->source_path)||
        !query_call_text_equal(copy,callee->signature,member->signature)||
        !((copy)->status == XR_XIR_OK)||
        memcmp(&module->fingerprint,&declaration->source_fingerprint,sizeof(module->fingerprint)))return NULL;
    return member;
}
#include "xxir_source_core_calls_owner.inc.c"
static XrXirStatus query_call_signature(SourceQueryCopy *copy,const XrXirSourceCall *call,
    const unsigned char *receiver_index) {
    const XrXirSourceCallSignature *signature=&call->signature;
    if(!signature->known) {
        return signature->parameters||signature->parameter_count||signature->receiver_count||signature->result.type||
            signature->result.generic_owner||signature->result.known||signature->type_parameters||
            signature->type_parameter_count||signature->type_parameter_owner||signature->owner_type.known||
            signature->owner_type.type||signature->owner_type.generic_owner||signature->parameter_flags||
            signature->callable.known||signature->callable.type||signature->callable.generic_owner?XR_XIR_BAD_STRUCTURE:XR_XIR_OK;
    }
    const XrXirSourceView *view=&copy->snapshot->view;
    if((!!signature->type_parameters!=!!signature->type_parameter_count)||
        (!!signature->type_parameter_owner!=!!signature->type_parameter_count)||
        signature->type_parameter_owner>view->declaration_count||signature->type_parameter_count>65536)
        return XR_XIR_BAD_STRUCTURE;
    if(signature->type_parameter_owner&&view->declarations[signature->type_parameter_owner-1].generic_parameter_count!=
        signature->type_parameter_count)return XR_XIR_BAD_STRUCTURE;
    if(signature->type_parameter_owner) {
        uint32_t owner=call->body,remaining=view->declaration_count;
        while(owner&&owner<=view->declaration_count&&owner!=signature->type_parameter_owner&&remaining--) {
            if(!((copy)->status == XR_XIR_OK))return copy->status;
            owner=view->declarations[owner-1].generic_parent;
        }
        if(owner!=signature->type_parameter_owner)return XR_XIR_BAD_STRUCTURE;
    }
    for(uint32_t p=0;p<signature->type_parameter_count;++p) {
        if(query_length(copy,signature->type_parameters[p])<2)
            return copy->status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:copy->status;
    }
    if(signature->parameter_count>65536||
        (!!signature->parameters!=!!signature->parameter_count)||signature->receiver_count>1||
        signature->receiver_count>signature->parameter_count)return XR_XIR_BAD_STRUCTURE;
    if(call->reference==UINT32_MAX) {
        if(!signature->callable.known||signature->receiver_count||signature->owner_type.known||
            signature->owner_type.type||signature->owner_type.generic_owner)return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status=query_call_signature_type(copy,signature->callable);
        if(status!=XR_XIR_OK)return status;
        const XrXirTypeNode *actual=xr_xir_callable_signature(view->types,signature->callable.type);
        if(!actual||actual->parameter_count!=signature->parameter_count||actual->result!=signature->result.type||
            signature->result.generic_owner!= (xr_xir_type_span(view->types,actual->result)?signature->callable.generic_owner:0))return XR_XIR_BAD_TYPE;
        status=query_call_signature_type(copy,signature->result);
        if(status!=XR_XIR_OK)return status;
        bool rest=(actual->flags&XR_XIR_CALLABLE_REST)!=0;
        if(!!signature->parameter_flags!=rest)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t p=0;p<actual->parameter_count;++p) {
            if(!((copy)->status==XR_XIR_OK))return copy->status;
            XrXirType type=actual->parameters[p].type;
            if(xr_xir_type_is_cell(view->types,type))type=xr_xir_cell_element(view->types,type);
            if(!signature->parameters[p].known||signature->parameters[p].type!=type||
                signature->parameters[p].generic_owner!=(xr_xir_type_span(view->types,type)?signature->callable.generic_owner:0)||
                (rest&&signature->parameter_flags[p]!=(p+1==actual->parameter_count?XR_XIR_SOURCE_CALL_VARIADIC:0)))return XR_XIR_BAD_TYPE;
        }
        return XR_XIR_OK;
    }
    if(call->reference>=view->reference_count||signature->callable.known||signature->callable.type||
        signature->callable.generic_owner)return XR_XIR_BAD_STRUCTURE;
    uint32_t target=view->references[call->reference].target;
    const XrNativeMemberDeclaration *native=NULL;
    if(target&&target<=view->declaration_count&&view->declarations[target-1].kind==XR_XIR_SOURCE_MEMBER&&
        view->declarations[target-1].native_identity) {
        native=query_call_native(copy,target);if(copy->status!=XR_XIR_OK)return copy->status;
        if(!native)return XR_XIR_BAD_STRUCTURE;
    } else if(!query_call_callable(copy->snapshot,target)||
        (target&&target<=view->declaration_count&&view->declarations[target-1].native_identity)) {
        XrXirStatus core=query_call_core(copy,target);if(core!=XR_XIR_OK)return core;
    }
    const XrXirSourceDeclaration *callee=&view->declarations[target-1];
    if(callee->id!=target||signature->parameter_count!=callee->parameter_count)return XR_XIR_BAD_STRUCTURE;
    uint32_t receivers=receiver_index[target-1];
    if(callee->checked_receiver_count) {
        if(!((copy)->status == XR_XIR_OK))return copy->status;
        if(callee->checked_receiver_count!=1||receivers||callee->kind!=XR_XIR_SOURCE_FUNCTION||
            copy->snapshot->syntax.declarations[callee->id-1].role!=XR_XIR_SOURCE_SYNTAX_NONE||
            callee->range.line||callee->range.column||callee->range.end_line||callee->range.end_column||
            !callee->parent||callee->parent>view->declaration_count||
            view->declarations[callee->parent-1].kind!=XR_XIR_SOURCE_TYPE)return XR_XIR_BAD_STRUCTURE;
        if(!signature->owner_type.known)return XR_XIR_BAD_TYPE;
        receivers=callee->checked_receiver_count;
    }
    /* A member of a built-in type may run a function of the library, which declares the receiver by name. */
    bool runs_member=signature->receiver_count&&!receivers&&callee->kind==XR_XIR_SOURCE_FUNCTION&&
        !(callee->parent&&callee->parent<=view->declaration_count&&
            view->declarations[callee->parent-1].kind==XR_XIR_SOURCE_TYPE);
    if(!runs_member&&receivers!=signature->receiver_count)return XR_XIR_BAD_STRUCTURE;
    if(native) {
        uint32_t owner=view->declarations[callee->parent-1].native_identity;
        bool receiver=owner==XR_NATIVE_DECLARATION_ARRAY?xr_xir_type_is_array(view->types,signature->owner_type.type):
            owner==XR_NATIVE_DECLARATION_STRING&&signature->owner_type.type==XR_XIR_STRING;
        if(owner==XR_NATIVE_DECLARATION_INTEGER) {
            XrXirType type=signature->owner_type.type;
            XrXirType result=signature->result.type,argument=XR_XIR_I64;
            if(source_integer_own_operation(native->operation)) {
                argument=type;
                receiver=xr_native_shape_is(native->result,XR_NATIVE_SHAPE_SELF)?result==type:
                    xr_native_shape_is(native->result,XR_NATIVE_SHAPE_NULLABLE)?xr_xir_nullable_element(view->types,result)==type:
                    source_overflowing_type_of(view->types,result,type);
            } else receiver=source_integer_bit_operation(native->operation)&&
                result==(xr_native_shape_is(native->result,XR_NATIVE_SHAPE_SELF)?type:XR_XIR_I64);
            receiver=receiver&&xr_xir_type_is_integer(type)&&
                (!signature->parameter_count||signature->parameters[0].type==argument);
        }
        if(!signature->owner_type.known||!receiver||
            (!!signature->parameter_flags!=!!signature->parameter_count))return XR_XIR_BAD_TYPE;
    }
    bool rest=!native&&(callee->flags&XR_XIR_SOURCE_DECL_REST);
    if(!native&&!!signature->parameter_flags!=rest)return XR_XIR_BAD_STRUCTURE;
    if(rest&&(!signature->parameter_count||signature->receiver_count||callee->native_identity||
        !xr_xir_type_is_array(view->types,signature->parameters[signature->parameter_count-1].type)))return XR_XIR_BAD_TYPE;
    if(signature->owner_type.known) {
        if(!callee->parent||callee->parent>view->declaration_count||view->declarations[callee->parent-1].kind!=XR_XIR_SOURCE_TYPE||
            (signature->owner_type.generic_owner&&signature->owner_type.generic_owner!=signature->type_parameter_owner))return XR_XIR_BAD_TYPE;
        XrXirStatus owner=query_call_signature_type(copy,signature->owner_type);if(owner!=XR_XIR_OK)return owner;
    } else if(signature->owner_type.type||signature->owner_type.generic_owner)return XR_XIR_BAD_TYPE;
    if(signature->result.generic_owner&&signature->result.generic_owner!=signature->type_parameter_owner)return XR_XIR_BAD_TYPE;
    XrXirStatus status=query_call_signature_type(copy,signature->result);
    for(uint32_t p=0;p<signature->parameter_count&&status==XR_XIR_OK;++p) {
        if(rest&&signature->parameter_flags[p]!=(p+1==signature->parameter_count?XR_XIR_SOURCE_CALL_VARIADIC:0))
            return XR_XIR_BAD_STRUCTURE;
        if(native) {
            if(!((copy)->status == XR_XIR_OK))return copy->status;
            uint32_t expected=(native->parameters[p].optional?XR_XIR_SOURCE_CALL_OPTIONAL:0)|
                (native->parameters[p].variadic?XR_XIR_SOURCE_CALL_VARIADIC:0);
            if(signature->parameter_flags[p]!=expected)return XR_XIR_BAD_STRUCTURE;
        }
        if(signature->parameters[p].generic_owner&&signature->parameters[p].generic_owner!=signature->type_parameter_owner)
            return XR_XIR_BAD_TYPE;
        status=query_call_signature_type(copy,signature->parameters[p]);
    }
    return status;
}
static XrXirStatus query_call_argument_bindings(const XrXirSourceCall *call) {
    if(!call->argument_binding_known)
        return call->argument_formals||call->argument_count?XR_XIR_BAD_STRUCTURE:XR_XIR_OK;
    if(!call->signature.known||call->argument_count>65536||
        (!!call->argument_formals!=!!call->argument_count))return XR_XIR_BAD_STRUCTURE;
    for(uint32_t a=0;a<call->argument_count;++a) {
        uint32_t formal=call->argument_formals[a];
        if(formal!=UINT32_MAX&&(formal<call->signature.receiver_count||formal>=call->signature.parameter_count))
            return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
static XrXirStatus query_call_items(SourceQueryCopy *copy,const XrXirSourceCalls *calls,
    const unsigned char *receiver_index) {
    const XrXirSourceSnapshot *snapshot=copy->snapshot;
    const XrXirSourceView *view=&snapshot->view;
    uint32_t next=0;
    for(uint32_t i=0;i<calls->count;++i) {
        if(!((copy)->status == XR_XIR_OK))return copy->status;
        const XrXirSourceCall *call=&calls->items[i];
        if(!query_syntax_range(view,call->range,!call->selection_known)||(call->body&&
            (!query_call_callable(snapshot,call->body)||call->module_initializer||
                view->declarations[call->body-1].range.module!=call->range.module)))return XR_XIR_BAD_STRUCTURE;
        uint32_t caller=call->body&&snapshot->syntax.declarations[call->body-1].role!=XR_XIR_SOURCE_SYNTAX_NONE?call->body:0;
        if(call->caller!=caller)return XR_XIR_BAD_STRUCTURE;
        if(call->caller&&call->selection_known&&calls->functions[call->caller-1].known&&
            !query_call_contains(calls->functions[call->caller-1].range,call->range))return XR_XIR_BAD_STRUCTURE;
        XrXirStatus signature=query_call_signature(copy,call,receiver_index);if(signature!=XR_XIR_OK)return signature;
        signature=query_call_argument_bindings(call);if(signature!=XR_XIR_OK)return signature;
        if(call->reference==UINT32_MAX)continue;
        while(next<view->reference_count&&view->references[next].access!=XR_XIR_SOURCE_CALL) {
            if(!((copy)->status == XR_XIR_OK))return copy->status;
            ++next;
        }
        if(call->reference!=next||next>=view->reference_count)return XR_XIR_BAD_STRUCTURE;
        XrXirSourceRange selection=snapshot->syntax.references[next];
        if(call->range.module!=selection.module||call->selection_known!=query_syntax_range(view,selection,false)||
            (call->selection_known&&!query_syntax_same_range(call->range,selection)))return XR_XIR_BAD_STRUCTURE;
        ++next;
    }
    while(next<view->reference_count) {
        if(!((copy)->status == XR_XIR_OK))return copy->status;
        if(view->references[next++].access==XR_XIR_SOURCE_CALL)return XR_XIR_BAD_STRUCTURE;
    }
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_calls_copy(XrXirSourceSnapshot *snapshot,const XrXirSourceCalls *calls) {
    if(!snapshot||!calls||snapshot->calls_ready||!snapshot->syntax_ready||
        calls->declaration_count!=snapshot->view.declaration_count||
        (!!calls->functions!=!!calls->declaration_count)|| (!!calls->items!=!!calls->count))return XR_XIR_BAD_STRUCTURE;
    SourceQueryCopy copy={snapshot,XR_XIR_OK};
    SourceQueryMemory *previous=snapshot->memory;
    XrXirSourceCalls owned=*calls;
    /* The first declaration_count bytes of the zeroed function table hold the
     * temporary receiver index until we copy the ranges for publication. */
    void *functions=query_allocate(&copy,calls->declaration_count,sizeof(*calls->functions));
    if(copy.status==XR_XIR_OK)copy.status=query_call_functions(&copy,calls,functions);
    if(copy.status==XR_XIR_OK)copy.status=query_call_items(&copy,calls,functions);
    if(copy.status==XR_XIR_OK&&functions)
        memcpy(functions,calls->functions,calls->declaration_count*sizeof(*calls->functions));
    owned.functions=functions;
    owned.items=query_copy(&copy,calls->items,calls->count,sizeof(*calls->items));
    if(copy.status==XR_XIR_OK)for(uint32_t i=0;i<calls->count&&copy.status==XR_XIR_OK;++i) {
        const XrXirSourceCallSignature *signature=&calls->items[i].signature;
        if(!((&copy)->status == XR_XIR_OK))break;
        ((XrXirSourceCall *)owned.items)[i].argument_formals=query_copy(&copy,calls->items[i].argument_formals,
            calls->items[i].argument_count,sizeof(*calls->items[i].argument_formals));
        XrXirSourceCallSignature value=*signature;
        value.parameters=query_copy(&copy,signature->parameters,signature->parameter_count,sizeof(*signature->parameters));
        const char **names=query_allocate(&copy,signature->type_parameter_count,sizeof(*names));
        for(uint32_t p=0;names&&p<signature->type_parameter_count&&copy.status==XR_XIR_OK;++p)
            names[p]=query_string(&copy,signature->type_parameters[p]);
        value.type_parameters=names;
        value.parameter_flags=query_copy(&copy,signature->parameter_flags,
            signature->parameter_flags?signature->parameter_count:0,sizeof(*signature->parameter_flags));
        if(copy.status==XR_XIR_OK)((XrXirSourceCall *)owned.items)[i].signature=value;
    }
    (void)((&copy)->status == XR_XIR_OK);
    if(copy.status!=XR_XIR_OK) {
        while(snapshot->memory!=previous) {SourceQueryMemory *next=snapshot->memory->next;xr_compile_resources_free(snapshot->memory);snapshot->memory=next;}
        return copy.status;
    }
    snapshot->calls=owned;snapshot->calls_ready=true;return XR_XIR_OK;
}
XR_FUNC const XrXirSourceCalls *xr_xir_compile_source_snapshot_calls(const XrXirSourceSnapshot *snapshot) {
    return snapshot&&snapshot->calls_ready?&snapshot->calls:NULL;
}
