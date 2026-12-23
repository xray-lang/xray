/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_call_plan.inc.c - One ordered argument inference driver
 *
 * KEY CONCEPT:
 *   Authentic consumers fix the declaration prefix; one private driver gathers
 *   value evidence and publishes a complete tuple before consumer-specific proof.
 */
/* The parser's construction spelling is not declaration authority. Both
 * syntax forms expose their authentic argument lists to the same call worker.
 * A ref receiver's place joins the call's exclusive ref places. */
typedef struct SourceCallSyntax {
    SourceNode **arguments;
    XrCallArgAccess *arg_accesses;
    int arg_count;
    SourceTypeRef **type_args;
    int type_arg_count;
    struct SourceCallExpansion *expanded;
    SourceNode *reference_receiver;
    SourceArgumentLabel *arg_labels;
} SourceCallSyntax;
static bool source_call_syntax(SourceContext *ctx,SourceNode *node,SourceCallSyntax *output) {
    *output=(SourceCallSyntax){0};
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (source_is_call(ctx, node)) {
        SourceCallExprForm call = source_call_expr_form(ctx, node);
        *output=(SourceCallSyntax){call.arguments,call.arg_accesses,call.arg_count,call.type_args,call.type_arg_count,NULL,NULL,call.arg_labels};
    } else if (source_is_construction(ctx, node) && !source_new_expr_form(ctx, node).is_type_namespace) {
        SourceNewExprForm call = source_new_expr_form(ctx, node);
        *output=(SourceCallSyntax){call.arguments,call.arg_accesses,call.arg_count,call.type_args,call.type_arg_count,NULL,NULL,call.arg_labels};
    } else if(source_is_super_call(ctx, node) && !source_super_call_form(ctx, node).method_name) {
        SourceSuperCallForm call = source_super_call_form(ctx, node);
        *output=(SourceCallSyntax){call.arguments,call.arg_accesses,call.arg_count,NULL,0,NULL,NULL,call.arg_labels};
    } else return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"direct call requires its authentic syntax");
    if (output->arg_count<0 || output->arg_count>65536 || output->type_arg_count<0 ||
        output->type_arg_count>65536 || (output->arg_count && !output->arguments) ||
        (output->type_arg_count && !output->type_args))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call arity or type arguments are not admitted");
    return true;
}
typedef enum SourceCallFamily { SOURCE_CALL_FUNCTION, SOURCE_CALL_REQUIREMENT, SOURCE_CALL_CONSTRUCTOR,
    SOURCE_CALL_INDIRECT, SOURCE_CALL_NATIVE, SOURCE_CALL_VARIADIC_READ } SourceCallFamily;
typedef struct SourceCallStorage {
    XrXirType *types;
    SourceValue *values;
} SourceCallStorage;
_Static_assert(_Alignof(SourceMemory)>=_Alignof(XrXirType) &&
    _Alignof(SourceMemory)>=_Alignof(SourceValue) &&
    sizeof(SourceMemory)%_Alignof(SourceValue)==0,"call storage view alignment");
/* Both views retain the existing source-arena lifetime; expression plans keep
 * their separate region owner and are released when that region is sealed. */
static bool source_call_storage(SourceContext *ctx,size_t types,uint64_t values,
    SourceCallStorage *output) {
    *output=(SourceCallStorage){0};
    if (types>SIZE_MAX/sizeof(XrXirType))
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"source metadata budget exhausted");
    size_t offset=(size_t)types*sizeof(XrXirType);
    size_t padding=(_Alignof(SourceValue)-offset%_Alignof(SourceValue))%_Alignof(SourceValue);
    if(padding>SIZE_MAX-offset)return source_fail(ctx,NULL,XR_XIR_OVERFLOW,"call storage alignment overflow");
    offset+=padding;
    if (values>(SIZE_MAX-offset)/sizeof(SourceValue))
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"source metadata budget exhausted");
    size_t bytes=offset+(size_t)values*sizeof(SourceValue);
    unsigned char *storage=bytes ? source_alloc(ctx,1,bytes) : NULL;
    if (bytes && !storage) return false;
    output->types=types ? (XrXirType *)storage : NULL;
    output->values=values ? (SourceValue *)(storage+offset) : NULL;
    return true;
}
typedef struct SourceCallDisplayBinding {
    const uint32_t *argument_formals;
    uint32_t argument_count;
    bool argument_binding_known;
} SourceCallDisplayBinding;
/* The private editor reads the root only after the other explicit arguments. */
typedef struct SourceMemberPlace {
    SourceValue place;
    XrXirTypedBodyPlace typed;
    XrXirType type;
    uint32_t field;
    bool constructor;
} SourceMemberPlace;
static bool source_member_place(SourceContext *, SourceNode *, SourceNode *, const char *, unsigned, SourceMemberPlace *);
static bool source_member_read(SourceContext *, const SourceMemberPlace *, SourceValue *);
static bool source_member_store(SourceContext *, const SourceMemberPlace *, SourceValue, const char *);

