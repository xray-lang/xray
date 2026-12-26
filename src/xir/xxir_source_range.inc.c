/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_range.inc.c - Canonical range expressions through ordinary class calls
 *
 * KEY CONCEPT:
 *   Literal authority selects the owned prelude constructor; lexical names and
 *   ordinary constructor access checks keep their existing meaning.
 */
static bool source_range_is(SourceContext *ctx,XrXirType type) {
    SourceName *name=source_prelude_name(ctx,"Range");
    const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,type);
    return name && name->kind==SOURCE_NOMINAL && name->module+1==ctx->prelude_module &&
        node && node->kind==XR_XIR_TYPE_NOMINAL && node->nominal.declaration==name->index &&
        node->nominal.argument_count==1;
}
/* What a range counts through. */
static XrXirType source_range_element(SourceContext *ctx,XrXirType range) {
    return xr_xir_type_node(&ctx->types,range)->nominal.arguments[0];
}
/* Count, endpoint membership and display use the authenticated prelude
 * bodies. None confers an interface witness on a type with a matching name. */
static bool source_range_query(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const char *name,const SourceValue *argument,XrXirType result,SourceValue *value) {
    const XrXirTypeNode *nominal=xr_xir_type_node(&ctx->types,receiver.type);
    SourceName *method=find_name(ctx,ctx->nominal_methods[nominal->nominal.declaration],name);
    if(!method) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"canonical Range query method is missing");
    const XrXirFunctionIdentity *identity=&ctx->identities[method->index];
    const XrXirFunction *function=&ctx->functions[method->index];
    const XrXirType element=source_range_element(ctx,receiver.type);
    uint32_t count=argument?2u:1u;
    if(identity->nominal_owner!=nominal->nominal.declaration+1 || identity->member_access ||
        !identity->exported || identity->method_kind!=XR_XIR_READ_METHOD || function->parameter_count!=count ||
        function->result!=result || function->error_type!=XR_XIR_NEVER ||
        (argument && (argument->type!=element || function->parameters[1]!=XR_XIR_TYPE_PARAMETER_BASE)))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"canonical Range query signature is invalid");
    SourceValue arguments[2]={receiver};
    if(argument)arguments[1]=*argument;
    XrXirInstruction call={XR_XIR_CALL,result,{0},{0},method->index,{0}};
    return source_type_arguments(ctx,node,&element,1,&call) && source_recipe_group(ctx,call,arguments,count,value);
}
static bool source_range_length(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value) {
    if(!source_range_is(ctx,receiver.type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"len requires the actual canonical Range declaration");
    return source_range_query(ctx,node,receiver,"count",NULL,XR_XIR_I64,value);
}
/* The integer type that two ends count in, or the unit type when they share none. */
static XrXirType source_range_common(SourceContext *ctx,XrXirType start,XrXirType end) {
    if(start==end) return xr_xir_type_is_integer(start) || source_is_integer_parameter(ctx,start) ? start : XR_XIR_UNIT;
    if(!xr_xir_type_is_integer(start) || !xr_xir_type_is_integer(end) ||
        xr_xir_integer_signed(start)!=xr_xir_integer_signed(end)) return XR_XIR_UNIT;
    return xr_xir_integer_bits(start)<xr_xir_integer_bits(end) ? end : start;
}
/* Reads both ends, the start first, and brings them to `wanted` or to the type
 * that they share. */
static bool source_range_ends(SourceContext *ctx,SourceNode *node,XrXirType wanted,SourceValue *start,SourceValue *end) {
    const SourceRangeForm range=source_range_form(ctx,node);
    if(!range.start || !range.end) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"range requires both endpoints");
    SourceExpectedType first,last;
    if(!source_known_type(ctx,range.start,&first) || !source_known_type(ctx,range.end,&last) ||
        !source_expression(ctx,range.start,first,start) || !source_expression(ctx,range.end,last,end)) return false;
    if(wanted==XR_XIR_UNIT) wanted=source_range_common(ctx,start->type,end->type);
    if(wanted==XR_XIR_UNIT) return source_fail_types(ctx,node,XR_XIR_BAD_TYPE,
        "E0324: the ends of a range need one integer type; convert one of them with `as`",start->type,"and",end->type);
    const SourceExpectedType place={true,wanted,false};
    XrXirTypedConversion conversion;
    return source_conversion_plan(ctx,range.start,start->type,place,&conversion) && source_conversion_emit(ctx,&conversion,start) &&
        source_conversion_plan(ctx,range.end,end->type,place,&conversion) && source_conversion_emit(ctx,&conversion,end);
}
static bool source_range_value(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceExpectedType known;
    SourceValue arguments[3];
    if(!source_known_type(ctx,node,&known)) return false;
    const XrXirType type=known.type;
    const bool ranged=known.present && source_range_is(ctx,type);
    if(!source_range_ends(ctx,node,ranged ? source_range_element(ctx,type) : XR_XIR_UNIT,&arguments[0],&arguments[1])) return false;
    if(!ranged) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"canonical Range is outside this module's authority");
    const XrXirTypeNode *nominal=xr_xir_type_node(&ctx->types,type);
    XrXirStatus status=library_range_record(&ctx->nominals.declarations[nominal->nominal.declaration]);
    if(status!=XR_XIR_OK) return source_fail(ctx,node,status,"canonical Range fields are invalid");
    uint32_t constructor=source_hir_nominal_defaults(ctx,nominal->nominal.declaration).constructor;
    if(!constructor || ctx->identities[constructor].nominal_owner!=nominal->nominal.declaration+1 ||
        ctx->identities[constructor].method_kind!=XR_XIR_CONSTRUCTOR ||
        ctx->identities[constructor].member_access!=XR_XIR_MEMBER_PUBLIC ||
        ctx->identities[constructor].exported!=1 ||
        ctx->functions[constructor].parameter_count!=3)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"canonical Range constructor is invalid");
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_BOOL,XR_XIR_BOOL,{0},{0},
        source_range_form(ctx, node).inclusive_end?1:0,{0}},&arguments[2])) return false;
    SourceCallPlan call={.family=SOURCE_CALL_CONSTRUCTOR,
        .function_parameters=ctx->functions[constructor].parameters,.declaration={.function=constructor}};
    if(!source_hir_call_prepare(ctx,node,&call,3))return false;
    for(uint32_t p=0;p<3;++p) {
        XrXirTypedCallUseInput input={.kind=XR_XIR_TYPED_CALL_ACCESS,.formal=p,.argument=p,.access=XR_CALL_ARG_PLAIN};
        if(!source_hir_call_use(ctx,node,&call,input,NULL,NULL))return false;
    }
    return source_constructor_emit(ctx,node,&(SourceConstructorEmission){type,constructor,3,arguments,call.signature},value);
}
/* A range counts by one. Indexing reads the captured receiver after evaluating
 * its index once. A narrow type may not hold the index, so its start and the
 * index are added as i64, and the sum is a number of the type again. */
