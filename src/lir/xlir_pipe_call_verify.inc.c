/* This proof uses verified instructions, dominance and owner transfers.
 * Both paths are bounded and can handle only one fresh Pipe and the
 * two scalar fields from its provider. */
enum { LIR_PIPE_VALUE_LIMIT = 96, LIR_PIPE_BLOCK_LIMIT = 16 };

typedef enum LirPipeOrigin {
    LIR_PIPE_UNKNOWN, LIR_PIPE_EMPTY_TOKEN, LIR_PIPE_INITIAL_FIELDS, LIR_PIPE_OWNER,
    LIR_PIPE_HOST_RESULT, LIR_PIPE_HOST_FIELDS, LIR_PIPE_READ, LIR_PIPE_WRITE,
    LIR_PIPE_TRUE, LIR_PIPE_FALSE, LIR_PIPE_PRESENT, LIR_PIPE_ABSENT, LIR_PIPE_SOME, LIR_PIPE_NONE
} LirPipeOrigin;

static bool lir_pipe_sync_signature(const XrLirFunctionData *f, uint32_t parameters) {
    return f->kind == XR_LIR_FUNCTION_DEFINITION && !f->error && !f->generator &&
        !f->initializer_module && !f->has_cleanups && !f->cleanup_owner && !f->closure.callable &&
        !f->consumed_parameter_count && f->parameter_count == parameters && f->value_count <= LIR_PIPE_VALUE_LIMIT &&
        (!parameters || (f->parameter_types[0] == XR_LIR_I64 && f->parameter_types[1] == XR_LIR_I64));
}

static bool lir_pipe_initial_fields_type(const XrLirModule *m, XrLirType type, XrLirType payload) {
    XrLirTypeView tuple;
    const XrLirRecordField *fields;
    uint32_t count;
    return type == payload || (xr_lir_type_view(m, type, &tuple) == XR_LIR_OK && tuple.kind == XR_LIR_TYPE_TUPLE &&
        xr_lir_aggregate_fields(m, type, &fields, &count) == XR_LIR_OK && count == 2 &&
        fields[0].type == XR_LIR_I64 && fields[1].type == XR_LIR_I64);
}

static bool lir_pipe_initial_fields(const XrLirModule *m, const XrLirFunctionData *f, XrLirType payload) {
    if (!lir_pipe_sync_signature(f, 2) || !lir_pipe_initial_fields_type(m, f->result, payload) || f->block_count != 1 ||
        f->blocks[0].instruction_count != 2) return false;
    const XrLirInstructionView *create = &f->blocks[0].instructions[0].view;
    const XrLirInstructionView *ret = &f->blocks[0].instructions[1].view;
    return create->op == XR_LIR_RECORD_NEW && create->operand_count == 2 &&
        create->operands[0] == f->parameters[0] && create->operands[1] == f->parameters[1] &&
        ret->op == XR_LIR_RET && ret->operand_count == 1 && ret->operands[0] == create->result;
}

static bool lir_pipe_constructor(const XrLirModule *m, uint32_t id, XrLirType pipe, XrLirType payload) {
    const XrLirFunctionData *f = &m->functions[id - 1];
    if (!lir_pipe_sync_signature(f, 2) || f->result != pipe || f->block_count != 1 ||
        f->blocks[0].instruction_count > LIR_PIPE_VALUE_LIMIT) return false;
    LirPipeOrigin facts[LIR_PIPE_VALUE_LIMIT + 1] = {0};
    facts[f->parameters[0]] = LIR_PIPE_READ;
    facts[f->parameters[1]] = LIR_PIPE_WRITE;
    bool made = false;
    const XrLirBlockData *block = &f->blocks[0];
    for (uint32_t n = 0; n < block->instruction_count; ++n) {
        const XrLirInstructionView *v = &block->instructions[n].view;
        LirPipeOrigin a = v->operand_count ? facts[v->operands[0]] : LIR_PIPE_UNKNOWN;
        LirPipeOrigin b = v->operand_count > 1 ? facts[v->operands[1]] : LIR_PIPE_UNKNOWN;
        switch (v->op) {
        case XR_LIR_CALL:
            if (a != LIR_PIPE_READ || b != LIR_PIPE_WRITE ||
                !lir_pipe_initial_fields(m, &m->functions[v->callee - 1], payload)) return false;
            facts[v->result] = LIR_PIPE_INITIAL_FIELDS;
            break;
        case XR_LIR_RECORD_NEW:
            if (!lir_pipe_initial_fields_type(m, v->type, payload) || a != LIR_PIPE_READ || b != LIR_PIPE_WRITE) return false;
            facts[v->result] = LIR_PIPE_INITIAL_FIELDS;
            break;
        case XR_LIR_RECORD_FIELD:
            if (a != LIR_PIPE_INITIAL_FIELDS || v->bits > 1) return false;
            facts[v->result] = v->bits ? LIR_PIPE_WRITE : LIR_PIPE_READ;
            break;
        case XR_LIR_CLASS_NEW:
            if (made || v->type != pipe || a != LIR_PIPE_READ || b != LIR_PIPE_WRITE) return false;
            made = true;
            facts[v->result] = LIR_PIPE_OWNER;
            break;
        case XR_LIR_VALUE_RETAIN: case XR_LIR_VALUE_DROP:
            if (a != LIR_PIPE_OWNER) return false;
            if (v->result) facts[v->result] = a;
            else facts[v->operands[0]] = LIR_PIPE_UNKNOWN;
            break;
        case XR_LIR_RET:
            return a == LIR_PIPE_OWNER;
        default:
            return false;
        }
    }
    return false;
}

