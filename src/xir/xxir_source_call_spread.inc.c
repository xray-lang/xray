/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_call_spread.inc.c - Authentic tuple argument projections
 *
 * KEY CONCEPT:
 *   A spread is built once, where it stands among the arguments. The fields
 *   that it supplies share that value and pass the ordinary argument checks.
 */
typedef struct SourceCallSpread {
    SourceNode *source;
    uint32_t first,count;
    bool built;
    SourceValue value;
} SourceCallSpread;
typedef struct SourceCallProjection {
    const SourceCallSpread *spread;
    uint32_t field,formal,argument;
    XrXirTypedBodySignature signature;
    bool rest;
} SourceCallProjection;
typedef struct SourceCallEntry {
    SourceNode *syntax;
    XrCallArgAccess access;
    const SourceCallProjection *projection; /* NULL for an argument that is a value of its own. */
    bool reference;
} SourceCallEntry;
typedef struct SourceCallExpansion {
    SourceCallEntry *entries;
    SourceCallSpread *spreads;
    uint32_t spread_count,next_spread;
    uint32_t entry_capacity;
} SourceCallExpansion;
static SourceNode *source_call_argument_syntax(const SourceCallSyntax *call,uint32_t index) {
    return call->expanded ? call->expanded->entries[index].syntax : call->arguments[index];
}
static XrCallArgAccess source_call_argument_access(const SourceCallSyntax *call,uint32_t index) {
    return call->expanded ? call->expanded->entries[index].access :
        call->arg_accesses ? call->arg_accesses[index] : XR_CALL_ARG_PLAIN;
}
/* A spread Array as a whole is the rest argument. */
static SourceExpression source_call_argument_expression(const SourceContext *ctx,const SourceCallSyntax *call,uint32_t index) {
    SourceExpression argument={.syntax=source_call_argument_syntax(call,index)};
    if (call->expanded) argument.projection=call->expanded->entries[index].projection;
    if (argument.syntax && !argument.projection && source_is(argument.syntax, XR_HIR_NODE_SPREAD))
        argument.syntax=source_only(ctx, argument.syntax);
    return argument;
}
/* How many arguments a spread supplies. The Array of a rest parameter is one.
 * A literal shows its fields even when they do not fit the parameters. */
static bool source_call_spread_shape(SourceContext *ctx,SourceNode *node,bool rest,uint32_t *arity,bool *array) {
    SourceExpectedType known;
    if (!source_request_poll(ctx,node) || !source_known_type(ctx,node,&known)) return false;
    *array=rest && known.present && xr_xir_type_is_array(&ctx->types,known.type);
    *arity=1;
    if (*array) return true;
    if (!known.present && source_is(node, XR_HIR_NODE_TUPLE)) {
        const SourceTupleLiteralForm tuple=source_tuple_literal_form(ctx, node);
        *arity=0;
        for (int i=0;i<tuple.count;++i) {
            uint32_t fields=1;bool whole;
            if (source_is(tuple.elements[i], XR_HIR_NODE_SPREAD) &&
                !source_call_spread_shape(ctx,source_only(ctx, tuple.elements[i]),false,&fields,&whole)) return false;
            if (fields>65536-*arity) return source_fail(ctx,node,XR_XIR_BUDGET,"call spread arity exceeds its bound");
            *arity+=fields;
        }
        return true;
    }
    XrXirTypedTupleView tuple={0};
    const XrXirStatus status=known.present ?
        xr_xir_typed_tuple_view(&ctx->types,known.type,ctx->request,&tuple,NULL) : XR_XIR_BAD_TYPE;
    if (status!=XR_XIR_OK) return source_fail(ctx,node,status,"call spread requires a statically known Tuple");
    *arity=tuple.count;
    return true;
}
/* Only this private entry vector grows. Projections keep pointers to spread
 * records, which never move. */
