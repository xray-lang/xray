/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_class_stages.inc.c - Definition-owned constructor field transactions
 *
 * KEY CONCEPT:
 *   Parent initialization produces fields, never a second class object.
 */
static SourceNode *source_class_constructor(SourceContext *ctx,const SourceClassDeclForm *type) {
    for(int m=0;m<type->method_count;++m)
        if(source_is_method(ctx, type->methods[m]) && source_method_decl_form(ctx, type->methods[m]).is_constructor)
            return type->methods[m];
    return NULL;
}
/* Tell from the declaration alone why a class cannot take part in a field
 * transaction, and which NODE of it says so. Only a derived class needs one. */
static const char *source_class_stage_refusal(SourceContext *ctx,SourceNode **node) {
    SourceClassDeclForm type = source_class_decl_form(ctx, *node);
    if(type.type_param_count)return "a generic class cannot extend another class yet";
    for(int i=0;i<type.interface_count;++i)
        if(source_sendable_marker(ctx,type.interfaces[i]))return "a Sendable class cannot extend another class yet";
    SourceNode *constructor=source_class_constructor(ctx,&type);
    if(!constructor)return NULL;
    SourceMethodDeclForm method = source_method_decl_form(ctx, constructor);
    if(method.is_private || method.is_protected) {
        *node=constructor;return "a derived class cannot have a non-public constructor yet";
    }
    if(method.throws_clause.type) {
        *node=constructor;return "a derived constructor cannot declare errors yet";
    }
    return NULL;
}
/* Leave simple field stores in the leaf constructor. A tuple round trip
 * can cost more than a literal, a projection or a zero-argument call.
 * Opaque storage must go directly into the object, never a field tuple. */
