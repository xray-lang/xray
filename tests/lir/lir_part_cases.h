/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_part_cases.h - Reading a field or an element where it lies
 */
#include "lir/xlir_part.h"

typedef struct {
    XrLirModule *module;
    XrLirType cells, row, page;
    XrLirFunction noise, run;
    XrLirBlock entry;
    XrLirValue value; // the page, an owner of the entry block
} PartFixture;

static XrLirValue part_value(PartFixture *p, XrLirOp op, XrLirType type, uint64_t bits, XrLirValue from) {
    XrLirValue result = {0};
    OK(xr_lir_emit_value(p->module, p->entry, &(XrLirInstruction){.op=op, .type=type, .bits=bits, .operands=&from,
        .operand_count=1}, &result));
    return result;
}
static void part_effect(PartFixture *p, XrLirOp op, XrLirValue from) {
    OK(xr_lir_emit_effect(p->module, p->entry, &(XrLirInstruction){.op=op, .type=XR_LIR_UNIT, .operands=&from,
        .operand_count=from.id ? 1u : 0u, .callee=op == XR_LIR_CALL ? p->noise : (XrLirFunction){0}}));
}
static XrLirValue part_cell(PartFixture *p, XrLirValue cells) {
    const XrLirValue operands[] = {cells, test_constant(p->module, p->entry, XR_LIR_I64, 2)};
    XrLirValue result = {0};
    OK(xr_lir_emit_value(p->module, p->entry, &(XrLirInstruction){.op=XR_LIR_FIXED_ARRAY_GET, .type=XR_LIR_I64,
        .operands=operands, .operand_count=2}, &result));
    return result;
}
static XrLirValue part_page(PartFixture *p, XrLirValue row) {
    const XrLirValue operands[] = {test_constant(p->module, p->entry, XR_LIR_I64, 7), row};
    XrLirValue result = {0};
    OK(xr_lir_emit_value(p->module, p->entry, &(XrLirInstruction){.op=XR_LIR_RECORD_NEW, .type=p->page,
        .operands=operands, .operand_count=2}, &result));
    return result;
}
/* struct Row { id: i64, cells: [i64; 4], text: string } inside struct Page. */
static void part_fixture(PartFixture *p) {
    *p = (PartFixture){0};
    OK(xr_lir_module_create(NULL, &p->module));
    XrLirModule *m = p->module;
    OK(xr_lir_fixed_array_type(m, XR_LIR_I64, 4, &p->cells));
    const XrLirRecordField row[] = {{"id", 2, XR_LIR_I64, 0, 0}, {"cells", 5, p->cells, 0, 0},
        {"text", 4, XR_LIR_STRING, 0, 0}};
    const XrLirRecordIdentity rows = {.module="fixture", .module_length=7, .name="Row", .name_length=3};
    OK(xr_lir_record_type(m, &rows, row, 3, &p->row));
    const XrLirRecordField page[] = {{"id", 2, XR_LIR_I64, 0, 0}, {"row", 3, p->row, 0, 0}};
    const XrLirRecordIdentity pages = {.module="fixture", .module_length=7, .name="Page", .name_length=4};
    OK(xr_lir_record_type(m, &pages, page, 2, &p->page));
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="noise", .name_length=5, .result=XR_LIR_UNIT}, &p->noise));
    OK(xr_lir_define_function(m, p->noise));
    XrLirBlock body = test_block(m, p->noise, NULL, 0);
    OK(xr_lir_set_entry(m, p->noise, body));
    test_return(m, body, (XrLirValue){0});
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="run", .name_length=3, .result=XR_LIR_I64}, &p->run));
    OK(xr_lir_define_function(m, p->run));
    p->entry = test_block(m, p->run, NULL, 0);
    OK(xr_lir_set_entry(m, p->run, p->entry));
    XrLirLiteral literal = {0};
    OK(xr_lir_add_literal(m, "text", 4, &literal));
    XrLirValue text = {0}, made = {0}, id = test_constant(m, p->entry, XR_LIR_I64, 7);
    OK(xr_lir_emit_value(m, p->entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
        .bits=literal.id}, &text));
    const XrLirValue items[] = {id, id, id, id};
    OK(xr_lir_emit_value(m, p->entry, &(XrLirInstruction){.op=XR_LIR_FIXED_ARRAY_NEW, .type=p->cells,
        .operands=items, .operand_count=4}, &made));
    const XrLirValue columns[] = {id, made, text};
    OK(xr_lir_emit_value(m, p->entry, &(XrLirInstruction){.op=XR_LIR_RECORD_NEW, .type=p->row, .operands=columns,
        .operand_count=3}, &made));
    part_effect(p, XR_LIR_STRING_DROP, text);
    p->value = part_page(p, made);
    part_effect(p, XR_LIR_VALUE_DROP, made);
}
static void part_verification(void) {
    enum { VALID, NESTED, OWNER_GONE, KEPT, CALL_BETWEEN, ON_EDGE, NO_FIELD, OTHER_TYPE, SCALAR, MODES };
    static const char *const expected[MODES] = {
        [OWNER_GONE]="borrowed", [KEPT]="a part is used as a value of its own",
        [CALL_BETWEEN]="a part is read after its value could change", [ON_EDGE]="borrowed"};
    for (unsigned mode = 0; mode < MODES; ++mode) {
        PartFixture p;
        part_fixture(&p);
        XrLirModule *m = p.module;
        XrLirValue result = test_constant(m, p.entry, XR_LIR_I64, 0), row = {0};
        const XrLirInstruction look = {.op=XR_LIR_PART, .type=mode == OTHER_TYPE ? p.cells : mode == SCALAR ? XR_LIR_I64 : p.row,
            .bits=mode == NO_FIELD ? 3u : mode == SCALAR ? 1u : 2u, .operands=&p.value, .operand_count=1};
        const XrLirStatus emitted = xr_lir_emit_value(m, p.entry, &look, &row);
        if (mode == NO_FIELD || mode == OTHER_TYPE || mode == SCALAR) {
            if (emitted == XR_LIR_OK) {
                part_effect(&p, XR_LIR_VALUE_DROP, p.value);
                test_return(m, p.entry, result);
                CHECK(xr_lir_module_finish(m, NULL) != XR_LIR_OK);
            }
            xr_lir_module_destroy(m);
            continue;
        }
        OK(emitted);
        if (mode == OWNER_GONE) part_effect(&p, XR_LIR_VALUE_DROP, p.value);
        if (mode == CALL_BETWEEN) part_effect(&p, XR_LIR_CALL, (XrLirValue){0});
        if (mode == KEPT) part_effect(&p, XR_LIR_VALUE_DROP, part_page(&p, row));
        if (mode == NESTED) result = part_cell(&p, part_value(&p, XR_LIR_PART, p.cells, 2, row));
        if (mode == VALID || mode == OWNER_GONE || mode == CALL_BETWEEN)
            result = part_value(&p, XR_LIR_RECORD_FIELD, XR_LIR_I64, 0, row);
        if (mode != OWNER_GONE) part_effect(&p, XR_LIR_VALUE_DROP, p.value);
        if (mode == ON_EDGE) {
            XrLirBlock next = test_block(m, p.run, &p.row, 1);
            test_branch(m, p.entry, next, &row, 1);
            XrLirValue landed = {0};
            OK(xr_lir_block_parameter(m, next, 0, &landed));
            p.entry = next;
            part_effect(&p, XR_LIR_VALUE_DROP, landed);
            result = test_constant(m, next, XR_LIR_I64, 0);
        }
        test_return(m, p.entry, result);
        XrLirDiagnostic diagnostic = {0};
        const XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (mode == VALID || mode == NESTED) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[mode]));
        xr_lir_module_destroy(m);
    }
}
/* What only looks at a value reads it where it lies. The copy goes, the
 * release of the copy goes, and the release of the whole follows the last
 * look. A copy with a use of its own, or one that a call separates from the
 * looks at it, stays a copy. */