static LirPipeOrigin lir_pipe_presence_compare(const XrLirInstructionView *v, LirPipeOrigin test, LirPipeOrigin constant) {
    if (test == LIR_PIPE_TRUE || test == LIR_PIPE_FALSE) {
        LirPipeOrigin swap = test;
        test = constant;
        constant = swap;
    }
    if ((test != LIR_PIPE_PRESENT && test != LIR_PIPE_ABSENT) ||
        (constant != LIR_PIPE_TRUE && constant != LIR_PIPE_FALSE) ||
        (v->predicate != XR_LIR_EQ && v->predicate != XR_LIR_NE)) return LIR_PIPE_UNKNOWN;
    bool last_inverted = constant == (v->predicate == XR_LIR_EQ ? LIR_PIPE_FALSE : LIR_PIPE_TRUE);
    return (test == LIR_PIPE_ABSENT) != last_inverted ? LIR_PIPE_ABSENT : LIR_PIPE_PRESENT;
}

static bool lir_pipe_follow(const XrLirFunctionData *f, XrLirEdgeView edge, LirPipeOrigin *facts, uint32_t *block) {
    const XrLirBlockData *target = &f->blocks[edge.target - 1];
    LirPipeOrigin arguments[2];
    if (edge.argument_count > 2) return false;
    for (uint32_t n = 0; n < edge.argument_count; ++n) arguments[n] = facts[edge.arguments[n]];
    for (uint32_t n = 0; n < edge.argument_count; ++n) facts[target->parameters[n]] = arguments[n];
    *block = edge.target;
    return true;
}

/* The provider's tag controls the sole conditional. On the present path,
 * the proven unwrap, two i64 writes and inline transfers use an existing
 * frame and at most a bounded number of references to the fresh object. */
