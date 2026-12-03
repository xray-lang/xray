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
    uint32_t members = 0;
    for (uint32_t i = 1; i + 1 < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if (v->op == XR_LIR_CONST || (v->op == XR_LIR_VALUE_DROP &&
            xr_lir_channel_endpoint(f->values[v->operands[0] - 1].type))) continue;
        if (v->op != XR_LIR_SCOPED_GO || v->operands[0] != group) return false;
        const XrLirInstructionView *release = &block->instructions[++i].view;
        if (release->op != XR_LIR_TASK_RELEASE || release->operands[0] != v->result) return false;
        ++members;
    }
    const XrLirInstructionView *branch = lir_terminator(f, body);
    if (!members || branch->op != XR_LIR_BR) return false;
    uint32_t joining = branch->edges[0].target - 1;
    const XrLirInstructionView *join = lir_terminator(f, joining);
    if (!lir_cleanup_one_predecessor(g, joining) || f->blocks[joining].instruction_count != 1 ||
        lir_cleanup_frontier(f, joining + 1) != role || join->op != XR_LIR_SCOPE_JOIN ||
        join->operands[0] != group) return false;
    uint32_t leaving = join->edges[0].target - 1;
    const XrLirInstructionView *cleanup = &f->blocks[leaving].instructions[0].view;
    return lir_cleanup_one_predecessor(g, leaving) && lir_cleanup_frontier(f, leaving + 1) == role &&
        cleanup->op == XR_LIR_CALL && cleanup->callee == role;
}
