/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_array_c_fixture.h - Dynamic typed Array calls, COW cells and module payloads
 */
#ifndef LIR_ARRAY_C_FIXTURE_H
#define LIR_ARRAY_C_FIXTURE_H
#include "lir_module_fixture.h"
typedef struct CArrayFixture { XrLirModule *module; XrLirType element; } CArrayFixture;

static XrLirSource ca_source(void) { return (XrLirSource){"array-c.xr", 10, 3, 1, 3, 9}; }
static XrLirValue ca_constant(CArrayFixture *c, XrLirBlock b, int64_t value) {
    XrLirValue output = {0};
    XrLirInstruction op = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=(uint64_t)value};
    OK(xr_lir_emit_value(c->module, b, &op, &output));
    return output;
}
static XrLirValue ca_value(CArrayFixture *c, XrLirBlock b, XrLirOp op,
    XrLirType type, const XrLirValue *args, uint32_t count) {
    XrLirValue output = {0};
    XrLirInstruction instruction = {.op=op, .type=type, .operands=args, .operand_count=count, .source=ca_source()};
    OK(xr_lir_emit_value(c->module, b, &instruction, &output));
    return output;
}
static void ca_effect(CArrayFixture *c, XrLirBlock b, XrLirOp op, XrLirValue value) {
    XrLirInstruction instruction = {.op=op, .type=XR_LIR_UNIT, .operands=&value,
        .operand_count=1, .source=ca_source()};
    OK(xr_lir_emit_effect(c->module, b, &instruction));
}
static XrLirValue ca_intrinsic(CArrayFixture *c, XrLirBlock b, XrLirArrayOperation operation,
    XrLirType type, const XrLirValue *args, uint32_t count) {
    XrLirValue output = {0};
    uint32_t id = 0;
    OK(xr_lir_array_operation(c->module, c->element, operation, &id));
    XrLirInstruction op = {.op=XR_LIR_CALL_INTRINSIC, .type=type, .intrinsic=id,
        .operands=args, .operand_count=count, .source=ca_source()};
    if (type == XR_LIR_UNIT) OK(xr_lir_emit_effect(c->module, b, &op));
    else OK(xr_lir_emit_value(c->module, b, &op, &output));
    return output;
}
static void ca_return(CArrayFixture *c, XrLirBlock b, XrLirValue value) {
    XrLirInstruction op = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&value, .operand_count=1};
    OK(xr_lir_set_terminator(c->module, b, &op));
}
static XrLirValue ca_text(CArrayFixture *c, XrLirBlock b, const char *bytes, size_t length) {
    XrLirLiteral literal = {0};
    XrLirValue output = {0};
    OK(xr_lir_add_literal(c->module, bytes, length, &literal));
    XrLirInstruction op = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
        .bits=literal.id, .source=ca_source()};
    OK(xr_lir_emit_value(c->module, b, &op, &output));
    return output;
}
static XrLirValue ca_number(CArrayFixture *c, XrLirBlock b, XrLirValue value) {
    if (c->element == XR_LIR_I64) return value;
    XrLirValue length = ca_value(c, b, XR_LIR_STRING_LEN, XR_LIR_I64, &value, 1);
    ca_effect(c, b, XR_LIR_STRING_DROP, value);
    return length;
}
static XrLirValue ca_binary(CArrayFixture *c, XrLirBlock b, XrLirOp op, XrLirValue a, XrLirValue other) {
    XrLirValue operands[] = {a, other};
    return ca_value(c, b, op, XR_LIR_I64, operands, 2);
}

static XrLirFunction ca_helper(CArrayFixture *c, uint32_t count) {
    XrLirFunction function = {0};
    XrLirFunctionSpec spec = {.name="dynamic_array", .name_length=13, .parameters=&c->element,
        .parameter_count=1, .result=XR_LIR_ARRAY};
    OK(xr_lir_declare_function(c->module, &spec, &function));
    XrLirArrayShape shape = {c->element};
    OK(xr_lir_set_array_result(c->module, function, &shape));
    OK(xr_lir_define_function(c->module, function));
    XrLirBlock entry = {0};
    OK(xr_lir_add_block(c->module, function, NULL, 0, &entry));
    OK(xr_lir_set_entry(c->module, function, entry));
    XrLirValue parameter = {0}, values[300];
    OK(xr_lir_function_parameter(c->module, function, 0, &parameter));
    CHECK(count <= 300);
    for (uint32_t p = 0; p < count; ++p)
        values[p] = c->element == XR_LIR_I64 ? ca_binary(c, entry, XR_LIR_ADD,
            parameter, ca_constant(c, entry, p)) : parameter;
    XrLirValue array = ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY, values, count);
    ca_return(c, entry, array);
    return function;
}

