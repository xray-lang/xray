/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_module_borrow_cases.h - Module loan effects and their owned storage
 */
#ifndef XIR_MODULE_BORROW_CASES_H
#define XIR_MODULE_BORROW_CASES_H

typedef struct ModuleBorrowFixture {
    XrXirTypeNode nodes[2];
    XrXirTypes types;
    XrXirType parameter;
    XrXirType callback_type;
    XrXirCallableParameter callback_parameter;
    XrXirInstruction init[6], read[3], call[4];
    XrXirBlock blocks[3];
    XrXirFunction functions[3];
    XrXirFunctionIdentity identities[3];
    XrXirSourceModule source;
    XrXirSlot slots[2];
    XrXirDeclarations declarations;
    uint32_t actual;
    XrXirModule module;
} ModuleBorrowFixture;

static void module_borrow_fixture(ModuleBorrowFixture *fixture, bool conflict) {
    *fixture = (ModuleBorrowFixture){0};
    fixture->nodes[0] = (XrXirTypeNode){.kind=XR_XIR_TYPE_CELL,.element=XR_XIR_I64};
    fixture->types = (XrXirTypes){.nodes=fixture->nodes,.count=1};
    fixture->parameter = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirType cell = fixture->parameter;
    XrXirInstruction init[] = {
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},
        {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64},
        {.op=XR_XIR_PLACE_INIT,.args={1,0}},
        {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_PLACE_INIT,.args={3,0}},
        {.op=XR_XIR_RETURN}};
    XrXirInstruction read[] = {
        {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64,.immediate=conflict?0:1},
        {.op=XR_XIR_PLACE_READ,.type=XR_XIR_I64,.args={1}},
        {.op=XR_XIR_RETURN,.args={2}}};
    XrXirInstruction call[] = {
        {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64},
        {.op=XR_XIR_PLACE_BORROW,.type=cell},
        {.op=XR_XIR_CALL,.type=XR_XIR_I64,.args={0,1},.immediate=1},
        {.op=XR_XIR_RETURN,.args={2}}};
    fixture->actual=1;
    memcpy(fixture->init,init,sizeof(init));
    memcpy(fixture->read,read,sizeof(read));
    memcpy(fixture->call,call,sizeof(call));
    fixture->blocks[0].count=6;
    fixture->blocks[1].count=3;
    fixture->blocks[2].count=4;
    fixture->functions[0]=(XrXirFunction){.name="init",.name_length=4,.error_type=XR_XIR_NEVER,
        .blocks=fixture->blocks,.block_count=1,.instructions=fixture->init,.instruction_count=6};
    fixture->functions[1]=(XrXirFunction){.name="read",.name_length=4,.result=XR_XIR_I64,
        .parameters=&fixture->parameter,.parameter_count=1,.error_type=XR_XIR_NEVER,
        .blocks=fixture->blocks+1,.block_count=1,.instructions=fixture->read,.instruction_count=3};
    fixture->functions[2]=(XrXirFunction){.name="call",.name_length=4,.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,
        .blocks=fixture->blocks+2,.block_count=1,.instructions=fixture->call,.instruction_count=4,
        .operands=&fixture->actual,.operand_count=1};
    fixture->source=(XrXirSourceModule){.name="module",.name_length=6};
    fixture->slots[0]=fixture->slots[1]=(XrXirSlot){.type=XR_XIR_I64,.mutable=1};
    fixture->declarations=(XrXirDeclarations){.modules=&fixture->source,.module_count=1,
        .functions=fixture->identities,.slots=fixture->slots,.slot_count=2,.entry_function=2};
    fixture->module=(XrXirModule){.stage=XR_XIR_BUILT,.linkage_kind=XR_XIR_PROGRAM,
        .types=&fixture->types,.functions=fixture->functions,.function_count=3,.declarations=&fixture->declarations};
}

