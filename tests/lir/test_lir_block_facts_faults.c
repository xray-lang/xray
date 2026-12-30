/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_block_facts_faults.c - Unpublished CFG fact allocation refunds
 */
#include "base/xmalloc.h"
#include "lir/xlir_builder.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1); } } while (0)
typedef union FactAllocation { long double alignment;void *pointer;size_t bytes; } FactAllocation;
static size_t fact_attempts,fact_fail_at=SIZE_MAX,fact_live,fact_bytes;
static void *fact_allocate(size_t bytes) {
    if (fact_attempts++==fact_fail_at || bytes>SIZE_MAX-sizeof(FactAllocation)) return NULL;
    FactAllocation *owned=xr_malloc(sizeof(*owned)+bytes);if (!owned) return NULL;
    owned->bytes=bytes;++fact_live;fact_bytes+=bytes;return owned+1;
}
static void *fact_zero(size_t count,size_t size) {
    if (size && count>SIZE_MAX/size) return NULL;
    size_t bytes=count*size;void *result=fact_allocate(bytes);if (result) memset(result,0,bytes);return result;
}
static void fact_release(void *pointer) {
    if (!pointer) return;
    FactAllocation *owned=(FactAllocation *)pointer-1;
    REQUIRE(fact_live && fact_bytes>=owned->bytes);--fact_live;fact_bytes-=owned->bytes;xr_free(owned);
}
/* The production builder keeps its ordinary provider. Only the actual CFG
 * fact producer and its matching retirement are injected into this unit. */
#undef xr_malloc
#undef xr_calloc
#undef xr_free
#define xr_malloc(bytes) fact_allocate(bytes)
#define xr_calloc(count,size) fact_zero(count,size)
#define xr_free(pointer) fact_release(pointer)
#include "lir/xlir_internal.h"
static size_t suspension_reads;
static bool count_suspension(const XrLirInstructionView *op) {
    ++suspension_reads;
    return xr_lir_internal_suspends(op);
}
#define xr_lir_internal_suspends(op) count_suspension(op)
#include "lir/xlir_verify.c"
#undef xr_lir_internal_suspends

static XrLirModule *fact_module(XrLirBlock *late) {
    XrLirModule *module=NULL;REQUIRE(xr_lir_module_create(NULL,&module)==XR_LIR_OK);
    for (uint32_t f=0;f<2;++f) {
        XrLirFunction function={0};XrLirBlock entry={0};
        REQUIRE(xr_lir_declare_function(module,&(XrLirFunctionSpec){.name=f ? "second" : "actual",.name_length=6,
            .result=XR_LIR_I64},&function)==XR_LIR_OK);REQUIRE(xr_lir_define_function(module,function)==XR_LIR_OK);
        REQUIRE(xr_lir_add_block(module,function,NULL,0,&entry)==XR_LIR_OK);
        REQUIRE(xr_lir_set_entry(module,function,entry)==XR_LIR_OK);
        REQUIRE(xr_lir_add_block(module,function,NULL,0,&late[f])==XR_LIR_OK);
        REQUIRE(xr_lir_set_terminator(module,entry,&(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,
            .edge_count=1,.edges={{late[f],NULL,0}}})==XR_LIR_OK);
        XrLirValue seed={0},cell={0},value={0};
        REQUIRE(xr_lir_emit_value(module,late[f],&(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,
            .bits=f+7},&seed)==XR_LIR_OK);
        REQUIRE(xr_lir_emit_value(module,late[f],&(XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=XR_LIR_I64_CELL,
            .operands=&seed,.operand_count=1},&cell)==XR_LIR_OK);
        REQUIRE(xr_lir_emit_value(module,late[f],&(XrLirInstruction){.op=XR_LIR_CELL_READ,.type=XR_LIR_I64,
            .operands=&cell,.operand_count=1},&value)==XR_LIR_OK);
        REQUIRE(xr_lir_set_terminator(module,late[f],&(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
            .operands=&value,.operand_count=1})==XR_LIR_OK);
    }
    return module;
}
/* A failed relocation cannot publish a partial directory. Successful
 * publication retains the receiver's allocations, even at the memory limit. */
