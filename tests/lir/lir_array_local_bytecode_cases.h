/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_array_local_bytecode_cases.h - Array binding updates with snapshots under allocation failure
 */
#ifndef LIR_ARRAY_LOCAL_BYTECODE_CASES_H
#define LIR_ARRAY_LOCAL_BYTECODE_CASES_H
#include "lir_module_fixture.h"

static XrLirValue array_local_const(ArrayForwardFixture c,uint64_t bits) {
    return array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=bits});
}
static XrLirValue array_local_get(ArrayForwardFixture c,uint32_t operation,XrLirValue array,XrLirValue index) {
    XrLirValue args[]={array,index};
    return array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,
        .intrinsic=operation,.operands=args,.operand_count=2});
}
static ArrayForwardFixture array_local_fixture(bool snapshot,bool call) {
    ArrayForwardFixture c={0}; OK(lir_array_module(&c.module));
    XrLirFunction observe={0};
    if (call) {
        OK(xr_lir_declare_function(c.module,&(XrLirFunctionSpec){.name="observe_local",.name_length=13,
            .result=XR_LIR_UNIT},&observe));
        OK(xr_lir_define_function(c.module,observe)); XrLirBlock block={0};
        OK(xr_lir_add_block(c.module,observe,NULL,0,&block)); OK(xr_lir_set_entry(c.module,observe,block));
        array_forward_return(c.module,block,(XrLirValue){0});
    }
    OK(xr_lir_declare_function(c.module,&(XrLirFunctionSpec){.name="local_array",.name_length=11,
        .result=XR_LIR_I64},&c.function));
    OK(xr_lir_define_function(c.module,c.function)); OK(xr_lir_add_block(c.module,c.function,NULL,0,&c.block));
    OK(xr_lir_set_entry(c.module,c.function,c.block));
    uint32_t make=0,set=0,push=0,get=0,len=0;
    OK(xr_lir_array_operation(c.module,XR_LIR_I64,XR_LIR_ARRAY_OP_NEW,&make));
    OK(xr_lir_array_mutator(c.module,XR_LIR_I64,XR_LIR_ARRAY_CELL,XR_LIR_ARRAY_OP_SET,&set));
    OK(xr_lir_array_mutator(c.module,XR_LIR_I64,XR_LIR_ARRAY_CELL,XR_LIR_ARRAY_OP_PUSH,&push));
    OK(xr_lir_array_operation(c.module,XR_LIR_I64,XR_LIR_ARRAY_OP_GET,&get));
    OK(xr_lir_array_operation(c.module,XR_LIR_I64,XR_LIR_ARRAY_OP_LEN,&len));
    XrLirValue initial[]={array_local_const(c,17),array_local_const(c,25)};
    c.initial=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,
        .type=XR_LIR_ARRAY,.intrinsic=make,.operands=initial,.operand_count=2});
    if (snapshot) c.saved=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ARRAY_RETAIN,
        .type=XR_LIR_ARRAY,.operands=&c.initial,.operand_count=1});
    c.cell=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=XR_LIR_ARRAY_CELL,
        .operands=&c.initial,.operand_count=1});
    array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,
        .operands=&c.initial,.operand_count=1});
    XrLirValue zero=array_local_const(c,0),two=array_local_const(c,2);
    XrLirValue args[]={c.cell,zero,array_local_const(c,41)};
    array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_UNIT,
        .intrinsic=set,.operands=args,.operand_count=3});
    if (call) array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_UNIT,.callee=observe});
    XrLirValue append[]={c.cell,array_local_const(c,1)};
    array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_UNIT,
        .intrinsic=push,.operands=append,.operand_count=2});
    append[1]=array_local_const(c,7);
    array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_UNIT,
        .intrinsic=push,.operands=append,.operand_count=2});
    c.result=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CELL_READ,.type=XR_LIR_ARRAY,
        .operands=&c.cell,.operand_count=1});
    array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ARRAY_CELL_DROP,.type=XR_LIR_UNIT,
        .operands=&c.cell,.operand_count=1});
    XrLirValue sum[]={array_local_get(c,get,c.result,zero),array_local_get(c,get,c.result,two)};
    XrLirValue answer=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,
        .operands=sum,.operand_count=2});
    XrLirValue last[]={array_local_get(c,get,c.result,array_local_const(c,3)),append[1]};
    XrLirValue difference=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_SUB,.type=XR_LIR_I64,
        .operands=last,.operand_count=2});
    XrLirValue add[]={answer,difference};
    answer=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,.operands=add,.operand_count=2});
    XrLirValue length=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,
        .intrinsic=len,.operands=&c.result,.operand_count=1});
    XrLirValue expected_length[]={length,array_local_const(c,4)};
    difference=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_SUB,.type=XR_LIR_I64,
        .operands=expected_length,.operand_count=2});
    add[0]=answer; add[1]=difference;
    answer=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,.operands=add,.operand_count=2});
    if (snapshot) {
        XrLirValue check[]={array_local_get(c,get,c.saved,zero),initial[0]};
        XrLirValue snapshot_difference=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_SUB,
            .type=XR_LIR_I64,.operands=check,.operand_count=2});
        XrLirValue snapshot_add[]={answer,snapshot_difference};
        answer=array_forward_value(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ADD,.type=XR_LIR_I64,
            .operands=snapshot_add,.operand_count=2});
        array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,
            .operands=&c.saved,.operand_count=1});
    }
    array_forward_effect(c.module,c.block,(XrLirInstruction){.op=XR_LIR_ARRAY_DROP,.type=XR_LIR_UNIT,
        .operands=&c.result,.operand_count=1});
    array_forward_return(c.module,c.block,answer);
    XrLirDiagnostic diagnostic={0}; XrLirStatus status=xr_lir_module_finish(c.module,&diagnostic);
    if (status!=XR_LIR_OK) fprintf(stderr,"local Array finish f%u b%u i%u: %s\n",
        diagnostic.function,diagnostic.block,diagnostic.instruction,diagnostic.message);
    CHECK(status==XR_LIR_OK); return c;
}
#if defined(XR_ARRAY_LOCAL_ALLOC_CASES)
XrRbcProgram *rbc_record_push_fixture(unsigned pushes, bool siblings);
static size_t record_push_failures(unsigned pushes, bool siblings) {
    XrRbcProgram *program = rbc_record_push_fixture(pushes, siblings);
    uint64_t expected = 2 * pushes + (siblings ? 1 : 8);
    size_t failures = allocation_sweep("record", 2u * pushes + (unsigned)siblings, program, NULL, 0, 0, NULL);
    array_forwarding_run_retired(program, NULL, 0, expected);
    CHECK(!live_allocations);
    return failures;
}

/* A local Array outside a held chain updates through its binding; a snapshot
 * keeps the original backing shared, so every write takes copy-on-write. */
static void array_local_allocation_cases(void) {
    ArrayForwardFixture c=array_local_fixture(true,true);
    callable_allocation_failures(c.module,c.function,42,"local Array snapshot and guest call");
    XrRbcProgram *program=array_forwarding_compile(array_local_fixture(true,true));
    (void)allocation_sweep("local", 0, program, NULL, 0, 0, NULL); array_forwarding_run_retired(program,NULL,0,42); CHECK(!live_allocations);
    /* The first push detaches from the saved record. Later pushes grow an
     * unshared backing. The first successful budget must refund the whole bill. */
    for (unsigned siblings = 0; siblings < 2; ++siblings) {
        size_t small = record_push_failures(32, siblings != 0), large = record_push_failures(128, siblings != 0);
        /* Quadrupling the push count needs two additional capacity doublings. */
        CHECK(large == small + 2);
        printf("record Array push (%u siblings): %zu/%zu billed failures before success\n", siblings, small, large);
    }
}
#endif
#endif // LIR_ARRAY_LOCAL_BYTECODE_CASES_H
