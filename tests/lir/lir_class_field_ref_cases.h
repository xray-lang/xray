/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_class_field_ref_cases.h - Field and value identities of class field edits
 */
/* A borrowed scalar field is read, edited in a cell and written back. An owner
 * leaves the field for the edit, so each take has its write. */
static void class_field_edit_counts(const XrLirModule *module, const char *function_name, uint32_t reads,
    uint32_t takes, uint32_t writes) {
    uint32_t found[3] = {0};
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrLirFunctionData *function = &module->functions[f];
        XrLirFunctionView view;
        OK(xr_lir_function_view(module, (XrLirFunction){module, f + 1}, &view));
        if (!view.name || !strstr(view.name, function_name)) continue;
        for (uint32_t b = 0; b < function->block_count; ++b) {
            const XrLirBlockData *block = &function->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirOp op = block->instructions[i].view.op;
                found[0] += op == XR_LIR_CLASS_FIELD;
                found[1] += op == XR_LIR_CLASS_TAKE;
                found[2] += op == XR_LIR_CLASS_WRITE;
            }
        }
    }
    if (found[0] != reads || found[1] != takes || found[2] != writes)
        fprintf(stderr, "%s: %u reads, %u takes, %u writes\n", function_name, found[0], found[1], found[2]);
    CHECK(found[0] == reads && found[1] == takes && found[2] == writes);
}

/* Checks one field access of the program and every way to misname its field
 * or value. `other_field` has another type than the accessed one. */
static void class_field_access_admission(const XrRbcModule *module, const XrRbcFunction *function, size_t pc,
    XrRbcValueCode **slot, uint32_t index, uint32_t other_field, uint32_t fixed_field) {
    XrRbcValueCode *code = *slot, candidate = *code;
    XrRbcValueAccess *accesses = xr_calloc(code->access_count, sizeof(*accesses));
    CHECK(accesses);
    memcpy(accesses, code->accesses, code->access_count * sizeof(*accesses));
    candidate.accesses = accesses;
    *slot = &candidate;
    const XrRbcValueAccess original = accesses[index];
    const bool read = original.operation == XR_RBC_VALUE_CLASS_FIELD, write = original.operation == XR_RBC_VALUE_CLASS_WRITE;
    CHECK(xr_rbc_value_instruction_valid(module, function, pc));
    accesses[index].index = other_field;
    CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
    accesses[index].index = UINT32_MAX;
    CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
    accesses[index].index = fixed_field;
    CHECK(!xr_rbc_value_instruction_valid(module, function, pc) || read);
    accesses[index] = original;
    if (write) accesses[index].other = 0;
    else accesses[index].result = 0;
    CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
    accesses[index] = original;
    accesses[index].source = 0;
    CHECK(!xr_rbc_value_instruction_valid(module, function, pc));
    *slot = code;
    xr_free(accesses);
}

static void class_field_ref_admission(void) {
    enum { FIXED, COUNT, ITEMS };
    static const char text[] =
        "class Slot {\n    const fixed: i64\n    count: i64\n    items: Array<i64>\n"
        "    init() { this.fixed = 1; this.count = 2; this.items = [3] }\n}\n"
        "fn add(value: ref i64) { value += 1 }\n"
        "fn scalarEdit(slot: Slot) { add(ref slot.count) }\n"
        "fn ownerEdit(slot: Slot) { slot.items.push(4) }\n"
        "const slot = Slot()\nscalarEdit(slot)\nownerEdit(slot)\n"
        "print(slot.fixed, slot.count, slot.items)\n";
    XrLirLowered lowered = lower_checked_text(text);
    class_field_edit_counts(lowered.module, "scalar", 1, 0, 1);
    class_field_edit_counts(lowered.module, "owner", 0, 1, 1);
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
    uint32_t reads = 0, takes = 0, writes = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        const XrRbcValueCode *code = codes[f];
        for (size_t pc = 0; code && pc < function->code_count; ++pc) {
            uint32_t word = function->code[pc], index = word >> 16;
            if (xr_rbc_word_op(word) != XR_RBC_VALUE_ACCESS || index >= code->access_count) continue;
            const XrRbcValueAccess access = code->accesses[index];
            const bool take = access.operation == XR_RBC_VALUE_CLASS_TAKE, write = access.operation == XR_RBC_VALUE_CLASS_WRITE;
            if (access.operation != XR_RBC_VALUE_CLASS_FIELD && !take && !write) continue;
            reads += !take && !write;
            takes += take;
            writes += write;
            class_field_access_admission(&view, function, pc, &codes[f], index, access.index == ITEMS ? COUNT : ITEMS, FIXED);
        }
    }
    CHECK(reads && takes && writes);
    xr_free(codes);
    xr_rbc_program_destroy(program);
}