static void slice_publication(void) {
    XrLirModule *m = NULL;
    REQUIRE(xr_lir_module_create(NULL, &m) == XR_LIR_OK);
    XrLirType parameters[2];
    REQUIRE(xr_lir_callable_type(m, &(XrLirCallableType){.result=XR_LIR_UNIT}, parameters) == XR_LIR_OK);
    REQUIRE(xr_lir_slice_type(m, XR_LIR_I64, &parameters[1]) == XR_LIR_OK);
    XrLirFunction f;
    REQUIRE(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="relay", .name_length=5,
        .parameters=parameters, .parameter_count=2, .result=XR_LIR_UNIT}, &f) == XR_LIR_OK);
    XrLirSliceWriter write = {0};
    REQUIRE(xr_lir_internal_slice_prepare(1, 1, 1, false, &write) == XR_LIR_INVALID_ARGUMENT);
    REQUIRE(xr_lir_internal_slice_prepare(1, SIZE_MAX, 1, true, &write) == XR_LIR_OUT_OF_MEMORY);
    REQUIRE(xr_lir_internal_slice_prepare(1, 1, SIZE_MAX, true, &write) == XR_LIR_OUT_OF_MEMORY);
    fact_attempts = 0;
    REQUIRE(xr_lir_internal_slice_prepare(1, 1, 1, true, &write) == XR_LIR_OK);
    size_t sites = fact_attempts;
    REQUIRE(sites && write.owner && write.functions && write.terms && write.callback_loans);
    xr_lir_slice_facts_destroy(write.owner);
    write = (XrLirSliceWriter){0};
    for (size_t point = 0; point < sites; ++point) {
        fact_attempts = 0;
        fact_fail_at = point;
        REQUIRE(xr_lir_internal_slice_prepare(1, 1, 1, true, &write) == XR_LIR_OUT_OF_MEMORY);
        REQUIRE(!write.owner && !write.functions && !write.terms && !write.callback_loans);
        REQUIRE(!fact_live && !fact_bytes && !m->slice_facts);
    }
    fact_fail_at = SIZE_MAX;
    REQUIRE(xr_lir_internal_slice_prepare(1, 1, 1, true, &write) == XR_LIR_OK);
    XrLirSliceWriter original = write;
    REQUIRE(xr_lir_internal_slice_prepare(1, 0, 0, true, &write) == XR_LIR_INVALID_ARGUMENT);
    write.functions[f.id] = (XrLirSliceFunctionFact){.function=f.id, .parameter_count=2, .available=true,
        .result_parameter=UINT32_MAX, .write={0,1}, .callback_loans={0,1}};
    write.terms[0] = (XrLirSliceEffect){XR_LIR_SLICE_EFFECT_CALLBACK, 0};
    write.callback_loans[0] = (XrLirSliceCallbackLoan){0, XR_LIR_SLICE_EFFECT_PARAMETER, 2};
    REQUIRE(xr_lir_internal_slice_publish(m, &write) == XR_LIR_INVALID_ARGUMENT);
    REQUIRE(!m->slice_facts && write.owner == original.owner);
    write.callback_loans[0].loan_parameter = 1;
    fact_fail_at = fact_attempts;
    REQUIRE(xr_lir_internal_slice_publish(m, &write) == XR_LIR_OK && fact_attempts == fact_fail_at);
    REQUIRE(!write.owner && !write.functions && !write.terms && !write.callback_loans);
    XrLirSliceFactsView received;
    REQUIRE(xr_lir_slice_facts_view(m->slice_facts, &received) == XR_LIR_OK);
    REQUIRE(received.functions == original.functions && received.terms == original.terms &&
        received.callback_loans == original.callback_loans);
    fact_fail_at = SIZE_MAX;
    xr_lir_module_destroy(m);
    REQUIRE(!fact_live && !fact_bytes);
    printf("Slice receiver: %zu allocation failures, publication without copying\n", sites);
}

/* Both borrowed entries reach the same helper, with the Buffer entry first.
 * Neither an upper bound nor a successful Class check proves Buffer safety. */
