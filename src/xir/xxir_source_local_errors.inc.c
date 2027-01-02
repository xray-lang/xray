/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_local_errors.inc.c - Declaration-based function-local error checks
 */
static bool source_declaration_failure(SourceContext *ctx, const XrXirModule *module,
    const XrXirConstraintSite *site, XrXirStatus status, const char *fallback);
static bool source_parameter_constraints(SourceContext *ctx, SourceNode *node,
    const SourceGenericParameter *parameter, XrXirConstraint *output);
#define SOURCE_ERROR_NONE "E0352: an error type is an enum, a union of enums or Error"
#define SOURCE_ERROR_UNBOUND "E0358: a type parameter can be an error type only with the bound `Error`"
static bool source_error_prove(SourceContext *ctx,XrXirType type) {
    const uint32_t id=(uint32_t)type;
    const bool parameter=id>=XR_XIR_TYPE_PARAMETER_BASE && id<XR_XIR_TYPE_PARAMETER_LIMIT;
    /* The declaration itself is proved once every signature has said what it
     * promises about its type parameters. */
    if (ctx->type_scope.active || !ctx->signatures_promised) {
        if (parameter && !ctx->type_scope.active) {
            const XrXirGeneric *generic=&ctx->generics[ctx->function];const uint32_t p=id-XR_XIR_TYPE_PARAMETER_BASE;
            return (p<generic->parameter_count && generic->constraints[p].markers & XR_XIR_CONSTRAINT_ERROR) ||
                source_fail(ctx,NULL,XR_XIR_BAD_TYPE,SOURCE_ERROR_UNBOUND);
        }
        if (parameter) {
            uint32_t p=id-XR_XIR_TYPE_PARAMETER_BASE;XrXirConstraint constraint={0};
            if (p>=ctx->type_scope.count || !ctx->type_scope.parameters)
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"error type parameter has no declaration scope");
            if (!source_parameter_constraints(ctx,ctx->type_scope.node,ctx->type_scope.parameters[p],&constraint)) return false;
            if (!(constraint.markers & XR_XIR_CONSTRAINT_ERROR))
                return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,SOURCE_ERROR_UNBOUND);
            return true;
        }
        if (type==XR_XIR_NEVER || type==XR_XIR_ERROR || xr_xir_type_is_enum(&ctx->types,type)) return true;
        const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,type);
        if (node && node->kind==XR_XIR_TYPE_UNION) {
            uint32_t count=node->parameter_count;
            const XrXirCallableParameter *members=node->parameters;
            for (uint32_t p=0;p<count;++p)
                if (!source_error_prove(ctx,members[p].type)) return false;
            return true;
        }
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,SOURCE_ERROR_NONE);
    }
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirProofContext proof={&module,{XR_XIR_CONTEXT_FUNCTION,ctx->function,0}};
    XrXirStatus status=xr_xir_compile_type_markers_prove(&ctx->compile,&proof,type,XR_XIR_CONSTRAINT_ERROR);
    if (status==XR_XIR_OK) status=xr_xir_compile_type_access(&ctx->compile,&module,ctx->function,type);
    return status==XR_XIR_OK || source_fail(ctx,NULL,status,parameter?SOURCE_ERROR_UNBOUND:SOURCE_ERROR_NONE);
}
static bool source_error_type_ref(SourceContext *ctx,SourceTypeRef *type,XrXirType *output) {
    if (!type) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"error type is missing");
    if (source_is_type_name(type) && source_type_ref_form(ctx, type).name && !source_type_ref_form(ctx, type).nchildren &&
        source_text_same(ctx,NULL,source_type_ref_form(ctx, type).name,"Never") && !source_nominal_name(ctx,source_type_ref_form(ctx, type).name)) {
        *output=XR_XIR_NEVER;return true;
    }
    if (source_type_kind(type) == XR_HIR_SYNTAX_UNION) {
        if (source_type_ref_form(ctx, type).nchildren<2 || !source_type_ref_form(ctx, type).children) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"error union is malformed");
        XrXirCallableParameter *members=source_alloc(ctx,(uint32_t)source_type_ref_form(ctx, type).nchildren,sizeof(*members));
        if (!members) return false;
        /* Prove every original member before interning may select Error. */
        for (int p=0;p<source_type_ref_form(ctx, type).nchildren;++p)
            if (!source_error_type_ref(ctx,source_type_ref_form(ctx, type).children[p],&members[p].type)) return false;
        return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
            .parameters=members,.parameter_count=(uint32_t)source_type_ref_form(ctx, type).nchildren},output);
    }
    if (!source_type(ctx,type,output)) return false;
    const SourceTypeRef *outside=ctx->type_reference;
    if (type->row.line) ctx->type_reference=type;
    const bool proved=source_error_prove(ctx,*output);
    ctx->type_reference=outside;
    return proved;
}
/* The error type of a declaration with the promises GUARANTEES. */
static bool source_error_clause_type(SourceContext *ctx,
    const SourceThrowsClause *clause, uint32_t guarantees, XrXirType *output) {
    XrXirType error=XR_XIR_NEVER;
    SourceTypeRef *type=clause->type;
    if (type && !source_error_type_ref(ctx,type,&error)) {
        /* A primitive type does not say where it is written; the clause does. */
        if (!type->row.line && clause->line>0) {
            ctx->diagnostic.line=clause->line;ctx->diagnostic.column=clause->column;
        }
        return false;
    }
    if (!source_error_prove(ctx,error)) return false;
    if (error == XR_XIR_ERROR && (guarantees & XR_XIR_FUNCTION_NO_ALLOC)) {
        source_fail(ctx, NULL, XR_XIR_BAD_TYPE, "E0333: an `Error` takes storage of its own when it is thrown, "
            "and this function must never allocate; name the errors that it throws");
        ctx->diagnostic.line = clause->line;
        ctx->diagnostic.column = clause->column;
        return false;
    }
    *output=error;return true;
}
static SourceTryRegion *source_try_region_begin(SourceContext *ctx,SourceNode *node) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    SourceTryRegion *region=source_alloc(ctx,1,sizeof(*region));
    if (!region) return NULL;
    *region=(SourceTryRegion){body->active_try,body->try_regions,node,false};
    body->active_try=body->try_regions=region;return region;
}
static void source_try_region_error(SourceTryRegion *region,XrXirType error) {
    if (error==XR_XIR_NEVER || error==XR_XIR_UNIT) return;
    for (;region;region=region->parent) region->throwing=true;
}
static bool source_local_escape_until(SourceContext *ctx,SourceNode *node,XrXirType error,
    SourceLocalHandler *handlers,SourceLocalHandler *stop,bool asserted,XrXirType *output) {
    if (error==XR_XIR_UNIT) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"call has no declared error type");
    if (error==XR_XIR_NEVER || asserted) { *output=XR_XIR_NEVER;return true; }
    const XrXirTypeNode *error_node=xr_xir_type_node(&ctx->types,error);
    bool union_error=error_node && error_node->kind==XR_XIR_TYPE_UNION;
    uint32_t member_count=union_error ? error_node->parameter_count : 1,escaping=0;
    XrXirCallableParameter *remaining=source_alloc(ctx,member_count,sizeof(*remaining));
    if (!remaining) return false;
    for (uint32_t p=0;p<member_count;++p) {
        XrXirType member=union_error ? error_node->parameters[p].type : error;
        bool handled=false;
        SourceLocalHandler *handler=handlers;
        for (;handler&&handler!=stop;handler=handler->previous)
            for (uint32_t i=0;i<handler->count;++i)
                handled|=handler->complete[i] && (handler->types[i]==XR_XIR_ERROR || handler->types[i]==member);
        if(stop&&!handler)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"scope error handler is outside its lexical chain");
        if (!handled) remaining[escaping++]=(XrXirCallableParameter){member,0,0};
    }
    if (!escaping) { *output=XR_XIR_NEVER;return true; }
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
        .parameters=remaining,.parameter_count=escaping},output);
}
static bool source_local_escape(SourceContext *ctx,SourceNode *node,XrXirType error,
    SourceLocalHandler *handlers,bool asserted,XrXirType *output) {
    return source_local_escape_until(ctx,node,error,handlers,NULL,asserted,output);
}
/* Record the declared errors delivered to each enclosing catch before that
 * catch's clauses run. An inner handler can consume part of a union. */