typedef struct SourceJsonEditRoot {
    SourceNode *syntax;
    SourceName *binding;
    SourceValue container, key;
    SourceMemberPlace member;
    uint32_t argument;
} SourceJsonEditRoot;
static bool source_json_edit_capture(SourceContext *, SourceNode *, const SourceReferencePlan *, SourceJsonEditRoot *);
static bool source_json_edit_read(SourceContext *, const SourceJsonEditRoot *, SourceValue *);
typedef struct SourceCallPlan {
    SourceCallFamily family;
    SourceSubstitution prefix, substitution;
    const XrXirType *function_parameters;
    const XrXirCallableParameter *requirement_parameters;
    SourceValue *values;
    uint32_t parameter_offset, value_offset, default_owner;
    const uint32_t *parameter_kinds;
    const SourceExpectedType *argument_contexts;
    XrXirTypedSignatureInput declaration;
    XrXirTypedBodySignature signature;
    uint32_t rest_count, rest_array;
    XrXirType rest_element;
    bool fixed_arguments;
    bool named_arguments, json_encoding, json_path_root, caller_coordinates;
    SourceExpectedType json_input;
    SourceJsonEditRoot *json_edit_root;
    SourceValue *ordered_values;
    XrXirTypedCallBinding binding;
    /* Synchronous borrow of the active argument worker, never published. */
    const SourceCallSyntax *display_syntax;
    const uint32_t *display_argument_formals;
    uint32_t display_argument_count;
    bool display_argument_binding_known;
} SourceCallPlan;
/* Variadic READ recipes repeat one already instantiated caller-pool type. */
static XrXirType source_call_parameter_type(const SourceCallPlan *plan,uint32_t index) {
    if (plan->family==SOURCE_CALL_REQUIREMENT) return plan->requirement_parameters[index].type;
    return plan->function_parameters[plan->family==SOURCE_CALL_VARIADIC_READ ? 0 : index];
}
static uint32_t source_call_argument_parameter(const SourceCallPlan *plan,uint32_t argument) {
    if (plan->named_arguments && plan->binding.argument_formals) return plan->binding.argument_formals[argument];
    return plan->rest_count && (argument==plan->rest_array || argument>=plan->rest_count-1) ?
        plan->rest_count-1 : argument+plan->parameter_offset;
}
static bool source_call_rest_argument(const SourceCallPlan *plan,uint32_t argument) {
    if (plan->named_arguments && plan->binding.argument_formals)
        return plan->rest_count && plan->binding.argument_formals[argument] + 1 == plan->rest_count;
    return plan->rest_count && (argument==plan->rest_array || argument>=plan->rest_count-1);
}
static XrXirType source_call_argument_type(const SourceCallPlan *plan,uint32_t argument) {
    if (source_call_rest_argument(plan,argument) && argument!=plan->rest_array) return plan->rest_element;
    return source_call_parameter_type(plan,source_call_argument_parameter(plan,argument));
}
static bool source_call_caller_parameters(const SourceCallPlan *plan) {
    return plan->family==SOURCE_CALL_INDIRECT || plan->family==SOURCE_CALL_NATIVE ||
        plan->family==SOURCE_CALL_VARIADIC_READ;
}
static bool source_hir_call_prepare(SourceContext *ctx,SourceNode *node,SourceCallPlan *plan,uint32_t count) {
    if(plan->signature.owner) {
        if (xr_xir_typed_body_call_binding(ctx->typed_body,plan->signature,&plan->binding)) plan->named_arguments=true;
        (void)xr_xir_typed_body_call_default_owner(ctx->typed_body,plan->signature,&plan->default_owner);
        return true;
    }
    XrXirTypedSignatureInput declaration=plan->declaration;
    if(!source_hir_current_scope(ctx,&declaration.scope))return false;
    declaration.types=&ctx->types;declaration.origin=source_hir_origin(ctx,node,0);declaration.family=(XrXirTypedCallFamily)plan->family;
    declaration.count=plan->family==SOURCE_CALL_VARIADIC_READ?1:count;
    declaration.receiver_count=plan->value_offset;declaration.parameter_offset=plan->parameter_offset;declaration.native_parameters=plan->function_parameters;
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_body_signature(ctx->typed_body,&declaration,ctx->request,&plan->signature,&reason);
    if(status==XR_XIR_OK)(void)xr_xir_typed_body_call_default_owner(ctx->typed_body,plan->signature,&plan->default_owner);
    return status==XR_XIR_OK||source_fail(ctx,node,status,reason?reason:"call signature has no declaration owner");
}
static bool source_hir_call_use(SourceContext *ctx,SourceNode *node,const SourceCallPlan *plan,
    XrXirTypedCallUseInput input,SourceValue *value,XrXirTypedBodyAction *output) {
    if(!source_hir_current_scope(ctx,&input.scope))return false;
    input.types=&ctx->types;input.origin=source_hir_origin(ctx,node,0);
    if(value){input.type=value->type;input.value=value->id;}
    const char *reason=NULL;input.reason=&reason;
    XrXirTypedBodyUse use={0};XrXirTypedBodyAction action;
    XrXirStatus status=xr_xir_typed_body_call_argument(ctx->typed_body,plan->signature,&input,ctx->request,&use,&action);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason?reason:input.failure?input.failure:"call argument has no typed owner");
    if(output)*output=action;
    if(input.kind==XR_XIR_TYPED_CALL_PLAN)return true;
    if(value)value->type=action.target;
    if(!source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=use},value,ctx->bodies[ctx->function].count))return false;
    ctx->bodies[ctx->function].typed_projections->defaulted=input.defaulted;return true;
}
#include "xxir_source_call_binding.inc.c"
static bool source_default_binding_get(SourceContext *,SourceNode *,uint32_t,uint32_t,const XrXirDefaultBinding **);
static bool source_hir_default_input(SourceContext *ctx,SourceNode *node,uint32_t function,uint32_t formal,
    SourceValue value,XrXirTypedCallUseInput *input) {
    const XrXirDefaultBinding *binding=NULL;
    if(!source_default_binding_get(ctx,node,function,formal,&binding))return false;
    XrXirTypedBodyProjection producer={0};
    if(!binding||!source_hir_default_projection(ctx,value,&producer))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"default argument has no actual producer");
    if(producer.default_owner!=function||producer.default_parameter!=formal)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"default argument changed its declaration owner");
    input->defaulted=true;input->default_function=binding->function;
    input->default_value=producer.default_value;input->default_call=producer.default_call;
    input->default_conversion=producer.default_conversion;return true;
}
static bool source_call_display_complete(SourceContext *,SourceNode *,SourceCallPlan *);
static bool source_hir_call_commit(SourceContext *ctx,SourceNode *node,SourceCallPlan *plan,
    SourceValue *values,uint32_t count,uint32_t supplied) {
    uint32_t default_offset=0,target=0;
    if(plan->declaration.declaration_binding.owner&&!xr_xir_typed_body_binding_function_info(ctx->typed_body,
        plan->declaration.declaration_binding,&target,&default_offset))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call default declaration binding is missing");
    for(uint32_t p=0;p<count;++p) {
        bool requirement=plan->family==SOURCE_CALL_REQUIREMENT;
        XrXirTypedCallUseInput input={.kind=XR_XIR_TYPED_CALL_FINAL,.formal=requirement?(p?p-1:UINT32_MAX):p,
            .argument=requirement?(p?p-1:UINT32_MAX):p<plan->parameter_offset?UINT32_MAX:p-plan->parameter_offset};
        if(!requirement||p) {
            uint32_t formal=requirement?p-1:p;
            input.check_type=true;input.substitution=plan->substitution.types;input.substitution_count=plan->substitution.count;
            XrXirType type=source_call_parameter_type(plan,formal);
            if(source_call_caller_parameters(plan))input.expected=type;
            else if(!source_substitute(ctx,&plan->substitution,type,0,&input.expected))return false;
        }
        if (!requirement || p) {
            uint32_t formal = requirement ? p-1 : p;
            if (formal >= plan->parameter_offset) input.argument = source_call_final_argument(plan,formal);
        }
        if((!requirement||p)&&source_call_default_needed(plan,requirement?p-1:p,supplied)&&(!plan->rest_count||p+1!=plan->rest_count)&&
            (plan->family==SOURCE_CALL_FUNCTION||plan->family==SOURCE_CALL_CONSTRUCTOR||plan->declaration.declaration_binding.owner)) {
            if(!source_hir_default_input(ctx,node,plan->default_owner,p+default_offset,values[p],&input))return false;
        }
        if(!source_hir_call_use(ctx,node,plan,input,&values[p],NULL))return false;
    }
    return source_call_display_complete(ctx,node,plan);
}
static bool source_hir_call_group(SourceContext *ctx,XrXirTypedBodySignature signature,XrXirInstruction instruction,
    const SourceValue *arguments,SourceValue *value) {
    XrXirTypedBodyUse use={0};XrXirTypedBodyAction action;
    if(xr_xir_op_is_scoped_spawn(instruction.op)) {
        if(!arguments)return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"scoped spawn lost its actual group operand");
        XrXirStatus bound=xr_xir_typed_body_call_scope(ctx->typed_body,signature,
            (XrXirTypedScopeArgument){arguments[0].type,arguments[0].id},ctx->request);
        if(bound!=XR_XIR_OK)return source_fail(ctx,NULL,bound,"scoped spawn has no typed lexical group use");
    }
    XrXirStatus status=xr_xir_typed_body_call_finish(ctx->typed_body,signature,&instruction,ctx->request,&use,&action);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"call emission has no complete actual/formal owner");
    instruction.op=action.operation;instruction.type=action.target;
    SourceFunction *body=&ctx->bodies[ctx->function];uint32_t before=body->count;
    uint32_t block=body->block_count?body->current_block.identity:0;
    if(!source_recipe_group(ctx,instruction,arguments,action.argument_count,value)||
        !source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=use},value,before))return false;
    body->typed_projections->recipe=ctx->functions[ctx->function].parameter_count+before;
    body->typed_projections->block=block;
    if((instruction.op==XR_XIR_GENERATOR_NEW || instruction.op==XR_XIR_CALL) && instruction.immediate>=0 &&
        (uint64_t)instruction.immediate<ctx->function_capacity &&
        source_function_generates(ctx,(uint32_t)instruction.immediate))
        ctx->fresh_iterator=value->id+1u;
    return true;
}
static bool source_hir_call_native_finish(SourceContext *ctx,const SourceCallPlan *plan) {
    XrXirTypedBodyUse use={0};XrXirTypedBodyAction action;
    XrXirStatus status=xr_xir_typed_body_call_finish(ctx->typed_body,plan->signature,
        &(XrXirInstruction){XR_XIR_INVALID,XR_XIR_UNIT,{0},{0},0,{0}},ctx->request,&use,&action);
    return status==XR_XIR_OK||source_fail(ctx,NULL,status,"native call arguments have no complete typed owner");
}
typedef union SourceCallArgumentPlan {
    SourceExpressionPlan *value;
    SourceReferencePlan *reference;
} SourceCallArgumentPlan;
_Static_assert(sizeof(SourceCallArgumentPlan) == sizeof(SourceExpressionPlan *) &&
    _Alignof(SourceCallArgumentPlan) == _Alignof(SourceExpressionPlan *),"argument plan storage layout");