static void borrow_paths(void) {
    XrLirModule *m=NULL;
    REQUIRE(xr_lir_module_create(NULL,&m)==XR_LIR_OK);
    XrLirType window,callback,object,ref,callable,number=XR_LIR_I64;
    const XrLirRecordIdentity name={.module="test",.module_length=4,.name="Box",.name_length=3};
    REQUIRE(xr_lir_internal_named_class_type(m,&name,NULL,0,0,&object)==XR_LIR_OK);
    REQUIRE(xr_lir_value_ref_type(m,object,&ref)==XR_LIR_OK);
    REQUIRE(xr_lir_mutable_window_type(m,XR_LIR_U8,&window)==XR_LIR_OK);
    XrLirCallableParameter parameter={.type=window};
    REQUIRE(xr_lir_callable_type(m,&(XrLirCallableType){.parameters=&parameter,.parameter_count=1,
        .result=XR_LIR_UNIT},&callback)==XR_LIR_OK);
    parameter.type=number;
    REQUIRE(xr_lir_callable_type(m,&(XrLirCallableType){.parameters=&parameter,.parameter_count=1,
        .result=XR_LIR_UNIT},&callable)==XR_LIR_OK);
    XrLirFunction package,helper,roots[2];
    REQUIRE(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name="package",.name_length=7,.parameters=&number,
        .parameter_count=1,.result=number,.kind=XR_LIR_FUNCTION_EXTERNAL,
        .extern_kind=XR_LIR_EXTERN_PACKAGE_C_I64},&package)==XR_LIR_OK);
    REQUIRE(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name="shared",.name_length=6,
        .parameters=&number,.parameter_count=1,.result=XR_LIR_UNIT,.may_suspend=true,
        .suspend_conditional=true},&helper)==XR_LIR_OK);
    XrLirBlock body;
    XrLirValue argument,result;
    XrLirInstruction ret={.op=XR_LIR_RET,.type=XR_LIR_UNIT};
    REQUIRE(xr_lir_define_function(m,helper)==XR_LIR_OK);
    REQUIRE(xr_lir_set_closure_target(m,helper,(XrLirClosureTarget){.callable=callable})==XR_LIR_OK);
    REQUIRE(xr_lir_add_block(m,helper,NULL,0,&body)==XR_LIR_OK);
    REQUIRE(xr_lir_set_entry(m,helper,body)==XR_LIR_OK);
    REQUIRE(xr_lir_function_parameter(m,helper,0,&argument)==XR_LIR_OK);
    REQUIRE(xr_lir_emit_value(m,body,&(XrLirInstruction){.op=XR_LIR_CALL,.type=number,
        .callee=package,.operands=&argument,.operand_count=1},&result)==XR_LIR_OK);
    REQUIRE(xr_lir_set_terminator(m,body,&ret)==XR_LIR_OK);
    for (uint32_t i=0;i<2;++i) {
        XrLirType parameters[]={callable,i?ref:window};
        REQUIRE(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name=i?"object":"window",.name_length=6,
            .parameters=parameters,.parameter_count=2,.result=XR_LIR_UNIT},&roots[i])==XR_LIR_OK);
        REQUIRE(xr_lir_define_function(m,roots[i])==XR_LIR_OK);
        REQUIRE(xr_lir_add_block(m,roots[i],NULL,0,&body)==XR_LIR_OK);
        REQUIRE(xr_lir_set_entry(m,roots[i],body)==XR_LIR_OK);
        XrLirValue args[2];
        REQUIRE(xr_lir_emit_value(m,body,&(XrLirInstruction){.op=XR_LIR_FUNCTION_REF,.type=callable,
            .callee=helper},&args[0])==XR_LIR_OK);
        REQUIRE(xr_lir_emit_value(m,body,&(XrLirInstruction){.op=XR_LIR_CONST,.type=number},&args[1])==XR_LIR_OK);
        REQUIRE(xr_lir_emit_effect(m,body,&(XrLirInstruction){.op=i?XR_LIR_CALL:XR_LIR_CALL_INDIRECT,.type=XR_LIR_UNIT,
            .callee=i?helper:(XrLirFunction){0},.operands=args+i,.operand_count=2-i})==XR_LIR_OK);
        REQUIRE(xr_lir_set_terminator(m,body,&ret)==XR_LIR_OK);
    }
    XrLirSliceFunctionFact facts[5]={{0}};
    for (uint32_t i=1;i<=4;++i) facts[i]=(XrLirSliceFunctionFact){.function=i,.parameter_count=m->functions[i-1].parameter_count,
        .available=true,.result_parameter=UINT32_MAX};
    REQUIRE(xr_lir_internal_slice_effects_set(m,(XrLirSliceFactsView){.functions=facts,.function_count=4})==XR_LIR_OK);
    XrLirDiagnostic d;
    size_t live=fact_live,bytes=fact_bytes;
    fact_attempts=0;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_OK);
    size_t sites=fact_attempts;
    m->functions[package.id-1].package_blocks=true;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_OK);
    REQUIRE(xr_lir_set_closure_target(m,roots[0],(XrLirClosureTarget){.callable=callback,.capture_count=1})==XR_LIR_OK);
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_VERIFY_ERROR && d.function==helper.id && d.block==1 && d.instruction==1 &&
        !strcmp(d.message,"Buffer callback may suspend"));
    m->functions[package.id-1].package_blocks=false;
    XrLirInstructionView *window_call=&m->functions[roots[0].id-1].blocks[0].instructions[2].view;
    XrLirInstructionView *object_call=&m->functions[roots[1].id-1].blocks[0].instructions[2].view;
    XrLirInstructionView direct=*object_call,known=*window_call;
    uint32_t unknown[]={m->functions[roots[0].id-1].parameters[0],known.operands[1]};
    window_call->operands=unknown;
    /* Identical SSA numbering lets both bodies use the same known target.
     * Even a known indirect call is forbidden under the later Class root. */
    *object_call=known;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_VERIFY_ERROR && d.function==roots[1].id && d.instruction==3 &&
        !strcmp(d.message,"Class ref reaches a potentially suspending operation"));
    *object_call=(XrLirInstructionView){.op=XR_LIR_SLEEP,.type=XR_LIR_UNIT};
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_VERIFY_ERROR && d.function==roots[1].id && d.instruction==3 &&
        !strcmp(d.message,"Class ref reaches a potentially suspending operation"));
    /* A declaration error in an earlier body must not hide the broken loan. */
    m->functions[roots[0].id-1].may_error=true;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_VERIFY_ERROR && d.function==roots[1].id && d.instruction==3 &&
        !strcmp(d.message,"Class ref reaches a potentially suspending operation"));
    m->functions[roots[0].id-1].may_error=false;
    *object_call=direct;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_VERIFY_ERROR && d.function==roots[0].id && d.instruction==3 &&
        !strcmp(d.message,"Buffer callback may suspend"));
    *window_call=known;
    /* An unconditional declaration still constrains the caller even when
     * the loan walk found no physical wait in the helper. */
    m->functions[helper.id-1].suspend_conditional=false;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_VERIFY_ERROR && d.function==roots[0].id && d.instruction==3 &&
        !strcmp(d.message,"synchronous function calls a suspending target"));
    REQUIRE(xr_lir_verify(m,NULL)==XR_LIR_VERIFY_ERROR);
    m->functions[helper.id-1].suspend_conditional=true;
    fact_attempts=0;
    suspension_reads=0;
    REQUIRE(xr_lir_verify(m,&d)==XR_LIR_OK);
    /* All three bodies are reachable. Each instruction needs at most one
     * physical wait check across declaration and loan verification. */
    size_t instructions=0;
    for (uint32_t f=0;f<m->function_count;++f)
        for (uint32_t b=0;b<m->functions[f].block_count;++b)
            instructions+=m->functions[f].blocks[b].instruction_count;
    printf("Physical wait checks: %zu in %zu instructions\n",suspension_reads,instructions);
    REQUIRE(suspension_reads && suspension_reads<=instructions);
    printf("Activation borrow workspace: %zu verification allocations with one root kind, %zu with both\n",
        sites,fact_attempts);
    REQUIRE(fact_attempts==sites);
    for (size_t point=0;point<sites;++point) {
        fact_attempts=0;fact_fail_at=point;
        REQUIRE(xr_lir_verify(m,&d)==XR_LIR_OUT_OF_MEMORY);
        REQUIRE(fact_live==live && fact_bytes==bytes);
    }
    fact_fail_at=SIZE_MAX;
    REQUIRE(xr_lir_module_finish(m,&d)==XR_LIR_OK);
    xr_lir_module_destroy(m);
    REQUIRE(!fact_live && !fact_bytes);
}
/* A wait and its failure status both contradict a synchronous declaration.
 * The first site wins only if the entire landing is well formed. */