static void module_borrow_captured_origin(void) {
    for (uint32_t conflict=0;conflict<2;++conflict) {
        ModuleBorrowFixture fixture;
        module_borrow_fixture(&fixture,true);
        XrXirType fn=XR_XIR_CONSTRUCTED_TYPE_BASE+1;
        fixture.nodes[1]=(XrXirTypeNode){.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,
            .result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_MAIN};
        fixture.types.count=2;
        uint32_t forward=0,capture_actual=1;
        XrXirInstruction captured[]={
            {.op=XR_XIR_CALL,.type=XR_XIR_I64,.args={0,1},.immediate=1},
            {.op=XR_XIR_RETURN,.args={1}}};
        XrXirInstruction invoke[]={
            {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64,.immediate=conflict?0:1},
            {.op=XR_XIR_PLACE_BORROW,.type=fixture.parameter},
            {.op=XR_XIR_FUNCTION_REF,.type=fn,.args={0,1},.immediate=3},
            {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=2},
            {.op=XR_XIR_RETURN,.args={3}}};
        XrXirBlock blocks[]={{.count=2},{.count=5}};
        XrXirFunction functions[4]={fixture.functions[0],fixture.functions[1],
            {.name="invoke",.name_length=6,.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,
                .instructions=invoke,.instruction_count=5,.blocks=blocks+1,.block_count=1,
                .operands=&capture_actual,.operand_count=1},
            {.name="captured",.name_length=8,.parameters=&fixture.parameter,.parameter_count=1,
                .result=XR_XIR_I64,.error_type=XR_XIR_NEVER,.instructions=captured,.instruction_count=2,
                .blocks=blocks,.block_count=1,.operands=&forward,.operand_count=1}};
        XrXirFunctionIdentity identities[4]={{0},{0},{0},{.capture_owner=3,.capture_count=1}};
        fixture.declarations.functions=identities;
        fixture.declarations.entry_function=2;
        fixture.module.functions=functions;
        fixture.module.function_count=4;
        XrXirConstruction *construction=NULL;
        XrXirArtifact *artifact=NULL;
        XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_module_construction(&effect_context,&fixture.module,&construction)==XR_XIR_OK);
        XrXirStatus status=xr_xir_compile_check_v2(&effect_context,&fixture.module,construction,&artifact,&diagnostic);
        CHECK(status==XR_XIR_BAD_VALUE && !artifact);
        CHECK(diagnostic.function==2 && diagnostic.instruction==2);
        xr_xir_compile_artifact_free(artifact);
        xr_xir_compile_construction_free(construction);
    }
}