static bool source_catch_observe(SourceContext *ctx, SourceNode *node, XrXirType error,
    SourceLocalHandler *handlers) {
    if (error==XR_XIR_NEVER) return true;
    SourceLocalHandler *boundary=ctx->bodies[ctx->function].catch_inference_boundary;
    for (SourceLocalHandler *handler=handlers;handler && handler!=boundary;handler=handler->previous) {
        if (!handler->infer_binding || handler->incoming==XR_XIR_ERROR) continue;
        XrXirType reached;
        if (!source_local_escape_until(ctx,node,error,handlers,handler,false,&reached)) return false;
        if (reached==XR_XIR_NEVER || reached==handler->incoming) continue;
        XrXirCallableParameter members[]={{handler->incoming,0,0},{reached,0,0}};
        if (!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
            .parameters=members,.parameter_count=2},&handler->incoming)) return false;
    }
    return true;
}
static bool source_error_bound_failure(SourceContext *ctx, SourceNode *node,
    XrXirType error, XrXirType declared);

/* What the function that is being built declares that it throws. The Iterator
 * of a generator names the error that the generator ends with. */
static XrXirType source_local_bound(SourceContext *ctx) {
    const XrXirFunction *function=&ctx->functions[ctx->function];
    if (!(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR)) return function->error_type;
    const XrXirTypeNode *iterator=xr_xir_type_node(&ctx->types,function->result);
    return iterator && iterator->kind==XR_XIR_TYPE_ITERATOR ? iterator->result : XR_XIR_NEVER;
}
static bool source_local_accept(SourceContext *ctx, SourceNode *node, XrXirType error,
    SourceLocalHandler *handlers, bool asserted) {
    source_try_region_error(ctx->bodies[ctx->function].active_try,error);
    for(SourceTaskScope *scope=ctx->task_scope;scope;scope=scope->parent) if(scope->function==ctx->function) {
        XrXirType body_error=XR_XIR_NEVER;
        if(!source_local_escape_until(ctx,node,error,handlers,scope->handler,asserted,&body_error))return false;
        if(body_error!=XR_XIR_NEVER) {
            XrXirCallableParameter members[2]={{scope->body_error,XR_PARAM_READ,0},{body_error,XR_PARAM_READ,0}};
            if(!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
                .parameters=members,.parameter_count=2},&scope->body_error))return false;
        }
    }
    if (!asserted && !source_catch_observe(ctx,node,error,handlers)) return false;
    if (!source_local_escape(ctx,node,error,handlers,asserted,&error)) return false;
    if (error==XR_XIR_NEVER) return true;
    SourceFunction *body=&ctx->bodies[ctx->function];
    /* A cleanup has no error channel, whatever its function declares. */
    if (body->cleanup_depth)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,
            "E0387: defer must handle every business error inside its own body");
    const XrXirType declared=source_local_bound(ctx);
    const bool generator=(ctx->identities[ctx->function].promises & XR_XIR_FUNCTION_GENERATOR)!=0;
    XrXirType *bound=body->infer_initializer ? &body->initializer_seed :
        &ctx->functions[ctx->function].error_type;
    if (body->infer_errors && !generator) {
        XrXirCallableParameter members[2]={{*bound,0,0},{error,0,0}};
        if (!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
            .parameters=members,.parameter_count=2},bound)) return false;
        return true;
    }
    if (!xr_xir_error_bound_accepts(&ctx->types,error,declared)) {
        return source_error_bound_failure(ctx,node,error,declared);
    }
    return true;
}
static bool source_local_error(SourceContext *ctx, SourceNode *node, XrXirType error) {
    return source_local_accept(ctx,node,error,
        ctx->bodies[ctx->function].local_handler,
        ctx->bodies[ctx->function].error_context && ctx->bodies[ctx->function].error_context->asserted);
}
static bool source_local_error_arguments(SourceContext *ctx,uint32_t first,uint32_t count,
    const XrXirType **output) {
    const XrXirGeneric *caller=&ctx->generics[ctx->function];
    if (first>caller->argument_count ||
        count>caller->argument_count-first || (count && !caller->arguments) || (!count && first))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"call error substitution is invalid");
    *output=count?caller->arguments+first:NULL;return true;
}
static bool source_local_substitute_error(SourceContext *ctx,uint32_t target,
    const XrXirType *arguments,uint32_t count,XrXirType bound,XrXirType *output) {
    if (target>=ctx->function_count) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"call declaration is missing");
    if(count!=ctx->generics[target].parameter_count || (!!count!=!!arguments))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"call error substitution is invalid");
    SourceSubstitution substitution={arguments,count};
    if (bound==XR_XIR_UNIT) return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"call has no declared error type");
    return source_substitute(ctx,&substitution,bound,0,output);
}
static bool source_local_declared_error(SourceContext *ctx,uint32_t target,
    const XrXirType *arguments,uint32_t count,XrXirType *output) {
    if (target>=ctx->function_count) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"call declaration is missing");
    return source_local_substitute_error(ctx,target,arguments,count,ctx->functions[target].error_type,output);
}
static bool source_local_call_error(SourceContext *ctx,uint32_t target,
    uint32_t first,uint32_t count,XrXirType *output) {
    const XrXirType *arguments=NULL;
    return source_local_error_arguments(ctx,first,count,&arguments) &&
        source_local_declared_error(ctx,target,arguments,count,output);
}
static bool source_initialization_prepare(SourceContext *ctx,uint32_t function);
/* Initializers that run one another nest their preparation this deep. */
enum { SOURCE_INITIALIZER_NESTING = 64 };
/* The bound of a generated body that runs no other body whose errors are still
 * open. Preparing it here first leaves only bodies that run one another open. */
