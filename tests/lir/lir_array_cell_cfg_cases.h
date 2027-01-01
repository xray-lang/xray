/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_array_cell_cfg_cases.h - Physical Array Cell instances survive selected CFG edges
 */
#include "lir/xlir_internal.h"
#include "lir_module_fixture.h"

/* Each edge of a call retires a Cell of its caller, whatever it holds. A
 * retired Cell is empty: retiring it again does nothing, and reading it is an
 * error. */
static void array_cell_invoke_landing(void) {
    enum { BYTES, INTEGERS, RETIRE_AGAIN, READ_RETIRED, MODES };
    for (unsigned mode = BYTES; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(lir_array_module(&m));
        XrLirType error = XR_LIR_TYPE_INVALID;
        const XrLirRecordIdentity identity = {.module = "fixture", .module_length = 7,
            .name = "Failure", .name_length = 7};
        const XrLirSumVariant variant = {.name = "Missing", .name_length = 7};
        OK(xr_lir_error_sum_type(m, &identity, NULL, 0, &variant, 1, &error));
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name = "leaf", .name_length = 4,
            .result = XR_LIR_UNIT, .error = error}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = {0};
        OK(xr_lir_add_block(m, leaf, NULL, 0, &body));
        OK(xr_lir_set_entry(m, leaf, body));
        XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT};
        OK(xr_lir_set_terminator(m, body, &ret));

        XrLirFunction caller = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name = "caller", .name_length = 6,
            .result = XR_LIR_UNIT}, &caller));
        OK(xr_lir_define_function(m, caller));
        XrLirBlock call = {0}, success = {0}, failed = {0}, panic = {0};
        OK(xr_lir_add_block(m, caller, NULL, 0, &call));
        OK(xr_lir_add_block(m, caller, NULL, 0, &success));
        OK(xr_lir_add_block(m, caller, &error, 1, &failed));
        OK(xr_lir_add_block(m, caller, &error, 1, &panic));
        OK(xr_lir_set_entry(m, caller, call));
        uint32_t constructor = 0;
        XrLirType element = mode == INTEGERS ? XR_LIR_I64 : XR_LIR_U8;
        OK(xr_lir_array_operation(m, element, XR_LIR_ARRAY_OP_NEW, &constructor));
        XrLirValue array = {0}, cell = {0}, received = {0}, forwarded = {0};
        OK(xr_lir_emit_value(m, call, &(XrLirInstruction){.op = XR_LIR_CALL_INTRINSIC,
            .type = XR_LIR_ARRAY, .intrinsic = constructor}, &array));
        OK(xr_lir_emit_value(m, call, &(XrLirInstruction){.op = XR_LIR_CELL_NEW,
            .type = XR_LIR_ARRAY_CELL, .operands = &array, .operand_count = 1}, &cell));
        OK(xr_lir_emit_effect(m, call, &(XrLirInstruction){.op = XR_LIR_ARRAY_DROP,
            .type = XR_LIR_UNIT, .operands = &array, .operand_count = 1}));
        OK(xr_lir_set_terminator(m, call, &(XrLirInstruction){.op = XR_LIR_INVOKE,
            .type = XR_LIR_UNIT, .callee = leaf, .edges = {{success, NULL, 0}, {failed, NULL, 0}}, .edge_count = 2}));
        XrLirInstruction retire = {.op = XR_LIR_ARRAY_CELL_DROP, .type = XR_LIR_UNIT,
            .operands = &cell, .operand_count = 1};
        OK(xr_lir_emit_effect(m, success, &retire));
        OK(xr_lir_set_terminator(m, success, &ret));
        OK(xr_lir_emit_effect(m, failed, &retire));
        if (mode == RETIRE_AGAIN) OK(xr_lir_emit_effect(m, failed, &retire));
        if (mode == READ_RETIRED) {
            XrLirValue late = {0};
            OK(xr_lir_emit_value(m, failed, &(XrLirInstruction){.op = XR_LIR_CELL_READ,
                .type = XR_LIR_ARRAY, .operands = &cell, .operand_count = 1}, &late));
            OK(xr_lir_emit_effect(m, failed, &(XrLirInstruction){.op = XR_LIR_ARRAY_DROP,
                .type = XR_LIR_UNIT, .operands = &late, .operand_count = 1}));
        }
        OK(xr_lir_block_parameter(m, failed, 0, &received));
        OK(xr_lir_set_terminator(m, failed, &(XrLirInstruction){.op = XR_LIR_BR,
            .type = XR_LIR_UNIT, .edges = {{panic, &received, 1}}, .edge_count = 1}));
        OK(xr_lir_block_parameter(m, panic, 0, &forwarded));
        XrLirLiteral metadata = {0};
        OK(xr_lir_error_literal(m, error, &metadata));
        OK(xr_lir_set_terminator(m, panic, &(XrLirInstruction){.op = XR_LIR_PANIC_ERROR,
            .type = XR_LIR_UNIT, .operands = &forwarded, .operand_count = 1, .bits = metadata.id,
            .source = {"frame.xr", 8, 2, 1, 2, 4}}));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        CHECK(status == (mode == READ_RETIRED ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
        if (mode == READ_RETIRED) CHECK(strstr(diagnostic.message, "use follows release"));
        xr_lir_module_destroy(m);
    }
}

