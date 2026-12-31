/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_tuple_sendable.inc.c - Bounded conjunction from complete type facts
 *
 * KEY CONCEPT:
 *   Nominal identity is insufficient: every value field contributes, after
 *   the actual field projection has matched its owning declaration.
 */
#include "xxir_task_local_type.h"
static bool sendable_key_projection(const XrXirConstraintEnvironment *env,const XrXirTypeNode *node) {
    if(node->nominal.field_count || !env->types->nominals || !env->types->nominals->declarations) return false;
    XrXirType type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+(node-env->types->nodes));
    return xir_task_local_key_type(env->types,type);
}
static XrXirStatus sendable_callable(const XrXirTypeNode *node) {
    return (node->flags & XR_XIR_CALLABLE_SENDABLE) && xr_xir_callable_flags_valid(node->flags)
        ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
/* references counts the frames up to this one that hold their children behind a reference. */
typedef struct SendableFrame { uint32_t index, next, references; } SendableFrame;
static bool sendable_task_result(const XrXirConstraintEnvironment *environment,
    const XrXirTypeNode *node,XrXirTaskResultType *info) {
    uint32_t index=(uint32_t)(node-environment->types->nodes);
    return xr_xir_task_result_type_info(environment->types,
        (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+index),info);
}
static XrXirStatus sendable_nominal_shape(const XrXirConstraintEnvironment *environment,
    const XrXirTypeNode *node, const XrXirCompileContext *work,XirReadScratch *read,bool *reference) {
    *reference=false;
    const XrXirNominalTable *table = environment->types->nominals;
    if (!table || (!!table->declarations == !!table->identities) ||
        node->nominal.declaration >= table->count) return XR_XIR_BAD_TYPE;
    const XrXirNominalDeclaration *d = table->declarations ?
        &table->declarations[node->nominal.declaration] : NULL;
    const XrXirNominalIdentity *identity = table->identities ?
        &table->identities[node->nominal.declaration] : NULL;
    uint32_t kind = d ? d->kind : identity->kind, count = d ? d->field_count : identity->field_count;
    uint32_t arity = d ? d->parameter_count : identity->arity;
    uint32_t variant_count = d ? d->variant_count : identity->variant_count;
    const XrXirNominalVariant *variants = d ? d->variants : identity->variants;
    uint32_t flags=d?d->flags:identity->flags;
    bool shared_class=kind==XR_XIR_NOMINAL_CLASS && (flags & XR_XIR_NOMINAL_SENDABLE);
    if ((kind != XR_XIR_NOMINAL_ENUM && kind != XR_XIR_NOMINAL_STRUCT && !shared_class) ||
        (kind == XR_XIR_NOMINAL_ENUM ? (!variant_count || !variants) : (variant_count || variants)) ||
        node->nominal.argument_count != arity || (!!node->nominal.arguments != !!arity) ||
        (!!node->nominal.fields != !!node->nominal.field_count)) return XR_XIR_BAD_TYPE;
    /* Identity-only pools have no declaration from which missing fields can
     * be reconstructed. Generic declarations require a real projection. */
    if (node->nominal.field_count != count && !sendable_key_projection(environment,node) &&
        (!d || arity || node->nominal.field_count || (count && !d->fields))) return XR_XIR_BAD_TYPE;
    uint32_t end = 0;
    for (uint32_t v = 0; v < variant_count; ++v) {

        if (variants[v].field_begin != end || variants[v].field_count > count - end)
            return XR_XIR_BAD_STRUCTURE;
        end += variants[v].field_count;
    }
    if (kind == XR_XIR_NOMINAL_ENUM && end != count) return XR_XIR_BAD_STRUCTURE;
    if (count && (d ? !d->fields : !identity->fields)) return XR_XIR_BAD_STRUCTURE;
    if (shared_class) for (uint32_t f=0;f<count;++f) {

        uint32_t field_flags=d?d->fields[f].flags:identity->fields[f].flags;
        if ((field_flags & XR_XIR_FIELD_MUTABLE) && !xr_xir_field_guarded(flags, field_flags)) return XR_XIR_BAD_TYPE;
    }
    if (d && node->nominal.field_count) {
        if (!d->fields) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t f = 0; f < count; ++f) {
            XrXirStatus status = xir_type_match_read(work,&(XirTypeMatchRead){environment->types,environment->types,
                node->nominal.arguments,arity,d->fields[f].type,node->nominal.fields[f],read,false});
            if (status != XR_XIR_OK) return status;
        }
    }
    *reference=shared_class;return XR_XIR_OK;
}
static uint32_t sendable_child_count(const XrXirConstraintEnvironment *environment,
    const XrXirTypeNode *node) {
    if (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) return node->parameter_count;
    if (node->kind == XR_XIR_TYPE_MAP) return 2;
    if (node->kind != XR_XIR_TYPE_NOMINAL) return 1;
    XrXirTaskResultType info={0};
    if (sendable_task_result(environment,node,&info)) return 2;
    if (node->nominal.field_count) return node->nominal.field_count;
    const XrXirNominalTable *table = environment->types->nominals;
    return table->declarations ? table->declarations[node->nominal.declaration].field_count : 0;
}
/* A field of the type that the declaration names as an error can hold any of
 * several errors, as the error of a Task can. Without the declaration, the
 * union itself tells: nothing else takes one. */
