/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_storage_passed_runs.inc.c - Writes of closures that a call may run
 *
 * KEY CONCEPT:
 *   A closure that an unknown function got inside a call may run any number of
 *   times before the call returns. Each run finds in a captured variable what it
 *   held at the call or what an earlier run left there. After the call the
 *   variable holds the same, so both places read one value.
 */
enum {
    STORAGE_ANY_AGE = (1u << XIR_STORAGE_RECENT) | (1u << XIR_STORAGE_HISTORICAL)
};

static bool storage_function_type(const XirStorageFlow *flow, XrXirType type) {
    const XrXirTypes *types = xir_execution_types(flow->execution);
    return xr_xir_type_is_callable(types, type) && !xr_xir_type_is_c_callable(types, type);
}

/* What the closure captured, as the function that makes the call names it. A
 * closure that another run built names it through the application of that run. */
static XrXirStatus storage_passed_capture(XirStorageFlow *flow, const XirExecutionSite *site,
                                          uint32_t parameter, XirExecutionArgument *actual) {
    XrXirStatus status = xir_execution_argument(flow->execution, site, parameter, actual);
    if (status != XR_XIR_OK)
        return status;
    if (actual->function != site->function ||
        actual->environment != XIR_EXECUTION_CURRENT_ENVIRONMENT) {
        if (actual->environment >= XIR_EXECUTION_UNKNOWN_ENVIRONMENT)
            return XR_XIR_UNRESOLVED;
        uint32_t remainder = flow->request_remainder;
        XirStorageReference local;
        status = storage_local_reference(
            flow, site->function,
            (XirStorageReference) {actual->function, actual->value, actual->environment},
            actual->cell, &local);
        flow->request_remainder = remainder;
        if (status != XR_XIR_OK)
            return status;
        actual->function = local.function;
        actual->value = local.value;
        actual->environment = XIR_EXECUTION_CURRENT_ENVIRONMENT;
    }
    actual->caller_handle = actual->value;
    return XR_XIR_OK;
}

/* A closure whose captures belong to a call that has ended came through a
 * return or a stored place, and was checked there. */
static XrXirStatus storage_import_passed_run(void *opaque, const XirExecutionSite *site) {
    XirStorageFlow *flow = opaque;
    if (site->function >= flow->view.function_count)
        return flow->status = XR_XIR_BAD_STRUCTURE;
    for (uint32_t p = 0; p < site->argument_count && storage_step(flow); ++p) {
        XirExecutionArgument actual = {0};
        XrXirStatus status = storage_passed_capture(flow, site, p, &actual);
        if (status == XR_XIR_UNRESOLVED && flow->status == XR_XIR_OK)
            return XR_XIR_OK;
        if (status != XR_XIR_OK)
            return flow->status = status;
    }
    return flow->status == XR_XIR_OK ? storage_import_site(flow, site) : flow->status;
}

typedef struct StoragePassedSearch {
    uint32_t reference;
    bool found;
} StoragePassedSearch;

static XrXirStatus storage_passed_search(void *context, const XirExecutionSite *capture) {
    StoragePassedSearch *search = context;
    search->found |= capture->kind == XIR_EXECUTION_CALL && capture->index == search->reference;
    return XR_XIR_OK;
}

/* A formal of this function cannot hold a closure that the function built. */
static bool storage_passed_value_ages(XirStorageFlow *flow, const XirStorageValuePoint *point,
                                      uint32_t closure, uint32_t allocation, uint32_t *ages) {
    uint32_t found = 0, remainder = 0;
    if (storage_occurrence_find(flow, point, closure, allocation, &found, &remainder) != XR_XIR_OK)
        return false;
    *ages |= remainder & ~(uint32_t) XIR_EXECUTION_REMAINDER_PARAMETER ? STORAGE_ANY_AGE : found;
    return true;
}