static void module_borrow_projected_capture(void) {
    for (uint32_t conflict=0;conflict<2;++conflict) {
        XrXirType array=XR_XIR_CONSTRUCTED_TYPE_BASE,cell=array+1,fn=array+2;
        XrXirTypeNode nodes[]={
            {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_I64},
            {.kind=XR_XIR_TYPE_CELL,.element=XR_XIR_I64},
            {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_MAIN}};
        XrXirTypes types={.nodes=nodes,.count=3};
        uint32_t initial=0,capture=3,forward=0;
        XrXirInstruction init[]={
            {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},
            {.op=XR_XIR_ARRAY_NEW,.type=array,.args={0,1}},
            {.op=XR_XIR_COPY,.type=array,.args={1}},
            {.op=XR_XIR_SLOT_PLACE,.type=array},
            {.op=XR_XIR_PLACE_INIT,.args={3,2}},
            {.op=XR_XIR_SLOT_PLACE,.type=array,.immediate=1},
            {.op=XR_XIR_PLACE_INIT,.args={5,1}},
            {.op=XR_XIR_RETURN}};
        XrXirInstruction read[]={
            {.op=XR_XIR_SLOT_PLACE,.type=array},
            {.op=XR_XIR_PLACE_READ,.type=array,.args={1}},
            {.op=XR_XIR_ARRAY_LEN,.type=XR_XIR_I64,.args={2}},
            {.op=XR_XIR_RETURN,.args={3}}};
        XrXirInstruction invoke[]={
            {.op=XR_XIR_SLOT_PLACE,.type=array,.immediate=conflict?0:1},
            {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},
            {.op=XR_XIR_INDEX_PLACE,.type=XR_XIR_I64,.args={0,1}},
            {.op=XR_XIR_PLACE_BORROW,.type=cell,.args={2}},
            {.op=XR_XIR_FUNCTION_REF,.type=fn,.args={0,1},.immediate=3},
            {.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=4},
            {.op=XR_XIR_RETURN,.args={5}}};
        XrXirInstruction captured[]={
            {.op=XR_XIR_CALL,.type=XR_XIR_I64,.args={0,1},.immediate=1},
            {.op=XR_XIR_RETURN,.args={1}}};
        XrXirBlock blocks[]={{.count=8},{.count=4},{.count=7},{.count=2}};
        XrXirFunction functions[]={
            {.name="init",.name_length=4,.error_type=XR_XIR_NEVER,.instructions=init,.instruction_count=8,
                .blocks=blocks,.block_count=1,.operands=&initial,.operand_count=1},
            {.name="read",.name_length=4,.error_type=XR_XIR_NEVER,.result=XR_XIR_I64,.parameters=&cell,.parameter_count=1,
                .instructions=read,.instruction_count=4,.blocks=blocks+1,.block_count=1},
            {.name="invoke",.name_length=6,.error_type=XR_XIR_NEVER,.result=XR_XIR_I64,.instructions=invoke,.instruction_count=7,
                .blocks=blocks+2,.block_count=1,.operands=&capture,.operand_count=1},
            {.name="captured",.name_length=8,.error_type=XR_XIR_NEVER,.result=XR_XIR_I64,.parameters=&cell,.parameter_count=1,
                .instructions=captured,.instruction_count=2,.blocks=blocks+3,.block_count=1,.operands=&forward,.operand_count=1}};
        XrXirFunctionIdentity identities[4]={{0},{0},{0},{.capture_owner=3,.capture_count=1}};
        XrXirSourceModule source={.name="module",.name_length=6};
        XrXirSlot slots[]={{.type=array,.mutable=1},{.type=array,.mutable=1}};
        XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.slots=slots,
            .slot_count=2,.entry_function=2};
        XrXirModule module={.stage=XR_XIR_BUILT,.linkage_kind=XR_XIR_PROGRAM,.types=&types,
            .functions=functions,.function_count=4,.declarations=&declarations};
        XrXirConstruction *construction=NULL;
        XrXirArtifact *artifact=NULL;
        XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_module_construction(&effect_context,&module,&construction)==XR_XIR_OK);
        XrXirStatus status=xr_xir_compile_check_v2(&effect_context,&module,construction,&artifact,&diagnostic);
        CHECK(status==XR_XIR_BAD_VALUE && !artifact);
        CHECK(diagnostic.function==2 && diagnostic.instruction==4);
        xr_xir_compile_artifact_free(artifact);
        xr_xir_compile_construction_free(construction);
    }
}