static bool source_range_index(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    SourceNode *index,SourceValue *value) {
    SourceValue key={0},length={0},start={0};
    if (!source_range_is(ctx,receiver.type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"index requires the actual canonical Range declaration");
    if (!source_expression(ctx,index,(SourceExpectedType){true,XR_XIR_I64,false},&key)) return false;
    if (key.type!=XR_XIR_I64) return source_fail(ctx,index,XR_XIR_BAD_TYPE,"an index into a range must be i64");
    uint32_t declaration=xr_xir_type_node(&ctx->types,receiver.type)->nominal.declaration;
    XrXirStatus status=library_range_record(&ctx->nominals.declarations[declaration]);
    if (status!=XR_XIR_OK) return source_fail(ctx,node,status,"canonical Range fields are invalid");
    if (!source_range_length(ctx,node,receiver,&length) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_INDEX_CHECK,XR_XIR_UNIT,{key.id,length.id},{0},0,{0}},NULL) ||
        !source_hir_nominal_get(ctx,node,receiver,0,0,&start)) return false;
    const XrXirType element=start.type,sum=element==XR_XIR_U64 ? XR_XIR_U64 : XR_XIR_I64;
    return (start.type==sum || source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,sum,{start.id},{0},0,{0}},&start)) &&
        (key.type==sum || source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,sum,{key.id},{0},0,{0}},&key)) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ADD_INT,sum,{start.id,key.id},{0},0,{0}},value) &&
        (element==sum || source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONVERT_NUMBER,element,{value->id},{0},0,{0}},value));
}
