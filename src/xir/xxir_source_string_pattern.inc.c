/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_string_pattern.inc.c - String operations that search for a pattern
 *
 * KEY CONCEPT:
 *   split, replace and replaceAll reject an empty pattern with a declared
 *   error. Each is a module-local throwing body over the existing String and
 *   Array operations. Receiver and arguments are evaluated once before
 *   validation; partial results retire through ordinary frame ownership.
 */
static bool source_string_split_slice(SourceContext *ctx,SourceValue text,
    SourceValue first,SourceValue last,SourceValue *output) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const XrNativeIntrinsicDeclaration *slice=xr_native_intrinsic_for_member(native,
        xr_native_declaration_member(native,"slice"));
    if(!slice || slice->implementation!=XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"split lost its canonical String slice declaration");
    SourceValue arguments[]={text,first,last};
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_CALL_INTRINSIC,XR_XIR_STRING,
        {0},{0},slice->id,{0}},arguments,3,output);
}
/* Throws EmptyPattern when the pattern has no runes. */
static bool source_string_pattern_check(SourceContext *ctx,XrXirType error,SourceValue pattern,
    SourceValue *zero,SourceValue *width) {
    SourceValue empty;
    if(!source_bits_constant(ctx,XR_XIR_I64,0,zero) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_STRING_LEN,XR_XIR_I64,{pattern.id},{0},0,{0}},width) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_EQ_INT,XR_XIR_BOOL,{width->id,zero->id},{0},0,{0}},&empty))return false;
    SourceGuard invalid;
    if(!source_guard_open(ctx,empty,false,&invalid))return false;
    SourceValue failure;
    if(!source_recipe_group(ctx,(XrXirInstruction){XR_XIR_ENUM_NEW,error,{0},{0},0,{0}},NULL,0,&failure) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_THROW,XR_XIR_UNIT,{failure.id},{0},0,{0}},NULL))return false;
    ctx->returned=true;return source_guard_close(ctx,&invalid);
}
static bool source_string_replace_body(SourceContext *ctx,XrXirType error,bool all) {
    SourceValue arguments[]={{.id=0,.type=XR_XIR_STRING},{.id=1,.type=XR_XIR_STRING},{.id=2,.type=XR_XIR_STRING}};
    SourceValue zero,width,answer;
    if(!source_string_pattern_check(ctx,error,arguments[1],&zero,&width) ||
        !source_recipe_group(ctx,(XrXirInstruction){XR_XIR_STRING_REPLACE,XR_XIR_STRING,{0},{0},all,{0}},arguments,3,&answer) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RETURN,XR_XIR_UNIT,{answer.id},{0},0,{0}},NULL))return false;
    ctx->returned=true;return finish_body(ctx);
}
static bool source_string_split_body(SourceContext *ctx,XrXirType result,XrXirType error) {
    SourceValue text={.id=0,.type=XR_XIR_STRING},pattern={.id=1,.type=XR_XIR_STRING};
    SourceValue zero,width,length;
    if(!source_string_pattern_check(ctx,error,pattern,&zero,&width) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_STRING_LEN,XR_XIR_I64,{text.id},{0},0,{0}},&length))return false;
    SourceValue array,storage,place,cursor;XrXirType array_cell,index_cell;
    if(!source_cell_type(ctx,result,&array_cell) || !source_cell_type(ctx,XR_XIR_I64,&index_cell) ||
        !source_recipe_group(ctx,(XrXirInstruction){XR_XIR_ARRAY_NEW,result,{0},{0},0,{0}},NULL,0,&array) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_NEW,array_cell,{array.id},{0},0,{0}},&storage) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_PLACE,result,{storage.id},{0},0,{0}},&place) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_NEW,index_cell,{zero.id},{0},0,{0}},&cursor))return false;
    uint32_t head=ctx->bodies[ctx->function].block_count;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{head},0,{0}},NULL) || !begin_block(ctx))return false;
    SourceValue start,position,done;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_READ,XR_XIR_I64,{cursor.id},{0},0,{0}},&start))return false;
    SourceValue search[]={text,pattern,start};
    if(!source_recipe_group(ctx,(XrXirInstruction){XR_XIR_STRING_INDEX_OF,XR_XIR_I64,{0},{0},0,{0}},search,3,&position) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_LT_INT,XR_XIR_BOOL,{position.id,zero.id},{0},0,{0}},&done))return false;
    SourceGuard tail;
    if(!source_guard_open(ctx,done,false,&tail))return false;
    SourceValue field,answer;
    if(!source_string_split_slice(ctx,text,start,length,&field) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_PUSH,XR_XIR_UNIT,{place.id,field.id},{0},0,{0}},NULL) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_READ,result,{storage.id},{0},0,{0}},&answer) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RETURN,XR_XIR_UNIT,{answer.id},{0},0,{0}},NULL))return false;
    ctx->returned=true;
    if(!source_guard_close(ctx,&tail) || !source_string_split_slice(ctx,text,start,position,&field) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_PUSH,XR_XIR_UNIT,{place.id,field.id},{0},0,{0}},NULL))return false;
    SourceValue next;
    if(!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ADD_INT,XR_XIR_I64,{position.id,width.id},{0},0,{0}},&next) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_WRITE,XR_XIR_UNIT,{cursor.id,next.id},{0},0,{0}},NULL) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_JUMP,XR_XIR_UNIT,{0},{head},0,{0}},NULL))return false;
    ctx->returned=true;return finish_body(ctx);
}
static bool source_string_pattern_producer(SourceContext *ctx,AstNode *node,const SourceStringPattern *pattern,
    XrXirType result,XrXirType error,uint32_t *output) {
    uint32_t **producers=&ctx->string_pattern_producers[pattern-source_string_patterns],count=pattern->parameters;
    uint32_t module=ctx->module;
    if(module>=ctx->module_count || ctx->bodies[ctx->function].module!=module)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"string pattern has no actual module owner");
    if(!*producers) {
        *producers=source_alloc(ctx,ctx->module_count,sizeof(**producers));
        if(!*producers)return false;
    }
    if((*producers)[module]) {
        uint32_t found=(*producers)[module]-1;
        if(found>=ctx->function_count || ctx->identities[found].module!=module ||
            ctx->functions[found].result!=result || ctx->functions[found].error_type!=error)
            return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"string pattern helper changed its owned signature");
        *output=found;return true;
    }
    uint32_t outer=ctx->function,index=ctx->function_count;
    if(index>=ctx->function_capacity || index>=ctx->compile.limits.functions)
        return source_fail(ctx,node,XR_XIR_BUDGET,"string pattern helper function capacity exhausted");
    XrXirType *parameters=source_alloc(ctx,count,sizeof(*parameters));char *name=source_alloc(ctx,40,1);
    if(!parameters || !name)return false;
    for(uint32_t p=0;p<count;++p)parameters[p]=XR_XIR_STRING;
    if(source_format(ctx,name,40,pattern->helper,index)!=XR_DIAG_OK)
        return source_fail(ctx,node,XR_XIR_BUDGET,"string pattern helper name exhausted");
    SourceName declaration={.name=name,.node=node};
    if(!source_query_declare(ctx,&declaration,XR_XIR_SOURCE_FUNCTION,0,source_query_range(ctx,node,NULL)) ||
        !source_query_syntax_role(ctx,declaration.declaration,XR_XIR_SOURCE_SYNTAX_NONE,0))return false;
    SourceFunction *body=&ctx->bodies[index];body->node=node;body->module=module;
    body->parameters=parameters;body->declaration=declaration.declaration;
    ctx->functions[index]=(XrXirFunction){.name=name,.name_length=(uint32_t)source_text_size(ctx,name),
        .parameters=parameters,.parameter_count=count,.result=result,.error_type=error};
    ctx->generics[index]=(XrXirGeneric){0};
    ctx->identities[index]=(XrXirFunctionIdentity){.module=module,.promises=XR_XIR_FUNCTION_NO_SUSPEND};
    ++ctx->function_count;
    bool returned=ctx->returned;SourceLoop *loop=ctx->loop;
    SourceName *locals=ctx->locals,*scope=ctx->scope;SourceFact *facts=ctx->facts;SourceEpoch *epochs=ctx->epochs;
    SourceTypeScope type_scope=ctx->type_scope;uint32_t alternatives=ctx->flow_alternatives,debug_function=ctx->debug_function;
    XrXirSourceDebugPoint debug_point=ctx->debug_point;bool debug_entry=ctx->debug_entry,debug_jump=ctx->debug_jump_entry;
    SourceExpressionPlan *expression=ctx->active_expression,*argument=ctx->effect_argument;
    ctx->function=index;ctx->returned=false;ctx->loop=NULL;ctx->locals=ctx->scope=NULL;ctx->facts=NULL;ctx->epochs=NULL;
    ctx->type_scope=(SourceTypeScope){0};ctx->flow_alternatives=0;ctx->debug_function=index;
    ctx->debug_point=(XrXirSourceDebugPoint){0};ctx->debug_entry=ctx->debug_jump_entry=false;
    ctx->active_expression=ctx->effect_argument=NULL;
    bool ok=pattern->operation==XR_NATIVE_OPERATION_STRING_SPLIT?source_string_split_body(ctx,result,error):
        source_string_replace_body(ctx,error,pattern->operation==XR_NATIVE_OPERATION_STRING_REPLACE_ALL);
    ctx->function=outer;ctx->returned=returned;ctx->loop=loop;ctx->locals=locals;ctx->scope=scope;
    ctx->facts=facts;ctx->epochs=epochs;ctx->type_scope=type_scope;ctx->flow_alternatives=alternatives;
    ctx->debug_function=debug_function;ctx->debug_point=debug_point;ctx->debug_entry=debug_entry;ctx->debug_jump_entry=debug_jump;
    ctx->active_expression=expression;ctx->effect_argument=argument;
    if(!ok)return false;
    XrXirSourceType *query_parameters=source_alloc(ctx,count,sizeof(*query_parameters));
    const char *signature=source_owned_text(ctx,pattern->signature);
    if(!query_parameters || !signature)return false;
    for(uint32_t p=0;p<count;++p)query_parameters[p]=source_query_type(ctx,XR_XIR_STRING);
    XrXirSourceDeclaration *record=(XrXirSourceDeclaration *)&ctx->query.declarations[declaration.declaration-1];
    record->signature=signature;record->parameters=query_parameters;record->parameter_count=count;record->type=source_query_type(ctx,result);
    (*producers)[module]=index+1;*output=index;return true;
}
static bool source_string_pattern_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *output) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const CallExprNode *call=&node->as.call_expr;
    const SourceStringPattern *pattern=NULL;
    for(uint32_t p=0;p<SOURCE_STRING_PATTERNS;++p)
        if(source_string_patterns[p].operation==member->operation)pattern=source_string_patterns+p;
    uint32_t count=pattern?pattern->parameters-1:0;
    if(!pattern || receiver.type!=XR_XIR_STRING || !native || member!=xr_native_declaration_member(native,pattern->name) ||
        !member->is_public || !member->is_method || member->is_static || member->receiver!=XR_NATIVE_RECEIVER_READ ||
        member->result!=pattern->result || member->allocation!=XR_NATIVE_ALLOCATION_MAY_HEAP ||
        member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
        !member->failures || strcmp(member->failures,"allocation,retain,limit") ||
        member->parameter_count!=count || !member->parameters || call->arg_count!=(int)count || !call->arguments ||
        call->type_arg_count || call->default_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a String pattern operation requires its declared arguments");
    SourceValue arguments[3]={receiver};
    for(uint32_t p=0;p<count;++p) {
        if(member->parameters[p].type!=XR_NATIVE_TERM_STRING || member->parameters[p].optional ||
            member->parameters[p].variadic || (call->arg_accesses && call->arg_accesses[p]!=XR_CALL_ARG_PLAIN))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a String pattern operation requires ordinary READ String arguments");
        if(!source_plan_expression(ctx,call->arguments[p],(SourceExpectedType){true,XR_XIR_STRING,false,false},arguments+p+1))return false;
        if(arguments[p+1].type!=XR_XIR_STRING)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"a String pattern operation requires String arguments");
    }
    SourceName *error=source_prelude_name(ctx,"StringPatternError");
    if(!error || error->kind!=SOURCE_NOMINAL || error->index>=ctx->nominals.count ||
        ctx->nominals.declarations[error->index].native.native_id)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"a String pattern operation lost its canonical error declaration");
    XrXirType error_type=error->type,result=XR_XIR_STRING;uint32_t target;
    if((pattern->result==XR_NATIVE_TERM_ARRAY_STRING &&
            !source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_STRING},&result)) ||
        !source_string_pattern_producer(ctx,node,pattern,result,error_type,&target) ||
        !source_string_value_reference(ctx,call->callee,member,result))return false;
    return source_recipe_group(ctx,(XrXirInstruction){XR_XIR_CALL,result,{0},{0},target,{0}},arguments,count+1,output);
}