static XrLirValue ca_call_array(CArrayFixture *c, XrLirBlock block, XrLirFunction callee, XrLirValue seed) {
    XrLirValue result = {0};
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_ARRAY, .callee=callee,
        .operands=&seed, .operand_count=1, .source=ca_source()};
    OK(xr_lir_emit_value(c->module, block, &call, &result));
    return result;
}

static void ca_module(CArrayFixture *c) {
    XrLirStateModule module = {0};
    XrLirStateSlot slot = {.payload=XR_LIR_ARRAY, .mutable=true, .size=8, .alignment=8,
        .array_element=c->element};
    XrLirStateLayout layout = {.modules=&module, .module_count=1, .slots=&slot, .slot_count=1,
        .payload_size=8, .payload_alignment=8};
    OK(xr_lir_set_state_layout(c->module, &layout));
}

static XrLirFunction ca_array_copy(CArrayFixture *c) {
    XrLirType array=XR_LIR_ARRAY;XrLirFunction function={0};
    XrLirFunctionSpec spec={.name="array_copy",.name_length=10,.parameters=&array,.parameter_count=1,.result=XR_LIR_ARRAY};
    OK(xr_lir_declare_function(c->module,&spec,&function));
    XrLirArrayShape shape={c->element};OK(xr_lir_set_array_result(c->module,function,&shape));
    XrLirValue parameter={0};OK(xr_lir_function_parameter(c->module,function,0,&parameter));
    OK(xr_lir_set_array_shape(c->module,parameter,&shape));
    OK(xr_lir_define_function(c->module,function));XrLirBlock block={0};
    OK(xr_lir_add_block(c->module,function,NULL,0,&block));OK(xr_lir_set_entry(c->module,function,block));
    ca_return(c,block,ca_value(c,block,XR_LIR_ARRAY_RETAIN,XR_LIR_ARRAY,&parameter,1));
    return function;
}

/* A Cell that takes the Array over and gives it back later. An instruction
 * between one handoff and its release leaves only the other to move the owner. */
static XrLirValue ca_moved_owner(CArrayFixture *c, XrLirBlock entry, XrLirValue array, bool taken_at_once) {
    XrLirValue cell = ca_value(c, entry, XR_LIR_CELL_NEW, XR_LIR_ARRAY_CELL, &array, 1);
    if (!taken_at_once) (void)ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_LEN, XR_LIR_I64, &array, 1);
    ca_effect(c, entry, XR_LIR_ARRAY_DROP, array);
    XrLirValue held = ca_value(c, entry, XR_LIR_CELL_READ, XR_LIR_ARRAY, &cell, 1);
    if (taken_at_once) (void)ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_LEN, XR_LIR_I64, &held, 1);
    ca_effect(c, entry, XR_LIR_ARRAY_CELL_DROP, cell);
    return held;
}
static void ca_repeat(CArrayFixture *c, XrLirBlock entry, const char *name) {
    int64_t length = strstr(name, "empty") ? 0 : strstr(name, "negative") ? -1 : 3;
    XrLirValue fill = c->element == XR_LIR_I64 ? ca_constant(c, entry, 7) : ca_text(c, entry, "old!", 4);
    XrLirValue args[] = {ca_constant(c, entry, length), fill};
    XrLirValue array = ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_REPEAT, XR_LIR_ARRAY, args, 2);
    if (c->element == XR_LIR_STRING) ca_effect(c, entry, XR_LIR_STRING_DROP, fill);
    XrLirValue total = ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_LEN, XR_LIR_I64, &array, 1);
    if (length > 0) {
        XrLirValue saved = ca_value(c, entry, XR_LIR_ARRAY_RETAIN, XR_LIR_ARRAY, &array, 1);
        XrLirValue replacement = c->element == XR_LIR_I64 ? ca_constant(c, entry, 9) : ca_text(c, entry, "new", 3);
        XrLirValue index = ca_constant(c, entry, 0);
        XrLirValue cell = ca_value(c, entry, XR_LIR_CELL_NEW, XR_LIR_ARRAY_CELL, &array, 1);
        ca_effect(c, entry, XR_LIR_ARRAY_DROP, array);
        XrLirValue write[] = {cell, index, replacement};
        (void)ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_SET, XR_LIR_UNIT, write, 3);
        if (c->element == XR_LIR_STRING) ca_effect(c, entry, XR_LIR_STRING_DROP, replacement);
        array = ca_value(c, entry, XR_LIR_CELL_READ, XR_LIR_ARRAY, &cell, 1);
        ca_effect(c, entry, XR_LIR_ARRAY_CELL_DROP, cell);
        XrLirValue read[] = {saved, index};
        XrLirValue before = ca_number(c, entry, ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_GET, c->element, read, 2));
        read[0] = array;
        XrLirValue after = ca_number(c, entry, ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_GET, c->element, read, 2));
        total = ca_binary(c, entry, XR_LIR_ADD, total, ca_binary(c, entry, XR_LIR_ADD, before, after));
        ca_effect(c, entry, XR_LIR_ARRAY_DROP, saved);
    }
    if (!strcmp(name, "repeat-i64")) array = ca_moved_owner(c, entry, ca_moved_owner(c, entry, array, true), false);
    ca_effect(c, entry, XR_LIR_ARRAY_DROP, array);
    ca_return(c, entry, total);
}

