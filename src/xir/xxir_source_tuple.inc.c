/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_tuple.inc.c - Ordered evaluation with a non-Unit operand table
 */
static bool source_tuple_subscript(SourceContext *ctx, SourceNode *index, XrXirType tuple, uint32_t *field) {
    SourceStaticInteger integer;
    if (!source_required_integer(ctx, index, &integer))
        return source_fail(ctx, index, XR_XIR_BAD_TYPE, "Tuple index must be a compile-time integer");
    const XrXirTypeNode *signature = xr_xir_tuple_signature(&ctx->types, tuple);
    uint32_t arity = signature ? signature->parameter_count : 0;
    if (integer.value < 0 || (uint64_t)integer.value >= arity)
        return source_fail(ctx, index, XR_XIR_BAD_TYPE, "E0369: Tuple index out of range");
    *field = (uint32_t)integer.value;
    return true;
}
/* Index names participate in editor navigation even though projection emits
 * no operand for the index. Only the committed read publishes references. */
static bool source_tuple_index_references(SourceNode *node, void *owner) {
    SourceContext *ctx = owner;
    if (!node || source_is(node, XR_HIR_NODE_INT)) return true;
    if (!source_request_poll(ctx, node)) return false;
    if (source_is(node, XR_HIR_NODE_COMPTIME)) {
        SourceValue evaluated;
        SourceEarlyInteger *fact = source_integer_fact(ctx, node);
        SourceExpectedType expected = {0};
        if (fact && fact->hint != XR_XIR_UNIT)
            expected = (SourceExpectedType){.present=true,.type=fact->hint};
        return source_expression(ctx, node, expected, &evaluated);
    }
    if (source_is_member(ctx, node)) {
        SourceName *module = visible_name(ctx, source_variable_form(ctx, source_member_access_form(ctx, node).object).name);
        SourceName *target = imported_declaration(ctx, module, source_member_access_form(ctx, node).name);
        return target && source_query_module_qualifier(ctx, node, module) &&
            source_query_reference(ctx, node, module, target, XR_XIR_SOURCE_READ);
    }
    if (source_is_name(node)) {
        SourceName *binding = visible_name(ctx, source_variable_form(ctx, node).name);
        SourceName *target = binding && binding->kind == SOURCE_IMPORT ?
            imported_declaration(ctx, binding, binding->imported) : binding;
        return target && source_query_reference(ctx, node, binding, target, XR_XIR_SOURCE_READ);
    }
    return source_each_child(ctx, node, source_tuple_index_references, ctx);
}
typedef struct SourceTuplePrefix {
    XrXirTypedTupleContext context;
    uint32_t offset,count;
} SourceTuplePrefix;
/* The members a call expects of a tuple that is spread over its parameters. A
 * tuple settles the functions in it, also where a parameter leaves them open. */
