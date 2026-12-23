/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_call_spread.inc.c - Authentic tuple argument projections
 *
 * KEY CONCEPT:
 *   A spread owns one original expression plan. Logical argument projections
 *   share that result and enter the ordinary inference and conversion worker.
 */
typedef struct SourceCallSpread {
    SourceExpressionPlan *source;
    uint32_t first,count;
    XrXirType *known_fields;
    bool *field_known;
    bool prepared;
    SourceExpressionPlan **field_plans;
} SourceCallSpread;
typedef struct SourceCallProjection {
    SourceCallSpread *spread;
    uint32_t field,formal,argument;
    XrXirTypedBodySignature signature;
    bool rest;
} SourceCallProjection;
typedef struct SourceCallEntry {
    SourceNode *syntax;
    XrCallArgAccess access;
    SourceCallArgumentPlan plan;
    bool reference;
} SourceCallEntry;
typedef struct SourceCallExpansion {
    SourceCallEntry *entries;
    SourceCallSpread *spreads;
    uint32_t spread_count,next_spread;
    uint32_t entry_capacity;
} SourceCallExpansion;
static bool source_ground_type(SourceContext *ctx,SourceNode *node,uint32_t depth,SourceExpectedType *output);
static SourceNode *source_call_argument_syntax(const SourceCallSyntax *call,uint32_t index) {
    return call->expanded ? call->expanded->entries[index].syntax : call->arguments[index];
}
static XrCallArgAccess source_call_argument_access(const SourceCallSyntax *call,uint32_t index) {
    return call->expanded ? call->expanded->entries[index].access :
        call->arg_accesses ? call->arg_accesses[index] : XR_CALL_ARG_PLAIN;
}
static SourceName *source_call_spread_function(SourceContext *ctx,SourceNode *callee) {
    SourceName *binding=NULL;
    if (callee && source_form(ctx, callee)==AST_VARIABLE) binding=visible_name(ctx,source_variable_form(ctx, callee).name);
    else if (callee && source_form(ctx, callee)==AST_MEMBER_ACCESS && source_member_access_form(ctx, callee).object &&
        source_form(ctx, source_member_access_form(ctx, callee).object)==AST_VARIABLE) {
        SourceName *space=visible_name(ctx,source_variable_form(ctx, source_member_access_form(ctx, callee).object).name);
        if (space && space->kind==SOURCE_MODULE) binding=imported_declaration(ctx,space,source_member_access_form(ctx, callee).name);
    }
    if (binding && binding->kind==SOURCE_IMPORT) binding=imported_declaration(ctx,binding,binding->imported);
    return binding && binding->kind==SOURCE_FUNCTION ? binding : NULL;
}
/* Shape facts reserve operands only. Completion checks the real tuple type
 * and every declaration, conversion and access through the ordinary plan. */