#include "xxir_source_call_solution.inc.c"
#include "xxir_source_call_spread.inc.c"
#include "xxir_source_call_display.inc.c"
/* A ref argument transports the binding's stable Cell owner. The common
 * call admission establishes actual exclusive access after argument preparation;
 * its place must not overlap the ref receiver or any earlier ref argument. */
static bool source_reference_argument_syntax(SourceContext *ctx, uint32_t index,
    const bool *references, const SourceReferencePlan *plan,const SourceCallSyntax *call,SourceValue *value) {
    SourceNode *argument=source_call_argument_syntax(call,index);
    SourceNode *root=source_ref_root_syntax(ctx,argument);
    if (!root || (!source_is_name(root) && !source_is(root, XR_HIR_NODE_THIS)))
        return source_fail(ctx,argument,XR_XIR_BAD_TYPE,"ref argument requires an authentic named place root");
    SourceName *symbol=source_ref_binding(ctx,argument);
    if (!symbol) return source_fail(ctx,argument,XR_XIR_BAD_TYPE,"ref argument does not name a binding");
    if(!source_hir_reference(ctx,argument,symbol,root!=argument,"ref argument requires a mutable stored binding"))return false;
    if (call->reference_receiver && !source_reference_disjoint(ctx,call->reference_receiver,argument)) return false;
    for (uint32_t earlier=0;earlier<index;++earlier) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (references[earlier] &&
            !source_reference_disjoint(ctx,source_call_argument_syntax(call,earlier),argument)) return false;
    }
    XrNameSpan marker = source_is(root, XR_HIR_NODE_THIS) ? source_this_expr_form(ctx, root).access_marker_span :
        source_variable_form(ctx, root).access_marker_span;
    return source_query_ref_argument(ctx,symbol->declaration,marker) &&
        source_reference_place_planned(ctx,argument,plan,value);
}
/* Earlier argument effects invalidate only later argument planning. Values
 * still complete once in source order, and already read SSA values stay valid. */
