/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_tuple_cases.h - Exact I64 tuples and owner-free records survive owner
 * retirement and raw admission
 */
#include "lir_tuple_fixture.h"

static void tuple_reject_corrupt_access(const XrRbcProgram *program, XrRbcValueOperation operation,
    uint32_t invalid_index) {
    const XrRbcModule *owned = xr_rbc_program_view(program);
    const XrRbcFunction *entry = &owned->functions[0];
    const XrRbcValueCode *code = xr_rbc_module_value_code(owned, 0);
    CHECK(code && owned->borrowed_value_code_count == owned->function_count && owned->borrowed_value_image);
    const XrRbcValueCode **codes = xr_malloc(owned->function_count * sizeof(*codes));
    XrRbcValueAccess *accesses = xr_malloc(code->access_count * sizeof(*accesses));
    CHECK(codes && accesses);
    memcpy(codes, owned->borrowed_value_codes, owned->function_count * sizeof(*codes));
    memcpy(accesses, code->accesses, code->access_count * sizeof(*accesses));
    XrRbcValueCode changed = *code;
    changed.accesses = accesses;
    codes[0] = &changed;
    XrRbcModule raw = *owned;
    raw.code_lease = (XrRbcCodeLease){0};
    raw.borrowed_value_codes = codes;
    bool found = false;
    for (size_t pc = 0; pc < entry->code_count; ++pc) {
        uint32_t word = entry->code[pc], index = word >> 16;
        if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS || index >= code->access_count ||
            accesses[index].operation != operation) continue;
        CHECK(xr_rbc_value_instruction_valid(&raw, entry, pc));
        accesses[index].index = invalid_index;
        CHECK(!xr_rbc_value_instruction_valid(&raw, entry, pc));
        found = true;
        break;
    }
    CHECK(found);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_module_prepare(&raw, 0, NULL, 0, xr_rbc_program_locations(program), &execution) ==
        XR_RBC_INVALID && !execution);
    xr_free(accesses);
    xr_free(codes);
}

static void tuple_receiving_owners(void) {
    XrLirModule *source = tuple_fixture(TUPLE_PROJECT), *copies[3] = {0};
    OK(xr_lir_rebuild(source, &copies[0]));
    OK(xr_lir_inline(source, &copies[1]));
    OK(xr_lir_sccp(source, &copies[2]));
    xr_lir_module_destroy(source);
    for (unsigned n = 0; n < 3; ++n) {
        XrLirModule *module = copies[n];
        XrLirTypeView view;
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        OK(xr_lir_type_view(module, XR_LIR_TYPE_COUNT, &view));
        OK(xr_lir_aggregate_fields(module, XR_LIR_TYPE_COUNT, &fields, &count));
        CHECK(view.kind == XR_LIR_TYPE_TUPLE && !view.element && view.count == 2 && count == 2);
        CHECK(fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I64 && !fields[0].name && !fields[1].name);
        XrRbcProgram *program = NULL;
        XrRbcCompileDiagnostic diagnostic = {0};
        CHECK(xr_rbc_compile(module, (XrLirFunction){module, 1}, &program, &diagnostic) == XR_RBC_COMPILE_OK);
        xr_lir_module_destroy(module);
        const XrRbcModule *owned = xr_rbc_program_view(program);
        const XrtValueImage *image = xr_rbc_module_value_image(owned);
        const XrRbcValueCode *code = xr_rbc_module_value_code(owned, 0);
        CHECK(image && code && !owned->aggregate_type_count);
        bool projected = false;
        for (size_t a = 0; a < code->access_count; ++a) if (code->accesses[a].operation == XR_RBC_VALUE_RECORD_NEW) {
            uint32_t value = code->accesses[a].result;
            const XrtValueImageType *type = &image->types[code->homes->values[value].type - 1];
            CHECK(type->kind == XRT_VALUE_TUPLE && type->size == 16 && type->alignment == 8 &&
                type->field_count == 2 && !type->owned_count && image->slots[type->first_field + 1].offset == 8);
            projected = true;
        }
        CHECK(projected);
        tuple_reject_corrupt_access(program, XR_RBC_VALUE_RECORD_FIELD, 2);
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
        XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
        xr_rbc_execution_free(&execution);
        xr_rbc_program_destroy(program);
        uint64_t bits = 0;
        CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == 42);
        xr_rbc_outcome_free(&outcome);
    }
    puts("I64 Tuple receiving owners, physical layouts and sealed field projection passed");
}

