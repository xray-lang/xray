/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A group capability is local to the registered body and its drain. */
static bool lir_scope_body(const XrLirModule *m, const XrLirFunctionData *f, uint32_t owner,
    const LirGraph *g, uint32_t body, uint32_t group) {
    const XrLirBlockData *block = &f->blocks[body];
    uint32_t role = lir_cleanup_frontier(f, body + 1);
    const XrLirCleanupBlock *registration = lir_cleanup_registration(m, owner, role);
    if (!registration || registration->capture_count || !lir_cleanup_one_predecessor(g, body) ||
        f->blocks[g->predecessors[g->offsets[body]]].cleanup != registration) return false;
    const XrLirFunctionData *helper = &m->functions[role - 1];
    if (helper->parameter_count || helper->block_count != 1 ||
        helper->blocks[0].instruction_count != 1 || lir_terminator(helper, 0)->op != XR_LIR_RET) return false;
    bool member = false;
    for (uint32_t i = 1; i + 1 < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if (v->op != XR_LIR_SCOPED_GO) continue;
        if (v->operands[0] != group) return false;
        const XrLirInstructionView *release = &block->instructions[i + 1].view;
        if (release->op != XR_LIR_TASK_RELEASE || release->operands[0] != v->result) return false;
        member = true;
    }
    return member;
}