static bool source_call_spread_shape_kind(SourceContext *ctx,SourceNode *node,uint32_t depth,uint32_t *arity,bool *array) {
    if(array)*array=false;
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth>=128) return source_fail(ctx,node,XR_XIR_BUDGET,"call spread shape depth exhausted");
    if (array && source_form(ctx, node)==AST_ARRAY_LITERAL) {*array=true;*arity=1;return true;}
    if (source_form(ctx, node)==AST_GROUPING) return source_call_spread_shape_kind(ctx,source_grouping_form(ctx, node),depth+1,arity,array);
    if (source_form(ctx, node)==AST_TUPLE_LITERAL) {
        SourceTupleLiteralForm tuple = source_tuple_literal_form(ctx, node);
        if (tuple.count<0 || (tuple.count && !tuple.elements))
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread Tuple entries are missing");
        *arity=0;
        for (int f=0;f<tuple.count;++f) {
            SourceNode *field=tuple.elements[f];uint32_t count=1;
            if (!field) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread Tuple entry is missing");
            if (source_form(ctx, field)==AST_SPREAD_EXPR && !source_call_spread_shape_kind(ctx,source_spread_expr_form(ctx, field).expr,depth+1,&count,NULL)) return false;
            if (!((ctx)->diagnostic.status == XR_XIR_OK) || count>65536-*arity)
                return source_fail(ctx,node,XR_XIR_BUDGET,"call expanded arity exhausted");
            *arity+=count;
        }
        return true;
    }
    SourceExpectedType ground;
    if (!source_ground_type(ctx,node,depth,&ground)) return false;
    if (ground.present && source_form(ctx, node)==AST_VARIABLE) {
        SourceName *binding=visible_name(ctx,source_variable_form(ctx, node).name);
        uint32_t claims=source_fact_depth(ctx,binding);
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        for (uint32_t c=0;c<claims && xr_xir_type_is_nullable(&ctx->types,ground.type);++c) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            ground.type=xr_xir_nullable_element(&ctx->types,ground.type);
        }
    }
    if (!ground.present && source_form(ctx, node)==AST_CALL_EXPR) {
        SourceCallExprForm call = source_call_expr_form(ctx, node);
        SourceName *binding=source_call_spread_function(ctx,call.callee);
        if (ctx->diagnostic.status!=XR_XIR_OK) return false;
        if (binding) {
            XrXirType result=ctx->functions[binding->index].result;
            uint32_t parameters=ctx->generics[binding->index].parameter_count;
            if (call.type_arg_count && (uint32_t)call.type_arg_count==parameters && call.type_args) {
                XrXirType *types=source_alloc(ctx,parameters,sizeof(*types));
                if (!types) return false;
                for (uint32_t p=0;p<parameters;++p)
                    if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_type(ctx,call.type_args[p],&types[p])) return false;
                if (!source_substitute(ctx,&(SourceSubstitution){types,parameters},result,0,&result)) return false;
            } else if ((uint32_t)result>=XR_XIR_TYPE_PARAMETER_BASE &&
                (uint32_t)result-XR_XIR_TYPE_PARAMETER_BASE<parameters) {
                const XrXirFunction *function=&ctx->functions[binding->index];
                uint32_t count=call.arg_count>0 ? (uint32_t)call.arg_count : 0;
                for (uint32_t a=0;a<count && a<function->parameter_count;++a) {
                    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                    if (function->parameters[a]==result && source_form(ctx, call.arguments[a])!=AST_SPREAD_EXPR)
                        return source_call_spread_shape_kind(ctx,call.arguments[a],depth+1,arity,array);
                }
            }
            ground=(SourceExpectedType){true,result,false,false};
        }
    }
    if(array&&ground.present&&xr_xir_type_is_array(&ctx->types,ground.type)) {*array=true;*arity=1;return true;}
    if(!ground.present)return source_fail(ctx,node,XR_XIR_BAD_TYPE,"call spread requires a statically known Tuple");
    XrXirTypedTupleView tuple={0};XrXirStatus status=xr_xir_typed_tuple_view(&ctx->types,ground.type,ctx->request,&tuple,NULL);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"call spread requires a statically known Tuple");
    *arity=tuple.count;return true;
}
static bool source_call_spread_shape(SourceContext *ctx,SourceNode *node,uint32_t depth,uint32_t *arity) {
    return source_call_spread_shape_kind(ctx,node,depth,arity,NULL);
}
static bool source_call_spread_field_hints(SourceContext *ctx,SourceNode *node,uint32_t count,
    uint32_t depth,XrXirType *types,bool *known) {
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth>=128) return source_fail(ctx,node,XR_XIR_BUDGET,"call spread field depth exhausted");
    if (source_form(ctx, node)==AST_GROUPING)
        return source_call_spread_field_hints(ctx,source_grouping_form(ctx, node),count,depth+1,types,known);
    if (source_form(ctx, node)==AST_TUPLE_LITERAL) {
        SourceTupleLiteralForm tuple = source_tuple_literal_form(ctx, node);uint32_t at=0;
        for (int i=0;i<tuple.count;++i) {
            SourceNode *child=tuple.elements[i];uint32_t width=1;
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_form(ctx, child)==AST_SPREAD_EXPR) {
                if (!source_call_spread_shape(ctx,source_spread_expr_form(ctx, child).expr,depth+1,&width)) return false;
                if (width>count-at) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread field exceeds its static shape");
                if (width && !source_call_spread_field_hints(ctx,source_spread_expr_form(ctx, child).expr,width,depth+1,types+at,known+at)) return false;
            } else {
                if (at>=count) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread field exceeds its static shape");
                SourceExpectedType hint={0};
                if (source_form(ctx, child)==AST_LITERAL_STRING || source_form(ctx, child)==AST_LITERAL_RUNE ||
                    source_form(ctx, child)==AST_LITERAL_TRUE || source_form(ctx, child)==AST_LITERAL_FALSE)
                    hint=(SourceExpectedType){true,source_form(ctx, child)==AST_LITERAL_STRING ? XR_XIR_STRING :
                        source_form(ctx, child)==AST_LITERAL_RUNE ? XR_XIR_RUNE : XR_XIR_BOOL,false,false};
                else if (!source_ground_type(ctx,child,depth+1,&hint)) return false;
                if (hint.present && xr_xir_type_is_nullable(&ctx->types,hint.type) && source_form(ctx, child)==AST_VARIABLE) {
                    SourceName *binding=visible_name(ctx,source_variable_form(ctx, child).name);
                    if (source_fact_depth(ctx,binding)) hint.present=false;
                }
                if (ctx->diagnostic.status!=XR_XIR_OK) return false;
                types[at]=hint.type;known[at]=hint.present;
            }
            at+=width;
        }
        return at==count || source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread field count changed");
    }
    SourceExpectedType ground;
    if (!source_ground_type(ctx,node,depth,&ground)) return false;
    XrXirTypedTupleView tuple={0};bool ordered=ground.present&&xr_xir_typed_tuple_kind(&ctx->types,ground.type)!=XR_XIR_TYPED_TUPLE_OTHER;
    if(ordered) {
        XrXirStatus status=xr_xir_typed_tuple_view(&ctx->types,ground.type,ctx->request,&tuple,NULL);
        if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"call spread hint shape is invalid");
    }
    if (ordered && tuple.count==count) for (uint32_t f=0;f<count;++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        types[f]=tuple.fields[f].type;known[f]=true;
    }
    return true;
}
/* Recipe storage never moves a published plan. Only this private entry vector
 * grows; projections retain stable spread records rather than entry pointers. */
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
#include "xxir_source_call_spread_context.inc.c"
static bool source_call_expand(SourceContext *ctx,SourceNode *node,SourceCallSyntax *call,
    SourceCallPlan *formal,uint32_t parameter_count) {
    formal->display_syntax=call;
    if(formal->family!=SOURCE_CALL_NATIVE_CALLBACK&&!source_hir_call_prepare(ctx,node,formal,parameter_count))return false;
    if (call->arg_labels && !formal->signature.owner &&
        !source_hir_call_prepare(ctx,node,formal,parameter_count)) return false;
    if (!source_call_binding_begin(ctx,node,formal,call)) return false;
    bool present=formal->argument_contexts!=NULL||formal->rest_count||formal->named_arguments;
    for (int a=0;a<call->arg_count;++a) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (call->arguments[a] && source_form(ctx, call->arguments[a])==AST_SPREAD_EXPR) present=true;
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
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;uint32_t count=0;bool ok=false;
    for (int a=0;a<call->arg_count;++a) {
        SourceNode *input=call->arguments[a];
        if (!input || !((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        XrCallArgAccess access=call->arg_accesses ? call->arg_accesses[a] : XR_CALL_ARG_PLAIN;
        SourceCallSpread *spread=NULL;SourceExpressionPlan *array_plan=NULL;uint32_t arity=1;
        if (source_form(ctx, input)==AST_SPREAD_EXPR) {
            if (access!=XR_CALL_ARG_PLAIN) {source_fail(ctx,input,XR_XIR_BAD_TYPE,"call spread supplies ordinary READ values");goto done;}
            spread=&expanded->spreads[expanded->spread_count++];spread->first=count;
            if (!source_spread_expr_form(ctx, input).expr) {source_fail(ctx,input,XR_XIR_BAD_STRUCTURE,"call spread source is missing");goto done;}
            spread->source=source_plan_collect(ctx,source_spread_expr_form(ctx, input).expr,(SourceExpectedType){0});
            if (!spread->source) goto done;
            XrXirType ground=spread->source->ground_type;
            for (uint32_t claim=0;claim<spread->source->read_claims && xr_xir_type_is_nullable(&ctx->types,ground);++claim) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
                ground=xr_xir_nullable_element(&ctx->types,ground);
            }
            bool array=false;
            bool known=spread->source->type_ready&&xr_xir_typed_tuple_kind(&ctx->types,ground)!=XR_XIR_TYPED_TUPLE_OTHER;
            XrXirTypedTupleView known_shape={0};
            if (known) {
                XrXirStatus status=xr_xir_typed_tuple_view(&ctx->types,ground,ctx->request,&known_shape,NULL);
                if(status!=XR_XIR_OK){source_fail(ctx,input,status,"call spread hint shape is invalid");goto done;}
                arity=known_shape.count;
            } else if (!source_call_spread_shape_kind(ctx,source_spread_expr_form(ctx, input).expr,0,&arity,
                formal->rest_count&&a+1==call->arg_count?&array:NULL)) goto done;
            if(array) {
                array_plan=spread->source;--expanded->spread_count;spread=NULL;formal->rest_array=count;
                goto append_entry;
            }
            spread->known_fields=arity ? source_recipe_storage(ctx,arity,sizeof(*spread->known_fields)) : NULL;
            spread->field_known=arity ? source_recipe_storage(ctx,arity,sizeof(*spread->field_known)) : NULL;
            if (arity && (!spread->known_fields || !spread->field_known)) goto done;
            for (uint32_t f=0;f<arity;++f) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
                if (known) {spread->known_fields[f]=known_shape.fields[f].type;spread->field_known[f]=true;}
            }
            if (!known && arity && !source_call_spread_field_hints(ctx,source_spread_expr_form(ctx, input).expr,arity,0,
                    spread->known_fields,spread->field_known)) goto done;
            spread->count=arity;
            if (formal->argument_contexts && arity) {
                spread->field_plans=source_recipe_storage(ctx,arity,sizeof(*spread->field_plans));
                if (!spread->field_plans) goto done;
                SourceFact *field_facts=ctx->facts;SourceEpoch *field_epochs=ctx->epochs;uint32_t at=0;
                bool prepared=source_call_spread_field_plans(ctx,source_spread_expr_form(ctx, input).expr,
                    spread->field_plans,arity,&at,0);
                ctx->facts=field_facts;ctx->epochs=field_epochs;
                if (!prepared || at!=arity) goto done;
            }
            if (!source_planned_effects(ctx,spread->source,0)) goto done;
        }
append_entry:;
        uint32_t bound_parameter = count + formal->parameter_offset;
        if (!source_call_binding_item(ctx,node,formal,call,(uint32_t)a,arity,
                source_form(ctx, input)==AST_SPREAD_EXPR,&bound_parameter)) goto done;
        if (formal->parameter_offset>parameter_count || arity>parameter_count-formal->parameter_offset-count) {
            source_fail(ctx,input,XR_XIR_BAD_TYPE,"too many call arguments");goto done;
        }
        if (variadic && !source_call_expand_reserve(ctx,input,expanded,count,count+arity)) goto done;
        for (uint32_t f=0;f<arity;++f) {
            uint32_t parameter=bound_parameter+f;
            if(formal->rest_count&&parameter>=formal->rest_count-1)parameter=formal->rest_count-1;
            SourceCallEntry *entry=&expanded->entries[count++];entry->syntax=input;entry->access=access;
            XrXirTypedBodyAction parameter_action={0};
            /* Array's real native contract classifies expansion as READ. It
             * grants no use; contextual types and actual ACCESS are checked later. */
            if(!source_call_rest_argument(formal,count-1)&&formal->family!=SOURCE_CALL_NATIVE_CALLBACK&&!source_hir_call_use(ctx,input,formal,(XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_PLAN,
                .formal=parameter,.spread=spread!=NULL,.failure="call spread cannot satisfy a ref parameter"},NULL,&parameter_action))goto done;
            entry->reference=parameter_action.reference;
            if(source_call_rest_argument(formal,count-1)&&access!=XR_CALL_ARG_PLAIN) {
                source_fail(ctx,input,XR_XIR_BAD_TYPE,"rest arguments require READ values");goto done;
            }
            if (formal->json_edit_root && parameter == 0) {
                entry->plan.reference = NULL;
                if (spread || array_plan) {
                    source_fail(ctx,input,XR_XIR_BAD_TYPE,"a spread cannot supply the writable JSON root");
                    goto done;
                }
                if (source_form(ctx, input) == AST_INDEX_GET && !source_reference_effects(ctx, input, &entry->plan.reference))
                    goto done;
                continue;
            }
            if(array_plan) {entry->plan.value=array_plan;if(!source_planned_effects(ctx,array_plan,0))goto done;}
            else if (spread) {
                SourceCallProjection *projection=source_recipe_storage(ctx,1,sizeof(*projection));
                SourceExpressionPlan *plan=source_plan_collect(ctx,input,(SourceExpectedType){0});
                if (!projection || !plan) goto done;
                *projection=(SourceCallProjection){spread,f,parameter,count-1,formal->signature,source_call_rest_argument(formal,count-1)};plan->call_projection=projection;
                if (spread->field_known[f]) {plan->type_ready=true;plan->ground_type=spread->known_fields[f];}
                entry->plan.value=plan;
            } else if (entry->reference) {
                if (!source_reference_effects(ctx,input,&entry->plan.reference)) goto done;
            } else {
                entry->plan.value=source_plan_collect(ctx,input,(SourceExpectedType){0});
                if (!entry->plan.value || !source_planned_effects(ctx,entry->plan.value,0)) goto done;
            }
        }
    }
    if (!source_call_binding_complete(ctx,node,formal,call,count)) goto done;
    call->arg_count=(int)count;call->expanded=expanded;ok=true;
done:
    ctx->facts=facts;ctx->epochs=epochs;return ok;
}
static bool source_call_spread_read(SourceContext *ctx,SourceCallSpread *spread,SourceValue *value) {
    if (!source_plan_complete(ctx,spread->source,value)) return false;
    XrXirTypedTupleShape shape={0};XrXirTypedTupleInfo info={0};
    if(!source_tuple_shape(ctx,spread->source->syntax,value->type,&shape,&info))return false;
    if(xr_xir_typed_body_tuple_arity(ctx->typed_body,shape,spread->count,NULL)!=XR_XIR_OK)
        return source_fail(ctx,spread->source->syntax,XR_XIR_BAD_TYPE,"call spread arity differs from its static shape");
    return true;
}
static bool source_call_projection_complete(SourceContext *ctx,SourceExpressionPlan *plan,SourceValue *value) {
    SourceCallProjection projection=*plan->call_projection;SourceValue tuple;
    if (!source_call_spread_read(ctx,projection.spread,&tuple)) return false;
    if(projection.rest)return source_tuple_projection(ctx,plan->syntax,tuple,projection.field,value);
    XrXirTypedCallUseInput input={.types=&ctx->types,.scope=ctx->bodies[ctx->function].typed_scope,.origin=source_hir_origin(ctx,plan->syntax,0),.kind=XR_XIR_TYPED_CALL_SPREAD,
        .formal=projection.formal,.argument=projection.argument,.type=tuple.type,.value=tuple.id,.spread_field=projection.field};
    XrXirTypedBodyUse use={0};XrXirTypedBodyAction action;
    XrXirStatus status=xr_xir_typed_body_call_argument(ctx->typed_body,projection.signature,&input,ctx->request,&use,&action);
    if(status!=XR_XIR_OK)return source_fail(ctx,plan->syntax,status,"call spread projection exceeds its checked Tuple");
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.target,{tuple.id,0},{0},action.field,{0}},value)&&
        source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=use},value,before);
}
static bool source_call_spread_events(SourceContext *ctx,SourceNode *node,const SourceCallSyntax *call,
    const SourceCallPlan *formal,XrXirInferenceState *state,uint32_t position) {
    if (!call->expanded) return true;
    while (call->expanded->next_spread<call->expanded->spread_count) {
        SourceCallSpread *spread=&call->expanded->spreads[call->expanded->next_spread];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (spread->first>position) break;
        if (spread->first!=position || spread->prepared)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call spread event order changed");
        ++call->expanded->next_spread;
        spread->prepared=true;
        if (!spread->count) {SourceValue empty;if (!source_call_spread_read(ctx,spread,&empty)) return false;continue;}
        SourceExpressionPlan *literal=spread->source;
        while (source_form(ctx, literal->syntax)==AST_GROUPING && literal->left) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            literal=literal->left;
        }
        if (source_form(ctx, literal->syntax)!=AST_TUPLE_LITERAL) continue;
        if (formal->argument_contexts) {
            if (!source_call_spread_context(ctx,spread,literal,formal)) return false;
            continue;
        }
        SourceExpectedType *fields=source_recipe_storage(ctx,spread->count,sizeof(*fields));
        if (!fields) return false;
        for (uint32_t f=0;f<spread->count;++f) {
            if (spread->field_known[f]) {
                fields[f]=(SourceExpectedType){true,spread->known_fields[f],false,false};continue;
            }
            uint32_t parameter=spread->first+f+formal->parameter_offset;
            XrXirType wanted=source_call_argument_type(formal,parameter-formal->parameter_offset);
            SourceSubstitution substitution=formal->substitution;
            if (state) {
                XrXirInferenceKnown known={0};
                XrXirStatus status=xr_xir_compile_inference_expected_known(state,&ctx->types,wanted,&known);
                if (status!=XR_XIR_OK) return source_fail(ctx,node,status,"call spread context is invalid");
                if (!known.known) continue;
                substitution=(SourceSubstitution){known.arguments,known.argument_count};
            }
            if (source_call_caller_parameters(formal)) fields[f].type=wanted;
            else if (!source_substitute(ctx,&substitution,wanted,0,&fields[f].type)) return false;
            fields[f].present=true;
        }
        /* Unknown generic fields still infer from their own values. Concrete
         * siblings keep their contexts, including empty Array literals. */
        SourceTuplePrefix *prefix=source_recipe_storage(ctx,1,sizeof(*prefix));
        if (!prefix) return false;
        if (!source_tuple_prefix(ctx, fields, spread->count, NULL, prefix))
            return false;
        literal->tuple_prefix = prefix;
    }
    return true;
}