static void tuple_root_result(void) {
    for (uint32_t nullable = 0; nullable < 2; ++nullable) {
        XrLirModule *module = tuple_fixture(nullable ? TUPLE_RETURN_NULLABLE : TUPLE_RETURN);
        XrLirFunction root = {module, 1};
        XrRbcProgram *program = NULL;
        XrRbcCompileDiagnostic diagnostic = {0};
        CHECK(xr_rbc_compile(module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
        xr_lir_module_destroy(module);
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
        XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
        xr_rbc_execution_free(&execution);
        xr_rbc_program_destroy(program);
        const XrtValueImage *image = NULL;
        uint32_t type = 0;
        const uint8_t *bytes = NULL;
        CHECK(xr_rbc_outcome_inline(outcome, &image, &type, &bytes) && image && type && bytes);
        const XrtValueImageType *row = &image->types[type - 1];
        if (nullable) {
            CHECK(row->kind == XRT_VALUE_NULLABLE && bytes[row->nullable_tag] == 1 && row->nullable_element < type);
            bytes += row->nullable_payload;
            row = &image->types[row->nullable_element - 1];
        }
        CHECK(row->kind == XRT_VALUE_TUPLE && row->size == 2 * sizeof(int64_t) && row->field_count == 2);
        int64_t payload[2];
        for (uint32_t f = 0; f < 2; ++f)
            memcpy(&payload[f], bytes + image->slots[row->first_field + f].offset, sizeof(payload[f]));
        CHECK(payload[0] == -17 && payload[1] == 42);
        uint64_t untouched = 11;
        CHECK(!xr_rbc_outcome_bits(outcome, &untouched) && untouched == 11);
        xr_rbc_outcome_free(&outcome);
    }
}

static void tuple_group_admission(void) {
    CArrayFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirType tuple = 0;
    OK(xr_lir_tuple_i64_type(c.module, 2, &tuple));
    XrLirStateModule owner = {0};
    XrLirStateSlot slots[] = {
        {.payload=XR_LIR_I64, .mutable=true, .size=8, .alignment=8},
        {.payload=XR_LIR_I64, .mutable=true, .offset=8, .size=8, .alignment=8}};
    XrLirStateLayout layout = {.modules=&owner, .module_count=1, .slots=slots,
        .slot_count=2, .payload_size=16, .payload_alignment=8};
    OK(xr_lir_set_state_layout(c.module, &layout));
    XrLirType state_type = XR_LIR_STATE;
    XrLirFunction root = {0};
    XrLirFunctionSpec spec = {.name="group", .name_length=5, .parameters=&state_type,
        .parameter_count=1, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &spec, &root));
    OK(xr_lir_define_function(c.module, root));
    XrLirBlock block = {0};
    OK(xr_lir_add_block(c.module, root, NULL, 0, &block));
    OK(xr_lir_set_entry(c.module, root, block));
    OK(xr_lir_set_state_entry(c.module, root));
    XrLirValue state = {0};
    OK(xr_lir_function_parameter(c.module, root, 0, &state));
    ca_effect(&c, block, XR_LIR_MODULE_BEGIN, state);
    XrLirValue values[] = {ca_constant(&c, block, 42), ca_constant(&c, block, 17)};
    XrLirValue value = ca_value(&c, block, XR_LIR_RECORD_NEW, tuple, values, 2), refs[2] = {{0}};
    for (uint32_t n = 0; n < 2; ++n) {
        XrLirValue args[] = {state, values[n]};
        XrLirInstruction create = {.op=XR_LIR_STATE_CONSTRUCT, .type=XR_LIR_STATE_REF,
            .operands=args, .operand_count=2, .bits=n};
        OK(xr_lir_emit_value(c.module, block, &create, &refs[n]));
    }
    XrLirValue write_args[] = {refs[0], ca_constant(&c, block, 99)};
    XrLirInstruction write = {.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT,
        .operands=write_args, .operand_count=2};
    OK(xr_lir_emit_effect(c.module, block, &write));
    XrLirValue args[] = {state, value};
    XrLirInstruction publish = {.op=XR_LIR_STATE_GROUP_INITIALIZE, .type=XR_LIR_UNIT,
        .operands=args, .operand_count=2};
    OK(xr_lir_emit_effect(c.module, block, &publish));
    ca_effect(&c, block, XR_LIR_MODULE_READY, state);
    ca_return(&c, block, ca_value(&c, block, XR_LIR_STATE_READ, XR_LIR_I64, refs, 1));
    OK(xr_lir_module_finish(c.module, NULL));
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(c.module, root, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(c.module);
    tuple_reject_corrupt_access(program, XR_RBC_VALUE_STATE_GROUP_INITIALIZE, 1);
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    uint64_t bits = 0;
    CHECK(xr_rbc_outcome_bits(outcome, &bits) && bits == 99);
    xr_rbc_outcome_free(&outcome);
    xr_rbc_execution_free(&execution);
    xr_rbc_program_destroy(program);
}

/* An owner-free record carried around a loop and passed to itself on the back
 * edge takes the byte edge. It has no reference to copy or release. Owned
 * code must carry exactly that word; raw code may carry it or the generic
 * word, and never another edge word. */
static XrLirModule *byte_record_fixture(void) {
    CArrayFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirType record = 0;
    XrLirRecordField pair[] = {{"low", 3, XR_LIR_I64, 0, 0}, {"high", 4, XR_LIR_I64, 0, 0}};
    OK(xr_lir_record_type(c.module, &(XrLirRecordIdentity){.module="test", .module_length=4,
        .name="Pair", .name_length=4}, pair, 2, &record));
    XrLirFunction root = {0};
    XrLirFunctionSpec spec = {.name="byte_record", .name_length=11, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &spec, &root));
    OK(xr_lir_define_function(c.module, root));
    XrLirType carried[] = {record, XR_LIR_I64, XR_LIR_I64}, finished[] = {record, XR_LIR_I64};
    XrLirBlock entry = {0}, loop = {0}, done = {0};
    OK(xr_lir_add_block(c.module, root, NULL, 0, &entry));
    OK(xr_lir_add_block(c.module, root, carried, 3, &loop));
    OK(xr_lir_add_block(c.module, root, finished, 2, &done));
    OK(xr_lir_set_entry(c.module, root, entry));
    XrLirValue fields[] = {ca_constant(&c, entry, -17), ca_constant(&c, entry, 42)};
    XrLirValue initial[] = {ca_value(&c, entry, XR_LIR_RECORD_NEW, record, fields, 2),
        ca_constant(&c, entry, 0), ca_constant(&c, entry, 0)};
    XrLirInstruction branch = {.op=XR_LIR_BR, .type=XR_LIR_UNIT, .edge_count=1, .edges={{loop, initial, 3}}};
    OK(xr_lir_set_terminator(c.module, entry, &branch));
    XrLirValue at[3], out[2];
    for (uint32_t p = 0; p < 3; ++p) OK(xr_lir_block_parameter(c.module, loop, p, &at[p]));
    for (uint32_t p = 0; p < 2; ++p) OK(xr_lir_block_parameter(c.module, done, p, &out[p]));
    XrLirValue field = {0};
    XrLirInstruction get = {.op=XR_LIR_RECORD_FIELD, .type=XR_LIR_I64, .operands=&at[0], .operand_count=1, .bits=1};
    OK(xr_lir_emit_value(c.module, loop, &get, &field));
    XrLirValue total = ca_binary(&c, loop, XR_LIR_ADD, at[2], field);
    XrLirValue count = ca_binary(&c, loop, XR_LIR_ADD, at[1], ca_constant(&c, loop, 1));
    XrLirValue operands[] = {count, ca_constant(&c, loop, 5)}, condition = {0};
    XrLirInstruction compare = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_LT,
        .operands=operands, .operand_count=2};
    OK(xr_lir_emit_value(c.module, loop, &compare, &condition));
    XrLirValue back[] = {at[0], count, total}, leave[] = {at[0], total};
    branch = (XrLirInstruction){.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&condition, .operand_count=1,
        .edge_count=2, .edges={{loop, back, 3}, {done, leave, 2}}};
    OK(xr_lir_set_terminator(c.module, loop, &branch));
    get.operands = &out[0];
    get.bits = 0;
    OK(xr_lir_emit_value(c.module, done, &get, &field));
    ca_return(&c, done, ca_binary(&c, done, XR_LIR_ADD, out[1], field));
    OK(xr_lir_module_finish(c.module, NULL));
    return c.module;
}
/* A Tuple of integers has no reference that a retain or a drop could count. */
static void plain_values_are_not_counted(void) {
    for (uint32_t drop = 0; drop < 2; ++drop) {
        CArrayFixture c = {0};
        OK(xr_lir_module_create(NULL, &c.module));
        XrLirType tuple = 0;
        OK(xr_lir_tuple_i64_type(c.module, 2, &tuple));
        XrLirFunction root = {0};
        OK(xr_lir_declare_function(c.module, &(XrLirFunctionSpec){.name="plain", .name_length=5,
            .result=XR_LIR_UNIT}, &root));
        OK(xr_lir_define_function(c.module, root));
        XrLirBlock block = {0};
        OK(xr_lir_add_block(c.module, root, NULL, 0, &block));
        OK(xr_lir_set_entry(c.module, root, block));
        XrLirValue fields[] = {ca_constant(&c, block, 1), ca_constant(&c, block, 2)};
        XrLirValue value = ca_value(&c, block, XR_LIR_RECORD_NEW, tuple, fields, 2), copy = {0};
        XrLirInstruction count = {.op=drop ? XR_LIR_VALUE_DROP : XR_LIR_VALUE_RETAIN,
            .type=drop ? XR_LIR_UNIT : tuple, .operands=&value, .operand_count=1};
        XrLirStatus status = drop ? xr_lir_emit_effect(c.module, block, &count) :
            xr_lir_emit_value(c.module, block, &count, &copy);
        CHECK(status == XR_LIR_VERIFY_ERROR && !copy.id);
        xr_lir_module_destroy(c.module);
    }
}
static size_t byte_record_count(const XrRbcFunction *function, XrRbcOp op) {
    size_t count = 0;
    for (size_t pc = 0; pc < function->code_count; ++pc) count += xr_rbc_word_op(function->code[pc]) == op;
    return count;
}
static uint64_t byte_record_run(const XrRbcProgram *program) {
    XrRbcExecution *execution = NULL;
    CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK && execution);
    XrRbcOutcome *outcome = xr_rbc_execution_run(execution);
    uint64_t bits = 0;
    CHECK(xr_rbc_outcome_bits(outcome, &bits));
    xr_rbc_outcome_free(&outcome);
    xr_rbc_execution_free(&execution);
    return bits;
}
static bool byte_record_valid(const XrRbcModule *module, size_t pc, XrRbcOp op) {
    const XrRbcFunction *root = &module->functions[0];
    uint32_t *words = (uint32_t *)root->code, saved = words[pc];
    words[pc] = (saved & ~255u) | op;
    bool valid = xr_rbc_value_instruction_valid(module, root, pc);
    words[pc] = saved;
    return valid;
}
static void byte_record_words(void) {
    XrLirModule *module = byte_record_fixture();
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    CHECK(xr_rbc_compile(module, (XrLirFunction){module, 1}, &program, &diagnostic) == XR_RBC_COMPILE_OK);
    xr_lir_module_destroy(module);
    const XrRbcModule *owned = xr_rbc_program_view(program);
    const XrRbcFunction *root = &owned->functions[0];
    const XrRbcValueCode *code = xr_rbc_module_value_code(owned, 0);
    CHECK(code && byte_record_count(root, XR_RBC_VALUE_BYTE_EDGE) == 3);
    for (size_t pc = 0; pc < root->code_count; ++pc) {
        uint32_t word = root->code[pc];
        if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS) continue;
        XrRbcValueOperation operation = code->accesses[word >> 16].operation;
        CHECK(operation != XR_RBC_VALUE_EDGE && operation != XR_RBC_VALUE_COPY && operation != XR_RBC_VALUE_DROP);
    }
    /* Five turns read 42 from the carried record; the exit reads its -17. */
    CHECK(byte_record_run(program) == 193);
    XrRbcModule raw = *owned;
    raw.code_lease = (XrRbcCodeLease){0};
    CHECK(raw.borrowed_value_codes && raw.borrowed_value_code_count == 1 && raw.borrowed_value_image);
    for (size_t pc = 0; pc < root->code_count; ++pc) {
        XrRbcOp op = xr_rbc_word_op(root->code[pc]);
        if (op != XR_RBC_VALUE_BYTE_EDGE) continue;
        XrRbcOp other = XR_RBC_OWNER_EDGE;
        CHECK(byte_record_valid(owned, pc, op) && !byte_record_valid(owned, pc, XR_RBC_VALUE_ACCESS) &&
            !byte_record_valid(owned, pc, other));
        CHECK(byte_record_valid(&raw, pc, op) && byte_record_valid(&raw, pc, XR_RBC_VALUE_ACCESS) &&
            !byte_record_valid(&raw, pc, other));
    }
    xr_rbc_program_destroy(program);
}
