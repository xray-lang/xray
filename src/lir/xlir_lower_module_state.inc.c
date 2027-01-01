/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_module_state.inc.c - Module initialization order and slot layout
 *
 * KEY CONCEPT:
 *   The first publication of each slot belongs to its declaring initializer.
 */
/* The module slot whose place, or a reference to it, VALUE is. */
static uint32_t lower_module_slot(const Lower *c, uint32_t function, uint32_t value) {
    const XrXirFunction *f = &c->source->functions[function];
    const XrXirInstruction *place = lower_place_definition(f, xr_xir_borrowed_binding(f, value));
    return place && place->op == XR_XIR_SLOT_PLACE ? (uint32_t)place->immediate : UINT32_MAX;
}

static void lower_modules_free(Lower *c) {
    lower_class_calls_free(c);
    xr_free(c->error_types);
    xr_free(c->error_parts);
    xr_free(c->class_types);
    xr_free(c->task_workers);
    xr_compile_resources_free(c->iterators.waits);
    xr_free(c->channel_answers);
    xr_free(c->constructed_types);
    xr_compile_resources_free(c->view_flags);
    xr_free(c->constructed_cells);
    xr_free(c->box_types);
    xr_free(c->constructed_frames);
    xr_free(c->type_cycles);
    xr_free(c->slot_places);
    xr_free(c->state_slots);
    xr_free((void *)c->state_layout.modules);
    xr_free((void *)c->state_layout.dependencies);
    xr_free((void *)c->state_layout.slots);
    xr_free((void *)c->state_layout.keepers);
    xr_free((void *)c->state_layout.kept_slots);
    lower_keepers_free(c->keepers);
    xr_free(c->state_required);
    xr_free(c->module_order);
    xr_free(c->active_modules);
    xr_free(c->initializer_owner);
    xr_free(c->initializer_errors);
}
static bool lower_modules(Lower *c, const XrXirCompileContext *context) {
    const XrXirDeclarations *d = c->source->declarations;
    c->module_order = lower_alloc(c, d->module_count, sizeof(*c->module_order));
    c->active_modules = lower_alloc(c, d->module_count, 1);
    c->initializer_owner = lower_alloc(c, c->source->function_count, sizeof(*c->initializer_owner));
    if (!c->module_order || !c->active_modules || !c->initializer_owner)
        return false;
    for (uint32_t f = 0; f < c->source->function_count; ++f) c->initializer_owner[f] = UINT32_MAX;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        uint32_t init = d->modules[m].initializer;
        if (init >= c->source->function_count || c->initializer_owner[init] != UINT32_MAX) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked module initializer ownership");
            return false;
        }
        if (d->modules[m].storage != XR_XIR_MODULE_FRESH_STORAGE)
            return lower_unsupported(c, "module initializer or receiving storage");
        c->initializer_owner[init] = m;
    }
    XrXirStatus status = xr_xir_compile_declarations_active(context, d, c->module_order,
        c->active_modules, &c->initialization_count);
    if (status != XR_XIR_OK) {
        /* Ordering validates the dependency graph and allocates its workspace.
         * A failed allocation must never look like a source feature rejection. */
        if (status == XR_XIR_OUT_OF_MEMORY || status == XR_XIR_MEMORY_LIMIT || status == XR_XIR_BUDGET)
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate module initialization order");
        else
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked module initialization order");
        return false;
    }
    return true;
}
/* The receiving LIR owner copies the layout after declaration slots have
 * been assigned their canonical payload sizes and dense physical ordinals. */