static bool storage_passed_call_ages(XirStorageFlow *flow, const XirExecutionSite *site,
                                     uint32_t closure, uint32_t allocation, uint32_t *ages) {
    const StorageFunction *row = &flow->rows[site->function];
    XirStorageValuePoint point = {
        .function = site->function, .instruction = site->instruction, .point = XIR_STORAGE_BEFORE};
    StorageOperation operation = row->operations[site->instruction];
    if (operation.op == XR_XIR_CALL_INDIRECT || operation.op == XR_XIR_INVOKE_INDIRECT) {
        point.reference = (XirStorageReference) {site->function, operation.receiver,
                                                 XIR_EXECUTION_CURRENT_ENVIRONMENT};
        if (!storage_passed_value_ages(flow, &point, closure, allocation, ages))
            return false;
    }
    for (uint32_t s = row->site_heads[site->instruction]; s != UINT32_MAX && storage_step(flow);
         s = flow->sites[s].next) {
        XirExecutionSite call = flow->sites[s].site;
        for (uint32_t p = call.capture_count; p < call.argument_count && storage_step(flow); ++p) {
            XirExecutionArgument passed = {0};
            XrXirStatus status = xir_execution_argument(flow->execution, &call, p, &passed);
            if (status == XR_XIR_UNRESOLVED) {
                *ages |= STORAGE_ANY_AGE;
                continue;
            }
            if (status != XR_XIR_OK) {
                flow->status = status;
                return false;
            }
            if (passed.cell || !storage_function_type(flow, passed.type))
                continue;
            point.reference =
                (XirStorageReference) {passed.function, passed.value, passed.environment};
            if (!storage_passed_value_ages(flow, &point, closure, allocation, ages))
                return false;
        }
    }
    return flow->status == XR_XIR_OK;
}

/* A closure that runs during the same call may hold the one that writes. It then
 * brings the closure of the round in which it was built itself. */
static bool storage_passed_holder_ages(XirStorageFlow *flow, const XirExecutionSite *site,
                                       const XirExecutionSite *holder, uint32_t closure,
                                       uint32_t allocation, uint32_t *ages) {
    XirExecutionSite capture = {0};
    flow->status =
        xir_execution_site(flow->execution, XIR_EXECUTION_CALL, holder->reference, &capture);
    if (flow->status != XR_XIR_OK)
        return false;
    bool local = capture.function == site->function && capture.instruction != UINT32_MAX &&
                 holder->capture_environment == XIR_EXECUTION_CURRENT_ENVIRONMENT;
    for (uint32_t p = 0; p < holder->argument_count && storage_step(flow); ++p) {
        XirExecutionArgument held = {0};
        XrXirStatus status = storage_passed_capture(flow, holder, p, &held);
        if (status != XR_XIR_OK) {
            flow->status = status;
            return false;
        }
        if (!storage_function_type(flow, held.cell ? held.payload : held.type))
            continue;
        if (held.cell || !local) {
            uint32_t value = held.cell ? storage_call_input(flow, holder, held.value) : held.value;
            StoragePassedSearch search = {.reference = site->reference};
            bool complete = false;
            if (value == UINT32_MAX)
                return false;
            flow->status = xir_execution_visit_value_captures(
                flow->execution, site->function, value, storage_passed_search, &search, &complete);
            if (flow->status != XR_XIR_OK)
                return false;
            if (search.found)
                *ages |= STORAGE_ANY_AGE;
            continue;
        }
        uint32_t found = 0, built = 0;
        uint32_t parameters = flow->rows[site->function].body->parameter_count;
        XirStorageValuePoint point = {
            site->function,
            capture.instruction,
            {site->function, held.value, XIR_EXECUTION_CURRENT_ENVIRONMENT},
            XIR_STORAGE_BEFORE};
        if (!storage_passed_value_ages(flow, &point, closure, allocation, &found))
            return false;
        if (!found)
            continue;
        if (!storage_passed_call_ages(flow, site, parameters + capture.instruction, allocation,
                                      &built))
            return false;
        *ages |= built == (1u << XIR_STORAGE_RECENT) ? found : STORAGE_ANY_AGE;
    }
    return flow->status == XR_XIR_OK;
}

/* A loop that declares the variable makes a new one in every round. The run
 * writes the newest one if every way in which the call reaches the closure names
 * a closure of this round. */