static void part_rewriting(void) {
    enum { PATH, WHOLE_ENDS_FIRST, SECOND_REFERENCE, CALL_BETWEEN, USED_WHOLE, MODES };
    static const struct { uint32_t parts, copies, drops; } expected[MODES] = {
        [PATH]={2, 0, 2}, [WHOLE_ENDS_FIRST]={1, 0, 2}, [SECOND_REFERENCE]={1, 0, 2}, [CALL_BETWEEN]={0, 1, 3},
        [USED_WHOLE]={0, 1, 4}};
    for (unsigned mode = 0; mode < MODES; ++mode) {
        PartFixture p;
        part_fixture(&p);
        XrLirModule *m = p.module, *output = NULL;
        XrLirValue whole = mode == SECOND_REFERENCE ? part_value(&p, XR_LIR_VALUE_RETAIN, p.page, 0, p.value) : p.value;
        const XrLirValue row = part_value(&p, XR_LIR_RECORD_FIELD, p.row, 1, whole);
        XrLirValue result = {0};
        if (mode == PATH) result = part_cell(&p, part_value(&p, XR_LIR_RECORD_FIELD, p.cells, 1, row));
        if (mode == WHOLE_ENDS_FIRST) part_effect(&p, XR_LIR_VALUE_DROP, p.value);
        if (mode == CALL_BETWEEN) part_effect(&p, XR_LIR_CALL, (XrLirValue){0});
        if (mode == USED_WHOLE) part_effect(&p, XR_LIR_VALUE_DROP, part_page(&p, row));
        if (mode != PATH) result = part_value(&p, XR_LIR_RECORD_FIELD, XR_LIR_I64, 0, row);
        part_effect(&p, XR_LIR_VALUE_DROP, row);
        if (mode == SECOND_REFERENCE) part_effect(&p, XR_LIR_VALUE_DROP, whole);
        if (mode != WHOLE_ENDS_FIRST) part_effect(&p, XR_LIR_VALUE_DROP, p.value);
        test_return(m, p.entry, result);
        OK(xr_lir_module_finish(m, NULL));
        OK(xr_lir_part_reads(m, &output));
        const uint32_t copies = op_count(output, 1, XR_LIR_RECORD_FIELD) - (mode != PATH);
        CHECK(op_count(output, 1, XR_LIR_PART) == expected[mode].parts && copies == expected[mode].copies &&
            op_count(output, 1, XR_LIR_VALUE_DROP) == expected[mode].drops);
        xr_lir_module_destroy(output);
        xr_lir_module_destroy(m);
    }
}
/* struct Box { id: i64, choice: Choice } around the String of a variant. */
static XrLirValue part_box(PartFixture *p, XrLirType *choice, XrLirFunction *take) {
    XrLirModule *m = p->module;
    const XrLirRecordField payload[] = {{.type=XR_LIR_STRING}, {.type=XR_LIR_I64}, {.type=XR_LIR_I64}, {.type=XR_LIR_I64}};
    const XrLirSumVariant variants[] = {{.field_count=1}, {.field_begin=1, .field_count=3}};
    OK(xr_lir_sum_type(m, payload, 4, variants, 2, choice));
    const XrLirRecordField columns[] = {{"id", 2, XR_LIR_I64, 0, 0}, {"choice", 6, *choice, 0, 0}};
    const XrLirRecordIdentity boxes = {.module="fixture", .module_length=7, .name="Box", .name_length=3};
    XrLirType box = 0;
    OK(xr_lir_record_type(m, &boxes, columns, 2, &box));
    const XrLirType text_type = XR_LIR_STRING;
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="take", .name_length=4, .result=XR_LIR_UNIT,
        .parameters=&text_type, .parameter_count=1}, take));
    OK(xr_lir_define_function(m, *take));
    const XrLirBlock body = test_block(m, *take, NULL, 0);
    OK(xr_lir_set_entry(m, *take, body));
    test_return(m, body, (XrLirValue){0});
    XrLirLiteral literal = {0};
    OK(xr_lir_add_literal(m, "deep", 4, &literal));
    XrLirValue operands[2] = {{0}}, result = {0};
    OK(xr_lir_emit_value(m, p->entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
        .bits=literal.id}, &operands[0]));
    OK(xr_lir_emit_value(m, p->entry, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=*choice, .operands=operands,
        .operand_count=1}, &operands[1]));
    operands[0] = test_constant(m, p->entry, XR_LIR_I64, 1);
    OK(xr_lir_emit_value(m, p->entry, &(XrLirInstruction){.op=XR_LIR_RECORD_NEW, .type=box, .operands=operands,
        .operand_count=2}, &result));
    part_effect(p, XR_LIR_VALUE_DROP, operands[1]);
    part_effect(p, XR_LIR_VALUE_DROP, p->value);
    return result;
}
/* The String of a variant is lent by the sum around it. The whole stays until
 * the String has an owner of its own, and a call never gets the String of a
 * part, because it could change the value that the part lies in. */