static bool lir_pipe_call_path(const XrLirModule *m, const XrLirFunctionData *f, XrLirType pipe,
    XrLirType payload, bool opened) {
    LirPipeOrigin facts[LIR_PIPE_VALUE_LIMIT + 1] = {0};
    bool made = false, provider = false, selected = false;
    unsigned written = 0;
    uint32_t block = f->entry, visited = 0, work = LIR_PIPE_VALUE_LIMIT;
    for (;;) {
        uint32_t bit = UINT32_C(1) << (block - 1);
        if (visited & bit) return false;
        visited |= bit;
        const XrLirBlockData *current = &f->blocks[block - 1];
        for (uint32_t n = 0; n < current->instruction_count; ++n) {
            if (!work--) return false;
            const XrLirInstructionView *v = &current->instructions[n].view;
            LirPipeOrigin a = v->operand_count ? facts[v->operands[0]] : LIR_PIPE_UNKNOWN;
            LirPipeOrigin b = v->operand_count > 1 ? facts[v->operands[1]] : LIR_PIPE_UNKNOWN;
            switch (v->op) {
            case XR_LIR_CONST:
                if (!provider && v->type == XR_LIR_I64 && v->bits == UINT64_MAX)
                    facts[v->result] = LIR_PIPE_EMPTY_TOKEN;
                else if (v->type == XR_LIR_I1) facts[v->result] = v->bits ? LIR_PIPE_TRUE : LIR_PIPE_FALSE;
                else return false;
                break;
            case XR_LIR_CALL: case XR_LIR_CLASS_NEW:
                if (made || provider || v->type != pipe || a != LIR_PIPE_EMPTY_TOKEN || b != LIR_PIPE_EMPTY_TOKEN ||
                    (v->op == XR_LIR_CALL && !lir_pipe_constructor(m, v->callee, pipe, payload))) return false;
                made = true;
                facts[v->result] = LIR_PIPE_OWNER;
                break;
            case XR_LIR_HOST_PIPE_OPEN:
                if (!made || provider || !v->source.path_length || !v->source.line || !v->source.column) return false;
                provider = true;
                facts[v->result] = LIR_PIPE_HOST_RESULT;
                break;
            case XR_LIR_NULLABLE_IS_SOME:
                if (selected || a != LIR_PIPE_HOST_RESULT) return false;
                facts[v->result] = LIR_PIPE_PRESENT;
                break;
            case XR_LIR_ICMP:
                facts[v->result] = lir_pipe_presence_compare(v, a, b);
                if (!facts[v->result]) return false;
                break;
            case XR_LIR_NULLABLE_UNWRAP:
                if (!selected || !opened || a != LIR_PIPE_HOST_RESULT) return false;
                facts[v->result] = LIR_PIPE_HOST_FIELDS;
                break;
            case XR_LIR_RECORD_FIELD:
                if (a != LIR_PIPE_HOST_FIELDS || v->bits > 1) return false;
                facts[v->result] = v->bits ? LIR_PIPE_WRITE : LIR_PIPE_READ;
                break;
            case XR_LIR_CLASS_SCALAR_WRITE:
                if (!selected || !opened || a != LIR_PIPE_OWNER || v->bits > 1 ||
                    b != (v->bits ? LIR_PIPE_WRITE : LIR_PIPE_READ) || (written & (1u << v->bits))) return false;
                written |= 1u << v->bits;
                break;
            case XR_LIR_NULLABLE_SOME:
                if (!selected || !opened || written != 3 || a != LIR_PIPE_OWNER || v->type != f->result) return false;
                facts[v->result] = LIR_PIPE_SOME;
                break;
            case XR_LIR_NULLABLE_NONE:
                if (!selected || opened || v->type != f->result) return false;
                facts[v->result] = LIR_PIPE_NONE;
                break;
            case XR_LIR_VALUE_RETAIN: case XR_LIR_VALUE_DROP:
                if (a != LIR_PIPE_OWNER && a != LIR_PIPE_SOME && a != LIR_PIPE_NONE) return false;
                if (v->result) facts[v->result] = a;
                else facts[v->operands[0]] = LIR_PIPE_UNKNOWN;
                break;
            case XR_LIR_CONDBR:
                if (selected || (a != LIR_PIPE_PRESENT && a != LIR_PIPE_ABSENT)) return false;
                selected = true;
                if (!lir_pipe_follow(f, v->edges[(a == LIR_PIPE_PRESENT) != opened], facts, &block)) return false;
                break;
            case XR_LIR_BR:
                if (!lir_pipe_follow(f, v->edges[0], facts, &block)) return false;
                break;
            case XR_LIR_RET:
                return selected && a == (opened ? LIR_PIPE_SOME : LIR_PIPE_NONE);
            default:
                return false;
            }
        }
    }
}

static bool lir_pipe_call_body(const XrLirModule *m, uint32_t id, XrLirType result, uint32_t count) {
    const XrLirFunctionData *f = &m->functions[id - 1];
    if (count == 2) {
        XrLirType payload;
        return xr_lir_sys_pipe_class(m, result) && xr_lir_class_payload(m, result, &payload) &&
            lir_pipe_constructor(m, id, result, payload);
    }
    XrLirType pipe = lir_pipe_call_class(m, result), payload = XR_LIR_TYPE_INVALID;
    return pipe != XR_LIR_TYPE_INVALID && xr_lir_class_payload(m, pipe, &payload) &&
        lir_pipe_sync_signature(f, 0) && f->block_count <= LIR_PIPE_BLOCK_LIMIT &&
        lir_pipe_call_path(m, f, pipe, payload, false) && lir_pipe_call_path(m, f, pipe, payload, true);
}
