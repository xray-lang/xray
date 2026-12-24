/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A fresh recursive call can return a scalar leaf before entering the
 * continuation body. Fall through from an effect-free prefix with the
 * original arguments whenever the full body is needed.
 */

enum { C_COMPACT_LEAF_BLOCKS = 4 };

static bool c_compact_ready_leaf(const LirC *c, uint32_t id) {
    return (c->seen[id - 1] & LIR_C_COMPACT_READY_LEAF) != 0;
}

static bool c_compact_scalar(const XrLirInstructionView *v) {
    return v->op == XR_LIR_ICMP || v->op == XR_LIR_CONST ||
        ((v->op == XR_LIR_ADD || v->op == XR_LIR_SUB) && v->type == XR_LIR_I64);
}

static const XrLirInstructionView *c_compact_leaf_end(const XrLirFunctionData *f, uint32_t block) {
    if (!block) return NULL;
    const XrLirBlockData *body = &f->blocks[block - 1];
    if (body->parameter_count || !body->instruction_count || body->instruction_count > 3) return NULL;
    for (uint32_t i = 0; i + 1 < body->instruction_count; ++i)
        if (!c_compact_scalar(&body->instructions[i].view)) return NULL;
    const XrLirInstructionView *end = &body->instructions[body->instruction_count - 1].view;
    return end->op == XR_LIR_RET || end->op == XR_LIR_BR || end->op == XR_LIR_CONDBR ? end : NULL;
}

/* Forward edges without block parameters let the prefix reuse the original
 * scalar SSA definitions without carrying loop or merge state. */
static uint32_t c_compact_leaf_edge(const XrLirInstructionView *end, uint32_t block, uint32_t edge) {
    return end->edges[edge].target > block && !end->edges[edge].argument_count ? end->edges[edge].target : 0;
}

static bool c_compact_leaf_returns(const XrLirFunctionData *f, uint32_t block, unsigned limit) {
    const XrLirInstructionView *end = limit ? c_compact_leaf_end(f, block) : NULL;
    if (!end) return false;
    if (end->op == XR_LIR_RET) return true;
    for (uint32_t e = 0; e < end->edge_count; ++e)
        if (c_compact_leaf_returns(f, c_compact_leaf_edge(end, block, e), limit - 1)) return true;
    return false;
}

static void c_compact_leaf_value(LirC *c, uint32_t id) {
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) {
        if (c->view.parameters[p] == id) {
            c_format(c, "p%" PRIu32, p);
            return;
        }
    }
    c_format(c, "v%" PRIu32, id);
}

static void c_compact_leaf_scalar(LirC *c, const XrLirInstructionView *v, int indent) {
    c_format(c, "%*s%s v%" PRIu32 " = ", indent, "", c_type(c, v->type), v->result);
    if (v->op == XR_LIR_CONST) c_integer_literal(c, v->type, v->bits);
    else if (v->op == XR_LIR_ICMP && v->operands[0] == v->operands[1]) c_text(c, c_itself(v));
    else if (v->op == XR_LIR_ICMP) {
        c_compact_leaf_value(c, v->operands[0]);
        c_format(c, " %s ", c_predicates[v->predicate]);
        c_compact_leaf_value(c, v->operands[1]);
    } else {
        c_text(c, "xrt_task_scalar_from_u64((uint64_t)");
        c_compact_leaf_value(c, v->operands[0]);
        c_text(c, v->op == XR_LIR_ADD ? " + (uint64_t)" : " - (uint64_t)");
        c_compact_leaf_value(c, v->operands[1]);
        c_text(c, ")");
    }
    c_format(c, "; (void)v%" PRIu32 ";\n", v->result);
}

static void c_compact_leaf_emit(LirC *c, const XrLirFunctionData *f, uint32_t block,
    unsigned limit, int depth) {
    if (!c_request_poll(c)) return;
    const XrLirInstructionView *end = c_compact_leaf_end(f, block);
    XR_DCHECK(end && limit, "ready leaf emission uses its proven prefix");
    const XrLirBlockData *body = &f->blocks[block - 1];
    int indent = depth * 4;
    for (uint32_t i = 0; i + 1 < body->instruction_count; ++i)
        c_compact_leaf_scalar(c, &body->instructions[i].view, indent);
    if (end->op == XR_LIR_RET) {
        c_format(c, "%*sreturn ", indent, "");
        c_compact_leaf_value(c, end->operands[0]);
        c_text(c, ";\n");
        return;
    }
    uint32_t first = c_compact_leaf_edge(end, block, 0);
    if (end->op == XR_LIR_BR) {
        c_compact_leaf_emit(c, f, first, limit - 1, depth);
        return;
    }
    uint32_t second = c_compact_leaf_edge(end, block, 1);
    bool first_ready = c_compact_leaf_returns(f, first, limit - 1);
    bool second_ready = c_compact_leaf_returns(f, second, limit - 1);
    c_format(c, "%*sif (%s", indent, "", first_ready ? "" : "!");
    c_compact_leaf_value(c, end->operands[0]);
    c_text(c, ") {\n");
    c_compact_leaf_emit(c, f, first_ready ? first : second, limit - 1, depth + 1);
    if (first_ready && second_ready) {
        c_format(c, "%*s} else {\n", indent, "");
        c_compact_leaf_emit(c, f, second, limit - 1, depth + 1);
    }
    c_format(c, "%*s}\n", indent, "");
}