static void part_lending(void) {
    enum { PART_READ, PART_CALLED, KEPT_LATER, CALLED, MODES };
    for (unsigned mode = 0; mode < MODES; ++mode) {
        PartFixture p;
        part_fixture(&p);
        XrLirType choice = 0;
        XrLirFunction take = {0};
        const XrLirValue box = part_box(&p, &choice, &take);
        XrLirModule *m = p.module, *output = NULL;
        const bool part = mode == PART_READ || mode == PART_CALLED;
        const XrLirValue made = part ? part_value(&p, XR_LIR_PART, choice, 2, box) :
            part_value(&p, XR_LIR_RECORD_FIELD, choice, 1, box);
        if (mode == KEPT_LATER) part_effect(&p, XR_LIR_VALUE_DROP, box);
        const XrLirValue text = part_value(&p, XR_LIR_SUM_GET, XR_LIR_STRING, 0, made);
        XrLirValue result = test_constant(m, p.entry, XR_LIR_I64, 0), kept = {0};
        if (mode == PART_READ) result = part_value(&p, XR_LIR_STRING_LEN, XR_LIR_I64, 0, text);
        else if (mode == KEPT_LATER) kept = part_value(&p, XR_LIR_STRING_RETAIN, XR_LIR_STRING, 0, text);
        else OK(xr_lir_emit_effect(m, p.entry, &(XrLirInstruction){.op=XR_LIR_CALL, .type=XR_LIR_UNIT,
            .operands=&text, .operand_count=1, .callee=take}));
        if (!part) part_effect(&p, XR_LIR_VALUE_DROP, made);
        if (mode != KEPT_LATER) part_effect(&p, XR_LIR_VALUE_DROP, box);
        else part_effect(&p, XR_LIR_STRING_DROP, kept);
        test_return(m, p.entry, result);
        XrLirDiagnostic diagnostic = {0};
        const XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (mode == PART_CALLED) {
            CHECK(status == XR_LIR_VERIFY_ERROR &&
                !strcmp(diagnostic.message, "a part is read by what could change its value"));
        } else OK(status);
        if (!part) {
            OK(xr_lir_part_reads(m, &output));
            CHECK(op_count(output, 1, XR_LIR_PART) == (mode == KEPT_LATER ? 1u : 0u) &&
                op_count(output, 1, XR_LIR_RECORD_FIELD) == (mode == CALLED ? 1u : 0u));
            xr_lir_module_destroy(output);
        }
        xr_lir_module_destroy(m);
    }
}
static void part_cases(void) {
    part_verification();
    part_rewriting();
    part_lending();
    puts("fields and elements read in place passed");
}
