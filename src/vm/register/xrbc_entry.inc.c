/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_entry.inc.c - Conservative activation initialization requirements.
 *
 * KEY CONCEPT:
 *   Scalar locals start at zero unless every read follows a write within its
 *   basic block. Managed locals always start empty. Call entry consumes only
 *   this prepared register list and never scans bytecode.
 */

typedef struct {
    uint8_t registers[XR_RBC_REGISTER_COUNT_MAX];
    uint8_t count;
    bool isolated_scalar;
    uint16_t task_owner_slots;
} XrRbcEntry;

typedef struct {
    uint8_t clear[XR_RBC_REGISTER_COUNT_MAX];
    size_t defined[XR_RBC_REGISTER_COUNT_MAX], stamp;
    uint32_t parameters;
} XrRbcEntryState;

static void xr_rbc_entry_read(XrRbcEntryState *state, uint32_t slot) {
    if (slot >= state->parameters && state->defined[slot] != state->stamp) state->clear[slot] = 1;
}

static void xr_rbc_entry_instruction(const XrRbcModule *module, const XrRbcFunction *function, uint32_t word,
    XrRbcEntryState *state) {
    uint32_t op = xr_rbc_word_op(word), a = (word >> 8) & 255, b = (word >> 16) & 255, c = word >> 24;
    bool writes = false;
    switch (op) {
    case XR_RBC_SLEEP:
        if (!b) xr_rbc_entry_read(state, a);
        break;
    case XR_RBC_MODULE_BEGIN: case XR_RBC_MODULE_READY: case XR_RBC_STATE_PUBLISH:
        xr_rbc_entry_read(state, a);
        break;
    case XR_RBC_STATE_CONSTRUCT: case XR_RBC_STATE_INITIALIZE: case XR_RBC_STATE_REFERENCE: {
        XrRbcStateAccess access = function->state_accesses[word >> 16];
        xr_rbc_entry_read(state, op == XR_RBC_STATE_INITIALIZE ? a : access.state);
        if (op != XR_RBC_STATE_REFERENCE) xr_rbc_entry_read(state, access.value);
        writes = op != XR_RBC_STATE_INITIALIZE;
        break;
    }
    case XR_RBC_STATE_READ:
        xr_rbc_entry_read(state, b);
        writes = c != XRT_VALUE_UNIT;
        break;
    case XR_RBC_STATE_WRITE:
        xr_rbc_entry_read(state, a);
        if (c != XRT_VALUE_UNIT) xr_rbc_entry_read(state, b);
        break;
    case XR_RBC_LOADK: case XR_RBC_LOADI: case XR_RBC_RELOAD:
        writes = true;
        break;
    case XR_RBC_SLEEP_GUARD:
        if (!c) xr_rbc_entry_read(state, b);
        writes = true;
        break;
    case XR_RBC_MOV: case XR_RBC_NEG: case XR_RBC_FNEG: case XR_RBC_F32_TO_F64:
    case XR_RBC_F32_NEG:
    case XR_RBC_I64_TO_F32: case XR_RBC_U64_TO_F32: case XR_RBC_U64_TO_F64:
    case XR_RBC_F64_TO_F32:
    case XR_RBC_ITOF: case XR_RBC_FTOI: case XR_RBC_RUNE_FROM_I64:
    case XR_RBC_RUNE_IS_LETTER:
    case XR_RBC_RUNE_IS_NUMBER:
    case XR_RBC_RUNE_IS_ALPHANUMERIC:
    case XR_RBC_RUNE_IS_WHITESPACE:
    case XR_RBC_ADDI: case XR_RBC_SUBI: case XR_RBC_MULI: case XR_RBC_REMI:
    case XR_RBC_FLEK: case XR_RBC_ZEXT: case XR_RBC_SEXT:
    case XR_RBC_CELL_READ:
        xr_rbc_entry_read(state, b);
        writes = true;
        break;
    case XR_RBC_ADD: case XR_RBC_SUB: case XR_RBC_MUL: case XR_RBC_DIV: case XR_RBC_REM:
    case XR_RBC_AND: case XR_RBC_OR: case XR_RBC_XOR: case XR_RBC_SHL: case XR_RBC_SHR:
    case XR_RBC_USHR: case XR_RBC_FADD: case XR_RBC_FSUB: case XR_RBC_FMUL: case XR_RBC_FDIV:
    case XR_RBC_F32_ADD: case XR_RBC_F32_SUB: case XR_RBC_F32_MUL: case XR_RBC_F32_DIV:
    case XR_RBC_F32_EQ: case XR_RBC_F32_NE: case XR_RBC_F32_LT: case XR_RBC_F32_LE:
    case XR_RBC_FEQ: case XR_RBC_FNE: case XR_RBC_FLT: case XR_RBC_FLE: case XR_RBC_FGT:
    case XR_RBC_FGE:
        xr_rbc_entry_read(state, b);
        xr_rbc_entry_read(state, c);
        writes = true;
        break;
    case XR_RBC_CELL_WRITE: case XR_RBC_LT: case XR_RBC_LE: case XR_RBC_EQ:
    case XR_RBC_LTU: case XR_RBC_LEU:
    case XR_RBC_ARRAY_HELD_PUSH: case XR_RBC_ARRAY_HELD_PUSH_U8:
        xr_rbc_entry_read(state, b);
        xr_rbc_entry_read(state, a);
        break;
    case XR_RBC_ARRAY_HELD_GET: case XR_RBC_ARRAY_HELD_GET_U8:
        xr_rbc_entry_read(state, b);
        xr_rbc_entry_read(state, c);
        writes = true;
        break;
    case XR_RBC_ARRAY_HELD_SET: case XR_RBC_ARRAY_HELD_SET_U8:
        xr_rbc_entry_read(state, a);
        xr_rbc_entry_read(state, b);
        xr_rbc_entry_read(state, c);
        break;
    case XR_RBC_ARRAY_HELD_LEN:
        xr_rbc_entry_read(state, b);
        writes = true;
        break;
    case XR_RBC_CELL_NEW: case XR_RBC_SPILL:
        writes = true;
        xr_rbc_entry_read(state, a);
        break;
    case XR_RBC_RET: case XR_RBC_SPILL_ARG:
    case XR_RBC_LTI: case XR_RBC_LEI: case XR_RBC_GTI: case XR_RBC_GEI: case XR_RBC_EQI:
        xr_rbc_entry_read(state, a);
        break;
    case XR_RBC_CALL: case XR_RBC_CALLN: {
        uint32_t count;
        writes = true;
        if (op == XR_RBC_CALL) count = module->functions[word >> 16].parameter_count;
        else {
            XrRbcNativeShape shape = xr_rbc_native_shape(module->natives[word >> 16]);
            count = shape.window_inputs;
            writes = shape.writes_result;
        }
        for (uint32_t p = 1; p <= count; ++p) xr_rbc_entry_read(state, a + p);
        break;
    }
    case XR_RBC_PACKAGE_CALL_I64:
        xr_rbc_entry_read(state, a);
        writes = true;
        break;
    case XR_RBC_TASK_BEGIN_CANCEL_UNWIND: case XR_RBC_TEST_BEGIN_DEADLINE_UNWIND: case XR_RBC_TASK_IS_MAIN:
    case XR_RBC_FAIL_STATUS:
    case XR_RBC_CONTEXT_CAPTURE:
        writes = true; break;
    case XR_RBC_TASK_TIMEOUT_UNIT:
        xr_rbc_entry_read(state,b); xr_rbc_entry_read(state,c); writes = true; break;
    case XR_RBC_TASK_AWAIT_DISCARD_GUARD: case XR_RBC_TASK_GUARDED_I64: case XR_RBC_THREAD_DONE:
        xr_rbc_entry_read(state, b); writes = true; break;
    case XR_RBC_TASK_AWAIT_RAISE: case XR_RBC_TASK_AWAIT_RAISE_BORROWED: xr_rbc_entry_read(state, a); break;
    case XR_RBC_TASK_TRACK: xr_rbc_entry_read(state, a); break;
    case XR_RBC_TASK_YIELD: case XR_RBC_SLEEP_RAISE: case XR_RBC_CHANNEL_SEND_RAISE: case XR_RBC_TASK_CHECK_CANCELLED: case XR_RBC_TASK_RAISE_CANCEL:
    case XR_RBC_TASK_MASK_CLEANUP: case XR_RBC_TASK_RESTORE_CLEANUP: case XR_RBC_TEST_RAISE_DEADLINE:
    case XR_RBC_REPLACED_ERROR_LEAVE:
    case XR_RBC_RECOVERY_BASE: case XR_RBC_RECOVERY_SET: case XR_RBC_RECOVERY_MARK: case XR_RBC_FAIL_RETURN:
    case XR_RBC_UNWIND_BEGIN: case XR_RBC_UNWIND_END: case XR_RBC_PANIC_DISCARD:
    case XR_RBC_JMP: case XR_RBC_RET0: case XR_RBC_ARITHMETIC_PANIC:
        break;
    case XR_RBC_PRINT: {
        const uint64_t *shape = function->constants + (word >> 16);
        for (uint64_t n = 1; n <= shape[0]; ++n) xr_rbc_entry_read(state, xr_rbc_print_register(shape[n]));
        break;
    }
    default:
        memset(state->clear, 1, sizeof(state->clear));
        break;
    }
    if (writes) state->defined[a] = state->stamp;
}