static void module_borrow_cleanup_access(void) {
    for (uint32_t conflict=0;conflict<2;++conflict) {
        ModuleBorrowFixture fixture;
        module_borrow_fixture(&fixture,true);
        uint32_t actual=1;
        /* The cleanup copy between the body and its return reads module binding zero. */
        XrXirInstruction invoke[]={
            {.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64,.immediate=conflict?0:1},
            {.op=XR_XIR_PLACE_BORROW,.type=fixture.parameter},
            {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=7},
            {.op=XR_XIR_JUMP,.targets={1}},
            {.op=XR_XIR_CALL,.type=XR_XIR_I64,.args={0,1},.immediate=1},
            {.op=XR_XIR_JUMP,.targets={2}},
            {.op=XR_XIR_RETURN,.args={2}}};
        XrXirBlock blocks[]={{.count=4},{.first=4,.count=2},{.first=6,.count=1}};
        XrXirFunction functions[]={fixture.functions[0],fixture.functions[1],
            {.name="invoke",.name_length=6,.error_type=XR_XIR_NEVER,.result=XR_XIR_I64,
                .instructions=invoke,.instruction_count=7,.blocks=blocks,.block_count=3,.operands=&actual,.operand_count=1}};
        XrXirFunctionIdentity identities[3]={{0}};
        fixture.declarations.functions=identities;
        fixture.module.functions=functions;
        fixture.module.function_count=3;
        XrXirConstruction *construction=NULL;
        XrXirArtifact *artifact=NULL;
        XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_module_construction(&effect_context,&fixture.module,&construction)==XR_XIR_OK);
        XrXirStatus status=xr_xir_compile_check_v2(&effect_context,&fixture.module,construction,&artifact,&diagnostic);
        if (status!=(conflict?XR_XIR_BAD_TYPE:XR_XIR_OK))
            fprintf(stderr,"cleanup module access conflict%u status%u reason%u f%u i%u\n",conflict,status,
                diagnostic.reason,diagnostic.function,diagnostic.instruction);
        CHECK(status==(conflict?XR_XIR_BAD_TYPE:XR_XIR_OK));
        if (conflict) CHECK(!artifact && diagnostic.reason==XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS &&
            diagnostic.function==2 && diagnostic.instruction==4);
        else CHECK(artifact);
        xr_xir_compile_artifact_free(artifact);
        xr_xir_compile_construction_free(construction);
    }
}

/* Eight callback parameters fill the first sparse table to its growth
 * boundary. A retry that only sees the same entries needs no new storage. */
static void module_borrow_callback_retry(void) {
    EffectMark baseline = effect_mark();
    XrXirTypeNode callback = {.kind=XR_XIR_TYPE_CALLABLE, .element=XR_XIR_NEVER};
    XrXirTypes types = {.nodes=&callback, .count=1};
    XrXirType parameters[8];
    for (uint32_t p = 0; p < 8; ++p) parameters[p] = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirInstruction end = {.op=XR_XIR_RETURN};
    XrXirBlock block = {.count=1};
    XrXirFunction function = {.name="apply", .name_length=5, .error_type=XR_XIR_NEVER,
        .parameters=parameters, .parameter_count=8, .instructions=&end, .instruction_count=1,
        .blocks=&block, .block_count=1};
    XrXirFunctionIdentity identity = {0};
    XrXirSlot slot = {.type=XR_XIR_I64, .mutable=1};
    XrXirSourceModule source = {.name="module", .name_length=6};
    XrXirDeclarations declarations = {.modules=&source, .module_count=1, .functions=&identity,
        .slots=&slot, .slot_count=1};
    XrXirModule module = {.stage=XR_XIR_BUILT, .types=&types, .functions=&function,
        .function_count=1, .declarations=&declarations};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &roots, true, NULL) == XR_XIR_OK);
    EffectCheckBuild build = {.memory=&effect_context, .module=&module, .roots=roots};
    CHECK(roots->module_members == 16);
    size_t allocations = attempts;
    for (uint32_t p = 0; p < 8; ++p) {
        uint32_t node = roots->function[0].first + p;
        CHECK(!effect_module_evaluate(&build, node, false));
        CHECK(!effect_module_add(&build, node, EFFECT_MODULE_ACCESS, EFFECT_MODULE_CALLBACK, p, 0, 0));
        CHECK(roots->node[node].module_sets[EFFECT_MODULE_ACCESS] < roots->module_members);
        CHECK(roots->node[node].module_sets[EFFECT_MODULE_WRITE] < roots->module_members);
        uint32_t first = roots->node[node].module_sets[EFFECT_MODULE_ACCESS];
        CHECK(roots->module_member[first].instruction == UINT32_MAX);
    }
    CHECK(build.status == XR_XIR_OK && attempts == allocations && roots->module_members == 16);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static void module_borrow_sparse_growth(void) {
    const uint32_t count=96;
    XrXirSlot slots[96];
    XrXirInstruction instructions[97];
    for (uint32_t s=0;s<count;++s) {
        slots[s]=(XrXirSlot){.type=XR_XIR_I64,.mutable=1};
        instructions[s]=(XrXirInstruction){.op=XR_XIR_SLOT_PLACE,.type=XR_XIR_I64,.immediate=s};
    }
    instructions[count]=(XrXirInstruction){.op=XR_XIR_RETURN};
    XrXirBlock block={.count=count+1};
    XrXirFunction function={.name="slots",.name_length=5,.error_type=XR_XIR_NEVER,
        .instructions=instructions,.instruction_count=count+1,.blocks=&block,.block_count=1};
    XrXirFunctionIdentity identity={0};
    XrXirSourceModule source={.name="module",.name_length=6};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=&identity,.slots=slots,.slot_count=count};
    XrXirModule module={.stage=XR_XIR_BUILT,.functions=&function,.function_count=1,.declarations=&declarations};
    EffectMark baseline=effect_mark();
    EffectCheckedRoots *roots=NULL;
    attempts=0;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &roots, true, NULL)==XR_XIR_OK);
    size_t sites=attempts;
    CHECK(roots->module_index_capacity>=512 && roots->module_members==count*2);
    for (uint32_t s=0;s<count;++s) {
        XirModuleBorrowConflict conflict={0};
        CHECK(effect_module_conflict_set(&(EffectModuleQuery){.context=&effect_context,.roots=roots,.module=&module},
            roots->function[0].root,EFFECT_MODULE_ACCESS,
            (EffectModuleTarget){EFFECT_MODULE_SLOT,EFFECT_MODULE_ACCESS,s},&conflict));
        CHECK(conflict.slot==s && conflict.access_instruction==s);
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
    for (size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        attempts=0;injected=false;fail_at=point;roots=NULL;
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &roots, true, NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(injected && !roots);fail_at=SIZE_MAX;
        effect_mark_check(baseline);
    }
    printf("module sparse access: 96 binding identities, all rehashes and %zu failures PASS\n",sites);
}