static bool source_initialization_settled(SourceContext *ctx,uint32_t target,bool *settled) {
    if (ctx->bodies[target].initializer_state<SOURCE_INITIALIZER_PREPARING &&
        ctx->preparing_initializers<SOURCE_INITIALIZER_NESTING && !source_initialization_prepare(ctx,target)) return false;
    *settled=ctx->bodies[target].initializer_state==SOURCE_INITIALIZER_PREPARED && !ctx->bodies[target].initializer_open;
    return true;
}
static bool source_initialization_require(SourceContext *ctx,uint32_t function);
static XrXirTypedNominalDefaults source_hir_nominal_defaults(SourceContext *ctx,uint32_t declaration);
static XrXirType source_local_operand_type(SourceContext *ctx,uint32_t value) {
    const XrXirFunction *function=&ctx->functions[ctx->function];
    const SourceFunction *body=&ctx->bodies[ctx->function];
    if (value<function->parameter_count) return function->parameters ? function->parameters[value] : XR_XIR_UNIT;
    uint32_t ordinal=value-function->parameter_count;
    if (ordinal>=body->count || !body->recipes) return XR_XIR_UNIT;
    const SourceInstructionRecipe *recipe=&body->recipes[ordinal];
    return recipe->owner==ctx->function && recipe->value==value ? recipe->instruction.type : XR_XIR_UNIT;
}
static XrXirType source_local_thrown_type(SourceContext *ctx,SourceValue value) {
    if (value.type!=XR_XIR_ERROR) return value.type;
    const XrXirFunction *function=&ctx->functions[ctx->function];
    const SourceFunction *body=&ctx->bodies[ctx->function];
    for (uint32_t walked=0;walked<body->count;++walked) {
        if (value.id<function->parameter_count) break;
        uint32_t ordinal=value.id-function->parameter_count;
        if (ordinal>=body->count) break;
        const XrXirInstruction *op=&body->recipes[ordinal].instruction;
        if (op->op==XR_XIR_COPY || op->op==XR_XIR_OWNED_RETAIN) {
            if (op->args[0]>=value.id) break;
            value.id=op->args[0];continue;
        }
        if (op->op==XR_XIR_ENUM_GET && op->immediate==XR_XIR_TASK_RESULT_ERROR && !op->args[1]) {
            XrXirTaskResultType outcome={0};
            if (xr_xir_task_result_type_info(&ctx->types,source_local_operand_type(ctx,op->args[0]),&outcome))
                return outcome.error;
        }
        break;
    }
    return XR_XIR_ERROR;
}
#include "xxir_native_callable.h"