static bool source_tuple_prefix(SourceContext *ctx,const SourceExpectedType *fields,uint32_t count,SourceTuplePrefix *out) {
    XrXirTypedTupleExpected *received=count?source_alloc(ctx,count,sizeof(*received)):NULL;
    if(count&&!received)return false;
    for(uint32_t p=0;p<count;++p) {
        if(ctx->diagnostic.status!=XR_XIR_OK)return false;
        XrXirType member=fields[p].type;
        if(fields[p].present&&!source_settle(ctx,&member))return false;
        received[p]=(XrXirTypedTupleExpected){member,fields[p].present,fields[p].inferred};
    }
    XrXirTypedTupleContextInput input={.types=&ctx->types,.fields=received,.count=count,.kind=XR_XIR_TYPED_TUPLE_PREFIX};
    XrXirTypedTupleContext context={0};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_tuple_context(ctx->typed_body,&input,ctx->request,&context,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,reason?reason:"Tuple prefix receive failed");
    *out=(SourceTuplePrefix){context,0,count};return true;
}
static bool source_tuple_context(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,
    uint32_t count,SourceTuplePrefix *out) {
    XrXirTypedTupleContextInput input={.types=&ctx->types,.type=expected.type,.count=count,
        .kind=XR_XIR_TYPED_TUPLE_EXACT,.from_type=true,.inferred=expected.inferred};
    XrXirTypedTupleContext context={0};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_tuple_context(ctx->typed_body,&input,ctx->request,&context,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,status==XR_XIR_BAD_TYPE?
        "E0352: the tuple has another number of elements than the type here":reason?reason:"Tuple context receive failed");
    uint32_t size=0;if(!xr_xir_typed_body_tuple_context_size(ctx->typed_body,context,&size))return false;
    *out=(SourceTuplePrefix){context,0,size};return true;
}
static SourceExpectedType source_tuple_field_context(SourceContext *ctx,SourceNode *node,const SourceTuplePrefix *context,uint32_t index) {
    if(!context)return (SourceExpectedType){.inferred=true};
    XrXirTypedTupleExpected expected={0};
    if(index>=context->count||!xr_xir_typed_body_tuple_expected(ctx->typed_body,context->context,context->offset+index,&expected)) {
        source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0352: the tuple has another number of elements than the type here");return (SourceExpectedType){0};
    }
    return (SourceExpectedType){expected.present,expected.type,expected.inferred};
}
/* A tuple keeps its members, so the type of a function in it is settled. */
static SourceExpectedType source_tuple_function_context(SourceContext *ctx, const SourceNode *node, uint32_t index) {
    SourceExpectedType tuple;
    const XrXirTypeNode *type = source_known_type(ctx, node, &tuple) && tuple.present ?
        xr_xir_tuple_signature(&ctx->types, tuple.type) : NULL;
    const XrXirType member = type && index < type->parameter_count ? type->parameters[index].type : XR_XIR_UNIT;
    return (SourceExpectedType){xr_xir_callable_signature(&ctx->types, member) != NULL, member, true};
}
static bool source_tuple_shape(SourceContext *ctx,SourceNode *node,XrXirType type,XrXirTypedTupleShape *shape,XrXirTypedTupleInfo *info) {
    const char *reason=NULL;XrXirStatus status=xr_xir_typed_body_tuple_receive(ctx->typed_body,&ctx->types,type,ctx->request,shape,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason?reason:"Tuple requires a statically known ordered shape");
    return xr_xir_typed_body_tuple_info(ctx->typed_body,*shape,info)||source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple shape has no owner");
}
static bool source_tuple_construct(SourceContext *ctx,SourceNode *node,XrXirType tuple,
    const SourceValue *fields,uint32_t count,const SourceTuplePrefix *context,SourceValue *value) {
    XrXirTypedTupleShape shape={0};XrXirTypedTupleInfo info={0};
    if(!source_tuple_shape(ctx,node,tuple,&shape,&info))return false;
    XrXirTypedTupleValue *values=count?source_alloc(ctx,count,sizeof(*values)):NULL;
    if(count&&!values)return false;
    for(uint32_t p=0;p<count;++p){if(ctx->diagnostic.status!=XR_XIR_OK)return false;values[p]=(XrXirTypedTupleValue){fields[p].type,fields[p].id};}
    XrXirTypedBodyScope scope={0};if(!source_hir_current_scope(ctx,&scope))return false;
    XrXirTypedTupleConstructInput input={.types=&ctx->types,.scope=scope,.origin=source_hir_origin(ctx,node,0),.shape=shape,
        .context=context?context->context:(XrXirTypedTupleContext){0},.values=values,
        .count=count,.context_offset=context?context->offset:0};
    XrXirTypedTupleAction action;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_tuple_construct(ctx->typed_body,&input,ctx->request,&action,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason?reason:"Tuple construction receive failed");
    SourceValue *payloads=action.tuple.physical_count?source_recipe_storage(ctx,action.tuple.physical_count,sizeof(*payloads)):NULL;
    if(action.tuple.physical_count&&!payloads)return false;
    for(uint32_t p=0;p<action.tuple.physical_count;++p){if(ctx->diagnostic.status!=XR_XIR_OK)return false;payloads[p]=fields[action.tuple.physical_fields[p]];}
    uint32_t before=ctx->bodies[ctx->function].count;
    if(action.operation==XR_XIR_INVALID)*value=(SourceValue){.id=UINT32_MAX,.type=action.type,.place={0}};
    else if(!source_recipe_group(ctx,(XrXirInstruction){action.operation,action.type,{0},{0},0,{0}},payloads,action.tuple.physical_count,value))return false;
    return source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=action.use},value,before);
}
static bool source_tuple_projection(SourceContext *ctx,SourceNode *node,SourceValue receiver,uint32_t field,SourceValue *value) {
    XrXirTypedTupleShape shape={0};XrXirTypedTupleInfo info={0};XrXirTypedBodyScope scope={0};
    if(!source_tuple_shape(ctx,node,receiver.type,&shape,&info)||!source_hir_current_scope(ctx,&scope))return false;
    XrXirTypedTupleFieldInput input={.types=&ctx->types,.scope=scope,.origin=source_hir_origin(ctx,node,0),
        .shape=shape,.receiver_type=receiver.type,.receiver=receiver.id,.field=field};
    XrXirTypedTupleAction action;const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_body_tuple_field(ctx->typed_body,&input,ctx->request,&action,&reason);
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,reason?reason:"Tuple projection receive failed");
    uint32_t before=ctx->bodies[ctx->function].count;
    return source_recipe_record(ctx,(XrXirInstruction){action.operation,action.type,{receiver.id,0},{0},action.field,{0}},value)&&
        source_hir_binding_emitted(ctx,&(XrXirTypedBindingAction){.use=action.use},value,before);
}
static bool source_tuple_expanded_literal(SourceContext *ctx,SourceNode *node,
    SourceExpectedType expected,SourceValue *value);
