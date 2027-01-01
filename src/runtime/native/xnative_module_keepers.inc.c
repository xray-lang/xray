/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_module_keepers.inc.c - Members that end before their State
 *
 * KEY CONCEPT:
 *   The initializer gives up a released member at its end. A task or a function
 *   that can outlive the initializer owns a keeper of the members it uses, and
 *   a member ends with the last of its holders. It stays in its place until
 *   then, so no reader has to know who keeps it.
 */
typedef struct ModuleKeeper {
    XrtManagedHeader header;
    XrtModuleState *state; /* Ends after every execution of its program. */
    uint32_t keeper;
} ModuleKeeper;

/* One holder of SLOT less. Only holders read it, so the last one is alone. */
static void module_slot_leave(XrtModuleState *state, uint32_t slot) {
    if (atomic_fetch_sub_explicit(&state->holders[slot], 1, memory_order_acq_rel) != 1) return;
    xrt_value_drop(module_slot_type(state, slot)->plan, module_payload(state, slot));
}
static void module_keeper_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    const ModuleKeeper *keeper = (const ModuleKeeper *)owner;
    if (!keeper->state) return;
    const XrtModuleLayoutView *view = &keeper->state->layout->view;
    const XrtModuleKeeperSpec row = view->keepers[keeper->keeper];
    for (uint32_t n = row.slot_count; n--;) module_slot_leave(keeper->state, view->kept_slots[row.first_slot + n]);
}
static const XrtRuntimeTypeSpec module_keeper_spec = {
    .fixed_size = sizeof(ModuleKeeper), .alignment = alignof(ModuleKeeper),
    .capacity_offset = SIZE_MAX, .drop_payload = module_keeper_drop
};
XR_FUNCDEF bool xrt_module_keeper_matches(const XrtManagedHeader *owner) {
    return xrt_managed_layout_matches_static(owner, &module_keeper_spec);
}

/* The initializer of MODULE starts as the holder of its released members. */
static XrtManagedStatus module_keepers_begin(XrtModuleState *state, uint32_t module) {
    const XrtModuleLayoutView *view = &state->layout->view;
    for (uint32_t s = 0; s < view->slot_count; ++s)
        if (view->slots[s].module == module && module_slot_released(state, s))
            atomic_store_explicit(&state->holders[s], 1, memory_order_relaxed);
    if (!view->keeper_count || state->keeper_ops) return XRT_MANAGED_OK;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(state->billing, &module_keeper_spec, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(state->billing, plan, &state->keeper_ops);
    if (plan) xrt_runtime_type_plan_drop(plan);
    return status;
}
/* At the end of the State only members that keep each other still have
 * holders, and the State ends them. */
static void module_keepers_abandon(XrtModuleState *state) {
    for (uint32_t s = 0; s < state->layout->view.slot_count; ++s)
        if (atomic_load_explicit(&state->holders[s], memory_order_acquire))
            atomic_store_explicit(&state->holders[s], UINT32_MAX, memory_order_relaxed);
}

XRAY_API XrtModuleStatus xrt_module_release(XrtModuleState *view, uint32_t slot) {
    XrtModuleState *state = view ? view->owner : NULL;
    XRT_PROVEN(state && slot < state->layout->view.slot_count && module_slot_released(state, slot) &&
        (state->stored[slot] || atomic_load_explicit(&state->published_at[slot], memory_order_relaxed)),
        "an initializer gives up a member that it has stored");
    if (state->stored[slot]) module_slot_leave(state, slot);
    return XRT_MANAGED_OK;
}
XRAY_API XrtModuleStatus xrt_module_give(XrtModuleState *view, uint32_t slot) {
    XrtModuleState *state = view ? view->owner : NULL;
    XRT_PROVEN(state && slot < state->layout->view.slot_count && module_slot_released(state, slot) &&
        state->stored[slot] && !state->busy, "an initializer moves the value of a member that has one");
    if (module_slot_mutable(state, slot)) {
        /* Nothing else holds a variable whose value moves. */
        XRT_PROVEN(atomic_load_explicit(&state->holders[slot], memory_order_relaxed) == 1,
            "a variable that something else keeps stays where it is");
        state->busy = true;
        xrt_value_drop(module_slot_type(state, slot)->plan, module_payload(state, slot));
        module_leave(state);
        return XRT_MANAGED_OK;
    }
    state->stored[slot] = false;
    module_slot_leave(state, slot);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedHeader *xrt_module_keeper_new(const XrtModuleState *view, uint32_t keeper, uint32_t source_id) {
    XRT_PROVEN(view && keeper < view->layout->view.keeper_count && view->owner->keeper_ops, "a keeper is one of the layout");
    XrtModuleState *state = view->owner;
    const XrtModuleKeeperSpec row = state->layout->view.keepers[keeper];
    XrtManagedPending pending = {0};
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_managed_prepare(state->keeper_ops, sizeof(ModuleKeeper), &pending);
    if (status == XRT_MANAGED_OK) {
        for (uint32_t n = 0; n < row.slot_count; ++n) {
            _Atomic(uint32_t) *holders = &state->holders[state->layout->view.kept_slots[row.first_slot + n]];
            XR_UNUSED const uint32_t before = atomic_fetch_add_explicit(holders, 1, memory_order_relaxed);
            XRT_PROVEN(before && before < UINT32_MAX / 2, "whoever keeps members for others keeps them itself");
        }
        ((ModuleKeeper *)pending.value)->state = state;
        ((ModuleKeeper *)pending.value)->keeper = keeper;
        status = xrt_managed_commit(&pending, &made);
    }
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source_id);
    return made;
}
