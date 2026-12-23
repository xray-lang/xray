/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_inference.c - One bounded incremental evidence collector
 *
 * KEY CONCEPT:
 *   Each value is observed once; exact matching and complete finalization precede
 *   publication, while partial known shapes can guide a later expression.
 */
#include "xxir_type_inference.h"
#include "xxir_view_types_internal.h"
#include "../types/xcompile_memory.h"
#include "../base/xmalloc.h"
#include <string.h>
typedef struct InferenceTask {
    struct InferenceTask *next;
    XrXirInferencePair pair;
    uint32_t depth;
} InferenceTask;
typedef struct InferenceObservation {
    struct InferenceObservation *next;
    XrXirInferencePair pair;
} InferenceObservation;
struct XrXirInferenceState {
    XrXirCompileContext context;
    XrXirType *arguments;
    uint32_t *kinds;
    unsigned char *solved;
    uint32_t prefix_count, count, caller_count;
    InferenceObservation *first, *last;
    XrXirStatus status;
    bool finalized;
    XrXirInferenceUnionOwner union_owner;
};
typedef struct InferenceWalk {
    XrXirInferenceState *state;
    const XrXirTypes *types;
    InferenceTask *first, *last;
} InferenceWalk;
static void *inference_alloc(XrXirInferenceState *s, uint64_t bytes) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!bytes || s->status != XR_XIR_OK) return NULL;
    if (bytes > SIZE_MAX) { s->status = XR_XIR_BUDGET; return NULL; }

    void *p = xir_compile_calloc(&s->context, 1,(size_t)bytes, &allocation_status);
    if (!p) s->status = allocation_status;
    return p;
}
static void inference_enqueue(InferenceWalk *w, XrXirType formal, XrXirType actual, uint32_t depth) {
    XrXirInferenceState *s = w->state;
    if (!((s)->status == XR_XIR_OK)) return;
    if ((uint64_t)depth*sizeof(InferenceTask) > s->context.limits.frame_bytes) { s->status = XR_XIR_BUDGET; return; }
    InferenceTask *task = inference_alloc(s,sizeof(*task));
    if (!task) return;
    task->pair = (XrXirInferencePair){formal,actual}; task->depth = depth;
    if (w->last) w->last->next = task; else w->first = task;
    w->last = task;
}
static void inference_walk_dispose(InferenceWalk *w) {
    while (w->first) { InferenceTask *next = w->first->next; xr_compile_resources_free(w->first); w->first = next; }


}
static XrXirStatus inference_match(XrXirInferenceState *s, const XrXirTypes *types,
    const XrXirType *arguments, uint32_t count, XrXirInferencePair pair) {
    XrXirCompileContext match = s->context;
    const XrXirTypeNode *from=xr_xir_callable_signature(types,pair.formal),*to=xr_xir_callable_signature(types,pair.actual);
    if (!from || !to) return xr_xir_compile_type_substitution_matches_between(&match,types,types,arguments,count,pair.formal,pair.actual);
    if (from->parameter_count!=to->parameter_count || !xr_xir_callable_flags_compatible(to->flags,from->flags)) return XR_XIR_BAD_TYPE;
    XrXirErrorMatch errors={types,types,arguments,count,from->element,to->element,NULL,NULL};
    XrXirStatus status=xr_xir_compile_error_substitution_accepts(&match,&errors);
    if (status==XR_XIR_OK) status=xr_xir_compile_type_substitution_matches_between(&match,types,types,arguments,count,from->result,to->result);
    for (uint32_t p=0;status==XR_XIR_OK && p<from->parameter_count;++p) {
        if (from->parameters[p].mode!=to->parameters[p].mode ||
            xr_xir_substituted_parameter_escaping(types,&from->parameters[p],types,to->parameters[p].type) !=
                (to->parameters[p].escaping != 0)) return XR_XIR_BAD_TYPE;
        status=xr_xir_compile_type_substitution_matches_between(&match,types,types,arguments,count,from->parameters[p].type,to->parameters[p].type);
    }
    return status;
}
static bool inference_error_known(InferenceWalk *w,const XrXirType *known,uint32_t count,XrXirType actual) {
    XrXirInferenceState *s=w->state;
    for (uint32_t p=0;p<count;++p) {
        XrXirErrorMatch match={w->types,w->types,s->arguments,s->count,known[p],actual,NULL,NULL};
        XrXirStatus status=xr_xir_compile_error_substitution_accepts(&s->context,&match);
        if (status==XR_XIR_OK) return true;
        if (status!=XR_XIR_BAD_TYPE) {s->status=status;return false;}
    }
    return false;
}
static void inference_error_union(InferenceWalk *w,const InferenceTask *task,const XrXirTypeNode *from) {
    XrXirInferenceState *s=w->state;uint32_t unknown=UINT32_MAX,known_count=0;
    if (!xr_xir_error_bound_accepts(w->types,task->pair.actual,XR_XIR_ERROR)) {s->status=XR_XIR_BAD_TYPE;return;}
    uint32_t count=from->parameter_count;
    XrXirType *known=inference_alloc(s,(uint64_t)count*sizeof(*known));
    if (!known) return;
    for (uint32_t p=0;p<count && s->status==XR_XIR_OK;++p) {
        XrXirType member=from->parameters[p].type;uint32_t id=(uint32_t)member;
        if (id>=XR_XIR_TYPE_PARAMETER_BASE && id<XR_XIR_TYPE_PARAMETER_LIMIT) {
            uint32_t index=id-XR_XIR_TYPE_PARAMETER_BASE;
            if (index>=s->count) {s->status=XR_XIR_BAD_TYPE;break;}
            if (!s->solved[index]) {
                if (unknown!=UINT32_MAX && unknown!=index) {s->status=XR_XIR_BAD_TYPE;break;}
                unknown=index;continue;
            }
        }
        XrXirInferenceKnown view={0};
        s->status=xr_xir_compile_inference_expected_known(s,w->types,member,&view);
        if (s->status==XR_XIR_OK && !view.known) s->status=XR_XIR_BAD_TYPE;
        known[known_count++]=member;
    }
    if (s->status!=XR_XIR_OK || unknown==UINT32_MAX) {xr_compile_resources_free(known);return;}
    const XrXirTypeNode *actual=xr_xir_type_node(w->types,task->pair.actual);
    bool set=actual && actual->kind==XR_XIR_TYPE_UNION;
    uint32_t actual_count=set ? actual->parameter_count : task->pair.actual==XR_XIR_NEVER ? 0u : 1u;
    XrXirType *residual=actual_count ? inference_alloc(s,(uint64_t)actual_count*sizeof(*residual)) : NULL;
    uint32_t used=0;
    for (uint32_t p=0;p<actual_count && s->status==XR_XIR_OK;++p) {
        XrXirType member=set ? actual->parameters[p].type : task->pair.actual;
        if (!inference_error_known(w,known,known_count,member) && s->status==XR_XIR_OK) residual[used++]=member;
    }
    xr_compile_resources_free(known);
    XrXirType solution=used ? residual[0] : XR_XIR_NEVER;
    if (s->status==XR_XIR_OK && used>1) {
        if (!s->union_owner.intern) s->status=XR_XIR_BAD_TYPE;
        else {
            s->status=s->union_owner.intern(s->union_owner.context,residual,used,&solution);
            w->types=s->union_owner.types;
            if (s->status==XR_XIR_OK) s->status=xr_xir_compile_type_expression_shape(&s->context,w->types,solution,s->caller_count);
        }
    }
    if (s->status==XR_XIR_OK && !xr_xir_error_bound_accepts(w->types,solution,XR_XIR_ERROR)) s->status=XR_XIR_BAD_TYPE;
    if (s->status==XR_XIR_OK) {s->arguments[unknown]=solution;s->solved[unknown]=1;}
    xr_compile_resources_free(residual);
}
static void inference_pair(InferenceWalk *w, const InferenceTask *task) {
    XrXirInferenceState *s = w->state;
    if (!((s)->status == XR_XIR_OK)) return;
    uint32_t id = (uint32_t)task->pair.formal;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        uint32_t index = id-XR_XIR_TYPE_PARAMETER_BASE;
        if (index < s->prefix_count) return;
        if (index >= s->count || (task->pair.actual == XR_XIR_UNIT &&
            (!s->kinds || s->kinds[index] != XR_XIR_BINDER_RESULT_VARIABLE)) ||
            xr_xir_type_is_cell(w->types,task->pair.actual)) { s->status = XR_XIR_BAD_TYPE; return; }
        uint32_t borrowed=0;
        s->status=xr_xir_compile_view_type_flags(&s->context,w->types,task->pair.actual,&borrowed);
        if (s->status!=XR_XIR_OK) return;
        if (borrowed) {s->status=XR_XIR_BAD_TYPE;return;}
        if (s->solved[index]) s->status = inference_match(s,w->types,NULL,0,
            (XrXirInferencePair){s->arguments[index],task->pair.actual});
        else { s->arguments[index] = task->pair.actual; s->solved[index] = 1; }
        return;
    }
    const XrXirTypeNode *from = xr_xir_type_node(w->types,task->pair.formal);
    if (!from) return;
    if (from->kind==XR_XIR_TYPE_UNION) {inference_error_union(w,task,from);return;}
    const XrXirTypeNode *to = xr_xir_type_node(w->types,task->pair.actual);
    if (!to || from->kind != to->kind || from->parameter_count != to->parameter_count || from->flags != to->flags) {
        s->status = XR_XIR_BAD_TYPE; return;
    }
    if (task->depth == UINT32_MAX) { s->status = XR_XIR_BUDGET; return; }
    uint32_t depth = task->depth+1;
    if (from->kind == XR_XIR_TYPE_NOMINAL) {
        if (from->nominal.declaration != to->nominal.declaration ||
            from->nominal.argument_count != to->nominal.argument_count) { s->status = XR_XIR_BAD_TYPE; return; }
        for (uint32_t a = 0; a < from->nominal.argument_count && s->status == XR_XIR_OK; ++a)
            inference_enqueue(w,from->nominal.arguments[a],to->nominal.arguments[a],depth);
    } else if (from->kind == XR_XIR_TYPE_CALLABLE || from->kind == XR_XIR_TYPE_TUPLE || from->kind == XR_XIR_TYPE_DATA_UNION) {
        if (from->kind == XR_XIR_TYPE_CALLABLE) {
            inference_enqueue(w,from->result,to->result,depth);
            inference_enqueue(w,from->element,to->element,depth);
        }
        for (uint32_t p = 0; p < from->parameter_count && s->status == XR_XIR_OK; ++p) {
            if (from->parameters[p].mode != to->parameters[p].mode ||
                (from->kind == XR_XIR_TYPE_CALLABLE && xr_xir_substituted_parameter_escaping(w->types,&from->parameters[p],
                    w->types,to->parameters[p].type) != (to->parameters[p].escaping != 0))) { s->status = XR_XIR_BAD_TYPE; break; }
            inference_enqueue(w,from->parameters[p].type,to->parameters[p].type,depth);
        }
    } else if (from->kind == XR_XIR_TYPE_MAP || from->kind == XR_XIR_TYPE_TASK || from->kind == XR_XIR_TYPE_ITERATOR) {
        inference_enqueue(w, from->element, to->element, depth);
        inference_enqueue(w, from->result, to->result, depth);
    } else if (from->kind == XR_XIR_TYPE_FIXED_ARRAY || from->kind == XR_XIR_TYPE_ARRAY || from->kind == XR_XIR_TYPE_SET || from->kind == XR_XIR_TYPE_CELL ||
               from->kind == XR_XIR_TYPE_SLICE || (from->kind == XR_XIR_TYPE_MUT_SLICE || from->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(from->kind) || from->kind == XR_XIR_TYPE_PTR || from->kind == XR_XIR_TYPE_MUT_PTR) ||
               (from->kind == XR_XIR_TYPE_NULLABLE || from->kind == XR_XIR_TYPE_ATOMIC || from->kind == XR_XIR_TYPE_TASK))
        inference_enqueue(w,from->element,to->element,depth);
    else s->status = XR_XIR_BAD_TYPE;
}
XR_FUNC void xr_xir_compile_inference_dispose(XrXirInferenceState *s) {
    if (!s) return;
    while (s->first) { InferenceObservation *next = s->first->next; xr_compile_resources_free(s->first); s->first = next; }
    xr_compile_resources_free(s->kinds); xr_compile_resources_free(s->solved); xr_compile_resources_free(s->arguments);  xr_compile_resources_free(s);
}
XR_FUNC XrXirStatus xr_xir_compile_inference_begin(const XrXirCompileContext *compile_context, const XrXirInferenceRequest *r, XrXirInferenceState **output) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *budget = &compile_state;

    if (!r || !budget || !output || (!!r->prefix != !!r->prefix_count) || r->prefix_count > 65536 ||
        r->own_count > 65536-r->prefix_count || r->caller_parameter_count > 65536 ||
        (r->union_owner.intern ? !r->union_owner.types || r->union_owner.types!=r->types :
            r->union_owner.context || r->union_owner.types)) return XR_XIR_BAD_STRUCTURE;


    XrXirInferenceState *s = xir_compile_calloc(compile_context, 1,sizeof(*s), &allocation_status);
    if (!s) return allocation_status;
    s->context = *compile_context;s->union_owner=r->union_owner;
    s->prefix_count = r->prefix_count; s->count = r->prefix_count+r->own_count; s->caller_count = r->caller_parameter_count;
    s->arguments = inference_alloc(s,(uint64_t)s->count*sizeof(*s->arguments)); s->solved = inference_alloc(s,s->count);
    if (r->parameter_kinds) {
        s->kinds = inference_alloc(s,(uint64_t)s->count*sizeof(*s->kinds));
        bool result = false;
        for (uint32_t p=0;p<s->count && ((s)->status == XR_XIR_OK);++p) {
            uint32_t kind = r->parameter_kinds[p];
            if (kind > XR_XIR_BINDER_RESULT_VARIABLE) {s->status=XR_XIR_BAD_STRUCTURE;break;}
            result |= kind == XR_XIR_BINDER_RESULT_VARIABLE;
            s->kinds[p]=kind;
        }
        if (s->status == XR_XIR_OK && (!s->count || !result)) s->status=XR_XIR_BAD_STRUCTURE;
    }
    for (uint32_t p = 0; p < s->prefix_count && ((s)->status == XR_XIR_OK); ++p) {
        if ((r->prefix[p] == XR_XIR_UNIT && (!s->kinds || s->kinds[p] != XR_XIR_BINDER_RESULT_VARIABLE)) ||
            xr_xir_type_is_cell(r->types,r->prefix[p])) { s->status = XR_XIR_BAD_TYPE; break; }
        s->status = xr_xir_compile_type_expression_shape(budget, r->types, r->prefix[p], s->caller_count);
        uint32_t borrowed=0;
        if (s->status==XR_XIR_OK) s->status=xr_xir_compile_view_type_flags(budget,r->types,r->prefix[p],&borrowed);
        if (s->status==XR_XIR_OK && borrowed) s->status=XR_XIR_BAD_TYPE;
        if (s->status == XR_XIR_OK) { s->arguments[p] = r->prefix[p]; s->solved[p] = 1; }
    }
    XrXirStatus status = s->status;
    if (status == XR_XIR_OK) *output = s; else xr_xir_compile_inference_dispose(s);
    return status;
}
XR_FUNC XrXirStatus xr_xir_compile_inference_observe(XrXirInferenceState *s, const XrXirTypes *types, XrXirInferencePair pair) {
    if (!s || s->finalized) return XR_XIR_BAD_STRUCTURE;
    if (s->status != XR_XIR_OK) return s->status;
    s->status = xr_xir_compile_type_expression_shape(&s->context, types, pair.formal, s->count);
    if (s->status == XR_XIR_OK) s->status = xr_xir_compile_type_expression_shape(&s->context, types, pair.actual, s->caller_count);
    InferenceObservation *observation = inference_alloc(s,sizeof(*observation));
    if (observation) {
        observation->pair = pair;
        if (s->last) s->last->next = observation; else s->first = observation;
        s->last = observation;
    }
    InferenceWalk walk = {s,types,NULL,NULL};
    inference_enqueue(&walk,pair.formal,pair.actual,1);
    for (InferenceTask *task = walk.first; task && s->status == XR_XIR_OK; task = task->next) inference_pair(&walk,task);
    inference_walk_dispose(&walk); return s->status;
}
XR_FUNC XrXirStatus xr_xir_compile_inference_expected_known(XrXirInferenceState *s, const XrXirTypes *types, XrXirType formal, XrXirInferenceKnown *output) {
    if (!s || !output || s->finalized) return XR_XIR_BAD_STRUCTURE;
    if (s->status != XR_XIR_OK) return s->status;
    s->status = xr_xir_compile_type_expression_shape(&s->context, types, formal, s->count);
    InferenceWalk walk = {s,types,NULL,NULL}; bool known = true;
    inference_enqueue(&walk,formal,XR_XIR_UNIT,1);
    for (InferenceTask *task = walk.first; task && s->status == XR_XIR_OK; task = task->next) {
        if (!((s)->status == XR_XIR_OK)) break;
        uint32_t id = (uint32_t)task->pair.formal;
        if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
            if (id-XR_XIR_TYPE_PARAMETER_BASE >= s->count) { s->status = XR_XIR_BAD_TYPE; break; }
            if (!s->solved[id-XR_XIR_TYPE_PARAMETER_BASE]) known = false;
            continue;
        }
        const XrXirTypeNode *node = xr_xir_type_node(types,task->pair.formal);
        if (!node) continue;
        if (task->depth == UINT32_MAX) { s->status = XR_XIR_BUDGET; break; }
        uint32_t depth = task->depth+1;
        if (node->kind == XR_XIR_TYPE_CALLABLE || node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) {
            if (node->kind == XR_XIR_TYPE_CALLABLE) {
                inference_enqueue(&walk,node->result,XR_XIR_UNIT,depth);
                inference_enqueue(&walk,node->element,XR_XIR_UNIT,depth);
            }
            for (uint32_t p = 0; p < node->parameter_count && s->status == XR_XIR_OK; ++p)
                inference_enqueue(&walk,node->parameters[p].type,XR_XIR_UNIT,depth);
        } else if (node->kind == XR_XIR_TYPE_NOMINAL) {
            for (uint32_t p = 0; p < node->nominal.argument_count && s->status == XR_XIR_OK; ++p)
                inference_enqueue(&walk,node->nominal.arguments[p],XR_XIR_UNIT,depth);
        } else {
            inference_enqueue(&walk,node->element,XR_XIR_UNIT,depth);
            if (node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_ITERATOR)
                inference_enqueue(&walk,node->result,XR_XIR_UNIT,depth);
        }
    }
    inference_walk_dispose(&walk);
    if (s->status == XR_XIR_OK) *output = known ?
        (XrXirInferenceKnown){true,s->arguments,s->count} : (XrXirInferenceKnown){0};
    return s->status;
}
XR_FUNC XrXirStatus xr_xir_compile_inference_finalize(XrXirInferenceState *s, const XrXirTypes *types, XrXirType *output, uint32_t output_count) {
    if (!s || s->finalized || output_count != s->count || (!!output != !!output_count)) return XR_XIR_BAD_STRUCTURE;
    if (s->status != XR_XIR_OK) return s->status;
    for (uint32_t p = 0; p < s->count && ((s)->status == XR_XIR_OK); ++p)
        if (!s->solved[p]) s->status = XR_XIR_BAD_TYPE;
    for (InferenceObservation *item = s->first; item && ((s)->status == XR_XIR_OK); item = item->next)
        s->status = inference_match(s,types,s->arguments,s->count,item->pair);
    if (s->status == XR_XIR_OK && ((s)->status == XR_XIR_OK)) {
        if (!((s)->status == XR_XIR_OK)) return s->status;
        if (s->count) memcpy(output,s->arguments,(size_t)s->count*sizeof(*output));
        s->finalized = true;
    }
    return s->status;
}