static bool source_tuple_literal(SourceContext *ctx,SourceNode *node,SourceExpectedType expected,SourceValue *value) {
    SourceTupleLiteralForm literal = source_tuple_literal_form(ctx, node);
    if (literal.count<0 || (literal.count && !literal.elements))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple literal ordered fields are missing");
    if (!literal.count) {
        SourceTuplePrefix context={0};
        if(expected.present) {
            XrXirTypedTupleContextInput input={.types=&ctx->types,.type=expected.type,.count=0,.kind=XR_XIR_TYPED_TUPLE_EXACT,.from_type=true};
            XrXirStatus status=xr_xir_typed_body_tuple_context(ctx->typed_body,&input,ctx->request,&context.context,NULL);
            if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"() is the value of a function that returns nothing; this place needs another type");
        }
        return source_tuple_construct(ctx,node,XR_XIR_UNIT,NULL,0,expected.present?&context:NULL,value);
    }
    if (ctx->active_expression->tuple_prefix)
        return source_tuple_expanded_literal(ctx,node,expected,value);
    for (int i=0;i<literal.count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (literal.elements[i] && source_is(literal.elements[i], XR_HIR_NODE_SPREAD))
            return source_tuple_expanded_literal(ctx,node,expected,value);
    }
    uint32_t count=(uint32_t)literal.count;
    SourceTuplePrefix context={0};if(expected.present&&!source_tuple_context(ctx,node,expected,count,&context))return false;
    XrXirCallableParameter *fields=source_alloc(ctx,count,sizeof(*fields));
    SourceValue *values=source_alloc(ctx,count,sizeof(*values));
    if (!fields || !values) return false;
    for (uint32_t i=0;i<count;++i) {
        SourceNode *child=literal.elements[i];SourceValue element={0};
        if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple literal entry is missing");
        SourceExpectedType hint=source_tuple_field_context(ctx,node,expected.present?&context:NULL,i);
        if (!hint.present) hint = source_tuple_function_context(ctx, node, i);
        if (!source_expression(ctx,child,hint,&element)) return false;
        fields[i]=(XrXirCallableParameter){element.type,0,0};
        values[i]=element;
    }
    XrXirType tuple=XR_XIR_UNIT;
    return source_hir_tuple_type(ctx,fields,count,&tuple)&&
        source_tuple_construct(ctx,node,tuple,values,count,expected.present?&context:NULL,value);
}
static bool source_tuple_spread_value(SourceContext *ctx,SourceNode *node,
    const SourceTuplePrefix *context,SourceValue *value) {
    /* A literal consumes its own statically expanded prefix. The enclosing
     * literal checks total arity; no speculative value evaluation is needed. */
    SourceExpression self = {.syntax = node, .tuple_prefix = source_is(node, XR_HIR_NODE_TUPLE) ? context : NULL};
    return source_expression_in(ctx, &self, (SourceExpectedType){0}, value);
}
static bool source_tuple_append(SourceContext *ctx,SourceNode *node,const SourceTuplePrefix *context,
    SourceValue element,SourceValue **fields,uint32_t *count,uint32_t *capacity) {
    if (*count>=65536) return source_fail(ctx,node,XR_XIR_BUDGET,"Tuple expanded arity exhausted");
    SourceExpectedType hint=source_tuple_field_context(ctx,node,context,*count);
    if(ctx->diagnostic.status!=XR_XIR_OK)return false;
    XrXirTypedConversion conversion;
    if (!source_conversion_plan(ctx,node,element.type,hint,&conversion) ||
        !source_conversion_emit(ctx,&conversion,&element)) return false;
    SourceValue *grown=source_query_append(ctx,*fields,count,capacity,sizeof(**fields));
    if (!grown) return false;
    *fields=grown;grown[*count-1]=element;return true;
}
static bool source_tuple_expanded_literal(SourceContext *ctx,SourceNode *node,
    SourceExpectedType expected,SourceValue *value) {
    SourceTupleLiteralForm literal = source_tuple_literal_form(ctx, node);
    const SourceTuplePrefix *context=ctx->active_expression->tuple_prefix;
    bool exact=context==NULL && expected.present;
    SourceTuplePrefix owned={0};
    if (exact) {
        if (!source_tuple_context(ctx, node, expected, UINT32_MAX, &owned))
            return false;
        context = &owned;
    }
    SourceValue *fields=NULL;uint32_t count=0,capacity=0;
    for (int i=0;i<literal.count;++i) {
        SourceNode *child=literal.elements[i];SourceValue element;
        if (!child || !((ctx)->diagnostic.status == XR_XIR_OK))
            return child ? false : source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple literal entry is missing");
        if (!source_is(child, XR_HIR_NODE_SPREAD)) {
            if (count>=65536) return source_fail(ctx,child,XR_XIR_BUDGET,"Tuple expanded arity exhausted");
            SourceExpectedType hint=source_tuple_field_context(ctx,child,context,count);
            if (!hint.present) hint = source_tuple_function_context(ctx, node, count);
            if(ctx->diagnostic.status!=XR_XIR_OK)return false;
            if (!source_expression(ctx,child,hint,&element)) return false;
            SourceValue *grown=source_query_append(ctx,fields,&count,&capacity,sizeof(*fields));
            if (!grown) return false;
            fields=grown;fields[count-1]=element;continue;
        }
        child=source_only(ctx, child);
        if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Tuple spread source is missing");
        SourceTuplePrefix tail={context?context->context:(XrXirTypedTupleContext){0},context?context->offset+count:0,
            context?context->count-count:0};
        if(context) {
            XrXirTypedTupleContext sliced={0};XrXirStatus status=xr_xir_typed_body_tuple_context_slice(ctx->typed_body,
                context->context,tail.offset,tail.count,ctx->request,&sliced);
            if(status!=XR_XIR_OK)return source_fail(ctx,child,status,"Tuple prefix slice receive failed");
            tail.context=sliced;tail.offset=0;
        }
        if (!source_tuple_spread_value(ctx,child,context ? &tail : NULL,&element)) return false;
        if (element.type==XR_XIR_UNIT) continue;
        XrXirTypedTupleShape shape={0};XrXirTypedTupleInfo info={0};
        XrXirStatus status=xr_xir_typed_body_tuple_receive(ctx->typed_body,&ctx->types,element.type,ctx->request,&shape,NULL);
        if(status!=XR_XIR_OK)return source_fail(ctx,child,status,status==XR_XIR_BAD_TYPE?
            "Tuple literal spread requires a statically known Tuple":"Tuple spread receive failed");
        if(!xr_xir_typed_body_tuple_info(ctx->typed_body,shape,&info))return false;
        for (uint32_t f=0;f<info.count;++f) {
            SourceValue field;
            if (!((ctx)->diagnostic.status == XR_XIR_OK) ||
                !source_tuple_projection(ctx,child,element,f,&field) ||
                !source_tuple_append(ctx,child,context,field,&fields,&count,&capacity)) return false;
        }
    }
    if (!count)return source_tuple_construct(ctx,node,XR_XIR_UNIT,NULL,0,context,value);
    XrXirCallableParameter *types=source_alloc(ctx,count,sizeof(*types));
    if (!types) return false;
    for (uint32_t f=0;f<count;++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        types[f]=(XrXirCallableParameter){fields[f].type,0,0};
    }
    XrXirType tuple;
    return source_hir_tuple_type(ctx,types,count,&tuple)&&source_tuple_construct(ctx,node,tuple,fields,count,context,value);
}
