/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_class_field_ref_cases.h - Result and field identities of exclusive calls
 */
static void class_field_ref_admission(const char *programs) {
    char *text = read_file(programs, "../../fixtures/lir_cli/array_lower/class_unit_ref_call", "xr");
    XrLirLowered lowered = lower_checked_text(text);
    xr_free(text);
    uint32_t units = 0, integers = 0;
    for (uint32_t f = 0; f < lowered.module->function_count; ++f) {
        const XrLirFunctionData *function = &lowered.module->functions[f];
        for (uint32_t b = 0; b < function->block_count; ++b) {
            const XrLirBlockData *block = &function->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                XrLirInstructionView call = block->instructions[i].view;
                if (call.op != XR_LIR_CLASS_I64_REF_CALL) continue;
                OK(xr_lir_internal_instruction_check(lowered.module, f + 1, &call, NULL));
                if (call.type == XR_LIR_UNIT) {
                    CHECK(!call.result);
                    XrLirFunctionData *target = &lowered.module->functions[call.callee - 1];
                    CHECK(!target->error && !target->cleanup_owner && !target->closure.callable);
                    target->error = XR_LIR_I64;
                    CHECK(xr_lir_internal_instruction_check(lowered.module, f + 1, &call, NULL) == XR_LIR_VERIFY_ERROR);
                    target->error = 0;
                    target->cleanup_owner = f + 1;
                    CHECK(xr_lir_internal_instruction_check(lowered.module, f + 1, &call, NULL) == XR_LIR_VERIFY_ERROR);
                    target->cleanup_owner = 0;
                    target->closure.callable = XR_LIR_I64;
                    CHECK(xr_lir_internal_instruction_check(lowered.module, f + 1, &call, NULL) == XR_LIR_VERIFY_ERROR);
                    target->closure.callable = 0;
                    ++units;
                } else {
                    CHECK(call.type == XR_LIR_I64 && call.result);
                    ++integers;
                }
                call.type = call.type == XR_LIR_UNIT ? XR_LIR_I64 : XR_LIR_UNIT;
                CHECK(xr_lir_internal_instruction_check(lowered.module, f + 1, &call, NULL) == XR_LIR_VERIFY_ERROR);
            }
        }
    }
    CHECK(units == 3 && integers == 1);
    XrRbcProgram *program = NULL;
    CHECK(xr_rbc_compile(lowered.module, lowered.entry, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&lowered);

    const XrRbcModule *module = xr_rbc_program_view(program);
    const XrRbcCodeOwner *producer = xr_rbc_module_code_owner(module);
    CHECK(producer && producer->value_codes);
    XrRbcValueCode **codes = xr_calloc(module->function_count, sizeof(*codes));
    CHECK(codes);
    memcpy(codes, producer->value_codes, module->function_count * sizeof(*codes));
    XrRbcModule view = *module;
    XrRbcCodeOwner owner = *producer;
    owner.module = &view;
    owner.value_codes = codes;
    view.code_lease.owner = &owner;
    units = integers = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        const XrRbcValueCode *code = codes[f];
        for (size_t pc = 0; code && pc < function->code_count; ++pc) {
            uint32_t word = function->code[pc], index = word >> 16;
            if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS || index >= code->access_count ||
                code->accesses[index].operation != XR_RBC_VALUE_CLASS_I64_REF_CALL) continue;
            XrRbcValueAccess *accesses = xr_calloc(code->access_count, sizeof(*accesses));
            CHECK(accesses);
            memcpy(accesses, code->accesses, code->access_count * sizeof(*accesses));
            XrRbcValueCode candidate = *code;
            candidate.accesses = accesses;
            codes[f] = &candidate;
            CHECK(xr_rbc_value_instruction_valid(&view, function, pc));
            XrRbcValueAccess original = accesses[index];
            bool unit = module->functions[original.index].unit_result;
            CHECK(unit == !original.result);
            if (unit) ++units;
            else ++integers;
            /* The opposite kind of call in this same body supplies a real
             * target and a real destination, not an invalid ordinal. */
            const XrRbcValueAccess *other = NULL;
            for (uint32_t a = 0; a < code->access_count; ++a) {
                if (code->accesses[a].operation == original.operation && unit == (code->accesses[a].result != 0))
                    other = &code->accesses[a];
            }
            CHECK(other);
            accesses[index].result = other->result;
            CHECK(!xr_rbc_value_instruction_valid(&view, function, pc));
            accesses[index] = original;
            accesses[index].index = other->index;
            CHECK(!xr_rbc_value_instruction_valid(&view, function, pc));
            accesses[index] = original;
            accesses[index].first = 0; /* bool pad */
            CHECK(!xr_rbc_value_instruction_valid(&view, function, pc));
            accesses[index].first = UINT32_MAX;
            CHECK(!xr_rbc_value_instruction_valid(&view, function, pc));
            accesses[index] = original;
            XrRbcValueCode target = *codes[original.index];
            XrLirValueHomes homes = *target.homes;
            target.homes = &homes;
            codes[original.index] = &target;
            CHECK(xr_rbc_value_instruction_valid(&view, function, pc));
            homes.result_type = codes[other->index]->homes->result_type;
            CHECK(!xr_rbc_value_instruction_valid(&view, function, pc));
            homes.result_type = 0;
            CHECK(!xr_rbc_value_instruction_valid(&view, function, pc));
            codes[original.index] = producer->value_codes[original.index];
            codes[f] = producer->value_codes[f];
            xr_free(accesses);
        }
    }
    CHECK(units == 3 && integers == 1);
    xr_free(codes);
    xr_rbc_program_destroy(program);
}