static bool source_call_collect_arguments(SourceContext *ctx,const SourceCallPlan *plan,
    const SourceCallSyntax *call,SourceCallArgumentPlan *arguments,bool *references) {
    if (call->expanded) {
        for (uint32_t a=0;a<(uint32_t)call->arg_count;++a) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            arguments[a]=call->expanded->entries[a].plan;
            references[a]=call->expanded->entries[a].reference;
        }
        return true;
    }
    SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;bool ok=true;
    for (uint32_t a=0;ok && a<(uint32_t)call->arg_count;++a) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) {ok=false;break;}
        uint32_t parameter=source_call_argument_parameter(plan,a);
        XrXirTypedBodyAction parameter_action={0};
        if(!source_call_rest_argument(plan,a)&&!source_hir_call_use(ctx,NULL,plan,(XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_PLAN,.formal=parameter},NULL,&parameter_action)){ok=false;break;}
        references[a]=parameter_action.reference;
        arguments[a].value=NULL;
        if (plan->json_edit_root && parameter == 0) {
            arguments[a].reference = NULL;
            if (source_is_index(ctx, call->arguments[a]))
                ok = source_reference_effects(ctx, call->arguments[a], &arguments[a].reference);
            continue;
        }
        if (references[a]) {
            /* The place recipe completes these same selector plans once. */
            ok=source_reference_effects(ctx,call->arguments[a],&arguments[a].reference);
        } else {
            arguments[a].value=source_plan_collect(ctx,call->arguments[a],(SourceExpectedType){false,XR_XIR_UNIT,false, false});
            ok=arguments[a].value && source_planned_effects(ctx,arguments[a].value,0);
        }
    }
    ctx->facts=facts;ctx->epochs=epochs;return ok && ctx->diagnostic.status==XR_XIR_OK;
}
typedef struct SourceCallArgumentCompletion {
    const SourceCallPlan *plan;
    const SourceCallSyntax *call;
    SourceCallArgumentPlan *arguments;
    const bool *references;
    const SourceCallSolution *solution; /* NULL when the source writes the type arguments or none are needed */
} SourceCallArgumentCompletion;