static XrLirValue ca_unsigned_number(CArrayFixture *c, XrLirBlock block, XrLirValue value) {
    return ca_value(c, block, XR_LIR_INTCAST, XR_LIR_I64, &value, 1);
}
static void ca_unsigned_cycle(CArrayFixture *c, XrLirFunction root, XrLirBlock *entry, XrLirValue *array,
    XrLirValue seed) {
    XrLirType types[] = {XR_LIR_ARRAY, XR_LIR_ARRAY, XR_LIR_I64};
    XrLirBlock loop = {0}, done = {0};
    OK(xr_lir_add_block(c->module, root, types, 3, &loop));
    OK(xr_lir_add_block(c->module, root, types, 2, &done));
    XrLirValue values[3], outputs[2];
    XrLirArrayShape shape = {c->element};
    for (uint32_t p = 0; p < 3; ++p) {
        OK(xr_lir_block_parameter(c->module, loop, p, &values[p]));
        if (p < 2) {
            OK(xr_lir_set_array_shape(c->module, values[p], &shape));
            OK(xr_lir_block_parameter(c->module, done, p, &outputs[p]));
            OK(xr_lir_set_array_shape(c->module, outputs[p], &shape));
        }
    }
    XrLirValue initial[] = {*array, ca_intrinsic(c, *entry, XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY, &seed, 1),
        ca_constant(c, *entry, 0)};
    XrLirInstruction branch = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1, .edges={{loop, initial, 3}}};
    OK(xr_lir_set_terminator(c->module, *entry, &branch));
    XrLirValue count = ca_binary(c, loop, XR_LIR_ADD, values[2], ca_constant(c, loop, 1));
    XrLirValue operands[] = {count, ca_constant(c, loop, 4)}, condition = {0};
    XrLirInstruction compare = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_LT,
        .operands=operands, .operand_count=2};
    OK(xr_lir_emit_value(c->module, loop, &compare, &condition));
    XrLirValue back[] = {values[1], values[0], count};
    branch = (XrLirInstruction){.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&condition, .operand_count=1,
        .edge_count=2, .edges={{loop, back, 3}, {done, values, 2}}};
    OK(xr_lir_set_terminator(c->module, loop, &branch));
    ca_effect(c, done, XR_LIR_ARRAY_DROP, outputs[1]);
    *entry = done; *array = outputs[0];
}
static void ca_unsigned(CArrayFixture *c, XrLirBlock entry, const char *name, XrLirFunction root) {
    XrLirValue state = {0}, reference = {0};
    bool stateful = !strncmp(name, "state-", 6);
    if (stateful) {
        OK(xr_lir_function_parameter(c->module, root, 0, &state));
        ca_effect(c, entry, XR_LIR_MODULE_BEGIN, state);
        reference = ca_value(c, entry, XR_LIR_STATE_REFERENCE, XR_LIR_STATE_REF, &state, 1);
    }
    XrLirValue source = ca_constant(c, entry, -1);
    XrLirValue seed = ca_value(c, entry, XR_LIR_INTCAST, c->element, &source, 1);
    if (!strncmp(name, "unsigned-spills", 15)) {
        XrLirValue arrays[300];
        for (uint32_t p = 0; p < 300; ++p) {
            source = ca_constant(c, entry, c->element == XR_LIR_U8 ? (int64_t)p : -1 - (int64_t)p);
            XrLirValue value = ca_value(c, entry, XR_LIR_INTCAST, c->element, &source, 1);
            arrays[p] = ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY, &value, 1);
        }
        XrLirValue total = ca_constant(c, entry, 0), index = ca_constant(c, entry, 0);
        for (uint32_t p = 0; p < 300; ++p) {
            XrLirValue read[] = {arrays[p], index};
            XrLirValue value = ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_GET, c->element, read, 2);
            total = ca_binary(c, entry, XR_LIR_ADD, total, ca_unsigned_number(c, entry, value));
            ca_effect(c, entry, XR_LIR_ARRAY_DROP, arrays[p]);
        }
        ca_return(c, entry, total);
        return;
    }
    XrLirFunction helper = ca_helper(c, 3);
    XrLirValue array = {0};
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_ARRAY, .callee=helper,
        .operands=&seed, .operand_count=1, .source=ca_source()};
    OK(xr_lir_emit_value(c->module, entry, &call, &array));
    if (!strncmp(name, "return-", 7)) { ca_return(c, entry, array); return; }
    if (stateful) {
        XrLirValue args[] = {state, array};
        XrLirValue initial = ca_value(c, entry, XR_LIR_STATE_CONSTRUCT, XR_LIR_STATE_REF, args, 2);
        ca_effect(c, entry, XR_LIR_STATE_PUBLISH, initial);
        ca_effect(c, entry, XR_LIR_MODULE_READY, state);
    }
    if (!strncmp(name, "phi-", 4)) {
        ca_unsigned_cycle(c, root, &entry, &array, seed);
    }
    XrLirValue saved = ca_value(c, entry, XR_LIR_ARRAY_RETAIN, XR_LIR_ARRAY, &array, 1);
    source = ca_constant(c, entry, 2);
    XrLirValue replacement = ca_value(c, entry, XR_LIR_INTCAST, c->element, &source, 1);
    XrLirValue index = ca_constant(c, entry, 0);
    XrLirValue cell = ca_value(c, entry, XR_LIR_CELL_NEW, XR_LIR_ARRAY_CELL, &array, 1);
    ca_effect(c, entry, XR_LIR_ARRAY_DROP, array);
    XrLirValue args[] = {cell, index, replacement};
    (void)ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_SET, XR_LIR_UNIT, args, 3);
    args[1] = seed;
    (void)ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_PUSH, XR_LIR_UNIT, args, 2);
    array = ca_value(c, entry, XR_LIR_CELL_READ, XR_LIR_ARRAY, &cell, 1);
    ca_effect(c, entry, XR_LIR_ARRAY_CELL_DROP, cell);
    if (stateful) {
        XrLirValue write[] = {reference, array};
        XrLirInstruction op = {.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT, .operands=write, .operand_count=2, .source=ca_source()};
        OK(xr_lir_emit_effect(c->module, entry, &op));
        XrLirValue loaded = ca_value(c, entry, XR_LIR_STATE_READ, XR_LIR_ARRAY, &reference, 1);
        ca_effect(c, entry, XR_LIR_ARRAY_DROP, array); array = loaded;
    }
    XrLirValue read[] = {saved, index};
    XrLirValue before = ca_unsigned_number(c, entry, ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_GET, c->element, read, 2));
    read[0] = array;
    XrLirValue after = ca_unsigned_number(c, entry, ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_GET, c->element, read, 2));
    XrLirValue total = ca_binary(c, entry, XR_LIR_ADD, before, after);
    total = ca_binary(c, entry, XR_LIR_ADD, total, ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_LEN, XR_LIR_I64, &array, 1));
    read[0] = ca_constant(c, entry, 3); read[1] = seed;
    XrLirValue repeated = ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_REPEAT, XR_LIR_ARRAY, read, 2);
    total = ca_binary(c, entry, XR_LIR_ADD, total, ca_intrinsic(c, entry, XR_LIR_ARRAY_OP_LEN, XR_LIR_I64, &repeated, 1));
    ca_effect(c, entry, XR_LIR_ARRAY_DROP, repeated);
    ca_effect(c, entry, XR_LIR_ARRAY_DROP, saved);
    ca_effect(c, entry, XR_LIR_ARRAY_DROP, array);
    ca_return(c, entry, total);
}