/* Only authenticated scalar code whose complete instruction stream can run
 * without runtime state, a fault, allocation or suspension may leave the
 * scheduler owner. Unseal, call, value, spill and cleanup paths keep their
 * ordinary activation and dynamic admission rules. */
static bool rbc_private_scalar_op(XrRbcOp op) {
    switch (op) {
    case XR_RBC_MOV: case XR_RBC_LOADK: case XR_RBC_LOADI:
    case XR_RBC_ADD: case XR_RBC_SUB: case XR_RBC_MUL: case XR_RBC_NEG:
    case XR_RBC_ADDI: case XR_RBC_SUBI: case XR_RBC_MULI:
    case XR_RBC_AND: case XR_RBC_OR: case XR_RBC_XOR:
    case XR_RBC_LT: case XR_RBC_LE: case XR_RBC_EQ: case XR_RBC_LTU: case XR_RBC_LEU:
    case XR_RBC_LTI: case XR_RBC_LEI: case XR_RBC_GTI: case XR_RBC_GEI: case XR_RBC_EQI:
    case XR_RBC_ZEXT: case XR_RBC_SEXT: case XR_RBC_JMP: case XR_RBC_RET: return true;
    default: return false;
    }
}
static bool xr_rbc_entries(const XrRbcModule *module, XrRbcEntry *entries) {
    const XrRbcCodeOwner *sealed=xr_rbc_module_code_owner(module);
    size_t maximum = 0;
    for (size_t f = 0; f < module->function_count; ++f)
        if (maximum < module->functions[f].code_count) maximum = module->functions[f].code_count;
    uint8_t *targets = xr_malloc(maximum);
    if (!targets) return false;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        bool scalar=sealed && !xr_rbc_module_value_code(module,(uint32_t)f) && function->result_kind==XR_RBC_BITS &&
            !function->unit_result && !function->cleanup_only && !function->capture_count && !function->state_capture &&
            !function->cell_count && !function->spill_count && !function->environment_count &&
            !function->aggregate_parameter_count && !function->aggregate_result_type;
        for (uint32_t r=0;scalar && function->register_kinds && r<function->register_count;++r)
            if (function->register_kinds[r]!=XR_RBC_BITS) scalar=false;
        XrRbcEntryState state = {.parameters = function->parameter_count};
        uint32_t task_owner_slots = 0;
        memset(targets, 0, function->code_count);
        targets[0] = 1;
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            uint32_t word = function->code[pc], op = xr_rbc_word_op(word);
            if (op == XR_RBC_TASK_TRACK) {
                uint32_t count = ((word >> 16) & 255u) + 1;
                if (count > task_owner_slots) task_owner_slots = count;
            }
            if (scalar && !rbc_private_scalar_op((XrRbcOp)op)) scalar=false;
            if (op == XR_RBC_JMP) {
                uint32_t bits = word >> 8;
                int32_t offset = bits <= XR_RBC_JUMP_MAX ? (int32_t)bits : (int32_t)bits - 16777216;
                targets[pc + 1 + (size_t)offset] = 1;
            }
            if (xr_rbc_op_is_branch(op)) targets[pc + 2] = 1;
            if ((op == XR_RBC_JMP || xr_rbc_op_is_exit(op)) &&
                pc + 1 < function->code_count) targets[pc + 1] = 1;
        }
        for (uint32_t r = function->parameter_count; r < function->register_count; ++r)
            state.clear[r] = function->register_kinds && function->register_kinds[r] != XR_RBC_BITS;
        for (size_t pc = 0; pc < function->code_count; ++pc) {
            if (targets[pc]) state.stamp = pc + 1;
            xr_rbc_entry_instruction(module, function, function->code[pc], &state);
        }
        entries[f].isolated_scalar=scalar;
        entries[f].task_owner_slots = (uint16_t)task_owner_slots;
        entries[f].count = 0;
        for (uint32_t r = function->parameter_count; r < function->register_count; ++r)
            if (state.clear[r]) entries[f].registers[entries[f].count++] = (uint8_t)r;
    }
    xr_free(targets);
    return true;
}

static XR_AINLINE void xr_rbc_entry_clear(XrRbcRegister *registers, const XrRbcEntry *entry) {
    /* The byte list may alias the registers it clears, so read its length once. */
    const unsigned count = entry->count;
    for (unsigned i = 0; i < count; ++i)
        registers[entry->registers[i]] = (XrRbcRegister){0};
}