/* An error whose value names its type: an enum, an error union or `Error`.
 * A type parameter names none until it is specialized. */
static bool source_local_named_error(const XrXirTypes *types,XrXirType error) {
    const XrXirTypeNode *node=xr_xir_type_node(types,error);
    return error==XR_XIR_ERROR || xr_xir_type_is_enum(types,error) || (node && node->kind==XR_XIR_TYPE_UNION);
}
/* A propagating call forwards such an error into its caller's declared bound:
 * the same type, a larger error union holding every member, or `Error`. */
static bool source_local_forwards(const XrXirTypes *types,XrXirType error,XrXirType bound) {
    const XrXirTypeNode *target=xr_xir_type_node(types,bound);
    if (error==bound && xr_xir_type_is_parameter(error)) return true;
    return source_local_named_error(types,error) && (error==bound || bound==XR_XIR_ERROR ||
        (target && target->kind==XR_XIR_TYPE_UNION && xr_xir_error_bound_accepts(types,error,bound)));
}
/* Whether the function that is being built hands this error on to its caller,
 * with no handler of its own around the call. */
static bool source_local_hands_on(SourceContext *ctx,XrXirType error) {
    const SourceFunction *caller=&ctx->bodies[ctx->function];
    if (caller->error_context || caller->local_handler) return false;
    /* A generated body throws whatever its calls throw. */
    if (caller->infer_initializer) return true;
    if (caller->infer_errors || !ctx->active_expression || ctx->active_expression->owner!=ctx->function) return false;
    bool initializer=caller->module<ctx->module_count && ctx->modules[caller->module].initializer==ctx->function;
    /* The startup wrapper builds its bound from the escaping errors. */
    if (initializer && !caller->frontier && source_local_named_error(&ctx->types, error)) return true;
    return caller->node && (source_item(ctx, caller->node) == XR_HIR_DEF_FUNCTION ||
        source_is_method(ctx, caller->node) || source_is(caller->node, XR_HIR_NODE_CLOSURE)) &&
        source_local_forwards(&ctx->types,error,source_local_bound(ctx));
}
static bool source_local_call(SourceContext *ctx,const XrXirInstruction *op,bool *propagates,bool *has_error_channel) {
    *propagates=false;
    *has_error_channel=false;
    XrXirType error=XR_XIR_NEVER;uint32_t target=UINT32_MAX, class_method=UINT32_MAX;
    if (op->op==XR_XIR_CALL) {
        if (op->immediate<0 || (uint64_t)op->immediate>=ctx->function_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"call declaration is missing");
        target=(uint32_t)op->immediate;
    } else if (op->op==XR_XIR_CALL_DEFAULT) {
        const XrXirDefaultBinding *binding=NULL;
        XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
        XrXirStatus status=xr_xir_compile_default_lookup(&ctx->compile,&module,op->targets[0],op->targets[1],&binding);
        if (status!=XR_XIR_OK || !binding || binding->function>=ctx->function_count)
            return source_fail(ctx,NULL,status==XR_XIR_OK?XR_XIR_BAD_STRUCTURE:status,"call default declaration is missing");
        target=binding->function;
    } else if (op->op==XR_XIR_CALL_INDIRECT) {
        if (op->immediate<0 || (uint64_t)op->immediate>UINT32_MAX)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"indirect call operand is invalid");
        uint32_t reference=(uint32_t)op->immediate;
        error=xr_xir_callable_error(&ctx->types,source_local_operand_type(ctx,reference));
        uint32_t parameters=ctx->functions[ctx->function].parameter_count;
        const SourceFunction *body=&ctx->bodies[ctx->function];
        if (reference>=parameters && reference-parameters<body->count) {
            const XrXirInstruction *producer=&body->recipes[reference-parameters].instruction;
            if (producer->op==XR_XIR_CLASS_METHOD_REF && producer->immediate>=0 &&
                (uint64_t)producer->immediate<ctx->function_count) class_method=(uint32_t)producer->immediate;
        }
    } else if (op->op==XR_XIR_CALL_REQUIREMENT) {
        if (xr_xir_required_interface(op)>=ctx->interfaces.count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"call requirement declaration is missing");
        const XrXirInterfaceDeclaration *owner=&ctx->interfaces.declarations[xr_xir_required_interface(op)];
        if (xr_xir_required_member(op)>=owner->method_count)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"call requirement member is missing");
        const XrXirInterfaceMethod *method=&owner->methods[xr_xir_required_member(op)];
        const XrXirTypeNode *signature=xr_xir_callable_signature(&ctx->types,method->signature);
        uint32_t first=op->type_arguments[0],count=op->type_arguments[1];
        const XrXirGeneric *caller=&ctx->generics[ctx->function];
        if (!signature || owner->parameter_count>UINT32_MAX-method->own_parameter_count ||
            count!=owner->parameter_count+method->own_parameter_count || first>caller->argument_count ||
            count>caller->argument_count-first || (count && !caller->arguments) || (!count && first))
            return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"call requirement error substitution is invalid");
        XrXirType declared=signature->element;
        SourceSubstitution substitution={count?caller->arguments+first:NULL,count};
        if (!source_substitute(ctx,&substitution,declared,0,&error)) return false;
    } else return true;
    SourceNode *node=ctx->active_expression && ctx->active_expression->owner==ctx->function ?
        ctx->active_expression->syntax : ctx->bodies[ctx->function].node;
    for (const SourceExpression *around = ctx->active_expression; around && around->owner == ctx->function; around = around->parent)
        if (source_is(around->syntax, XR_HIR_NODE_TRY)) { node = around->syntax; break; }
    if (target!=UINT32_MAX) {
        if (ctx->bodies[target].infer_initializer) {
            bool ready=ctx->bodies[target].initializer_state==SOURCE_INITIALIZER_READY ||
                (ctx->task_scope && ctx->task_scope->function==ctx->function) ||
                (!ctx->bodies[ctx->function].infer_initializer && !ctx->preparing_initializers),settled=false;
            if (ready ? !source_initialization_require(ctx,target) : !source_initialization_settled(ctx,target,&settled))
                return false;
            if (ready || settled) {
                const XrXirType *arguments=NULL;
                if (!source_local_error_arguments(ctx,op->type_arguments[0],op->type_arguments[1],&arguments) ||
                    !source_local_substitute_error(ctx,target,arguments,op->type_arguments[1],
                        ready ? ctx->functions[target].error_type : ctx->bodies[target].initializer_seed,&error)) return false;
                *has_error_channel=error!=XR_XIR_NEVER;
                if (!source_local_error(ctx,node,error)) return false;
                *propagates=*has_error_channel && source_local_hands_on(ctx,error);
                if (ready) return true;
            }
            SourceFunction *body=&ctx->bodies[ctx->function];
            uint32_t count=op->type_arguments[1];const XrXirType *source=NULL;
            if(!source_local_error_arguments(ctx,op->type_arguments[0],count,&source))return false;
            XrXirType *arguments=count?source_alloc(ctx,count,sizeof(*arguments)):NULL;
            if(count&&(!arguments||!source_copy_bytes(ctx,node,arguments,source,(size_t)count*sizeof(*arguments))))return false;
            SourcePendingError *site=source_alloc(ctx,1,sizeof(*site));
            if (!site) return false;
            *site=(SourcePendingError){body->pending_errors,body->local_handler,node,target,
                arguments,count,
                body->error_context && body->error_context->asserted,body->active_try,
                body->cleanup_depth!=0};
            body->pending_errors=site;
            if (settled) return true;
            /* Initializers that run one another keep their bounds open until
             * the initializer graph has reached a fixed point. */
            body->initializer_open=true;
            if (!site->asserted && !source_catch_observe(ctx,node,XR_XIR_ERROR,site->handler)) return false;
            *has_error_channel=true;
            *propagates=body->infer_initializer && ctx->identities[ctx->function].method_kind!=XR_XIR_CONSTRUCTOR_FIELDS &&
                source_local_hands_on(ctx,XR_XIR_ERROR);
            return true;
        }
        if (!source_local_call_error(ctx,target,op->type_arguments[0],op->type_arguments[1],&error)) return false;
    }
    *has_error_channel=error!=XR_XIR_NEVER;
    if (!source_local_error(ctx,node,error)) return false;
    /* A bound requirement and its dispatch witness each forward a single
     * call, including its error, without a source expression around it. */
    if ((op->op == XR_XIR_CALL_REQUIREMENT || class_method != UINT32_MAX) &&
        (!ctx->active_expression || ctx->active_expression->owner != ctx->function)) {
        *propagates=source_local_forwards(&ctx->types,error,ctx->functions[ctx->function].error_type);
        return true;
    }
    if ((op->op!=XR_XIR_CALL && op->op!=XR_XIR_CALL_INDIRECT && op->op!=XR_XIR_CALL_REQUIREMENT) ||
        (!ctx->bodies[ctx->function].infer_initializer && (!ctx->active_expression ||
            ctx->active_expression->owner!=ctx->function || !source_runs_callable(ctx, ctx->active_expression->syntax))))
        return true;
    /* The signature of a function value names its exact error, whatever body
     * it runs. A named target forwards its error once its body is known. */
    if (op->op==XR_XIR_CALL || class_method!=UINT32_MAX) {
        if (class_method!=UINT32_MAX) target=class_method;
        const SourceFunction *callee=&ctx->bodies[target];
        if (ctx->identities[target].promises & XR_XIR_FUNCTION_GENERATOR) return true;
        bool has_body = (callee->node && ((source_item(ctx, callee->node) == XR_HIR_DEF_FUNCTION && source_function_decl_form(ctx, callee->node).body) ||
            (source_is_method(ctx, callee->node) && source_method_decl_form(ctx, callee->node).body))) ||
            (callee->checked_library && ctx->functions[target].block_count) ||
            callee->block_count; /* A generated helper is complete before its first call. */
        if (!has_body) {
            XrXirDeclarations declarations;
            XrXirModule module = source_module_view(ctx, &declarations);
            if (!xir_strict_utf8_callable(&module, target)) return true;
        }
    }
    *propagates=source_local_hands_on(ctx,error);
    return true;
}
typedef struct SourceInitializationFrame {
    struct SourceInitializationFrame *next;
    uint32_t function;
} SourceInitializationFrame;
/* One more generated body whose error type has to settle with this graph. */
static bool source_initialization_frame(SourceContext *ctx,SourceInitializationFrame *head,
    SourceInitializationFrame **tail,uint32_t target) {
    if (!ctx->bodies[target].infer_initializer || ctx->bodies[target].initializer_state==SOURCE_INITIALIZER_READY) return true;
    for (const SourceInitializationFrame *seen=head;seen;seen=seen->next) {
        if (!source_request_poll(ctx,ctx->bodies[target].node)) return false;
        if (seen->function==target) return true;
    }
    SourceInitializationFrame *next=source_alloc(ctx,1,sizeof(*next));
    if (!next) return false;
    *next=(SourceInitializationFrame){NULL,target};(*tail)->next=next;*tail=next;
    return true;
}
/* Only generated initializer/default bodies contribute inferred edges. Every
 * ordinary, imported or explicit init declaration remains an authoritative leaf.
 * Working bounds are private until the complete reachable graph is stable. */
