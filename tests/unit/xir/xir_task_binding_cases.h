/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_task_binding_cases.h - Every exit returns the task as it received it
 */
#ifndef XIR_TASK_BINDING_CASES_H
#define XIR_TASK_BINDING_CASES_H

static XrXirArtifact *task_binding_source(void) {
    static const char text[] =
        "const trace = ContextKey<i64>(7)\n"
        "fn spare() {}\n"
        "export fn bound(early: bool, note: bool) -> i64 {\n"
        "    provide (trace: 19) {\n"
        "        if (note) { spare(); spare() }\n"
        "        if (early) { return 3 }\n"
        "    }\n"
        "    return 5\n"
        "}\n";
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources,&session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_MEMORY,"task-bindings",NULL};
    XrXirSourceRequest request = {session,NULL,&authority,&effect_context,NULL,NULL,XR_XIR_PROGRAM,NULL,XR_XIR_HOST_TARGET};
    XrXirSourceResult source = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check_text(&request,
        &(XrXirSourceText){NULL,text,sizeof(text)-1},&source,&diagnostic,NULL);
    if (status != XR_XIR_OK) fprintf(stderr,"task bindings %d:%d %s\n",diagnostic.line,diagnostic.column,diagnostic.message);
    CHECK(status == XR_XIR_OK && source.checked);
    XrXirArtifact *checked = source.checked;
    source.checked = NULL;
    xr_xir_compile_source_result_free(&source);
    xr_compile_session_free(session);
    return checked;
}

/* Verify the module with one instruction replaced, then restore it. */
static void task_binding_attack(const XrXirModule *module, const XrXirConstruction *construction,
    XrXirInstruction *code, uint32_t at, XrXirInstruction attack, uint32_t function, uint32_t expected) {
    XrXirInstruction original = code[at];
    XrXirDiagnostic diagnostic = {0};
    code[at] = attack;
    XrXirStatus status = xir_compile_structure_verify_input(&effect_context,
        (XirEffectInput){module,construction,NULL},&diagnostic);
    code[at] = original;
    CHECK(status == XR_XIR_BAD_STRUCTURE && diagnostic.function == function && diagnostic.instruction == expected);
}

static void task_binding_exits(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *source = task_binding_source();
    const XrXirModule *original = xr_xir_compile_artifact_module(source);
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(source);
    uint32_t bound = root_find(original,"bound");
    XrXirStatus status = XR_XIR_OK;
    XrXirFunction *functions = xir_compile_copy(&effect_context,original->functions,
        (size_t)original->function_count*sizeof(*functions),&status);
    CHECK(status == XR_XIR_OK && functions);
    XrXirFunction *function = &functions[bound];
    XrXirInstruction *code = xir_compile_copy(&effect_context,function->instructions,
        (size_t)function->instruction_count*sizeof(*code),&status);
    CHECK(status == XR_XIR_OK && code);
    function->instructions = code;
    XrXirModule module = *original;
    module.stage = XR_XIR_BUILT; module.provenance = NULL; module.functions = functions;
    XrXirDiagnostic diagnostic = {0};
    CHECK(xir_compile_structure_verify_input(&effect_context,
        (XirEffectInput){&module,construction,NULL},&diagnostic) == XR_XIR_OK);
    uint32_t push = UINT32_MAX, call = UINT32_MAX, arms = UINT32_MAX, pops = 0, ends = 0, unwinds = 0;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        if (code[i].op == XR_XIR_TASK_LOCAL_PUSH) { CHECK(push == UINT32_MAX); push = i; }
        if (code[i].op == XR_XIR_CALL && arms != UINT32_MAX) call = i;
        if (code[i].op == XR_XIR_BRANCH && arms == UINT32_MAX) arms = i;
        if (code[i].op == XR_XIR_TASK_LOCAL_POP) ++pops;
    }
    /* Leaving the block early, falling out of it and a cancelled wait in its
     * calls each run their own copy. */
    CHECK(push != UINT32_MAX && call != UINT32_MAX && arms != UINT32_MAX && pops == 3);
    for (uint32_t b = 0; b < function->block_count; ++b) {
        uint32_t pop = UINT32_MAX, end = function->blocks[b].first+function->blocks[b].count-1;
        for (uint32_t i = function->blocks[b].first; i <= end; ++i)
            if (code[i].op == XR_XIR_TASK_LOCAL_POP) pop = i;
        if (pop == UINT32_MAX) continue;
        /* This exit forgets its copy: the end behind it still has a binding. */
        while (code[end].op == XR_XIR_JUMP) {
            const XrXirBlock *next = &function->blocks[code[end].targets[0]];
            end = next->first+next->count-1;
        }
        CHECK(code[end].op == XR_XIR_RETURN || code[end].op == XR_XIR_UNWIND);
        unwinds += code[end].op == XR_XIR_UNWIND;
        task_binding_attack(&module,construction,code,pop,(XrXirInstruction){.op=XR_XIR_PRINT},bound,end);
        /* A wait there could end the function with the binding still open. */
        task_binding_attack(&module,construction,code,pop,(XrXirInstruction){.op=XR_XIR_TASK_YIELD},bound,pop);
        ++ends;
    }
    CHECK(ends == 3 && unwinds == 1);
    /* The cancelled wait marks its copy as one, leaves it, and ends cancelled. */
    uint32_t enter = UINT32_MAX, leave = UINT32_MAX, unwind = UINT32_MAX;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        if (code[i].op == XR_XIR_CLEANUP_ENTER) { CHECK(enter == UINT32_MAX && code[i].immediate == 1); enter = i; }
        if (code[i].op == XR_XIR_CLEANUP_EXIT) { CHECK(leave == UINT32_MAX); leave = i; }
        if (code[i].op == XR_XIR_UNWIND) { CHECK(unwind == UINT32_MAX); unwind = i; }
    }
    CHECK(enter != UINT32_MAX && leave != UINT32_MAX && unwind != UINT32_MAX);
    XrXirInstruction ordinary = code[enter];
    ordinary.immediate = 0;
    task_binding_attack(&module,construction,code,enter,ordinary,bound,enter);
    task_binding_attack(&module,construction,code,leave,(XrXirInstruction){.op=XR_XIR_PRINT},bound,unwind);
    task_binding_attack(&module,construction,code,unwind,
        (XrXirInstruction){.op=XR_XIR_RETURN,.args={code[push].args[1]}},bound,unwind);
    /* A removal without a binding fails where it stands. */
    task_binding_attack(&module,construction,code,push,(XrXirInstruction){.op=XR_XIR_TASK_LOCAL_POP},bound,push);
    /* One arm binds once more instead of its second call, so the other arm
     * disagrees where they meet. */
    const XrXirBlock *bare = &function->blocks[code[arms].targets[1]];
    CHECK(call < bare->first && code[bare->first+bare->count-1].op == XR_XIR_JUMP);
    task_binding_attack(&module,construction,code,call,code[push],bound,bare->first+bare->count-1);
    CHECK(xir_compile_structure_verify_input(&effect_context,
        (XirEffectInput){&module,construction,NULL},&diagnostic) == XR_XIR_OK);
    xr_compile_resources_free(code);
    xr_compile_resources_free(functions);
    effect_artifact_free(source);
    effect_mark_check(baseline);
    printf("task bindings: three exits, a marked cleanup, an open wait, an early removal and uneven arms PASS\n");
}

#endif // XIR_TASK_BINDING_CASES_H