/* A closure whose own result nothing tells still gets the parameters its place
 * declares, so that what is wrong inside of it can be said. */
static bool source_call_open_callback_context(SourceContext *ctx, const SourceNode *argument,
    const SourceCallSolution *solution, XrXirType formal, SourceExpectedType *output) {
    const XrXirTypeNode *callable = xr_xir_callable_signature(&ctx->types, formal);
    if (!argument || (!source_is(argument, XR_HIR_NODE_CLOSURE) && !source_is_name(argument) &&
            !source_is(argument, XR_HIR_NODE_SPECIALIZE)) ||
        !callable || (callable->flags & (XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_REST))) return true;
    XrXirTypeNode header = *callable;
    header.result = XR_XIR_UNIT;
    XrXirType type;
    if (!source_intern_type(ctx, header, &type)) return false;
    if (!source_call_known(ctx, solution, type)) return true;
    const SourceSubstitution partial = {solution->types, solution->count};
    *output = (SourceExpectedType){.present = true, .infer_result = true};
    return source_substitute(ctx, &partial, type, 0, &output->type);
}

static bool source_call_complete_argument(SourceContext *ctx,SourceNode *node,
    const SourceCallArgumentCompletion *request,uint32_t a) {
    const SourceCallPlan *plan=request->plan;const SourceCallSyntax *call=request->call;
    SourceCallArgumentPlan *arguments=request->arguments;const bool *references=request->references;
    const SourceCallSolution *solution=request->solution;
    bool requirement=plan->family==SOURCE_CALL_REQUIREMENT;
    if (!source_call_spread_events(ctx,node,call,plan,solution,a)) return false;
    uint32_t parameter=source_call_argument_parameter(plan,a);
    XrXirType formal=source_call_argument_type(plan,a);
    SourceNode *access_site=references[a]?source_call_argument_syntax(call,a):node;
    const char *access_failure=references[a]?"a ref parameter requires a ref argument":requirement?
        "interface method arguments must use their declared modes":"direct call arguments must use the declared READ contract";
    XrXirTypedBodyAction access={0};
    if(source_call_rest_argument(plan,a) && source_call_argument_access(call,a)!=XR_CALL_ARG_PLAIN)
        return source_fail(ctx,access_site,XR_XIR_BAD_TYPE,"rest arguments require READ values");
    if(!source_call_rest_argument(plan,a)&&!source_hir_call_use(ctx,access_site,plan,(XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_ACCESS,
        .formal=parameter,.argument=a,.access=source_call_argument_access(call,a),.failure=access_failure},NULL,&access))return false;
    if (references[a]) {
        SourceValue *reference=&plan->values[a+plan->value_offset];
        if (!source_reference_argument_syntax(ctx,a,references,arguments[a].reference,call,reference)) return false;
        return source_hir_call_use(ctx,source_call_argument_syntax(call,a),plan,(XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_VALUE,
            .formal=parameter,.argument=a,.failure="indirect argument type mismatch"},reference,NULL);
    }
    if (plan->json_edit_root && parameter == 0) {
        SourceNode *root = source_call_argument_syntax(call, a);
        plan->json_edit_root->argument = a;
        return source_json_edit_capture(ctx, root, arguments[a].reference, plan->json_edit_root);
    }
    SourceExpressionPlan *argument=arguments[a].value;
    bool escaping = plan->family==SOURCE_CALL_FUNCTION &&
        xr_xir_function_parameter_escaping(&ctx->functions[plan->declaration.function],parameter);
    SourceExpectedType expected={false,XR_XIR_UNIT, false, false};
    if (!source_call_known(ctx,solution,formal)) {
        if (plan->family==SOURCE_CALL_FUNCTION && !access.consuming && !escaping && !plan->fixed_arguments &&
            !source_call_rest_argument(plan,a) &&
            !source_call_open_callback_context(ctx,argument->syntax,solution,formal,&expected)) return false;
    } else {
        if (plan->argument_contexts) expected=plan->argument_contexts[parameter];
        else {
            expected.present=true;
            if (source_call_caller_parameters(plan)) expected.type=formal;
            else if (!source_substitute(ctx,&plan->substitution,formal,0,&expected.type)) return false;
            /* A written function type states its contract. The tree knows no
             * execution bounds, so what a type parameter stands for takes the
             * contract that the values have. */
            expected.inferred=solution && expected.type!=formal && !xr_xir_type_is_callable(&ctx->types,formal);
        }
    }
    bool encode = plan->json_encoding && parameter == 0;
    bool path_root = plan->json_path_root && parameter == 0;
    if (encode || path_root) {
        expected = plan->json_input;
        if (!expected.present && !source_json_encoding_hint(ctx, argument->syntax, &expected)) return false;
    }
    SourceValue *value=&plan->values[a+plan->value_offset];
    argument->expected=expected;
    SourceExpressionPlan *previous_argument = ctx->effect_argument;
    /* Escaping parameters receive their fixed bound before shared checking. */
    bool callback_context=plan->family!=SOURCE_CALL_INDIRECT;
    if(plan->family==SOURCE_CALL_INDIRECT) {
        const XrXirTypeNode *signature=xr_xir_callable_signature(&ctx->types,plan->declaration.callable);
        if(!signature || parameter>=signature->parameter_count || !signature->parameters)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"indirect argument lost its declared parameter contract");
        /* The mapped signature ordinal, rather than the syntax argument,
         * supplies the same nonescaping call-bound conversion as a direct
         * declaration. Read only scalars here; completing the expression may
         * grow the type pool and cannot retain this descriptor. */
        escaping=signature->parameters[parameter].escaping!=0;
        callback_context=!(signature->flags&XR_XIR_CALLABLE_C_ABI) &&
            signature->parameters[parameter].mode!=XR_PARAM_REF &&
            xr_xir_callable_signature(&ctx->types,signature->parameters[parameter].type) &&
            !xr_xir_type_is_c_callable(&ctx->types,signature->parameters[parameter].type);
    }
    bool callback = callback_context && !escaping && !plan->fixed_arguments && expected.present &&
        xr_xir_callable_signature(&ctx->types,expected.type);
    if (callback) {
        ctx->effect_argument = argument;
    }
    bool completed = source_plan_complete(ctx,argument,value);
    ctx->effect_argument = previous_argument;
    if (!completed) return false;
    if (!source_call_known(ctx,solution,formal) && xr_xir_callable_signature(&ctx->types,formal) &&
        !xr_xir_callable_signature(&ctx->types,value->type))
        return source_fail(ctx,argument->syntax,XR_XIR_BAD_TYPE,xr_xir_callable_mismatch(&ctx->types,value->type,formal,true));
    if (encode && !source_json_encoding_operand(ctx, argument->syntax, value)) return false;
    if (path_root) {
        if (value->type != XR_XIR_JSON_VALUE && !xr_xir_json_object_type(&ctx->types, value->type))
            return source_fail(ctx, argument->syntax, XR_XIR_BAD_TYPE, "JSON path requires a JSON.Value or JSON.Object root");
        if (!source_json_carrier(ctx, argument->syntax, value)) return false;
    }
    XrXirTypedBodyAction consuming={0};
    if(!source_call_rest_argument(plan,a)&&!source_hir_call_use(ctx,node,plan,
        (XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_PLAN,.formal=parameter},NULL,&consuming))return false;
    if(consuming.consuming&&source_call_argument_access(call,a)==XR_CALL_ARG_PLAIN&&
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_COPY,value->type,{value->id},{0},0,{0}},value))return false;
    return source_call_rest_argument(plan,a) || source_hir_call_use(ctx,node,plan,(XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_VALUE,
        .formal=parameter,.argument=a,.failure="indirect argument type mismatch"},value,NULL);
}
static bool source_call_plan_arguments(SourceContext *ctx, SourceNode *node,
    const SourceCallPlan *plan,const SourceCallSyntax *call,const XrXirConstraint *own_constraints) {
    uint32_t prefix=plan->prefix.count, count=plan->substitution.count;
    if (prefix>count) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call binder prefix exceeds its declaration");
    uint32_t own=count-prefix;
    if (call->type_arg_count && (!own || (uint32_t)call->type_arg_count!=own || !call->type_args))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"call requires its exact own type arguments");
    XrXirType *types=(XrXirType *)plan->substitution.types;
    bool inferred=own && !call->type_arg_count, ok=false;
    SourceCallSolution solution={0};
    if (inferred) {
        if (!source_call_solve(ctx,node,prefix,types,count,&solution)) return false;
    } else if (own) {
        if (!own_constraints) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"call own binder constraints are missing");
        uint32_t *markers=source_alloc(ctx,own,sizeof(*markers));
        if (!markers) return false;
        for (uint32_t p=0;p<own;++p) markers[p]=own_constraints[p].markers;
        for (uint32_t p=0;p<own;++p) {
            if (ctx->diagnostic.status!=XR_XIR_OK) return false;
            bool accepted=(markers[p] & XR_XIR_CONSTRAINT_ERROR) ?
                source_error_type_ref(ctx,call->type_args[p],&types[prefix+p]) :
                source_type(ctx,call->type_args[p],&types[prefix+p]);
            if (!accepted) return false;
        }
        source_retire_array(ctx,markers);
    }
    uint32_t argument_count=(uint32_t)call->arg_count;
    SourceCallArgumentPlan *arguments=argument_count ? source_recipe_storage(ctx,argument_count,sizeof(*arguments)) : NULL;
    bool *references=argument_count ? source_recipe_storage(ctx,argument_count,sizeof(*references)) : NULL;
    if (argument_count && (!arguments || !references)) goto done;
    if (!source_call_collect_arguments(ctx,plan,call,arguments,references)) goto done;
    SourceCallArgumentCompletion completion={plan,call,arguments,references,inferred?&solution:NULL};
    for (uint32_t a=0;a<argument_count;++a)
        if (!source_call_complete_argument(ctx,node,&completion,a)) goto done;
    if (!source_call_spread_events(ctx,node,call,plan,completion.solution,argument_count)) goto done;
    if (plan->json_edit_root) {
        const SourceJsonEditRoot *root = plan->json_edit_root;
        if (!root->syntax) {
            source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "JSON path editor lost its root binding");
            goto done;
        }
        SourceValue *root_value = &plan->values[root->argument];
        if (!source_json_edit_read(ctx, root, root_value) ||
            !source_json_carrier(ctx, root->syntax, root_value) ||
            !source_hir_call_use(ctx, root->syntax, plan, (XrXirTypedCallUseInput){.kind=XR_XIR_TYPED_CALL_VALUE,
                .formal=0,.argument=root->argument}, root_value, NULL)) goto done;
    }
    if (inferred && !source_call_solved(ctx,node,plan,&solution)) goto done;
    /* The call's borrow begins after every argument value has completed. */
    for (uint32_t a=0;a<argument_count;++a) if (references[a]) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        SourceName *binding=source_ref_binding(ctx,source_call_argument_syntax(call,a));
        if (!binding || !source_fact_push(ctx,binding,0)) goto done;
    }
    ok=source_call_binding_values(ctx,node,plan);