static bool sendable_error_field(const XrXirConstraintEnvironment *environment, const XrXirTypeNode *node, uint32_t at) {
    const XrXirNominalTable *table = environment->types->nominals;
    if (!table->declarations) {
        const XrXirTypeNode *held = at < node->nominal.field_count ?
            xr_xir_type_node(environment->types, node->nominal.fields[at]) : NULL;
        return held && held->kind == XR_XIR_TYPE_UNION;
    }
    if (at >= table->declarations[node->nominal.declaration].field_count) return false;
    const XrXirNominalDeclaration *d = &table->declarations[node->nominal.declaration];
    uint32_t parameter = (uint32_t)d->fields[at].type - XR_XIR_TYPE_PARAMETER_BASE;
    return parameter < d->parameter_count && (d->constraints[parameter].markers & XR_XIR_CONSTRAINT_ERROR);
}
static XrXirType sendable_child(const XrXirConstraintEnvironment *environment,
    const XrXirTypeNode *node, uint32_t at) {
    if (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) return node->parameters[at].type;
    if (node->kind == XR_XIR_TYPE_MAP) return at ? node->result : node->element;
    if (node->kind != XR_XIR_TYPE_NOMINAL) return node->element;
    XrXirTaskResultType info={0};
    if (sendable_task_result(environment,node,&info)) return at ? info.error : info.element;
    if (sendable_key_projection(environment,node)) return node->nominal.arguments[0];
    return node->nominal.field_count ? node->nominal.fields[at] :
        environment->types->nominals->declarations[node->nominal.declaration].fields[at].type;
}
typedef struct SendableWalk {
    uint32_t *state;
    SendableFrame *frames;
    uint32_t depth;
    XirReadScratch *read;
} SendableWalk;
static XrXirStatus sendable_enter(const XrXirConstraintEnvironment *environment,
    XrXirType type, SendableWalk *walk,
    const XrXirCompileContext *work,bool error_edge) {
    const XrXirTypeNode *node = xr_xir_type_node(environment->types, type);
    if(node && node->kind==XR_XIR_TYPE_DATA_UNION &&
        (error_edge||!xr_xir_data_union_shape(environment->types,type)))return XR_XIR_BAD_TYPE;
    if (node && node->kind == XR_XIR_TYPE_UNION) {
        if (!error_edge || node->parameter_count < 2 || !node->parameters) return XR_XIR_BAD_TYPE;
    } else if (error_edge) {
        XrXirStatus status=constraint_markers(environment,type,XR_XIR_CONSTRAINT_ERROR,work,walk->read);
        if (status!=XR_XIR_OK) return status;
        if (type==XR_XIR_NEVER) return XR_XIR_OK;
    }
    if (type == XR_XIR_UNIT || type == XR_XIR_BOOL || type == XR_XIR_RUNE ||
        xr_xir_type_is_number(type) || type == XR_XIR_STRING) return XR_XIR_OK;
    uint32_t id = (uint32_t)type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) {
        const XrXirConstraint *fact = constraint_fact(environment, id - XR_XIR_TYPE_PARAMETER_BASE);
        return fact && (constraint_marker_closure(fact->markers) & XR_XIR_CONSTRAINT_SENDABLE) ?
            XR_XIR_OK : XR_XIR_BAD_TYPE;
    }
    if (!node || node->parameter_span > environment->parameter_count) return XR_XIR_BAD_TYPE;
    uint32_t index = id - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (node->kind == XR_XIR_TYPE_CALLABLE) return sendable_callable(node);
    if (walk->state[index] == UINT32_MAX) return XR_XIR_OK;
    if (walk->state[index]) {

        uint32_t active=walk->state[index]-1;
        if (active>=walk->depth || walk->frames[active].index!=index) return XR_XIR_BAD_STRUCTURE;
        /* A cycle through a reference adds no requirement of its own: every
         * part on it is already under proof, and its other parts still decide.
         * A cycle of plain values describes no storage. */
        uint32_t before=active?walk->frames[active-1].references:0;
        return walk->frames[walk->depth-1].references>before?XR_XIR_OK:XR_XIR_BAD_TYPE;
    }
    if (walk->depth >= environment->types->count) return XR_XIR_BAD_TYPE;
    if (node->kind == XR_XIR_TYPE_ATOMIC)
        return constraint_atomic(environment, node->element, XR_XIR_CONSTRAINT_ATOMIC_VALUE);
    /* An Array, a Map, a Set, a channel end, a Task and a class object keep what they hold behind a reference. */
    bool reference=node->kind == XR_XIR_TYPE_ARRAY || node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET ||
        node->kind == XR_XIR_TYPE_TASK || xr_xir_type_kind_is_channel_endpoint(node->kind);
    if (node->kind == XR_XIR_TYPE_NOMINAL) {
        XrXirTaskResultType info={0};
        /* Both logical arguments share this walk's active cycle state. */
        XrXirStatus status=sendable_task_result(environment,node,&info) ? XR_XIR_OK :
            sendable_nominal_shape(environment,node,work,walk->read,&reference);
        if (status != XR_XIR_OK) return status;
    } else if (node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) {
        if (!node->parameter_count || !node->parameters) return XR_XIR_BAD_STRUCTURE;
    } else if (node->kind != XR_XIR_TYPE_ARRAY && node->kind != XR_XIR_TYPE_MAP &&
               node->kind != XR_XIR_TYPE_SET && node->kind != XR_XIR_TYPE_NULLABLE &&
               node->kind != XR_XIR_TYPE_TASK && !xr_xir_type_kind_is_channel_endpoint(node->kind)) return XR_XIR_BAD_TYPE;
    uint32_t references=(walk->depth?walk->frames[walk->depth-1].references:0)+(reference?1u:0u);
    walk->state[index] = walk->depth+1; walk->frames[(walk->depth)++] = (SendableFrame){index, 0,references};
    return XR_XIR_OK;
}
static XrXirStatus constraint_sendable_graph(const XrXirConstraintEnvironment *environment,
    XrXirType type, const XrXirCompileContext *work,XirReadScratch *read) {
    const XrXirTypes *types = environment->types;
    if (!types || !types->count || !types->nodes) return XR_XIR_BAD_TYPE;
    uint64_t bytes = (uint64_t)types->count * (sizeof(SendableFrame) + sizeof(uint32_t));
    if ((types->count==UINT32_MAX) || (bytes > SIZE_MAX)) return XR_XIR_BUDGET;
    XrXirStatus status = XR_XIR_OK;
    SendableFrame *frames = xir_read_scratch_alloc(work,read,(size_t)bytes,true,&status);
    if (!frames) return status;
    uint32_t *state = (uint32_t *)(frames + types->count);
    SendableWalk walk={state,frames,0,read};
    status = sendable_enter(environment, type, &walk, work,false);
    while (walk.depth && status == XR_XIR_OK) {

        SendableFrame *frame = &frames[walk.depth - 1];
        const XrXirTypeNode *node = &types->nodes[frame->index];
        if (frame->next == sendable_child_count(environment, node)) {
            state[frame->index] = UINT32_MAX; --walk.depth; continue;
        }
        if ((node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) &&
            node->parameters[frame->next].mode) {
            status = XR_XIR_BAD_TYPE; break;
        }
        XrXirTaskResultType outcome={0};
        bool error_child=node->kind==XR_XIR_TYPE_UNION ||
            (node->kind==XR_XIR_TYPE_NOMINAL && (sendable_task_result(environment,node,&outcome) ? frame->next==1 :
                sendable_error_field(environment,node,frame->next)));
        XrXirType child = sendable_child(environment, node, frame->next++);
        /* Nominal projections can name later descriptors. All structural
         * edges retain their strict DAG order. */
        const XrXirTypeNode *child_node = xr_xir_type_node(types, child);
        if (node->kind != XR_XIR_TYPE_NOMINAL && child_node &&
            (uint32_t)child - XR_XIR_CONSTRUCTED_TYPE_BASE >= frame->index) {
            status = XR_XIR_BAD_TYPE; break;
        }
        status = sendable_enter(environment, child, &walk, work,error_child);
    }
    xir_read_scratch_release(read,frames); return status;
}
