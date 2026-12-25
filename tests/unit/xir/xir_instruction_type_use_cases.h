/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_instruction_type_use_cases.h - Builtin type proofs are function-local
 */
#ifndef XIR_INSTRUCTION_TYPE_USE_CASES_H
#define XIR_INSTRUCTION_TYPE_USE_CASES_H
/* client imports owner, which imports the enum. Only the parameter's
 * default call may name this enum in client. Its ID also aliases Unit
 * under a truncated shift, so put a Unit instruction before the call. */
static void instruction_default_enum_use(void) {
    uint32_t owner=1,source=2;
    XrXirSourceModule modules[]={{.name="client",.name_length=6,.dependencies=&owner,.dependency_count=1},
        {.name="owner",.name_length=5,.dependencies=&source,.dependency_count=1},
        {.name="source",.name_length=6}};
    XrXirFunctionIdentity ids[]={{.module=0},{.module=1,.exported=1},{.module=1}};
    XrXirDeclarations declarations={.modules=modules,.module_count=3,.functions=ids};
    XrXirNominalDeclaration nominal={.module={"source",6},.name={"Choice",6},.exported=1,
        .kind=XR_XIR_NOMINAL_ENUM};
    XrXirNominalTable table={.declarations=&nominal,.count=1};
    XrXirTypeNode node={.kind=XR_XIR_TYPE_NOMINAL};
    XrXirTypes types={.nodes=&node,.count=1,.nominals=&table};
    XrXirType choice=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirDefaultBinding binding={XR_XIR_DEFAULT_PARAMETER,1,0,2};
    XrXirDefaultTable defaults={&binding,1};
    XrXirInstruction ops[]={{.op=XR_XIR_TASK_YIELD},
        {.op=XR_XIR_CALL_DEFAULT,.type=choice,.targets={1,0}},
        {.op=XR_XIR_CALL_DEFAULT,.type=choice,.targets={1,0}},
        {.op=XR_XIR_RETURN}};
    XrXirBlock block={.count=4};
    XrXirFunction functions[]={{.name="body",.name_length=4,.error_type=XR_XIR_NEVER,
        .instructions=ops,.instruction_count=4,.blocks=&block,.block_count=1},
        {.parameters=&choice,.parameter_count=1,.error_type=XR_XIR_NEVER},
        {.result=choice,.error_type=XR_XIR_NEVER}};
    XrXirModule module={.declarations=&declarations,.functions=functions,.function_count=3,
        .types=&types,.defaults=&defaults,.stage=XR_XIR_BUILT};
    VerifyContext context={.module=&module,.remaining=*suite_context,
        .scratch={.resources=suite_context->resources},.pending={.resources=suite_context->resources}};
    /* An exported type is known wherever a value of it arrives; a private one only at home. */
    nominal.exported=0;
    CHECK(type_use_context(&context,0,choice)==XR_XIR_BAD_TYPE);
    CHECK(type_use_context(&context,1,choice)==XR_XIR_BAD_TYPE);
    nominal.exported=1;
    CHECK(type_use_context(&context,0,choice)==XR_XIR_OK);
    CHECK(type_use_context(&context,1,choice)==XR_XIR_OK);
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_OK);
    ops[2]=(XrXirInstruction){.op=XR_XIR_COPY,.type=choice,.args={1}};
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_OK);
    nominal.exported=0;
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_BAD_TYPE);
    CHECK(context.location.instruction==1);
    xir_type_scratch_free(&context.pending);
    xr_xir_constraint_scratch_free(&context.scratch);
}
static void instruction_type_use_cases(void) {
    static const char mem[]="stdlib-module-v1:module=3:mem:path=10:mem/mem.xr";
    XrXirSourceModule modules[]={{.name=mem,.name_length=sizeof(mem)-1},
        {.name="other",.name_length=5}};
    XrXirFunctionIdentity ids[]={{.module=0},{.module=1}};
    XrXirDeclarations declarations={.modules=modules,.module_count=2,.functions=ids};
    XrXirInstruction ops[]={{.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL},
        {.op=XR_XIR_LOCAL_UNINIT,.type=XR_XIR_BUFFER_STORAGE},
        {.op=XR_XIR_CONST_BOOL,.type=XR_XIR_BOOL,.immediate=1},
        {.op=XR_XIR_LOCAL_UNINIT,.type=XR_XIR_BUFFER_STORAGE},
        {.op=XR_XIR_RETURN}};
    XrXirBlock block={.count=5};
    XrXirFunction body={.name="body",.name_length=4,.error_type=XR_XIR_NEVER,
        .instructions=ops,.instruction_count=5,.blocks=&block,.block_count=1};
    XrXirFunction functions[]={body,body};
    XrXirModule module={.declarations=&declarations,.functions=functions,.function_count=2};
    VerifyContext context={.module=&module,.remaining=*suite_context,
        .scratch={.resources=suite_context->resources},.pending={.resources=suite_context->resources}};
    XrCompileResourceStats baseline=consumer_context_stats(suite_context);
    size_t before=packet_allocation_calls;
    context.remaining.limits.instructions=5;
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_OK);
    CHECK(!context.remaining.limits.instructions);
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_BUDGET);

    /* The same instructions are private to mem. A different owner cannot
     * borrow that access, even on the same verification context. */
    context.remaining=*suite_context;
    context.location.function=1;
    CHECK(function_shape(functions+1,XR_XIR_BUILT,&context,false)==XR_XIR_BAD_TYPE);
    CHECK(context.location.instruction==1 && !context.location.block);
    context.location.function=0;
    modules[0].lexical_scope=2;
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_BAD_TYPE);
    CHECK(context.location.instruction==1);
    modules[0].lexical_scope=0;

    /* A proven type does not establish instruction-specific shape. */
    ops[2].immediate=2;
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_BAD_TYPE);
    CHECK(context.location.instruction==2);
    ops[2].immediate=1;
    ops[2].op=XR_XIR_CONST_INT;
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_BAD_TYPE);
    CHECK(context.location.instruction==2);
    ops[2].op=XR_XIR_CONST_BOOL;
    XrXirType invalid[]={(XrXirType)4,(XrXirType)31,(XrXirType)32,(XrXirType)33};
    for (size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
        ops[2].type=invalid[i];
        CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_BAD_TYPE);
        CHECK(context.location.instruction==2);
    }
    ops[2].type=XR_XIR_BOOL;
    CHECK(function_shape(functions,XR_XIR_BUILT,&context,false)==XR_XIR_OK);
    CHECK(packet_allocation_calls==before);
    instruction_default_enum_use();
    CHECK(consumer_context_stats(suite_context).held_bytes==baseline.held_bytes);
}
#endif