/* A function may take out the Array that its caller lends. The place then takes
 * a new Array and nothing else, and every exit needs one in it. */
static void lent_array_taken(void) {
    enum { GIVEN_BACK, TAKEN_AGAIN, KEPT, READ_WHILE_OUT, KEPT_ON_ONE_WAY, FROM_A_LOCAL, MODES };
    static const char *const refusals[MODES] = {NULL, NULL, "a lent Array has to be back on each exit",
        "use follows release", "a lent Array has to be back on each exit", NULL};
    for (unsigned mode = GIVEN_BACK; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(lir_array_module(&m));
        XrLirFunction function = {0};
        XrLirBlock entry = {0}, left = {0}, right = {0};
        XrLirType parameter = mode == FROM_A_LOCAL ? XR_LIR_ARRAY_CELL : XR_LIR_ARRAY_REF;
        XrLirValue place = {0}, taken = {0}, condition = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name = "takes", .name_length = 5,
            .parameters = &parameter, .parameter_count = 1, .result = XR_LIR_UNIT}, &function));
        OK(xr_lir_function_parameter(m, function, 0, &place));
        OK(xr_lir_set_array_shape(m, place, &(XrLirArrayShape){XR_LIR_I64}));
        OK(xr_lir_define_function(m, function));
        OK(xr_lir_add_block(m, function, NULL, 0, &entry));
        const XrLirType owner = XR_LIR_ARRAY;
        OK(xr_lir_add_block(m, function, &owner, 1, &left));
        OK(xr_lir_add_block(m, function, &owner, 1, &right));
        for (unsigned side = 0; side < 2; ++side) {
            XrLirValue received = {0};
            OK(xr_lir_block_parameter(m, side ? right : left, 0, &received));
            OK(xr_lir_set_array_shape(m, received, &(XrLirArrayShape){XR_LIR_I64}));
        }
        OK(xr_lir_set_entry(m, function, entry));
        if (mode == FROM_A_LOCAL) {
            XrLirValue cell = place;
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op = XR_LIR_ARRAY_BORROW,
                .type = XR_LIR_ARRAY_REF, .operands = &cell, .operand_count = 1}, &place));
        }
        const XrLirInstruction take = {.op = XR_LIR_CELL_TAKE, .type = XR_LIR_ARRAY,
            .operands = &place, .operand_count = 1};
        XrLirStatus status = xr_lir_emit_value(m, entry, &take, &taken);
        CHECK((status == XR_LIR_OK) == (mode != FROM_A_LOCAL));
        if (mode == FROM_A_LOCAL) {
            xr_lir_module_destroy(m);
            continue;
        }
        if (mode == READ_WHILE_OUT) {
            XrLirValue read = {0};
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op = XR_LIR_ARRAY_REF_READ,
                .type = XR_LIR_ARRAY, .operands = &place, .operand_count = 1}, &read));
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op = XR_LIR_ARRAY_DROP,
                .type = XR_LIR_UNIT, .operands = &read, .operand_count = 1}));
        }
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op = XR_LIR_CONST, .type = XR_LIR_I1}, &condition));
        OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT,
            .operands = &condition, .operand_count = 1, .edge_count = 2, .edges = {{left, &taken, 1}, {right, &taken, 1}}}));
        for (unsigned side = 0; side < 2; ++side) {
            XrLirBlock block = side ? right : left;
            XrLirValue given[2] = {place};
            OK(xr_lir_block_parameter(m, block, 0, &given[1]));
            const bool kept = mode == KEPT || (mode == KEPT_ON_ONE_WAY && side);
            for (unsigned round = 0; round < (mode == TAKEN_AGAIN ? 2u : 1u); ++round) {
                if (round) OK(xr_lir_emit_value(m, block, &take, &given[1]));
                if (!kept) OK(xr_lir_emit_effect(m, block, &(XrLirInstruction){.op = XR_LIR_ARRAY_REF_WRITE,
                    .type = XR_LIR_UNIT, .operands = given, .operand_count = 2}));
                OK(xr_lir_emit_effect(m, block, &(XrLirInstruction){.op = XR_LIR_ARRAY_DROP,
                    .type = XR_LIR_UNIT, .operands = &given[1], .operand_count = 1}));
            }
            OK(xr_lir_set_terminator(m, block, &(XrLirInstruction){.op = XR_LIR_RET, .type = XR_LIR_UNIT}));
        }
        XrLirDiagnostic diagnostic = {0};
        status = xr_lir_module_finish(m, &diagnostic);
        CHECK(status == (refusals[mode] ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
        CHECK(!refusals[mode] || strstr(diagnostic.message, refusals[mode]));
        xr_lir_module_destroy(m);
    }
}

