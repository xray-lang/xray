/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_instance_types.inc.c - Receive the closed type arguments of an instance
 */
#include "xxir_source_receive_control.inc.c"
typedef struct SourceInstanceTypes {
    SourceContext *ctx;
    const XrXirTypes *source;
    XrXirType *mapped;
    uint32_t control_rows;
} SourceInstanceTypes;
static bool source_instance_argument(SourceInstanceTypes *input,XrXirType argument,
    uint32_t depth,XrXirType *output) {
    SourceContext *ctx=input->ctx;
    if (!source_receive_step(ctx,&input->control_rows)) return false;
    if (depth==128) return source_fail(ctx,NULL,XR_XIR_BUDGET,"constructed type substitution depth exhausted");
    if ((uint32_t)argument<XR_XIR_CONSTRUCTED_TYPE_BASE) { *output=argument;return true; }
    const XrXirTypeNode *found=xr_xir_type_node(input->source,argument);
    if (!found || found->parameter_span) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"instance argument is not a closed type");
    uint32_t index=(uint32_t)argument-XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (input->mapped[index]==(XrXirType)UINT32_MAX)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"instance argument has a cyclic inline type dependency");
    if (input->mapped[index]) { *output=input->mapped[index];return true; }
    input->mapped[index]=(XrXirType)UINT32_MAX;XrXirTypeNode node=*found;
    if (node.kind==XR_XIR_TYPE_NOMINAL) {
        if (!source_comptime_nominal_identities(ctx,input->source))
            return source_fail(ctx,NULL,ctx->diagnostic.status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:ctx->diagnostic.status,
                "instance argument changed its actual nominal declaration");
        XrXirType *arguments=node.nominal.argument_count?source_receive_alloc(ctx,node.nominal.argument_count,sizeof(*arguments)):NULL;
        if (node.nominal.argument_count && !arguments) return false;
        for (uint32_t a=0;a<node.nominal.argument_count;++a)
            if (!source_instance_argument(input,node.nominal.arguments[a],depth+1,&arguments[a])) return false;
        node.nominal.arguments=arguments;node.nominal.fields=NULL;node.nominal.field_count=0;
    } else if (node.kind==XR_XIR_TYPE_CALLABLE || node.kind==XR_XIR_TYPE_TUPLE || node.kind==XR_XIR_TYPE_UNION || node.kind==XR_XIR_TYPE_DATA_UNION) {
        XrXirCallableParameter *parameters=node.parameter_count?source_receive_alloc(ctx,node.parameter_count,sizeof(*parameters)):NULL;
        if (node.parameter_count && !parameters) return false;
        for (uint32_t p=0;p<node.parameter_count;++p) {
            if (!source_receive_step(ctx,&input->control_rows)) return false;
            parameters[p].mode=node.parameters[p].mode;
            parameters[p].escaping=node.parameters[p].escaping;
            if (!source_instance_argument(input,node.parameters[p].type,depth+1,&parameters[p].type)) return false;
        }
        node.parameters=parameters;
        if (node.kind==XR_XIR_TYPE_CALLABLE && !source_instance_argument(input,node.result,depth+1,&node.result)) return false;
        if (node.kind==XR_XIR_TYPE_CALLABLE && !source_instance_argument(input,node.element,depth+1,&node.element)) return false;
    } else if (!source_instance_argument(input,node.element,depth+1,&node.element)) return false;
    if (!source_intern_type(ctx,node,output)) return false;
    input->mapped[index]=*output;
    if (node.kind==XR_XIR_TYPE_NOMINAL) {
        /* Only nominal field edges may refer back to an established identity.
         * Complete current declaration matching above precedes receiving the
         * actual closed fields; common checking rederives every substitution. */
        uint32_t count=found->nominal.field_count;
        if (count!=ctx->nominals.declarations[node.nominal.declaration].field_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"instance nominal field closure is incomplete");
        XrXirType *fields=count?source_receive_alloc(ctx,count,sizeof(*fields)):NULL;
        if (count && !fields) return false;
        for (uint32_t f=0;f<count;++f) {
            if (!source_receive_step(ctx,&input->control_rows) ||
                !source_instance_argument(input,found->nominal.fields[f],depth+1,&fields[f])) return false;
        }
        /* Receiving field types can move the mutable pool. */
        XrXirTypeNode *owned=(XrXirTypeNode *)&ctx->types.nodes[(uint32_t)*output-XR_XIR_CONSTRUCTED_TYPE_BASE];
        owned->nominal.fields=fields;owned->nominal.field_count=count;
    }
    return true;
}
