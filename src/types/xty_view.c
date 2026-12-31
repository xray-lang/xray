/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_view.c - Finite borrowed storage and declared return shapes
 *
 * KEY CONCEPT:
 *   Earlier descriptor edges propagate borrowed leaves without expanding a DAG.
 */
#include "xty_view_internal.h"
#include "xcompile_memory.h"

static uint8_t view_slice_permission(const XrXirTypeNode *node) {
    if (node->kind==XR_XIR_TYPE_SLICE) return XR_XIR_VIEW_SHARED;
    if (node->kind==XR_XIR_TYPE_MUT_SLICE) return XR_XIR_VIEW_MUTABLE;
    return 0;
}

/* The descriptor pass has already checked every edge and payload. A single
 * ascending walk visits each physical Tuple edge once, including shared DAGs. */
static XrXirStatus view_flags_build_mode(const XrXirCompileContext *context,
    const XrXirTypes *types,uint8_t **output,bool pointers) {
    *output=NULL;
    if (!types) return XR_XIR_OK;
    if (!!types->count!=!!types->nodes) return XR_XIR_BAD_STRUCTURE;
    bool present=false;
    for (uint32_t i=0;i<types->count;++i) {

        present|=view_slice_permission(types->nodes+i) ||
            (pointers && view_pointer(types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i)));
    }
    if (!present) return XR_XIR_OK;
    if (types->count>context->limits.frame_bytes) return XR_XIR_BUDGET;
    XrXirStatus status=XR_XIR_OK;
    uint8_t *flags=xir_compile_calloc(context,types->count,sizeof(*flags),&status);
    if (!flags) return status;
    for (uint32_t i=0;i<types->count && status==XR_XIR_OK;++i) {

        const XrXirTypeNode *node=&types->nodes[i];
        uint8_t permission=view_slice_permission(node);
        if (permission) flags[i]=(uint8_t)(permission|4u);
        else if (pointers && view_pointer(types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i)))
            flags[i]=XR_XIR_VIEW_SHARED|4u;
        else if (node->kind==XR_XIR_TYPE_NULLABLE) flags[i]=(uint8_t)(view_flags_at(types,flags,node->element)|
            (view_leaves_at(types,flags,node->element)<<2));
        else if (node->kind==XR_XIR_TYPE_TUPLE)
            for (uint32_t p=0;p<node->parameter_count;++p) {

                flags[i]|=(uint8_t)view_flags_at(types,flags,node->parameters[p].type);
                uint32_t leaves=(flags[i]>>2)+view_leaves_at(types,flags,node->parameters[p].type);
                flags[i]=(uint8_t)((flags[i]&3u)|((leaves>1?2u:leaves)<<2));
            }
    }
    if (status==XR_XIR_OK) *output=flags;else xr_compile_resources_free(flags);
    return status;
}
static XrXirStatus view_flags_build(const XrXirCompileContext *context,
    const XrXirTypes *types,uint8_t **output) {
    return view_flags_build_mode(context,types,output,false);
}
XR_FUNC XrXirStatus xir_compile_view_static_flags_new(const XrXirCompileContext *context,
    const XrXirTypes *types,uint8_t **output) {
    if (!xir_compile_context_valid(context) || !output || *output) return XR_XIR_BAD_STRUCTURE;
    return view_flags_build_mode(context,types,output,true);
}
XR_FUNC XrXirStatus xir_compile_view_flags_new(const XrXirCompileContext *context,
    const XrXirTypes *types,uint8_t **output) {
    if (!xir_compile_context_valid(context) || !output || *output) return XR_XIR_BAD_STRUCTURE;
    return view_flags_build(context,types,output);
}