static bool source_class_computed_fields(SourceContext *ctx, uint32_t owner, SourceNode *constructor) {
    const XrXirNominalDeclaration *decl = &ctx->nominals.declarations[owner];
    if (!decl->field_count) return false;
    for (uint32_t f = 0; f < decl->field_count; ++f) {
        if (!(f % 64) && !source_request_poll(ctx, constructor)) return false;
        XrXirType field = decl->fields[f].type;
        const XrXirNominalNativeRecord *native = xr_xir_nominal_native_record(&ctx->types, field);
        if (field == XR_XIR_BUFFER_STORAGE || (native && xir_native_opaque_storage(native->native_id)))
            return false;
    }
    SourceNode *body = source_method_decl_form(ctx, constructor).body;
    if (!body) return false;
    SourceBlockForm block = source_block_form(ctx, body);
    for (int i = 0; i < block.count; ++i) {
        SourceNode *statement = block.statements[i];
        if (!(i % 64) && !source_request_poll(ctx, statement)) return false;
        if (!source_is_member_assignment(ctx, statement)) return true;
        SourceNode *value = source_child(ctx, statement, 1);
        if (!value || !value->row.count) continue;
        if (value->row.count == 1 && (source_is_member(ctx, value) || source_is(value, XR_HIR_NODE_CALL)))
            continue;
        return true;
    }
    return false;
}
static bool source_class_stage_eligible(SourceContext *ctx, SourceNode *node, uint32_t owner) {
    if(!node || source_item(ctx, node) != XR_HIR_DEF_CLASS)return false;
    SourceClassDeclForm type = source_class_decl_form(ctx, node);
    SourceNode *constructor = source_class_constructor(ctx, &type);
    if (!constructor || source_class_stage_refusal(ctx, &node)) return false;
    const XrHirDefinition *decl = source_definition(ctx, node);
    return type.super_name || (decl->flags & XR_HIR_DEF_HAS_CHILD) ||
        (ctx->linkage_kind == XR_XIR_LIBRARY && type.is_open) ||
        source_class_computed_fields(ctx, owner, constructor);
}
static bool source_class_stage_declare(SourceContext *ctx,SourceName *owner,
    uint32_t constructor,uint32_t index,bool implicit) {
    ctx->function=index;ctx->module=owner->module;
    XrXirFunction function=ctx->functions[constructor];
    XrXirType result;uint32_t count=ctx->nominals.declarations[owner->index].field_count;
    XrXirCallableParameter *fields=count?source_alloc(ctx,count,sizeof(*fields)):NULL;
    if(count&&!fields)return false;
    for(uint32_t f=0;f<count;++f)
        fields[f]=(XrXirCallableParameter){ctx->nominals.declarations[owner->index].fields[f].type,XR_PARAM_READ,0};
    if(!source_hir_tuple_type(ctx,fields,count,&result))return false;
    function.name="$class_fields";function.name_length=13;function.result=result;
    ctx->functions[index]=function;
    SourceFunction *body=&ctx->bodies[index];body->node=ctx->bodies[constructor].node;body->module=owner->module;
    body->parameters=ctx->bodies[constructor].parameters;
    if(implicit) {
        body->infer_errors=body->infer_initializer=true;
        if(!source_nominal_function_scope(ctx,index,owner))return false;
    } else if(!source_method_parameter_scope(ctx,body->node,&body->parameter_scope))return false;
    SourceName symbol={0};symbol.name=function.name;symbol.node=body->node;
    if(!source_query_declare(ctx,&symbol,XR_XIR_SOURCE_FUNCTION,owner->declaration,
        (XrXirSourceRange){.module=ctx->module}))return false;
    body->declaration=symbol.declaration;
    ctx->identities[index]=ctx->identities[constructor];
    ctx->identities[index].exported=0;ctx->identities[index].member_access=XR_XIR_MEMBER_PRIVATE;
    ctx->identities[index].method_kind=XR_XIR_CONSTRUCTOR_FIELDS;
    ctx->bodies[constructor].constructor_stage=index+1;
    return true;
}
static bool source_class_stage_declarations(SourceContext *ctx,uint32_t *next) {
    for(uint32_t d=0;d<ctx->nominals.count;++d) {
        SourceName *owner=ctx->nominal_sources[d];
        if(owner->checked_library || !owner->node)continue;
        if(ctx->nominals.declarations[d].parent) {
            SourceNode *node=owner->node;
            const char *refusal=source_class_stage_refusal(ctx,&node);
            ctx->module=owner->module;
            if(refusal)return source_fail(ctx,node,XR_XIR_UNSUPPORTED,refusal);
        }
        if (!source_class_stage_eligible(ctx, owner->node, d)) continue;
        if(!source_request_poll(ctx,owner->node))return false;
        if (ctx->function_count >= ctx->function_capacity)
            return source_fail(ctx, owner->node, XR_XIR_BUDGET, "class field helper capacity exhausted");
        ++ctx->function_count;
        ++ctx->first_closure;
        ++ctx->next_closure;
        uint32_t constructor=source_hir_nominal_defaults(ctx,d).constructor;
        if(!constructor || *next>=ctx->first_closure)return source_fail(ctx,owner->node,XR_XIR_BAD_STRUCTURE,"class field helper has no constructor owner");
        if(!source_class_stage_declare(ctx,owner,constructor,(*next)++,false))return false;
    }
    return ctx->diagnostic.status==XR_XIR_OK;
}
static bool source_class_stage_result(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    uint32_t owner=ctx->identities[ctx->function].nominal_owner-1;
    uint32_t count=ctx->nominals.declarations[owner].field_count;
    uint32_t parent=ctx->nominals.declarations[owner].parent;
    if(parent && !ctx->bodies[ctx->function].constructor_super) {
        XrXirLiteral name=ctx->nominals.declarations[parent-1].name;char message[256];
        if(source_format(ctx,message,sizeof(message),"E0361: Constructor must call super() because '%.*s' is its parent class",
            (int)name.length,(const char *)name.bytes)!=XR_DIAG_OK)
            return source_fail(ctx,node,XR_XIR_BUDGET,"class name size exhausted");
        return source_fail(ctx,ctx->bodies[ctx->function].node,XR_XIR_BAD_TYPE,message);
    }
    SourceValue *fields=count?source_alloc(ctx,count,sizeof(*fields)):NULL;if(count&&!fields)return false;
    for(uint32_t f=0;f<count;++f)if(!source_constructor_read(ctx,f,&fields[f]))return false;
    return source_tuple_construct(ctx,node,ctx->functions[ctx->function].result,fields,count,NULL,value);
}
static bool source_class_stage_call(SourceContext *ctx,SourceNode *node,uint32_t helper,
    SourceValue *arguments,SourceValue *value) {
    XrXirFunction function=ctx->functions[helper];
    SourceCallPlan plan={.family=SOURCE_CALL_FUNCTION,.function_parameters=function.parameters,.declaration={.function=helper}};
    if(!source_hir_call_prepare(ctx,node,&plan,function.parameter_count))return false;
    for(uint32_t p=0;p<function.parameter_count;++p) {
        uint32_t mode=xr_xir_declared_parameter_mode(&ctx->types,function.parameters[p],function.consume_parameters,function.consume_parameter_count,p);
        XrXirTypedCallUseInput input={.kind=XR_XIR_TYPED_CALL_ACCESS,.formal=p,.argument=p,
            .access=mode==XR_PARAM_MOVE?XR_CALL_ARG_MOVE:mode==XR_PARAM_REF?XR_CALL_ARG_REF:XR_CALL_ARG_PLAIN};
        if(!source_hir_call_use(ctx,node,&plan,input,NULL,NULL))return false;
    }
    return source_hir_call_commit(ctx,node,&plan,arguments,function.parameter_count,function.parameter_count) &&
        source_hir_call_group(ctx,plan.signature,(XrXirInstruction){.op=XR_XIR_CALL,.type=function.result,.immediate=helper},arguments,value);
}
static bool source_class_stage_wrapper(SourceContext *ctx) {
    SourceFunction *body=&ctx->bodies[ctx->function];uint32_t helper=body->constructor_stage-1;
    XrXirFunction function=ctx->functions[ctx->function];
    if(source_is_method(ctx, body->node) && !source_constructor_parameters(ctx))return false;
    SourceValue *arguments=function.parameter_count?source_alloc(ctx,function.parameter_count,sizeof(*arguments)):NULL;
    if(function.parameter_count&&!arguments)return false;
    for(uint32_t p=0;p<function.parameter_count;++p)arguments[p]=(SourceValue){.id=p,.type=function.parameters[p]};
    SourceValue tuple;
    if(!source_class_stage_call(ctx,body->node,helper,arguments,&tuple))return false;
    uint32_t owner=ctx->identities[ctx->function].nominal_owner-1,count=ctx->nominals.declarations[owner].field_count;
    SourceValue *fields=count?source_alloc(ctx,count,sizeof(*fields)):NULL;if(count&&!fields)return false;
    for(uint32_t f=0;f<count;++f)if(!source_tuple_projection(ctx,body->node,tuple,f,&fields[f]))return false;
    SourceValue value;
    if(!source_hir_nominal_construct(ctx,body->node,&(SourceNominalEmission){function.result,0,fields,count},&value) ||
        !source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_RETURN,.args={value.id}},NULL))return false;
    ctx->returned=true;return true;
}
static bool source_class_field_defaults(SourceContext *ctx,uint32_t first) {
    SourceFunction *body=&ctx->bodies[ctx->function];
    uint32_t owner=ctx->identities[ctx->function].nominal_owner-1,count=ctx->nominals.declarations[owner].field_count;
    XrXirType type;
    if(!source_constructor_field_owner(ctx,&type))return false;
    bool implicit=source_item(ctx, body->node) == XR_HIR_DEF_CLASS;
    XrXirTypedNominalDefaults defaults=source_hir_nominal_defaults(ctx,owner);
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    if(first>count || defaults.count!=count || (count && !defaults.fields))
        return source_fail(ctx,body->node,XR_XIR_BAD_STRUCTURE,"class field defaults have no matching owner");
    for(uint32_t f=first;f<count;++f) {
        if(!(f%64) && !source_request_poll(ctx,body->node))return false;
        SourceValue value;
        if(defaults.fields[f]) {
            if(!source_hir_nominal_helper(ctx,body->node,type,f,&value,NULL))return false;
        } else if(implicit) {
            XrXirType storage;
            if(!source_constructor_storage_type(ctx,type,f,&storage) ||
                !source_default_value(ctx,body->node,storage,&value))return false;
        } else continue;
        if(!source_constructor_store(ctx,f,value))return false;
    }
    return true;
}
static bool source_class_parent_stage(SourceContext *ctx,SourceNode *node,uint32_t parent,
    uint32_t *constructor,uint32_t *helper) {
    if(!parent || parent>ctx->nominals.count)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"parent field transaction has no owner");
    *constructor=source_hir_nominal_defaults(ctx,parent-1).constructor;
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    if(!*constructor || *constructor>=ctx->function_count ||
        ctx->identities[*constructor].nominal_owner!=parent ||
        ctx->identities[*constructor].method_kind!=XR_XIR_CONSTRUCTOR ||
        ctx->identities[*constructor].member_access!=XR_XIR_MEMBER_PUBLIC)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0377: the constructor of the base class is not public");
    /* Source binds one stage at declaration. A Checked constructor wrapper
     * already has a verified first call, relocated with its owner. Neither
     * kind of child needs a search through all imported functions. */
    const SourceFunction *body=&ctx->bodies[*constructor];
    uint32_t stage=body->checked_library?0:body->constructor_stage;
    if(body->checked_library) {
        const XrXirFunction *wrapper=&ctx->functions[*constructor];
        if(wrapper->instruction_count && wrapper->instructions && wrapper->instructions[0].op==XR_XIR_CALL &&
            wrapper->instructions[0].immediate<ctx->function_count)
            stage=(uint32_t)wrapper->instructions[0].immediate+1;
    }
    if(!stage || stage>ctx->function_count || ctx->bodies[stage-1].checked_library!=body->checked_library ||
        ctx->identities[stage-1].nominal_owner!=parent ||
        ctx->identities[stage-1].module!=ctx->identities[*constructor].module ||
        ctx->identities[stage-1].method_kind!=XR_XIR_CONSTRUCTOR_FIELDS) {
        if (ctx->functions[*constructor].error_type != XR_XIR_NEVER)
            return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "E0350: a constructor that declares errors cannot be inherited yet");
        /* Every admitted open library class supplies a stage, including
         * classes that rely on an implicit initializer. */
        return source_fail(ctx, node, XR_XIR_BAD_STRUCTURE, "the base class has no matching field initializer");
    }
    *helper=stage-1;
    return true;
}
static bool source_class_accept_prefix(SourceContext *ctx,SourceNode *node,uint32_t parent,SourceValue tuple) {
    uint32_t prefix=ctx->nominals.declarations[parent-1].field_count;
    for(uint32_t f=0;f<prefix;++f) {
        SourceValue field;
        if(!source_tuple_projection(ctx,node,tuple,f,&field) || !source_constructor_store(ctx,f,field))return false;
    }
    ctx->bodies[ctx->function].constructor_super=true;
    return source_class_field_defaults(ctx,prefix);
}
static bool source_class_implicit_derived(SourceContext *ctx,SourceName *owner,uint32_t parent) {
    SourceNode *node=owner->node;
    if(ctx->identities[ctx->function].method_kind!=XR_XIR_CONSTRUCTOR_FIELDS)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"derived initializer has no field transaction");
    uint32_t constructor,helper;
    if(!source_class_parent_stage(ctx,node,parent,&constructor,&helper))return false;
    if(ctx->functions[constructor].parameter_count)
        return source_fail(ctx,node,XR_XIR_UNSUPPORTED,"the constructor of the base class takes parameters, so this class needs its own constructor that calls `super(...)`");
    XrXirNominalDeclaration decl=ctx->nominals.declarations[owner->index];
    SourceValue tuple;
    return source_constructor_places(ctx,owner->type,&decl) &&
        source_class_stage_call(ctx,node,helper,NULL,&tuple) &&
        source_class_accept_prefix(ctx,node,parent,tuple) && source_constructor_return(ctx,node);
}
static bool source_class_super(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    const XrXirFunctionIdentity *identity=&ctx->identities[ctx->function];
    uint32_t parent=identity->nominal_owner?ctx->nominals.declarations[identity->nominal_owner-1].parent:0;
    if(!parent)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0362: super() can only be called in a class that extends another class");
    /* Only the body of the constructor has a first statement, so a call from a
     * method or from a closure in the body never is one. */
    SourceNode *block=identity->method_kind==XR_XIR_CONSTRUCTOR_FIELDS?
        source_method_decl_form(ctx, ctx->bodies[ctx->function].node).body:NULL;
    SourceNode *first=block && source_is_block(block) && source_block_form(ctx, block).count?source_block_form(ctx, block).statements[0]:NULL;
    if(first && source_is(first, XR_HIR_NODE_EVALUATE))first=source_only(ctx, first);
    if(first!=node)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0359: super() must be the first statement in constructor 'init'");
    uint32_t constructor,helper;
    if(!source_class_parent_stage(ctx,node,parent,&constructor,&helper))return false;
    SourceCallSyntax syntax;
    if(!source_call_syntax(ctx,node,&syntax))return false;
    if(!syntax.arg_labels&&!source_argument_arity(ctx,node,constructor,(uint32_t)syntax.arg_count))return false;
    XrXirFunction function=ctx->functions[helper];SourceCallStorage storage={0};
    if(!source_call_storage(ctx,0,function.parameter_count,&storage))return false;
    SourceCallPlan plan={.family=SOURCE_CALL_FUNCTION,.function_parameters=function.parameters,
        .values=storage.values,.declaration={.function=helper}};
    if(!source_call_expand(ctx,node,&syntax,&plan,function.parameter_count) ||
        !source_call_plan_arguments(ctx,node,&plan,&syntax,NULL))return false;
    for(uint32_t p=0;p<function.parameter_count;++p) {
        if(!source_call_default_needed(&plan,p,(uint32_t)syntax.arg_count))continue;
        if(!source_argument_default(ctx,node,constructor,p,&plan.substitution,plan.fixed_arguments,&storage.values[p]))return false;
    }
    SourceValue tuple;
    if(!source_hir_call_commit(ctx,node,&plan,storage.values,function.parameter_count,(uint32_t)syntax.arg_count) ||
        !source_hir_call_group(ctx,plan.signature,(XrXirInstruction){.op=XR_XIR_CALL,.type=function.result,.immediate=helper},storage.values,&tuple))return false;
    if(!source_class_accept_prefix(ctx,node,parent,tuple))return false;
    *value=(SourceValue){.id=UINT32_MAX,.type=XR_XIR_UNIT};return true;
}