/* A real owner forces selected-edge transactions while primitive phi values
 * exchange in parallel. Pointer and POD controls keep legacy publication. */
static void ca_scalar_edges(CArrayFixture *c, XrLirFunction root, XrLirBlock entry, unsigned mode, bool bound) {
    bool mixed=mode!=0; XrLirType extra=XR_LIR_PTR;
    if (mode==2) OK(lir_tuple_i64(c->module,1,&extra));
    XrLirType types[] = {XR_LIR_ARRAY,XR_LIR_I64,XR_LIR_I64,XR_LIR_I64,extra};
    XrLirBlock loop={0},done={0};
    OK(xr_lir_add_block(c->module,root,types,mixed ? 5 : 4,&loop));
    XrLirType outputs[] = {XR_LIR_ARRAY,XR_LIR_I64,XR_LIR_I64,extra};
    OK(xr_lir_add_block(c->module,root,outputs,mixed ? 4 : 3,&done));
    XrLirValue values[5]={{0}},result[4]={{0}};
    for (uint32_t p=0;p<(mixed ? 5u : 4u);++p) OK(xr_lir_block_parameter(c->module,loop,p,&values[p]));
    for (uint32_t p=0;p<(mixed ? 4u : 3u);++p) OK(xr_lir_block_parameter(c->module,done,p,&result[p]));
    XrLirArrayShape shape={XR_LIR_I64};
    OK(xr_lir_set_array_shape(c->module,values[0],&shape));
    OK(xr_lir_set_array_shape(c->module,result[0],&shape));
    XrLirValue seven=ca_constant(c,entry,7);
    /* The loop replaces its owner with a fresh copy each iteration. A chain
     * with two producers cannot stay in one home, so it moves on its edges
     * even when its payload is fixed I64. */
    XrLirValue array=ca_call_array(c,entry,ca_helper(c,1),seven);
    /* Keep a second, addressable owner alive across the same three edges
     * so the frame-backed transfer tests remain independent of the locals. */
    XrLirValue cell={0};
    if (bound) cell=ca_value(c,entry,XR_LIR_CELL_NEW,XR_LIR_ARRAY_CELL,&array,1);
    XrLirValue initial[]={array,ca_constant(c,entry,10),ca_constant(c,entry,20),ca_constant(c,entry,0),{0}};
    if (mode==2) {
        initial[4]=ca_value(c,entry,XR_LIR_RECORD_NEW,extra,&seven,1);
    } else if (mixed) {
        XrLirInstruction null_pointer={.op=XR_LIR_CONST,.type=XR_LIR_PTR};
        OK(xr_lir_emit_value(c->module,entry,&null_pointer,&initial[4]));
    }
    OK(xr_lir_set_terminator(c->module,entry,&(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,
        .edge_count=1,.edges={{loop,initial,mixed ? 5u : 4u}}}));
    XrLirValue count=ca_binary(c,loop,XR_LIR_ADD,values[3],ca_constant(c,loop,1));
    XrLirValue compared[]={count,ca_constant(c,loop,4)},condition={0};
    OK(xr_lir_emit_value(c->module,loop,&(XrLirInstruction){.op=XR_LIR_ICMP,.type=XR_LIR_I1,
        .predicate=XR_LIR_LT,.operands=compared,.operand_count=2},&condition));
    XrLirValue fresh=ca_value(c,loop,XR_LIR_ARRAY_RETAIN,XR_LIR_ARRAY,&values[0],1);
    ca_effect(c,loop,XR_LIR_ARRAY_DROP,values[0]);
    XrLirValue back[]={fresh,values[2],values[1],count,values[4]};
    XrLirValue done_arguments[]={fresh,values[1],values[2],values[4]};
    OK(xr_lir_set_terminator(c->module,loop,&(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
        .operands=&condition,.operand_count=1,.edge_count=2,
        .edges={{loop,back,mixed ? 5u : 4u},{done,done_arguments,mixed ? 4u : 3u}}}));
    XrLirValue total=ca_binary(c,done,XR_LIR_MUL,result[1],ca_constant(c,done,100));
    total=ca_binary(c,done,XR_LIR_ADD,total,result[2]);
    total=ca_binary(c,done,XR_LIR_ADD,total,ca_intrinsic(c,done,XR_LIR_ARRAY_OP_LEN,XR_LIR_I64,result,1));
    if (mode==2) total=ca_binary(c,done,XR_LIR_ADD,total,ca_value(c,done,XR_LIR_RECORD_FIELD,XR_LIR_I64,&result[3],1));
    ca_effect(c,done,XR_LIR_ARRAY_DROP,result[0]);
    if (bound) ca_effect(c,done,XR_LIR_ARRAY_CELL_DROP,cell);
    ca_return(c,done,total);
}