static bool source_initialization_require(SourceContext *ctx,uint32_t function) {
    if (function>=ctx->function_count)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"initialization declaration is missing");
    if (!ctx->bodies[function].infer_initializer) return true;
    if (ctx->bodies[function].initializer_state==SOURCE_INITIALIZER_READY) return true;
    uint32_t saved_function=ctx->function,saved_module=ctx->module;bool ok=false;
    SourceInitializationFrame *head=source_alloc(ctx,1,sizeof(*head));
    if (!head) return false;
    *head=(SourceInitializationFrame){NULL,function};SourceInitializationFrame *tail=head;
    for (SourceInitializationFrame *frame=head;frame;frame=frame->next) {
        uint32_t current=frame->function;
        if (ctx->bodies[current].initializer_state==SOURCE_INITIALIZER_READY) continue;
        ctx->function=current;ctx->module=ctx->bodies[current].module;
        if (!source_request_poll(ctx,ctx->bodies[current].node) ||
            !source_initialization_prepare(ctx,current)) goto done;
        for (SourcePendingError *site=ctx->bodies[current].pending_errors;site;site=site->next) {
            if (!source_request_poll(ctx,site->node)) goto done;
            uint32_t target=site->target;
            if (target>=ctx->function_count) {
                source_fail(ctx,site->node,XR_XIR_BAD_STRUCTURE,"initialization dependency is invalid");goto done;
            }
            if (!source_initialization_frame(ctx,head,&tail,target)) goto done;
        }
        /* A constructor promises what its field stage promises. */
        if (ctx->identities[current].method_kind==XR_XIR_CONSTRUCTOR_FIELDS) {
            const uint32_t constructor=source_hir_nominal_defaults(ctx,ctx->identities[current].nominal_owner-1).constructor;
            if (ctx->diagnostic.status!=XR_XIR_OK || !source_initialization_frame(ctx,head,&tail,constructor)) goto done;
        }
    }
    for (SourceInitializationFrame *frame=head;frame;frame=frame->next)
        if (ctx->bodies[frame->function].initializer_state!=SOURCE_INITIALIZER_READY)
            ctx->bodies[frame->function].initializer_bound=ctx->bodies[frame->function].initializer_seed;
    bool changed=true;
    while (changed) {
        changed=false;
        for (SourceInitializationFrame *frame=head;frame;frame=frame->next) {
            uint32_t current=frame->function;
            if (ctx->bodies[current].initializer_state==SOURCE_INITIALIZER_READY) continue;
            ctx->function=current;ctx->module=ctx->bodies[current].module;
            if (!source_request_poll(ctx,ctx->bodies[current].node)) goto done;
            XrXirType bound=ctx->bodies[current].initializer_seed;
            for (SourcePendingError *site=ctx->bodies[current].pending_errors;site;site=site->next) {
                if (!source_request_poll(ctx,site->node)) goto done;
                uint32_t target=site->target;
                XrXirType dependency=ctx->bodies[target].infer_initializer &&
                    ctx->bodies[target].initializer_state!=SOURCE_INITIALIZER_READY ? ctx->bodies[target].initializer_bound :
                    ctx->functions[target].error_type,error=XR_XIR_UNIT;
                if (!source_local_substitute_error(ctx,target,site->arguments,site->argument_count,dependency,&error) ||
                    !source_local_escape(ctx,site->node,error,site->handler,site->asserted,&error)) goto done;
                XrXirCallableParameter members[2]={{bound,0,0},{error,0,0}};
                if (!source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_UNION,
                    .parameters=members,.parameter_count=2},&bound)) goto done;
            }
            if (bound!=ctx->bodies[current].initializer_bound) {
                ctx->bodies[current].initializer_bound=bound;changed=true;
            }
        }
    }
    ctx->function=function;ctx->module=ctx->bodies[function].module;
    if (!source_request_poll(ctx,ctx->bodies[function].node)) goto done;
    for (SourceInitializationFrame *frame=head;frame;frame=frame->next) {
        uint32_t current=frame->function;
        if (ctx->bodies[current].initializer_state==SOURCE_INITIALIZER_READY) continue;
        ctx->functions[current].error_type=ctx->bodies[current].initializer_bound;
        ctx->bodies[current].initializer_state=SOURCE_INITIALIZER_READY;
    }
    ok=true;