static bool lower_state_layout(Lower *c, const XrXirCompileContext *context) {
    const XrXirDeclarations *d = c->source->declarations;
    if (!d->slot_count) return true;
    if (!lower_keepers_find(c, context)) return false;
    c->state_slots = lower_alloc(c, d->slot_count, sizeof(*c->state_slots));
    XrLirStateSlot *slots = lower_alloc(c, d->slot_count, sizeof(*slots));
    c->state_layout.slots = slots;
    if (!c->state_slots || !slots) return false;
    uint64_t end = 0;
    uint32_t alignment = 1;
    for (uint32_t s = 0; s < d->slot_count; ++s) {
        c->state_slots[s] = UINT32_MAX;
        const XrXirSlot *slot = &d->slots[s];
        if (!c->active_modules[slot->module]) continue;
        XrXirType type = slot->type;
        if (!lower_receive_type(c, type)) return false;
        XrLirStateSlot physical = {.module = slot->module, .payload = lower_type(c, type),
            .mutable = slot->mutable != 0, .released = lower_slot_released(c, s),
            .array_element = lower_array_element(c, type)};
        if (!xr_lir_internal_state_payload(c->module, physical.payload, &physical.size, &physical.alignment)) {
            XrLirSource source = lower_slot_source(c, s);
            lower_error_source(c, XR_LIR_UNSUPPORTED,
                "module slot payload type is not supported by LIR lowering yet", &source);
            return false;
        }
        uint64_t padding = (physical.alignment - end % physical.alignment) % physical.alignment;
        if (end > UINT64_MAX - padding || end + padding > UINT64_MAX - physical.size) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "module payload size overflow");
            return false;
        }
        physical.offset = end + padding;
        end = physical.offset + physical.size;
        if (physical.alignment > alignment) alignment = physical.alignment;
        c->state_slots[s] = c->state_layout.slot_count;
        slots[c->state_layout.slot_count++] = physical;
    }
    if (!c->state_layout.slot_count) return true;
    uint64_t padding = (alignment - end % alignment) % alignment;
    if (end > UINT64_MAX - padding) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "aligned module payload size overflow");
        return false;
    }
    c->state_layout.payload_size = end + padding;
    c->state_layout.payload_alignment = alignment;
    XrLirStateModule *modules = lower_alloc(c, d->module_count, sizeof(*modules));
    c->state_layout.modules = modules;
    c->state_layout.module_count = d->module_count;
    if (!modules) return false;
    uint64_t dependencies = 0;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        modules[m].first_dependency = (uint32_t)dependencies;
        dependencies += d->modules[m].dependency_count;
        if (dependencies > UINT32_MAX) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "module dependency count overflow");
            return false;
        }
        modules[m].dependency_count = d->modules[m].dependency_count;
    }
    c->state_layout.dependency_count = (uint32_t)dependencies;
    uint32_t *targets = lower_alloc(c, (size_t)dependencies, sizeof(*targets));
    c->state_layout.dependencies = targets;
    if (dependencies && !targets) return false;
    for (uint32_t m = 0; m < d->module_count; ++m)
        if (modules[m].dependency_count)
            memcpy(targets + modules[m].first_dependency, d->modules[m].dependencies,
                (size_t)modules[m].dependency_count * sizeof(*targets));
    return lower_keepers_layout(c);
}

/* Finds the place through which each slot gets its first value. */
static bool lower_state_publications(Lower *c) {
    const XrXirDeclarations *d = c->source->declarations;
    if (!c->state_layout.slot_count) return true;
    c->slot_places = lower_alloc(c, d->slot_count, sizeof(*c->slot_places));
    if (!c->slot_places) return false;
    for (uint32_t s = 0; s < d->slot_count; ++s) c->slot_places[s] = UINT32_MAX;
    for (uint32_t m = 0; m < c->initialization_count; ++m) {
        uint32_t module = c->module_order[m], init = d->modules[module].initializer;
        const XrXirFunction *function = &c->source->functions[init];
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (op->op != XR_XIR_PLACE_INIT) continue;
            c->function = init;
            c->instruction = i;
            uint32_t slot = lower_module_slot(c, init, op->args[0]);
            if (slot == UINT32_MAX || d->slots[slot].module != module || c->slot_places[slot] != UINT32_MAX)
                return lower_unsupported(c, "module slot publication owner");
            c->slot_places[slot] = op->args[0];
        }
    }
    for (uint32_t s = 0; s < d->slot_count; ++s)
        if (c->state_slots[s] != UINT32_MAX && c->slot_places[s] == UINT32_MAX)
            return lower_unsupported(c, "module slot without publication");
    return lower_storage_closures(c);
}