static void wait_and_landing(void) {
    XrLirModule *m = NULL;
    XrLirFunction f;
    XrLirBlock entry, normal, landing;
    XrLirType type = XR_LIR_U8;
    XrLirValue status;
    REQUIRE(xr_lir_module_create(NULL, &m) == XR_LIR_OK);
    REQUIRE(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="wait", .name_length=4,
        .result=XR_LIR_UNIT, .may_suspend=true}, &f) == XR_LIR_OK);
    REQUIRE(xr_lir_define_function(m, f) == XR_LIR_OK);
    REQUIRE(xr_lir_add_block(m, f, NULL, 0, &entry) == XR_LIR_OK);
    REQUIRE(xr_lir_add_block(m, f, NULL, 0, &normal) == XR_LIR_OK);
    REQUIRE(xr_lir_add_block(m, f, &type, 1, &landing) == XR_LIR_OK);
    REQUIRE(xr_lir_set_entry(m, f, entry) == XR_LIR_OK);
    REQUIRE(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_SLEEP, .type=XR_LIR_UNIT,
        .bits=1, .source={"wait.xr", 7, 17, 4, 17, 9}}) == XR_LIR_OK);
    REQUIRE(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_STATUS,
        .type=type}, &status) == XR_LIR_OK);
    REQUIRE(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT,
        .operands=&status, .operand_count=1, .edges={{.target=normal}, {.target=landing}}, .edge_count=2}) == XR_LIR_OK);
    REQUIRE(xr_lir_set_terminator(m, normal, &(XrLirInstruction){.op=XR_LIR_RET, .type=XR_LIR_UNIT}) == XR_LIR_OK);
    REQUIRE(xr_lir_block_parameter(m, landing, 0, &status) == XR_LIR_OK);
    REQUIRE(xr_lir_emit_effect(m, landing, &(XrLirInstruction){.op=XR_LIR_UNWIND_BEGIN, .type=XR_LIR_UNIT}) == XR_LIR_OK);
    REQUIRE(xr_lir_emit_effect(m, landing, &(XrLirInstruction){.op=XR_LIR_UNWIND_END, .type=XR_LIR_UNIT}) == XR_LIR_OK);
    REQUIRE(xr_lir_set_terminator(m, landing, &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT,
        .operands=&status, .operand_count=1}) == XR_LIR_OK);

    XrLirDiagnostic d;
    size_t live = fact_live, bytes = fact_bytes;
    fact_attempts = 0;
    REQUIRE(xr_lir_verify(m, &d) == XR_LIR_OK);
    size_t sites = fact_attempts;
    REQUIRE(sites > 0 && fact_live == live && fact_bytes == bytes);
    XrLirFunctionData *body = &m->functions[f.id - 1];
    XrLirInstructionView *begin = &body->blocks[landing.id - 1].instructions[0].view;
    body->may_suspend = false;
    REQUIRE(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR && d.function == f.id && d.block == entry.id &&
        d.instruction == 1 && d.source.line == 17 && d.source.column == 4 &&
        !strcmp(d.message, "synchronous function contains a suspending task instruction"));
    begin->op = XR_LIR_UNWIND_END;
    REQUIRE(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR && d.block == landing.id && d.instruction == 1 &&
        !strcmp(d.message, "unwinding has no cancellation set aside"));
    begin->callee = m->function_count + 1;
    REQUIRE(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR && d.block == landing.id && d.instruction == 1 &&
        !strcmp(d.message, "callee is outside its module"));
    begin->callee = 0;
    begin->op = XR_LIR_UNWIND_BEGIN;
    for (size_t point = 0; point < sites; ++point) {
        fact_attempts = 0;
        fact_fail_at = point;
        REQUIRE(xr_lir_verify(m, &d) == XR_LIR_OUT_OF_MEMORY);
        REQUIRE(fact_live == live && fact_bytes == bytes);
    }
    fact_fail_at = SIZE_MAX;
    body->may_suspend = true;
    REQUIRE(xr_lir_module_finish(m, &d) == XR_LIR_OK);
    xr_lir_module_destroy(m);
    REQUIRE(!fact_live && !fact_bytes);
    printf("Wait and landing: %zu allocation failures with exact refunds\n", sites);
}