typedef struct ViewSources {uint32_t count,last;} ViewSources;
/* Parameter P can lend what a function returns if it is a ref or holds a view. */
static void view_source_add(ViewSources *sources,uint32_t p,bool reference,uint32_t leaves) {
    if (reference) leaves=1;
    if (!leaves) return;
    sources->count=sources->count || leaves>1 ? 2u : 1u;sources->last=p;
}
XR_FUNC uint32_t xir_view_result_source(const XrXirTypes *types,const uint8_t *flags,
    XrXirViewSignature signature,uint32_t *sources) {
    const uint32_t receiver=signature.captures;
    ViewSources found={0,UINT32_MAX};
    for (uint32_t p=receiver+(signature.receiver?1u:0u);p<signature.count;++p) {
        const XrXirType type=signature.parameters[p];
        view_source_add(&found,p,xr_xir_type_is_cell(types,type),view_leaves_at(types,flags,type));
    }
    if (!found.count && signature.receiver && !signature.pointer && receiver<signature.count) found=(ViewSources){1,receiver};
    *sources=found.count;return found.last;
}
XR_FUNC XrXirStatus xir_view_return_candidate(
    const XrXirTypes *types,const uint8_t *flags,const XrXirTypeNode *node,uint32_t *output) {
    const uint32_t result=view_flags_at(types,flags,node->result);
    const bool receiver=(node->flags&XR_XIR_CALLABLE_LENDS_RECEIVER)!=0;
    *output=XR_XIR_VIEW_NO_SOURCE;
    if (!result) return receiver ? XR_XIR_BAD_TYPE : XR_XIR_OK;
    ViewSources found={0,UINT32_MAX};
    for (uint32_t p=0;p<node->parameter_count;++p)
        view_source_add(&found,p,node->parameters[p].mode==XR_PARAM_REF,view_leaves_at(types,flags,node->parameters[p].type));
    if (receiver) {
        *output=XR_XIR_VIEW_OF_RECEIVER;return found.count || (result&XR_XIR_VIEW_MUTABLE) ? XR_XIR_BAD_TYPE : XR_XIR_OK;
    }
    if (!found.count && view_pointer_result(types,node->result)) {*output=XR_XIR_VIEW_UNBOUND;return XR_XIR_OK;}
    if (found.count!=1) return XR_XIR_BAD_TYPE;
    const XrXirCallableParameter *lender=&node->parameters[found.last];
    const uint32_t permission=lender->mode==XR_PARAM_REF ? XR_XIR_VIEW_MUTABLE : view_flags_at(types,flags,lender->type);
    if ((result&XR_XIR_VIEW_MUTABLE) && !(permission&XR_XIR_VIEW_MUTABLE)) return XR_XIR_BAD_TYPE;
    *output=found.last;return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_view_types_verify(const XrXirCompileContext *context,const XrXirTypes *types) {
    uint8_t *flags=NULL;
    XrXirStatus status=view_flags_build(context,types,&flags);
    if (status!=XR_XIR_OK || !flags) return status;
    for (uint32_t i=0;i<types->count && status==XR_XIR_OK;++i) {

        const XrXirTypeNode *node=&types->nodes[i];
        if (node->kind==XR_XIR_TYPE_CALLABLE) {
            for(uint32_t p=0;p<node->parameter_count;++p)
                if(node->parameters[p].mode==XR_PARAM_MOVE && view_flags_at(types,flags,node->parameters[p].type)) {
                    status=XR_XIR_BAD_TYPE;break;
                }
            if(status!=XR_XIR_OK)break;
            uint32_t candidate;
            status=xir_view_return_candidate(types,flags,node,&candidate);
        } else if (node->kind==XR_XIR_TYPE_NOMINAL) {
            for (uint32_t a=0;a<node->nominal.argument_count && status==XR_XIR_OK;++a) {
                if (view_flags_at(types,flags,node->nominal.arguments[a])) status=XR_XIR_BAD_TYPE;
            }
            for (uint32_t f=0;f<node->nominal.field_count && status==XR_XIR_OK;++f) {
                if (view_flags_at(types,flags,node->nominal.fields[f])) status=XR_XIR_BAD_TYPE;
            }
        } else if (node->kind!=XR_XIR_TYPE_TUPLE && node->kind!=XR_XIR_TYPE_NULLABLE) {
            if (view_flags_at(types,flags,node->element) || view_flags_at(types,flags,node->result))
                status=XR_XIR_BAD_TYPE;
        }
    }
    xr_compile_resources_free(flags);return status;
}

XR_FUNC XrXirStatus xr_xir_compile_view_type_flags(const XrXirCompileContext *context,
    const XrXirTypes *types,XrXirType type,uint32_t *output) {
    if (!xir_compile_context_valid(context) || !output) return XR_XIR_BAD_STRUCTURE;

    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if (!node || (node->kind!=XR_XIR_TYPE_TUPLE && node->kind!=XR_XIR_TYPE_NULLABLE)) {
        /* In an admitted pool only these two composites propagate a borrowed
         * leaf. A direct slice needs no table but keeps its descriptor bound. */
        uint8_t permission=node ? view_slice_permission(node) : 0;
        if (permission && types->count>context->limits.frame_bytes) return XR_XIR_BUDGET;
        *output=permission;
        return XR_XIR_OK;
    }
    uint8_t *flags=NULL;
    XrXirStatus status=view_flags_build(context,types,&flags);
    if (status==XR_XIR_OK) *output=view_flags_at(types,flags,type);
    xr_compile_resources_free(flags);return status;
}