static bool source_call_expand_reserve(SourceContext *ctx,SourceNode *node,
    SourceCallExpansion *expanded,uint32_t count,uint32_t required) {
    if (required>65536 || count>required)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call entry capacity exceeds its checked arity");
    if (required<=expanded->entry_capacity) return true;
    uint32_t capacity=expanded->entry_capacity ? expanded->entry_capacity : 8;
    while (capacity<required) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        capacity*=2;
    }
    SourceCallEntry *entries=source_recipe_storage(ctx,capacity,sizeof(*entries));
    if (!entries || !source_copy_bytes(ctx,node,entries,expanded->entries,(size_t)count*sizeof(*entries))) return false;
    expanded->entries=entries;expanded->entry_capacity=capacity;
    return true;
}
static bool source_call_expand(SourceContext *ctx,SourceNode *node,SourceCallSyntax *call,
    SourceCallPlan *formal,uint32_t parameter_count) {
    formal->display_syntax=call;
    if(!source_hir_call_prepare(ctx,node,formal,parameter_count))return false;
    if (!source_call_binding_begin(ctx,node,formal,call)) return false;
    bool present=formal->argument_contexts!=NULL||formal->rest_count||formal->named_arguments;
    for (int a=0;a<call->arg_count;++a) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (call->arguments[a] && source_is(call->arguments[a], XR_HIR_NODE_SPREAD)) present=true;
    }
    if (!present) return true;
    SourceCallExpansion *expanded=source_recipe_storage(ctx,1,sizeof(*expanded));
    if (!expanded) return false;
    bool variadic=formal->family==SOURCE_CALL_VARIADIC_READ||formal->rest_count;
    if(formal->rest_count)parameter_count=65536;
    expanded->entry_capacity=variadic ? 0 : parameter_count;
    expanded->entries=expanded->entry_capacity ? source_recipe_storage(ctx,expanded->entry_capacity,sizeof(*expanded->entries)) : NULL;
    expanded->spreads=source_recipe_storage(ctx,(uint32_t)call->arg_count,sizeof(*expanded->spreads));
    if ((expanded->entry_capacity && !expanded->entries) || (call->arg_count && !expanded->spreads)) return false;
    uint32_t count=0;bool ok=false;
    for (int a=0;a<call->arg_count;++a) {
        SourceNode *input=call->arguments[a];
        if (!input || !((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        XrCallArgAccess access=call->arg_accesses ? call->arg_accesses[a] : XR_CALL_ARG_PLAIN;
        SourceCallSpread *spread=NULL;bool array=false;uint32_t arity=1;
        if (source_is(input, XR_HIR_NODE_SPREAD)) {
            if (access!=XR_CALL_ARG_PLAIN) {source_fail(ctx,input,XR_XIR_BAD_TYPE,"call spread supplies ordinary READ values");goto done;}
            SourceNode *source=source_only(ctx, input);
            if (!source) {source_fail(ctx,input,XR_XIR_BAD_STRUCTURE,"call spread source is missing");goto done;}
            if (!source_call_spread_shape(ctx,source,formal->rest_count&&a+1==call->arg_count,&arity,&array)) goto done;
            if (array) formal->rest_array=count;
            else {
                spread=&expanded->spreads[expanded->spread_count++];
                *spread=(SourceCallSpread){.source=source,.first=count,.count=arity};
            }
        }
        uint32_t bound_parameter = count + formal->parameter_offset;
        if (!source_call_binding_item(ctx,node,formal,call,(uint32_t)a,arity,
                source_is(input, XR_HIR_NODE_SPREAD),&bound_parameter)) goto done;
        if (formal->parameter_offset>parameter_count || arity>parameter_count-formal->parameter_offset-count) {
            source_fail(ctx,input,XR_XIR_BAD_TYPE,"E0355: too many call arguments");goto done;
        }
        if (variadic && !source_call_expand_reserve(ctx,input,expanded,count,count+arity)) goto done;
        for (uint32_t f=0;f<arity;++f) {
            uint32_t parameter=bound_parameter+f;
            if(formal->rest_count&&parameter>=formal->rest_count-1)parameter=formal->rest_count-1;
            SourceCallEntry *entry=&expanded->entries[count++];entry->syntax=input;entry->access=access;
            XrXirTypedBodyAction parameter_action={0};
            /* Array's real native contract classifies expansion as READ. It
             * grants no use; contextual types and actual ACCESS are checked later. */
            if(!source_call_rest_argument(formal,count-1)&&!source_hir_call_use(ctx,input,formal,(XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_PLAN,
                .formal=parameter,.spread=spread!=NULL,.failure="call spread cannot satisfy a ref parameter"},NULL,&parameter_action))goto done;
            entry->reference=parameter_action.reference;
            if(source_call_rest_argument(formal,count-1)&&access!=XR_CALL_ARG_PLAIN) {
                source_fail(ctx,input,XR_XIR_BAD_TYPE,"rest arguments require READ values");goto done;
            }
            if (formal->json_edit_root && parameter == 0) {
                if (spread || array) {
                    source_fail(ctx,input,XR_XIR_BAD_TYPE,"a spread cannot supply the writable JSON root");
                    goto done;
                }
                continue;
            }
            if (spread) {
                SourceCallProjection *projection=source_recipe_storage(ctx,1,sizeof(*projection));
                if (!projection) goto done;
                *projection=(SourceCallProjection){spread,f,parameter,count-1,formal->signature,
                    source_call_rest_argument(formal,count-1)};
                entry->projection=projection;
            }
        }
    }
    if (!source_call_binding_complete(ctx,node,formal,call,count)) goto done;
    call->arg_count=(int)count;call->expanded=expanded;ok=true;
done:
    return ok;
}
static bool source_call_projection_value(SourceContext *ctx,SourceNode *node,const SourceCallProjection *projection,SourceValue *value) {
    const SourceCallSpread *spread=projection->spread;
    const SourceValue tuple=spread->value;
    if (!spread->built) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread event order changed");
    if(projection->rest)return source_tuple_projection(ctx,node,tuple,projection->field,value);
    XrXirTypedCallUseInput input={.types=&ctx->types,.scope=ctx->bodies[ctx->function].typed_scope,.origin=source_hir_origin(ctx,node,0),.kind=XR_XIR_TYPED_CALL_SPREAD,
        .formal=projection->formal,.argument=projection->argument,.type=tuple.type,.value=tuple.id,.spread_field=projection->field};
    XrXirTypedBodyUse use={0};XrXirTypedBodyAction action;
    XrXirStatus status=xr_xir_typed_body_call_argument(ctx->typed_body,projection->signature,&input,ctx->request,&use,&action);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"call spread projection exceeds its checked Tuple");
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.target,{tuple.id,0},{0},action.field,{0}},value)&&
        source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=use},value,before);
}
/* A literal hands every parameter's type to the value written for it. */
static bool source_call_spread_prefix(SourceContext *ctx,const SourceCallSpread *spread,
    const SourceCallPlan *formal,const SourceCallSolution *solution,SourceTuplePrefix *prefix) {
    SourceExpectedType *fields=source_recipe_storage(ctx,spread->count,sizeof(*fields));
    if (!fields) return false;
    for (uint32_t f=0;f<spread->count;++f) {
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        if (formal->argument_contexts) {
            fields[f]=formal->argument_contexts[spread->first+f+formal->parameter_offset];
            continue;
        }
        const XrXirType wanted=source_call_argument_type(formal,spread->first+f);
        if (!source_call_known(ctx,solution,wanted)) continue;
        if (source_call_caller_parameters(formal)) fields[f].type=wanted;
        else if (!source_substitute(ctx,&formal->substitution,wanted,0,&fields[f].type)) return false;
        fields[f].present=true;
    }
    return source_tuple_prefix(ctx,fields,spread->count,prefix);
}
static bool source_call_spread_build(SourceContext *ctx,SourceCallSpread *spread,
    const SourceCallPlan *formal,const SourceCallSolution *solution) {
    SourceExpression self={.syntax=spread->source};
    SourceTuplePrefix prefix;
    if (spread->count && source_is(spread->source, XR_HIR_NODE_TUPLE)) {
        if (!source_call_spread_prefix(ctx,spread,formal,solution,&prefix)) return false;
        self.tuple_prefix=&prefix;
    }
    XrXirTypedTupleShape shape={0};XrXirTypedTupleInfo info={0};
    if (!source_expression_in(ctx,&self,(SourceExpectedType){0},&spread->value) ||
        !source_tuple_shape(ctx,spread->source,spread->value.type,&shape,&info)) return false;
    if (xr_xir_typed_body_tuple_arity(ctx->typed_body,shape,spread->count,NULL)!=XR_XIR_OK)
        return source_fail(ctx,spread->source,XR_XIR_BAD_TYPE,"call spread arity differs from its static shape");
    spread->built=true;
    return true;
}
static bool source_call_spread_events(SourceContext *ctx,SourceNode *node,const SourceCallSyntax *call,
    const SourceCallPlan *formal,const SourceCallSolution *solution,uint32_t position) {
    if (!call->expanded) return true;
    while (call->expanded->next_spread<call->expanded->spread_count) {
        SourceCallSpread *spread=&call->expanded->spreads[call->expanded->next_spread];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (spread->first>position) break;
        if (spread->first!=position || spread->built)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread event order changed");
        ++call->expanded->next_spread;
        if (!source_call_spread_build(ctx,spread,formal,solution)) return false;
    }
    return true;
}