int main(void) {
    slice_publication();
    borrow_paths();
    wait_and_landing();
    size_t sites=0;
    for (size_t point=0;!point || point<=sites;++point) {
        fact_fail_at=SIZE_MAX;XrLirBlock late[2];XrLirModule *module=fact_module(late);
        fact_attempts=0;fact_fail_at=point?point-1:SIZE_MAX;
        XrLirStatus status=xr_lir_module_finish(module,NULL);
        if (!point) {
            sites=fact_attempts;REQUIRE(status==XR_LIR_OK && sites);
            for (uint32_t f=0;f<2;++f) {bool repeat=true;REQUIRE(xr_lir_block_may_repeat(module,late[f],&repeat)==XR_LIR_OK && !repeat);}
        } else {
            REQUIRE(status==XR_LIR_OUT_OF_MEMORY);
            for (uint32_t f=0;f<2;++f) {
                bool sentinel=true;REQUIRE(xr_lir_block_may_repeat(module,late[f],&sentinel)!=XR_LIR_OK && sentinel);
                REQUIRE(!module->functions[f].block_multiplicity && !module->functions[f].block_multiplicity_count);
            }
        }
        fact_fail_at=SIZE_MAX;xr_lir_module_destroy(module);REQUIRE(!fact_live && !fact_bytes);
    }
    printf("CFG fact publication covers %zu real allocation failures with exact refunds\n",sites);return 0;
}