/* A self call queues the owner again. A second function in the same cycle
 * contributes a different write only after the owner's first evaluation. */
static void module_borrow_recursive_writes(void) {
    EffectMark baseline = effect_mark();
    ModuleBorrowFixture fixture;
    module_borrow_fixture(&fixture, false);
    XrXirInstruction rows[2][6];
    for (uint32_t i = 0; i < 2; ++i) {
        rows[i][0] = (XrXirInstruction){.op=XR_XIR_SLOT_PLACE, .type=XR_XIR_I64, .immediate=i};
        rows[i][1] = (XrXirInstruction){.op=XR_XIR_CONST_INT, .type=XR_XIR_I64, .immediate=7};
        rows[i][2] = (XrXirInstruction){.op=XR_XIR_PLACE_WRITE, .args={0,1}};
        rows[i][3] = (XrXirInstruction){.op=XR_XIR_CALL, .immediate=i+1};
        rows[i][4] = (XrXirInstruction){.op=XR_XIR_CALL, .immediate=2-i};
        rows[i][5] = (XrXirInstruction){.op=XR_XIR_RETURN};
        fixture.blocks[i+1].count = 6;
        fixture.functions[i+1] = (XrXirFunction){.error_type=XR_XIR_NEVER,
            .blocks=&fixture.blocks[i+1], .block_count=1, .instructions=rows[i], .instruction_count=6};
    }
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&fixture.module, NULL, NULL}, NULL, &roots, true, NULL) == XR_XIR_OK);
    EffectCheckBuild build = {.memory=&effect_context, .module=&fixture.module, .roots=roots};
    for (uint32_t pass = 0; pass < 3; ++pass) {
        if (pass == 2) effect_judge_again(roots);
        if (pass) CHECK(effect_check_close(&build) == XR_XIR_OK);
        for (uint32_t f = 1; f <= 2; ++f) for (uint32_t s = 0; s < 2; ++s) {
            CHECK(roots->node[roots->function[f].root].access_denied == EFFECT_ACCESS_SLOT);
            XirModuleBorrowConflict conflict = {0};
            const EffectModuleQuery query = {.context=&effect_context, .roots=roots, .module=&fixture.module, .function=f};
            CHECK(effect_module_conflict_set(&query, roots->function[f].root, EFFECT_MODULE_WRITE,
                (EffectModuleTarget){EFFECT_MODULE_SLOT, EFFECT_MODULE_WRITE, s}, &conflict));
            CHECK(conflict.slot == s && conflict.access_function == s + 1 && conflict.access_instruction == 2);
        }
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static void module_borrow_owner_cases(void) {
    EffectMark baseline=effect_mark();
    ModuleBorrowFixture fixture;
    module_borrow_fixture(&fixture,true);
    EffectCheckedRoots *roots=NULL;
    attempts=0;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&fixture.module, NULL, NULL}, NULL, &roots, true, NULL)==XR_XIR_OK);
    size_t sites=attempts;
    XrXirEffects effects={.resources=effect_context.resources,.count=3,.checked_roots=roots};
    XirModuleBorrowConflict conflict={0};
    CHECK(xir_effects_module_borrow_site(&effect_context,&effects,&fixture.module,2,2,&conflict)==XR_XIR_OK);
    CHECK(conflict.slot==0 && conflict.callee==1 && conflict.access_function==1 && !conflict.unknown);
    uint32_t members=roots->module_members;
    EffectCheckBuild build={.memory=&effect_context,.module=&fixture.module,.roots=roots};
    CHECK(effect_check_close(&build)==XR_XIR_OK && roots->module_members==members);
    XrXirTypes types=fixture.types;XrXirTypeNode nodes[2];
    memcpy(nodes,fixture.nodes,sizeof(nodes));types.nodes=nodes;
    memset(&fixture,0xCE,sizeof(fixture));
    const XrXirModule kept={.types=&types};
    CHECK(effect_module_conflict_set(&(EffectModuleQuery){.context=&effect_context,.roots=roots,.module=&kept,.function=1},
        roots->function[1].root,EFFECT_MODULE_ACCESS,
        (EffectModuleTarget){EFFECT_MODULE_SLOT,EFFECT_MODULE_ACCESS,0},&conflict));
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);

    module_borrow_fixture(&fixture,true);
    for (size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        attempts=0;injected=false;fail_at=point;roots=NULL;
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&fixture.module, NULL, NULL}, NULL, &roots, true, NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(injected && !roots);fail_at=SIZE_MAX;
        effect_mark_check(baseline);
    }
    XrXirCompileContext finite=effect_owner_new((XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE,128,true});
    uint64_t held=effect_stats(&finite).held_bytes;
    roots=NULL;
    CHECK(effect_checked_roots_build(&finite, (XirEffectInput){&fixture.module, NULL, NULL}, NULL, &roots, true, NULL)==XR_XIR_MEMORY_LIMIT && !roots);
    effect_owner_free(&finite,held);

    for (uint32_t variant=0;variant<2;++variant) {
        module_borrow_fixture(&fixture,variant==0);
        XrXirConstruction *construction=NULL;
        XrXirArtifact *artifact=NULL;
        XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_module_construction(&effect_context,&fixture.module,&construction)==XR_XIR_OK);
        XrXirStatus status=xr_xir_compile_check_v2(&effect_context,&fixture.module,construction,&artifact,&diagnostic);
        if (variant==0) {
            if (status!=XR_XIR_BAD_TYPE || diagnostic.reason!=XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS)
                fprintf(stderr,"module borrower raw status%u reason%u f%u b%u i%u\n",status,diagnostic.reason,
                    diagnostic.function,diagnostic.block,diagnostic.instruction);
            CHECK(status==XR_XIR_BAD_TYPE && diagnostic.reason==XR_XIR_DIAGNOSTIC_MODULE_BORROW_ACCESS && !artifact);
            CHECK(diagnostic.function==2 && diagnostic.instruction==2);
        } else {
            if (status!=XR_XIR_OK) fprintf(stderr,"module borrower positive status%u reason%u f%u b%u i%u\n",
                status,diagnostic.reason,diagnostic.function,diagnostic.block,diagnostic.instruction);
            CHECK(status==XR_XIR_OK && artifact);
            XrXirCheckedPacket packet={0};
            CHECK(xr_xir_compile_checked_write(artifact,&packet,&diagnostic)==XR_XIR_OK);
            xr_xir_compile_artifact_free(artifact);artifact=NULL;
            memset(&fixture,0xCE,sizeof(fixture));
            CHECK(xr_xir_compile_checked_read(&effect_context,packet.bytes,packet.length,&artifact,&diagnostic)==XR_XIR_OK);
            CHECK(xr_xir_compile_artifact_verify(artifact,&diagnostic)==XR_XIR_OK);
            xr_xir_compile_checked_packet_free(&packet);
        }
        xr_xir_compile_artifact_free(artifact);
        xr_xir_compile_construction_free(construction);
        effect_mark_check(baseline);
    }
    for (uint32_t unknown=0;unknown<2;++unknown) {
        module_borrow_fixture(&fixture,false);
        fixture.callback_type=XR_XIR_CONSTRUCTED_TYPE_BASE+1;
        fixture.callback_parameter=(XrXirCallableParameter){fixture.parameter,XR_PARAM_REF,false};
        fixture.nodes[1]=(XrXirTypeNode){.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,
            .parameters=&fixture.callback_parameter,.parameter_count=1,
            .flags=XR_XIR_CALLABLE_NO_SUSPEND|(unknown?0:XR_XIR_CALLABLE_SENDABLE)};
        fixture.types.count=2;
        fixture.functions[2].parameters=&fixture.callback_type;
        fixture.functions[2].parameter_count=1;
        fixture.functions[1].parameters=NULL;
        fixture.functions[1].parameter_count=0;
        fixture.read[1].args[0]=0;
        fixture.read[2].args[0]=1;
        fixture.declarations.entry_function=1;
        fixture.actual=2;
        fixture.call[1].args[0]=1;
        fixture.call[2].op=XR_XIR_CALL_INDIRECT;
        fixture.call[2].immediate=0;
        fixture.call[3].args[0]=3;
        XrXirConstruction *construction=NULL;
        XrXirArtifact *artifact=NULL;
        XrXirDiagnostic diagnostic={0};
        CHECK(xir_fixture_module_construction(&effect_context,&fixture.module,&construction)==XR_XIR_OK);
        XrXirStatus status=xr_xir_compile_check_v2(&effect_context,&fixture.module,construction,&artifact,&diagnostic);
        if (status!=(unknown?XR_XIR_BAD_TYPE:XR_XIR_OK))
            fprintf(stderr,"module unknown%u status%u reason%u f%u i%u\n",unknown,status,
                diagnostic.reason,diagnostic.function,diagnostic.instruction);
        CHECK(status==(unknown?XR_XIR_BAD_TYPE:XR_XIR_OK));
        if (unknown) CHECK(!artifact && diagnostic.reason==XR_XIR_DIAGNOSTIC_MODULE_BORROW_UNKNOWN);
        else CHECK(artifact);
        xr_xir_compile_artifact_free(artifact);
        xr_xir_compile_construction_free(construction);
        effect_mark_check(baseline);
    }
    printf("module borrower effects: direct CALL without FUNCTION_REF, distinct binding, cold owner, %zu failures PASS\n",sites);
    module_borrow_callback_retry();
    module_borrow_sparse_growth();
    module_borrow_recursive_writes();
    module_borrow_captured_origin();
    module_borrow_projected_capture();
    module_borrow_cleanup_access();
}
#endif