static bool storage_passed_run_recent(XirStorageFlow *flow, const XirExecutionSite *site,
                                      uint32_t handle, bool *recent) {
    uint32_t allocation = 0;
    *recent = !storage_repeated_cell(flow, site->function, handle, &allocation);
    if (*recent || flow->status != XR_XIR_OK)
        return flow->status == XR_XIR_OK;
    XirExecutionSite capture = {0};
    flow->status =
        xir_execution_site(flow->execution, XIR_EXECUTION_CALL, site->reference, &capture);
    if (flow->status != XR_XIR_OK)
        return false;
    if (capture.function != site->function || capture.instruction == UINT32_MAX ||
        site->capture_environment != XIR_EXECUTION_CURRENT_ENVIRONMENT)
        return true;
    uint32_t closure = flow->rows[site->function].body->parameter_count + capture.instruction;
    uint32_t ages = 0;
    if (!storage_passed_call_ages(flow, site, closure, allocation, &ages))
        return false;
    for (uint32_t s = flow->passed_runs; s != UINT32_MAX && storage_step(flow);
         s = flow->sites[s].next) {
        XirExecutionSite holder = flow->sites[s].site;
        if (holder.function == site->function && holder.instruction == site->instruction &&
            !storage_passed_holder_ages(flow, site, &holder, closure, allocation, &ages))
            return false;
    }
    *recent = ages == (1u << XIR_STORAGE_RECENT);
    return flow->status == XR_XIR_OK;
}

static uint32_t storage_passed_contents(XirStorageFlow *flow, const XirExecutionSite *site,
                                        uint32_t handle, XirStorageFlowBank bank) {
    StorageAddress address;
    if (!storage_address(flow, site->function, handle, &address))
        return UINT32_MAX;
    uint32_t root =
        address.count == 1 ? flow->rows[site->function].address_values[address.first] : handle;
    if (!storage_function_type(flow, storage_payload(flow, site->function, handle)))
        return storage_bank_state(flow, site->function, site->instruction, root, bank);
    bool recent = false;
    if (address.count == 1 && !storage_passed_run_recent(flow, site, root, &recent))
        return UINT32_MAX;
    return storage_point(flow, site->function, site->instruction, root,
                         storage_kind(recent ? STORAGE_DURING : STORAGE_DURING_ANY_AGE, bank),
                         site->order + 1);
}

/* The environment that a captured function value brings along. The contents
 * alone stand in for it while the inventory of points is closed. */
static uint32_t storage_passed_footprint(XirStorageFlow *flow, const XirExecutionSite *site,
                                         XirExecutionArgument actual, uint32_t contents) {
    uint32_t input = actual.cell ? storage_call_input(flow, site, actual.value) : actual.value;
    if (input == UINT32_MAX)
        return UINT32_MAX;
    XirStorageValuePoint use = {site->function,
                                site->instruction,
                                {site->function, input, XIR_EXECUTION_CURRENT_ENVIRONMENT},
                                XIR_STORAGE_BEFORE};
    if (flow->exposure_started && storage_existing_point(flow, use) == UINT32_MAX)
        return contents;
    uint32_t remainder = flow->request_remainder, footprint = UINT32_MAX;
    XrXirStatus status = storage_call_footprint(flow, site, actual, &footprint);
    flow->request_remainder = remainder;
    if (status == XR_XIR_UNRESOLVED && flow->status == XR_XIR_OK)
        return contents;
    if (status != XR_XIR_OK) {
        flow->status = status;
        return UINT32_MAX;
    }
    return contents == actual.value || storage_relation_bank(flow, site->function, contents,
                                                             footprint, XIR_STORAGE_FOOTPRINT)
               ? footprint
               : UINT32_MAX;
}

/* A closure that a call may run finds in the environment of a captured function
 * what the call finds there. */
static bool storage_bind_entry_footprint(XirStorageFlow *flow, const XirExecutionSite *site,
                                         uint32_t p, XirExecutionArgument actual,
                                         uint32_t contents) {
    const StorageFunction *closure = &flow->rows[site->declaration];
    if (closure->footprint_heads[p] == UINT32_MAX)
        return true;
    uint32_t footprint = storage_passed_footprint(flow, site, actual, contents);
    if (footprint == UINT32_MAX)
        return false;
    for (uint32_t l = closure->footprint_heads[p]; l != UINT32_MAX && storage_step(flow);
         l = closure->footprint_inputs[l].next) {
        uint32_t formal = flow->view.inputs[closure->footprint_inputs[l].input].value;
        if (!storage_binding(flow, (XirStorageBinding) {site->declaration, formal, site->function,
                                                        footprint,
                                                        XIR_EXECUTION_CURRENT_ENVIRONMENT}))
            return false;
    }
    return flow->status == XR_XIR_OK;
}