done:
    return ok;
}

/* Temporary recipes are consumed before returning and never enter source queries. */
typedef struct SourceCallConversions {
    SourceCallFamily family;
    SourceSubstitution substitution;
    const XrXirType *formals;
    const XrXirCallableParameter *concrete;
    SourceValue *values;
    uint32_t count, value_offset;
    bool fixed_generic_values;
} SourceCallConversions;
static bool source_call_conversions(SourceContext *ctx, SourceNode *node, const SourceCallConversions *request) {
    if (!request->count) return true;
    uint32_t first=request->count;
    XrXirTypedConversion *recipes=NULL;
    bool ok=false;
    for (uint32_t p=0;p<request->count;++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        XrXirType expected;
        if (request->family==SOURCE_CALL_FUNCTION) {
            if (!source_substitute(ctx,&request->substitution,request->formals[p],0,&expected)) goto done;
        } else expected=request->concrete[p].type;
        bool binding = false;
        if (!source_effect_argument_bound(ctx,request->values[p+request->value_offset],expected,&binding)) goto done;
        if (binding) {
            if (recipes) {
                XrXirType actual = request->values[p+request->value_offset].type;
                recipes[p-first] = (XrXirTypedConversion){.source=actual,.target=actual,.declared_bound=actual};
            }
            continue;
        }
        XrXirTypedConversion recipe;
        bool generic_value=!request->fixed_generic_values && request->family==SOURCE_CALL_FUNCTION &&
            xir_effect_parameter_identity(request->formals[p],XR_XIR_EFFECT_PARAMETER_FIXED);
        if (!source_conversion_plan_bound(ctx,node,request->values[p+request->value_offset].type,
            (SourceExpectedType){true,expected, false, false},generic_value,&recipe)) goto done;
        if (!recipes && recipe.kind!=XR_XIR_TYPED_CONVERSION_IDENTITY) {
            recipes=source_scratch(ctx,request->count-p,sizeof(*recipes),true);
            if (!recipes) goto done;
            first=p;
        }
        if (recipes) recipes[p-first]=recipe;
    }
    for (uint32_t p=first;p<request->count;++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto done;
        SourceValue *value=&request->values[p+request->value_offset];
        if (!source_conversion_emit(ctx,&recipes[p-first],value)) goto done;
        if (value->type!=recipes[p-first].target) {
            source_fail(ctx,node,XR_XIR_BAD_TYPE,request->family==SOURCE_CALL_FUNCTION ?
                "direct argument type mismatch" : "interface method argument type mismatch"); goto done;
        }
    }
    ok=true;
done:
    xr_compile_resources_free(recipes); return ok;
}