static void array_cell_cfg(void) {
    array_cell_invoke_landing();
    lent_array_taken();
    for (unsigned scenario = 0; scenario < 6; ++scenario) {
        XrLirModule *module = NULL;
        OK(lir_array_module(&module));
        XrLirFunction function = {0};
        XrLirFunctionSpec spec = {.name = "cell_cfg", .name_length = 8, .result = XR_LIR_UNIT};
        OK(xr_lir_declare_function(module, &spec, &function));
        OK(xr_lir_define_function(module, function));
        XrLirBlock entry = {0}, body = {0}, left = {0}, right = {0}, join = {0};
        OK(xr_lir_add_block(module, function, NULL, 0, &entry));
        OK(xr_lir_add_block(module, function, NULL, 0, &body));
        OK(xr_lir_add_block(module, function, NULL, 0, &left));
        OK(xr_lir_add_block(module, function, NULL, 0, &right));
        OK(xr_lir_add_block(module, function, NULL, 0, &join));
        OK(xr_lir_set_entry(module, function, entry));
        bool outer = scenario == 1;
        bool loop = scenario == 1 || scenario == 2 || scenario == 4;
        uint32_t constructor = 0;
        OK(xr_lir_array_operation(module, XR_LIR_I64, XR_LIR_ARRAY_OP_NEW, &constructor));
        XrLirValue array = {0}, cell = {0}, condition = {0};
        XrLirInstruction make = {.op = XR_LIR_CALL_INTRINSIC, .type = XR_LIR_ARRAY,
            .intrinsic = constructor};
        XrLirBlock definition = outer ? entry : body;
        OK(xr_lir_emit_value(module, definition, &make, &array));
        make = (XrLirInstruction){.op = XR_LIR_CELL_NEW, .type = XR_LIR_ARRAY_CELL,
            .operands = &array, .operand_count = 1};
        OK(xr_lir_emit_value(module, definition, &make, &cell));
        XrLirInstruction drop = {.op = XR_LIR_ARRAY_DROP, .type = XR_LIR_UNIT,
            .operands = &array, .operand_count = 1};
        OK(xr_lir_emit_effect(module, definition, &drop));
        make = (XrLirInstruction){.op = XR_LIR_CONST, .type = XR_LIR_I1, .bits = 1};
        OK(xr_lir_emit_value(module, body, &make, &condition));
        XrLirInstruction branch = {.op = XR_LIR_BR, .type = XR_LIR_UNIT, .edge_count = 1,
            .edges = {{body, NULL, 0}}};
        OK(xr_lir_set_terminator(module, entry, &branch));
        XrLirInstruction choice = {.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT,
            .operands = &condition, .operand_count = 1, .edge_count = 2,
            .edges = {{left, NULL, 0}, {right, NULL, 0}}};
        OK(xr_lir_set_terminator(module, body, &choice));
        for (unsigned side = 0; side < 2; ++side) {
            XrLirBlock block = side ? right : left;
            XrLirValue read = {0};
            XrLirInstruction use = {.op = XR_LIR_CELL_READ, .type = XR_LIR_ARRAY,
                .operands = &cell, .operand_count = 1};
            OK(xr_lir_emit_value(module, block, &use, &read));
            drop.operands = &read;
            OK(xr_lir_emit_effect(module, block, &drop));
            bool release = side ? scenario != 3 && scenario != 5 : !outer && scenario != 4;
            if (release) {
                XrLirInstruction retire = {.op = XR_LIR_ARRAY_CELL_DROP, .type = XR_LIR_UNIT,
                    .operands = &cell, .operand_count = 1};
                OK(xr_lir_emit_effect(module, block, &retire));
            }
            branch.edges[0].target = !side && loop ? body : join;
            OK(xr_lir_set_terminator(module, block, &branch));
        }
        if (scenario == 5) {
            XrLirValue read = {0};
            make = (XrLirInstruction){.op = XR_LIR_CELL_READ, .type = XR_LIR_ARRAY,
                .operands = &cell, .operand_count = 1};
            OK(xr_lir_emit_value(module, join, &make, &read));
            drop.operands = &read;
            OK(xr_lir_emit_effect(module, join, &drop));
        }
        XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT};
        OK(xr_lir_set_terminator(module, join, &ret));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        CHECK(status == (scenario < 3 ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        if (scenario == 3) CHECK(strstr(diagnostic.message, "release on each normal exit"));
        if (scenario == 4) CHECK(strstr(diagnostic.message, "reconstruction requires an empty lifetime"));
        if (scenario == 5) CHECK(strstr(diagnostic.message, "use follows release"));
        xr_lir_module_destroy(module);
    }
}