static bool storage_bind_passed_run(XirStorageFlow *flow, uint32_t site_index) {
    XirExecutionSite site = flow->sites[site_index].site;
    const StorageFunction *closure = &flow->rows[site.declaration];
    uint32_t first = flow->view.binding_count;
    for (uint32_t p = 0; p < site.argument_count && storage_step(flow); ++p) {
        XirExecutionArgument actual = {0};
        XrXirStatus status = storage_passed_capture(flow, &site, p, &actual);
        if (status != XR_XIR_OK) {
            flow->status = status;
            return false;
        }
        if (!storage_binding(flow,
                             (XirStorageBinding) {site.declaration, p, site.function, actual.value,
                                                  XIR_EXECUTION_CURRENT_ENVIRONMENT}))
            return false;
        uint32_t contents = actual.value;
        if (actual.cell) {
            contents = storage_passed_contents(flow, &site, actual.value, XIR_STORAGE_CONTENTS);
            if (contents == UINT32_MAX ||
                !storage_binding(flow,
                                 (XirStorageBinding) {site.declaration, closure->content_inputs[p],
                                                      site.function, contents,
                                                      XIR_EXECUTION_CURRENT_ENVIRONMENT}))
                return false;
        }
        if (actual.cell && flow->exposure_started) {
            uint32_t exposure =
                storage_passed_contents(flow, &site, actual.value, XIR_STORAGE_EXPOSURE);
            if (exposure == UINT32_MAX ||
                !storage_binding(flow,
                                 (XirStorageBinding) {site.declaration, closure->exposure_inputs[p],
                                                      site.function, exposure,
                                                      XIR_EXECUTION_CURRENT_ENVIRONMENT}))
                return false;
        }
        if (!storage_bind_entry_footprint(flow, &site, p, actual, contents))
            return false;
    }
    if (flow->status != XR_XIR_OK ||
        !storage_replace_bindings(flow, flow->sites[site_index].applications[0], first))
        return false;
    flow->sites[site_index].bindings_ready = true;
    return true;
}

/* Only a caller that sees a panic sees what a run left that panicked. The
 * closure checked each value where it wrote it, so whatever else its own callees
 * may have stored there needs no name here. */
static bool storage_apply_passed_runs(XirStorageFlow *flow, uint32_t function, StorageState state) {
    if (flow->passed_runs == UINT32_MAX ||
        !storage_function_type(flow, storage_payload(flow, function, state.handle)))
        return true;
    XirStorageFlowBank bank = storage_bank(state);
    uint32_t outcomes = storage_base_kind(state) == 4 ? 3 : 2;
    for (uint32_t s = flow->passed_runs; s != UINT32_MAX && storage_step(flow);
         s = flow->sites[s].next) {
        StorageExecution record = flow->sites[s];
        XirExecutionSite site = record.site;
        if (site.function != function || site.instruction != state.point ||
            site.order + 1 != state.order)
            continue;
        for (uint32_t p = 0; p < site.argument_count && storage_step(flow); ++p) {
            XirExecutionArgument actual = {0};
            XrXirStatus status = storage_passed_capture(flow, &site, p, &actual);
            if (status != XR_XIR_OK) {
                flow->status = status;
                return false;
            }
            if (!actual.cell)
                continue;
            StorageAddress address;
            if (!storage_address(flow, function, actual.value, &address))
                return false;
            bool names = false;
            for (uint32_t a = 0; a < address.count; ++a)
                names |= flow->rows[function].address_values[address.first + a] == state.handle;
            for (uint32_t o = 0; names && o < outcomes; ++o) {
                uint32_t exit = flow->rows[site.declaration].body->instruction_count + o;
                uint32_t source = storage_bank_state(flow, site.declaration, exit, p, bank);
                if (source == UINT32_MAX ||
                    !storage_cross(flow,
                                   (XirStorageCrossFlow) {site.declaration, source, function,
                                                          state.value, record.applications[0], bank,
                                                          bank == XIR_STORAGE_CONTENTS}))
                    return false;
            }
        }
    }
    return flow->status == XR_XIR_OK;
}