static void ca_unpublished_scalar_ref(XrLirModule **output, XrLirFunction *root) {
    CArrayFixture c={0};
    OK(xr_lir_module_create(NULL,&c.module));
    XrLirStateModule owner={0};
    XrLirStateSlot slot={.payload=XR_LIR_I64,.mutable=true,.size=8,.alignment=8};
    XrLirStateLayout layout={.modules=&owner,.module_count=1,.slots=&slot,.slot_count=1,
        .payload_size=8,.payload_alignment=8};
    OK(xr_lir_set_state_layout(c.module,&layout));
    XrLirType type=XR_LIR_I64_REF;
    XrLirFunction assign={0}; XrLirBlock body={0}; XrLirValue formal={0};
    OK(xr_lir_declare_function(c.module,&(XrLirFunctionSpec){.name="assign",.name_length=6,
        .parameters=&type,.parameter_count=1,.result=XR_LIR_I64},&assign));
    OK(xr_lir_define_function(c.module,assign));
    OK(xr_lir_function_parameter(c.module,assign,0,&formal));
    OK(xr_lir_add_block(c.module,assign,NULL,0,&body)); OK(xr_lir_set_entry(c.module,assign,body));
    XrLirValue replacement=ca_constant(&c,body,42), fields[]={formal,replacement};
    OK(xr_lir_emit_effect(c.module,body,&(XrLirInstruction){.op=XR_LIR_CELL_WRITE,.type=XR_LIR_UNIT,
        .operands=fields,.operand_count=2,.source={"array-c.xr",10,41,7,41,15}}));
    ca_return(&c,body,replacement);

    type=XR_LIR_STATE;
    OK(xr_lir_declare_function(c.module,&(XrLirFunctionSpec){.name="root",.name_length=4,
        .parameters=&type,.parameter_count=1,.result=XR_LIR_I64},root));
    OK(xr_lir_set_state_entry(c.module,*root)); OK(xr_lir_define_function(c.module,*root));
    XrLirBlock entry={0}; XrLirValue state={0}, result={0};
    OK(xr_lir_function_parameter(c.module,*root,0,&state));
    OK(xr_lir_add_block(c.module,*root,NULL,0,&entry)); OK(xr_lir_set_entry(c.module,*root,entry));
    ca_effect(&c,entry,XR_LIR_MODULE_BEGIN,state);
    XrLirValue initial[]={state,ca_constant(&c,entry,5)};
    (void)ca_value(&c,entry,XR_LIR_STATE_CONSTRUCT,XR_LIR_STATE_REF,initial,2);
    XrLirValue reference=ca_value(&c,entry,XR_LIR_STATE_REFERENCE,XR_LIR_STATE_REF,&state,1);
    OK(xr_lir_emit_value(c.module,entry,&(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_I64,
        .callee=assign,.operands=&reference,.operand_count=1},&result));
    ca_return(&c,entry,result); OK(xr_lir_module_finish(c.module,NULL));
    *output=c.module;
}
static inline void array_c_fixture(const char *name, XrLirModule **output, XrLirFunction *root) {
    if (!strcmp(name,"state-uninitialized-ref-write")) {
        ca_unpublished_scalar_ref(output,root);
        return;
    }
    bool string = strstr(name, "string") != NULL, state = !strncmp(name, "state-", 6);
    bool layout_only = !strcmp(name, "state-layout"), returned = !strncmp(name, "return-", 7);
    CArrayFixture c = {.element=string ? XR_LIR_STRING : XR_LIR_I64};
    if (strstr(name, "u8")) c.element = XR_LIR_U8;
    if (strstr(name, "u64")) c.element = XR_LIR_U64;
    OK(lir_array_module(&c.module));
    if (state) ca_module(&c);
    XrLirType state_type = XR_LIR_STATE;
    XrLirFunctionSpec spec = {.name="array_root", .name_length=10, .result=returned ? XR_LIR_ARRAY : XR_LIR_I64,
        .parameters=state ? &state_type : NULL, .parameter_count=state ? 1u : 0u};
    OK(xr_lir_declare_function(c.module, &spec, root));
    if (state) OK(xr_lir_set_state_entry(c.module, *root));
    if (returned) {
        XrLirArrayShape shape = {c.element};
        OK(xr_lir_set_array_result(c.module, *root, &shape));
    }
    OK(xr_lir_define_function(c.module, *root));
    XrLirBlock entry = {0};
    OK(xr_lir_add_block(c.module, *root, NULL, 0, &entry));
    OK(xr_lir_set_entry(c.module, *root, entry));
    if (!strncmp(name,"scalar-edge-",12)) {
        ca_scalar_edges(&c,*root,entry,!strcmp(name,"scalar-edge-pod") ? 2u : strstr(name,"-mixed") ? 1u : 0u,
            strstr(name,"-bound")!=NULL);
        OK(xr_lir_module_finish(c.module,NULL)); *output=c.module; return;
    }
    if (c.element == XR_LIR_U8 || c.element == XR_LIR_U64) {
        ca_unsigned(&c, entry, name, *root);
        OK(xr_lir_module_finish(c.module, NULL)); *output = c.module; return;
    }
    if (!strncmp(name, "repeat-", 7)) {
        ca_repeat(&c, entry, name);
        OK(xr_lir_module_finish(c.module, NULL)); *output = c.module; return;
    }
    if (layout_only) {
        ca_return(&c, entry, ca_constant(&c, entry, 9));
        OK(xr_lir_module_finish(c.module, NULL)); *output = c.module; return;
    }
    if (!strncmp(name,"array-spills",12)) {
        XrLirValue arrays[300];
        XrLirValue shared=string?ca_text(&c,entry,"value",5):(XrLirValue){0};
        for(uint32_t p=0;p<300;++p) {
            XrLirValue seed=string?shared:ca_constant(&c,entry,p);
            arrays[p]=ca_intrinsic(&c,entry,XR_LIR_ARRAY_OP_NEW,XR_LIR_ARRAY,&seed,1);
        }
        if(string)ca_effect(&c,entry,XR_LIR_STRING_DROP,shared);
        XrLirValue index=ca_constant(&c,entry,0),total=ca_constant(&c,entry,0);
        for(uint32_t p=0;p<300;++p) {
            XrLirValue args[]={arrays[p],index};
            XrLirValue value=ca_number(&c,entry,ca_intrinsic(&c,entry,XR_LIR_ARRAY_OP_GET,c.element,args,2));
            total=ca_binary(&c,entry,XR_LIR_ADD,total,value);
            ca_effect(&c,entry,XR_LIR_ARRAY_DROP,arrays[p]);
        }
        ca_return(&c,entry,total);
        OK(xr_lir_module_finish(c.module,NULL));*output=c.module;return;
    }
    XrLirValue state_value = {0}, reference = {0};
    if (state) {
        OK(xr_lir_function_parameter(c.module, *root, 0, &state_value));
        ca_effect(&c, entry, XR_LIR_MODULE_BEGIN, state_value);
        reference = ca_value(&c, entry, XR_LIR_STATE_REFERENCE, XR_LIR_STATE_REF, &state_value, 1);
        if (!strcmp(name, "state-uninitialized-read")) {
            XrLirValue unread = {0};
            XrLirInstruction op = {.op=XR_LIR_STATE_READ, .type=XR_LIR_ARRAY,
                .operands=&reference, .operand_count=1, .source={"array-c.xr", 10, 37, 9, 37, 15}};
            OK(xr_lir_emit_value(c.module, entry, &op, &unread));
            ca_effect(&c, entry, XR_LIR_ARRAY_DROP, unread);
        }
    }
    XrLirFunction helper = ca_helper(&c, !strcmp(name, "large") ? 300u : 2u);
    XrLirValue seed = string ? ca_text(&c, entry, "ab\0cd", 5) : ca_constant(&c, entry, 11);
    XrLirValue array = {0};
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_ARRAY, .callee=helper,
        .operands=&seed, .operand_count=1, .source=ca_source()};
    OK(xr_lir_emit_value(c.module, entry, &call, &array));
    if (string) ca_effect(&c, entry, XR_LIR_STRING_DROP, seed);
    XrLirFunction copy=ca_array_copy(&c);XrLirValue copied={0};
    call=(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_ARRAY,.callee=copy,
        .operands=&array,.operand_count=1,.source=ca_source()};
    OK(xr_lir_emit_value(c.module,entry,&call,&copied));ca_effect(&c,entry,XR_LIR_ARRAY_DROP,array);array=copied;
    if(!strncmp(name,"phi-",4)) {
        XrLirBlock join={0};XrLirType type=XR_LIR_ARRAY;XrLirValue selected={0},condition={0};
        OK(xr_lir_add_block(c.module,*root,&type,1,&join));
        OK(xr_lir_block_parameter(c.module,join,0,&selected));
        XrLirArrayShape shape={c.element};OK(xr_lir_set_array_shape(c.module,selected,&shape));
        XrLirInstruction op={.op=XR_LIR_CONST,.type=XR_LIR_I1,.bits=1};
        OK(xr_lir_emit_value(c.module,entry,&op,&condition));
        /* One path passes the call result, the other a fresh copy of it.
         * The join's owner has two producers, so both paths move it. */
        XrLirBlock left={0},right={0};XrLirValue through={0},copied_in={0};
        OK(xr_lir_add_block(c.module,*root,&type,1,&left));OK(xr_lir_add_block(c.module,*root,&type,1,&right));
        OK(xr_lir_block_parameter(c.module,left,0,&through));OK(xr_lir_block_parameter(c.module,right,0,&copied_in));
        OK(xr_lir_set_array_shape(c.module,through,&shape));OK(xr_lir_set_array_shape(c.module,copied_in,&shape));
        op=(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
            .edge_count=2,.edges={{left,&array,1},{right,&array,1}}};
        OK(xr_lir_set_terminator(c.module,entry,&op));
        XrLirValue fresh=ca_value(&c,right,XR_LIR_ARRAY_RETAIN,XR_LIR_ARRAY,&copied_in,1);
        ca_effect(&c,right,XR_LIR_ARRAY_DROP,copied_in);
        op=(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.edges={{join,&through,1}}};
        OK(xr_lir_set_terminator(c.module,left,&op));
        op=(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.edges={{join,&fresh,1}}};
        OK(xr_lir_set_terminator(c.module,right,&op));entry=join;array=selected;
    }
    if (returned) {
        ca_return(&c, entry, array);
        OK(xr_lir_module_finish(c.module, NULL)); *output = c.module; return;
    }
    if (state) {
        XrLirValue values[] = {state_value, array};
        if (!strcmp(name, "state-uninitialized-write")) {
            XrLirValue write[] = {reference, array};
            XrLirInstruction op = {.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT,
                .operands=write, .operand_count=2, .source={"array-c.xr", 10, 41, 7, 41, 14}};
            OK(xr_lir_emit_effect(c.module, entry, &op));
        }
        XrLirInstruction op = {.op=XR_LIR_STATE_CONSTRUCT, .type=XR_LIR_STATE_REF,
            .operands=values, .operand_count=2, .source=ca_source()};
        XrLirValue initializer = {0};
        OK(xr_lir_emit_value(c.module, entry, &op, &initializer));
        ca_effect(&c, entry, XR_LIR_STATE_PUBLISH, initializer);
        ca_effect(&c, entry, XR_LIR_MODULE_READY, state_value);
    }
    XrLirValue empty = ca_intrinsic(&c, entry, XR_LIR_ARRAY_OP_NEW, XR_LIR_ARRAY, NULL, 0);
    ca_effect(&c, entry, XR_LIR_ARRAY_DROP, empty);
    XrLirValue saved = ca_value(&c, entry, XR_LIR_ARRAY_RETAIN, XR_LIR_ARRAY, &array, 1);
    XrLirValue cell = ca_value(&c, entry, XR_LIR_CELL_NEW, XR_LIR_ARRAY_CELL, &array, 1);
    ca_effect(&c, entry, XR_LIR_ARRAY_DROP, array);
    XrLirValue tail = string ? ca_text(&c, entry, "tail", 4) : ca_constant(&c, entry, 33);
    XrLirValue args[3] = {cell, tail};
    (void)ca_intrinsic(&c, entry, XR_LIR_ARRAY_OP_PUSH, XR_LIR_UNIT, args, 2);
    if (string) ca_effect(&c, entry, XR_LIR_STRING_DROP, tail);
    XrLirValue snapshot = ca_value(&c, entry, XR_LIR_CELL_READ, XR_LIR_ARRAY, &cell, 1);
    XrLirValue index = ca_constant(&c, entry, 0);
    XrLirValue replacement = string ? ca_text(&c, entry, "changed!", 8) : ca_constant(&c, entry, 99);
    args[0] = cell; args[1] = index; args[2] = replacement;
    (void)ca_intrinsic(&c, entry, XR_LIR_ARRAY_OP_SET, XR_LIR_UNIT, args, 3);
    if (string) ca_effect(&c, entry, XR_LIR_STRING_DROP, replacement);
    XrLirValue current = ca_value(&c, entry, XR_LIR_CELL_READ, XR_LIR_ARRAY, &cell, 1);
    if (state) {
        args[0] = reference; args[1] = current;
        XrLirInstruction op = {.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT, .operands=args,
            .operand_count=2, .source=ca_source()};
        OK(xr_lir_emit_effect(c.module, entry, &op));
        ca_effect(&c, entry, XR_LIR_ARRAY_DROP, current);
        current = ca_value(&c, entry, XR_LIR_STATE_READ, XR_LIR_ARRAY, &reference, 1);
    }
    args[0] = saved; args[1] = index;
    XrLirValue first = ca_number(&c, entry, ca_intrinsic(&c, entry, XR_LIR_ARRAY_OP_GET, c.element, args, 2));
    args[0] = current;
    XrLirValue second = ca_number(&c, entry, ca_intrinsic(&c, entry, XR_LIR_ARRAY_OP_GET, c.element, args, 2));
    XrLirValue length = ca_intrinsic(&c, entry, XR_LIR_ARRAY_OP_LEN, XR_LIR_I64, &current, 1);
    XrLirValue scaled = ca_binary(&c, entry, XR_LIR_MUL, first, ca_constant(&c, entry, 100));
    XrLirValue checksum = ca_binary(&c, entry, XR_LIR_ADD, ca_binary(&c, entry, XR_LIR_ADD, scaled, second), length);
    ca_effect(&c, entry, XR_LIR_ARRAY_DROP, saved);
    ca_effect(&c, entry, XR_LIR_ARRAY_DROP, snapshot);
    ca_effect(&c, entry, XR_LIR_ARRAY_DROP, current);
    ca_effect(&c, entry, XR_LIR_ARRAY_CELL_DROP, cell);
    ca_return(&c, entry, checksum);
    OK(xr_lir_module_finish(c.module, NULL));
    *output = c.module;
}
#endif // LIR_ARRAY_C_FIXTURE_H