done:
    ctx->function=saved_function;ctx->module=saved_module;return ok;
}
static bool source_redundant_try(SourceContext *ctx,SourceNode *node) {
    source_mistake_doubt(ctx);
    if(node&&source_is(node, XR_HIR_NODE_HANDLE)) {
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,
            "E0336: nothing in this try body can throw, so its catch never runs; remove it or move its code");
    }
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,
        "E0336: this expression cannot throw; remove the `try`");
}
static bool source_local_errors_finish(SourceContext *ctx) {
    uint32_t saved_function=ctx->function,saved_module=ctx->module;bool ok=false;
    for (uint32_t f=0;f<ctx->function_count;++f) {
        ctx->function=f;ctx->module=ctx->bodies[f].module;
        if (!source_request_poll(ctx,ctx->bodies[f].node) || !source_initialization_require(ctx,f)) goto done;
    }
    for (uint32_t f=0;f<ctx->function_count;++f) {
        ctx->function=f;ctx->module=ctx->bodies[f].module;
        for (SourcePendingError *site=ctx->bodies[f].pending_errors;site;site=site->next) {
            XrXirType error;
            if (!source_request_poll(ctx,site->node) ||
                !source_local_declared_error(ctx,site->target,site->arguments,site->argument_count,&error)) goto done;
            source_try_region_error(site->try_region,error);
            if (!site->cleanup && ctx->bodies[f].infer_initializer) continue;
            ctx->bodies[f].cleanup_depth=site->cleanup;
            bool accepted=source_local_accept(ctx,site->node,error,site->handler,site->asserted);
            ctx->bodies[f].cleanup_depth=0;
            if (!accepted) goto done;
        }
        for (SourceTryRegion *region=ctx->bodies[f].try_regions;region;region=region->next) {
            if (!source_request_poll(ctx,region->node)) goto done;
            if (!region->throwing) {
                source_redundant_try(ctx,region->node);goto done;
            }
        }
    }
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirConstraintSite site={0};
    XrXirStatus status=xr_xir_compile_declaration_constraints_verify(&ctx->compile,&module,&site);
    if (status!=XR_XIR_OK) {source_declaration_failure(ctx,&module,&site,status,"ready declaration type obligations failed");goto done;}
    ok=true;
done:
    ctx->function=saved_function;ctx->module=saved_module;return ok;
}
