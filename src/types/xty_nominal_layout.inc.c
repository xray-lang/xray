/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_nominal_layout.inc.c - Bounded direct nominal field dependency proof
 *
 * KEY CONCEPT:
 *   Active paths reject infinite values; completed nodes permit shared fields.
 */
typedef struct NominalLayoutFrame { uint32_t index, next; } NominalLayoutFrame;
static XrXirStatus nominal_field_visibility(const XrXirTypes *types) {
    const XrXirNominalTable *table = types->nominals;
    if (!table->declarations) return XR_XIR_OK;
    for (uint32_t i = 0; i < table->count; ++i) {
        const XrXirNominalDeclaration *d = &table->declarations[i];
        /* Earlier fields can only move the declarer towards the root.
         * Walk each link at most once, even for an all-private chain. */
        uint32_t owner = i, depth = 0;
        for (uint32_t f = d->field_count; f-- > 0;) {
            const XrXirTypeNode *node = xr_xir_type_node(types, d->fields[f].type);
            while (node && xr_xir_inline_element_node(node)) {
                node = xr_xir_type_node(types, node->element);
            }
            if (!node || node->kind != XR_XIR_TYPE_NOMINAL) continue;
            const XrXirNominalDeclaration *target = &table->declarations[node->nominal.declaration];
            if (target->exported) continue;
            bool same = false;
            while (table->declarations[owner].parent) {
                uint32_t parent = table->declarations[owner].parent - 1;
                if (parent >= table->count) return XR_XIR_BAD_STRUCTURE;
                if (f >= table->declarations[parent].field_count) break;
                if (++depth >= table->count) return XR_XIR_BAD_TYPE;
                owner = parent;
            }
            XrXirStatus status = nominal_same_name(table->declarations[owner].module, target->module, &same);
            if (status != XR_XIR_OK) return status;
            if (!same) return XR_XIR_BAD_TYPE;
        }
    }
    return XR_XIR_OK;
}
/* The declared nominal on the active path nearest its top, and the field it
 * is descending: the edge that closed a cycle or leads to it. */
static void nominal_cycle_at(const XrXirTypes *types, const NominalLayoutFrame *stack, uint32_t depth,
    XrXirFieldCycle *cycle) {
    for (uint32_t d = depth; cycle && d; --d) {
        const XrXirTypeNode *node = &types->nodes[stack[d - 1].index];
        if (node->kind != XR_XIR_TYPE_NOMINAL || !stack[d - 1].next) continue;
        *cycle = (XrXirFieldCycle){node->nominal.declaration, stack[d - 1].next - 1};
        return;
    }
}
static XrXirStatus nominal_field_graph(const XrXirCompileContext *compile_context, const XrXirTypes *types,
    XrXirFieldCycle *cycle) {
    if (cycle) *cycle = (XrXirFieldCycle){UINT32_MAX, UINT32_MAX};
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!types || !types->nominals) return XR_XIR_OK;
    XrXirStatus status = nominal_field_visibility(types);
    if (status != XR_XIR_OK || !types->count) return status;
    uint64_t stack_bytes = (uint64_t) types->count * sizeof(NominalLayoutFrame);
    if (!((stack_bytes + types->count) <= SIZE_MAX)) return XR_XIR_BUDGET;
    NominalLayoutFrame *stack = xir_compile_alloc(compile_context, (size_t) (stack_bytes + types->count), &allocation_status);
    if (!stack) return allocation_status;
    unsigned char *state = (unsigned char *) stack + (size_t) stack_bytes;
    memset(state, 0, types->count);
    for (uint32_t root = 0; root < types->count && status == XR_XIR_OK; ++root) {
        if (state[root] || !xr_xir_inline_value_node(&types->nodes[root])) continue;
        uint32_t depth = 1; stack[0] = (NominalLayoutFrame) {root, 0}; state[root] = 1;
        while (depth && status == XR_XIR_OK) {
            NominalLayoutFrame *frame = &stack[depth - 1];
            const XrXirTypeNode *type_node = &types->nodes[frame->index];
            const XrXirNominalDeclaration *d = type_node->kind == XR_XIR_TYPE_NOMINAL &&
                !type_node->nominal.field_count && types->nominals->declarations ?
                &types->nominals->declarations[type_node->nominal.declaration] : NULL;
            uint32_t count = d ? d->field_count : xr_xir_inline_component_count(type_node);
            if (frame->next == count) { state[frame->index] = 2; --depth; continue; }

            XrXirType field = d ? d->fields[frame->next].type : xr_xir_inline_component(type_node, frame->next);
            ++frame->next;
            const XrXirTypeNode *child = xr_xir_type_node(types, field);
            /* A class field is an identity handle, so a cycle through one is finite and ends the walk. */
            if (!child || !xr_xir_inline_value_node(child) || xr_xir_type_is_class(types, field)) continue;
            uint32_t index = (uint32_t) field - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (state[index] == 1) { nominal_cycle_at(types, stack, depth, cycle); status = XR_XIR_BAD_TYPE; break; }
            if (state[index] == 2) continue;
            if (depth >= types->count) { status = XR_XIR_BAD_TYPE; break; }
            state[index] = 1; stack[depth++] = (NominalLayoutFrame) {index, 0};
        }
    }
    xr_compile_resources_free(stack); return status;
}
XR_FUNC XrXirStatus xr_xir_compile_nominal_field_graph_verify(
    const XrXirCompileContext *compile_context, const XrXirTypes *types) {
    return nominal_field_graph(compile_context, types, NULL);
}
XR_FUNC XrXirStatus xr_xir_compile_nominal_field_cycle(const XrXirCompileContext *compile_context,
    const XrXirTypes *types, XrXirFieldCycle *cycle) {
    if (!cycle) return XR_XIR_BAD_STRUCTURE;
    return nominal_field_graph(compile_context, types, cycle);
}
