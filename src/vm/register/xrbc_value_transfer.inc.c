/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_transfer.inc.c - Typed SSA operations in the existing scope CFG
 *
 * KEY CONCEPT:
 *   Authentic homes carry the verified owning facts. Ordinary bank definitions,
 *   State provenance and lexical scopes still pass the bytecode CFG receiver.
 */
static bool rbc_value_flow_read(RbcStringAdmission *state, const XrRbcValueCode *code,
    uint32_t value, RbcValueEdgeState *output) {
    if (!rbc_value_id(code,value)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    if (rbc_value_slice(state->module,code,value)) {
        /* Only the authentic shared producer grants this logical loan. The
         * receiving CFG transports its natural type, not another lifetime. */
        *output=(RbcValueEdgeState){.value={0,RBC_SLICE_BORROWED}};
        return true;
    }
    if (rbc_value_cell(state->module,code,value,false)) {
        /* The sealed producer already checked lexical Cell availability.
         * This receiver transports its complete borrowed identity only. */
        *output=(RbcValueEdgeState){.value={0,RBC_BITS}}; return true;
    }
    if (rbc_value_function(state->module,code,value,false)) {
        RbcFunctionFlow *functions=rbc_function_liveness(state);
        if (!functions) return false;
        /* A legal outer BIND may outlive the source's logical scope while its
         * activation storage remains valid. Read this value's own capability. */
        RbcFunctionFlow live=functions[value];
        if (!live.storage || !rbc_scope_contains(rbc_function_scopes(state->module,state->function),
                live.scope,rbc_scope_current(state))) return false;
        *output=(RbcValueEdgeState){.value={rbc_value_signature(state->module,code,value),RBC_FUNCTION},
            .scope=live.storage, .worker_function=live.worker_function};
        return true;
    }
    const XrLirHomeBinding *binding=rbc_value_binding(code,value);
    bool state_cap=rbc_value_binding_state_cap(code,value);
    if ((home && (home->owner_count || (home->type && code->locations[value].kind==XR_RBC_VALUE_NOWHERE))) ||
        (binding && !state_cap)) { *output=(RbcValueEdgeState){0}; return true; }
    XrRbcValueLocation location=code->locations[value];
    if (location.kind==XR_RBC_VALUE_AGGREGATE) {
        if (location.index>=state->function->aggregate_value_count || !state->aggregates[location.index]) return false;
        *output=(RbcValueEdgeState){.value={0,RBC_BITS}}; return true;
    }
    if (!rbc_value_location_valid(state->function,location)) return false;
    *output=(RbcValueEdgeState){0};
    if (location.kind==XR_RBC_VALUE_SPILL) output->value=state->spills[location.index];
    else {
        output->value=(RbcSpillState){state->origin[location.index],state->state[location.index]};
        const uint32_t *scopes=rbc_scope_state(state);
        if (scopes) output->scope=scopes[location.index+1];
    }
    return output->value.state!=RBC_EMPTY;
}
static bool rbc_value_flow_write(RbcStringAdmission *state, const XrRbcValueCode *code,
    uint32_t value, RbcValueEdgeState incoming) {
    if (!rbc_value_id(code,value)) return false;
    const XrLirValueHome *home=rbc_value_home(code,value);
    if (rbc_value_slice(state->module,code,value)) return incoming.value.state==RBC_SLICE_BORROWED;
    if (rbc_value_function(state->module,code,value,false)) {
        RbcFunctionFlow *functions=rbc_function_liveness(state);
        if (!functions || !incoming.scope || incoming.scope>3) return false;
        functions[value]=(RbcFunctionFlow){.scope=rbc_scope_current(state), .storage=(uint8_t)incoming.scope,
            .worker_function=incoming.worker_function};
        return true;
    }
    const XrLirHomeBinding *binding=rbc_value_binding(code,value);
    bool state_cap=rbc_value_binding_state_cap(code,value);
    if ((home && (home->owner_count || (home->type && code->locations[value].kind==XR_RBC_VALUE_NOWHERE))) ||
        (binding && !state_cap)) return true;
    XrRbcValueLocation location=code->locations[value];
    if (location.kind==XR_RBC_VALUE_AGGREGATE) {
        if (location.index>=state->function->aggregate_value_count) return false;
        state->aggregates[location.index]=1; return true;
    }
    if (!rbc_value_location_valid(state->function,location)) return false;
    if (location.kind==XR_RBC_VALUE_SPILL) { state->spills[location.index]=incoming.value; return true; }
    uint32_t index=location.index;
    XrRbcRegisterKind kind=rbc_register_kind(state->function,index);
    bool accepted=incoming.value.state==RBC_BITS ? rbc_bits_destination(state,index) :
        incoming.value.state==RBC_STATE_REFERENCE ? kind==XR_RBC_STATE_REF :
        incoming.value.state==RBC_STATE_BORROWED ? kind==XR_RBC_STATE || kind==XR_RBC_CALL_WINDOW :
        rbc_function_state(incoming.value.state) ? kind==XR_RBC_FUNCTION || kind==XR_RBC_CALL_WINDOW : false;
    if (!accepted || state->state[index]==RBC_STRING_OWNED || state->state[index]==RBC_CELL_OWNED) return false;
    state->state[index]=incoming.value.state; state->origin[index]=incoming.value.origin;
    uint32_t *scopes=rbc_scope_state(state);
    if (scopes) scopes[index+1]=incoming.scope;
    return true;
}
static bool rbc_value_flow_bits(RbcStringAdmission *state, const XrRbcValueCode *code, uint32_t value) {
    RbcValueEdgeState incoming;
    return rbc_value_flow_read(state,code,value,&incoming) && incoming.value.state==RBC_BITS;
}
static bool rbc_value_flow_reference(RbcStringAdmission *state, const XrRbcValueCode *code,
    uint32_t value, XrtValueKind kind, bool write) {
    RbcValueEdgeState incoming;
    return rbc_value_flow_read(state,code,value,&incoming) && incoming.value.state==RBC_STATE_REFERENCE &&
        xr_rbc_state_kind(state->module,incoming.value.origin)==(uint32_t)kind &&
        (!write || (incoming.value.origin&1u));
}
static bool rbc_value_flow_binding(RbcStringAdmission *state,const XrRbcValueCode *code,uint32_t value,bool write) {
    const XrLirHomeBinding *binding=rbc_value_binding(code,value);
    if (!binding) return false;
    if (binding->kind==XR_LIR_HOME_BINDING_CELL_BORROW) binding=rbc_value_binding(code,binding->source);
    if (!binding) return false;
    if (binding->kind!=XR_LIR_HOME_BINDING_STATE_BORROW) return true;
    XrtValueKind kind = rbc_value_kind(state->module, code, value);
    if (kind == XRT_VALUE_CLASS) {
        RbcValueEdgeState source;
        return rbc_value_flow_read(state, code, binding->source, &source) && source.value.state == RBC_STATE_REFERENCE &&
            source.value.origin == ((binding->type << 1) | 1u);
    }
    return rbc_value_flow_reference(state,code,binding->source,kind,write);
}
static bool rbc_value_array_transfer(RbcStringAdmission *state,const XrRbcValueCode *code,XrRbcValueAccess access) {
    const uint32_t *args=rbc_value_arguments(code,access);
    bool create=access.index==XR_LIR_ARRAY_OP_NEW;
    XrtValueKind kind=rbc_value_kind(state->module,code,create ? access.result : access.count ? args[0] : 0);
    if (xrt_value_kind_is_task_array(kind)) {
        /* An Array retains each element, so a borrowed handle may join it. */
        if (access.index==XR_LIR_ARRAY_OP_PUSH) {
            uint32_t item=code->locations[args[1]].index;
            return rbc_task_state(state->state[item]) && rbc_value_flow_binding(state,code,args[0],true);
        }
        if (create) {
            for (uint32_t p=0; p<access.count; ++p)
                if (!rbc_task_state(state->state[code->locations[args[p]].index])) return false;
        } else if (access.index==XR_LIR_ARRAY_OP_GET || access.index==XR_LIR_ARRAY_OP_TASK_FIRST ||
            access.index==XR_LIR_ARRAY_OP_TASK_ALL_I64) {
            RbcValueEdgeState array;
            uint32_t slot=code->locations[access.result].index;
            if (state->state[slot]!=RBC_EMPTY || !rbc_value_flow_read(state,code,args[0],&array) ||
                (access.index==XR_LIR_ARRAY_OP_GET && !rbc_value_flow_bits(state,code,args[1]))) return false;
            state->state[slot]=RBC_TASK_OWNED;
            return true;
        }
    }
    if (xr_lir_array_binding_update((XrLirArrayOperation)access.index)) {
        if (!rbc_value_flow_binding(state,code,args[0],true)) return false;
        for (uint32_t p=1;p<access.count;++p) {
            RbcValueEdgeState input; if (!rbc_value_flow_read(state,code,args[p],&input)) return false;
        }
        return true;
    }
    for (uint32_t p=0;p<access.count;++p) {
        RbcValueEdgeState input; if (!rbc_value_flow_read(state,code,args[p],&input)) return false;
    }
    return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
}
static bool rbc_value_map_transfer(RbcStringAdmission *state,const XrRbcValueCode *code,XrRbcValueAccess access) {
    const uint32_t *args=rbc_value_arguments(code,access);
    bool mutate=access.index==XR_LIR_MAP_OP_SET || access.index==XR_LIR_MAP_OP_REMOVE || access.index==XR_LIR_MAP_OP_CLEAR;
    uint32_t first=0;
    if (mutate) {
        if (!rbc_value_flow_binding(state,code,args[0],true)) return false;
        first=1;
    }
    for (uint32_t p=first;p<access.count;++p) {
        RbcValueEdgeState input;
        if (!rbc_value_flow_read(state,code,args[p],&input)) return false;
    }
    return !access.result || rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
}
static bool rbc_value_set_transfer(RbcStringAdmission *state,const XrRbcValueCode *code,XrRbcValueAccess access) {
    const uint32_t *args=rbc_value_arguments(code,access);
    bool mutate=access.index==XR_LIR_SET_ADD || access.index==XR_LIR_SET_REMOVE || access.index==XR_LIR_SET_CLEAR;
    uint32_t first=0;
    if (mutate) {
        if (!rbc_value_flow_binding(state,code,args[0],true)) return false;
        first=1;
    }
    for (uint32_t p=first;p<access.count;++p) {
        RbcValueEdgeState input;
        if (!rbc_value_flow_read(state,code,args[p],&input)) return false;
    }
    return !access.result || rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
}
static bool rbc_value_transfer(RbcStringAdmission *state, uint32_t index) {
    const XrRbcValueCode *code=rbc_value_code(state->module,state->function);
    if (!code || !code->accesses || index>=code->access_count) return false;
    XrRbcValueAccess access=code->accesses[index];
    RbcValueEdgeState incoming={0};
    switch (access.operation) {
    /* The landing released every owner; the frame keeps no register owner. */
    case XR_RBC_VALUE_FAIL_RETURN:
        if (rbc_scope_current(state)) return false;
        for (uint32_t r=0;r<state->function->register_count;++r)
            if (state->state[r]==RBC_STRING_OWNED || state->state[r]==RBC_CELL_OWNED ||
                state->state[r]==RBC_TASK_OWNED || state->state[r]==RBC_TASK_TRACKED ||
                state->state[r]==RBC_VIEW_FRAME || state->state[r]==RBC_VIEW_CELL ||
                state->state[r]==RBC_VIEW_SLICE || state->state[r]==RBC_VIEW_RETURNED) return false;
        return true;
    case XR_RBC_VALUE_ERROR_IS: case XR_RBC_VALUE_ERROR_NARROW:
    case XR_RBC_VALUE_ERROR_SNAPSHOT: case XR_RBC_VALUE_TASK_ERROR_EXACT:
        if (!rbc_value_flow_read(state,code,access.source,&incoming)) return false;
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_TASK_TIMEOUT_I64: case XR_RBC_VALUE_TASK_TIMEOUT_ERROR: {
        uint32_t slot=code->locations[access.source].index;
        if (!rbc_task_state(state->state[slot]) || !rbc_value_flow_bits(state,code,access.other)) return false;
        if (access.operation==XR_RBC_VALUE_TASK_TIMEOUT_ERROR) {
            uint32_t type=rbc_typed_timeout_shape(xr_rbc_module_value_image(state->module),
                rbc_value_home(code,access.result)->type,access.index,NULL,NULL);
            if (!type || type!=state->origin[slot]) return false;
        }
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_SCOPE_ERROR:
        if (state->state[access.window] != RBC_BITS) return false;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_TASK_ERROR: {
        /* Only the task its go named carries that worker's business error. */
        uint32_t slot = code->locations[access.source].index;
        if (state->state[slot] != RBC_TASK_OWNED || !state->origin[slot] ||
            state->origin[slot] != rbc_value_home(code, access.result)->type ||
            !rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = 0;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_TASK_POLL: {
        uint32_t slot = code->locations[access.source].index;
        if (rbc_register_kind(state->function, slot) == XR_RBC_TASK_AGGREGATE) {
            const XrtValueImage *image = xr_rbc_module_value_image(state->module);
            const XrtValueImageType *option = &image->types[rbc_value_home(code, access.result)->type - 1];
            const XrtValueImageType *result = &image->types[option->nullable_element - 1];
            if (state->state[slot] != RBC_TASK_OWNED ||
                state->origin[slot] != image->slots[result->first_field].type) return false;
        } else if (!rbc_task_error_matches(state, slot, access.index)) return false;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_PARALLEL_PLAN_LIMIT:
        return rbc_value_flow_bits(state, code, access.source) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_PARALLEL_PLAN_RANGE: case XR_RBC_VALUE_PARALLEL_PLAN_REDUCE:
    case XR_RBC_VALUE_PARALLEL_PLAN_MAP: {
        const uint32_t *args = code->arguments + access.first;
        if (!rbc_value_flow_read(state, code, args[0], &incoming)) return false;
        uint32_t first_callback = access.operation == XR_RBC_VALUE_PARALLEL_PLAN_REDUCE ? 5 : 4;
        for (uint32_t p = 1; p < first_callback; ++p)
            if (!rbc_value_flow_bits(state, code, args[p])) return false;
        for (uint32_t p = first_callback; p < access.count; ++p)
            if (!rbc_value_flow_read(state, code, args[p], &incoming)) return false;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_PARALLEL_MAP_INTO: case XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO: {
        bool plan = access.operation == XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO;
        const uint32_t *args = code->arguments + access.first;
        if (plan && !rbc_value_flow_read(state, code, args[0], &incoming)) return false;
        uint32_t callback = plan ? 4 : 3;
        for (uint32_t p = plan ? 1u : 0u; p < callback; ++p)
            if (!rbc_value_flow_bits(state, code, args[p])) return false;
        return rbc_value_flow_read(state, code, args[callback], &incoming) &&
            rbc_value_flow_binding(state, code, args[callback + 1], true);
    }
    case XR_RBC_VALUE_PARALLEL_RANGE: case XR_RBC_VALUE_PARALLEL_MAP: case XR_RBC_VALUE_PARALLEL_REDUCE: {
        const uint32_t *args = code->arguments + access.first;
        uint32_t words = access.operation == XR_RBC_VALUE_PARALLEL_REDUCE ? 4 : 3;
        for (uint32_t p = 0; p < words; ++p)
            if (!rbc_value_flow_bits(state, code, args[p])) return false;
        for (uint32_t p = words; p < access.count; ++p)
            if (!rbc_value_flow_read(state, code, args[p], &incoming)) return false;
        return
            (!access.result || rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}}));
    }
    case XR_RBC_VALUE_CHANNEL_SELECT:
        for (uint32_t p = 0; p < access.count; ++p)
            if (!rbc_value_flow_read(state, code, code->arguments[access.first + p], &incoming)) return false;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT: case XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT:
    case XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD:
    case XR_RBC_VALUE_CHANNEL_SEND_GUARD: case XR_RBC_VALUE_CHANNEL_SEND: case XR_RBC_VALUE_CHANNEL_RECV: case XR_RBC_VALUE_CHANNEL_RECV_OR:
    case XR_RBC_VALUE_ATOMIC_TOGGLE: case XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE:
    case XR_RBC_VALUE_ATOMIC_FETCH_ADD: case XR_RBC_VALUE_ATOMIC_FETCH_SUB: case XR_RBC_VALUE_ATOMIC_SWAP:
    case XR_RBC_VALUE_ATOMIC_NEW: case XR_RBC_VALUE_ATOMIC_LOAD: case XR_RBC_VALUE_ATOMIC_STORE:
    case XR_RBC_VALUE_GENERATOR_YIELD: case XR_RBC_VALUE_ITERATOR_HAS_NEXT: case XR_RBC_VALUE_ITERATOR_NEXT:
    case XR_RBC_VALUE_ITERATOR_NTH: case XR_RBC_VALUE_ITERATOR_CLOSE:
    case XR_RBC_VALUE_CHANNEL_NEW: case XR_RBC_VALUE_CHANNEL_TRY_SEND: case XR_RBC_VALUE_CHANNEL_TRY_RECV:
    case XR_RBC_VALUE_CHANNEL_CAPACITY: case XR_RBC_VALUE_CHANNEL_IS_CLOSED: case XR_RBC_VALUE_CHANNEL_CLOSE: {
        XrtValueKind element = xrt_value_channel_element(rbc_value_kind(state->module, code, access.source), true);
        bool managed_message = element == XRT_VALUE_STRING || element == XRT_VALUE_ARRAY_U8;
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            (!access.other || (managed_message ? rbc_value_flow_read(state,code,access.other,&incoming) :
                rbc_value_flow_bits(state,code,access.other))) &&
            (access.operation!=XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE || rbc_value_flow_bits(state,code,code->arguments[access.first])) &&
            (access.operation!=XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT || rbc_value_flow_bits(state,code,access.index)) &&
            (!access.result || rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}}));
    }
    case XR_RBC_VALUE_TASK_STRING_RESULT: case XR_RBC_VALUE_TASK_ARRAY_RESULT: case XR_RBC_VALUE_TASK_CAPTURE_RESULT:
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_CHANNEL_PRODUCE:
        return rbc_value_flow_bits(state, code, access.source) && rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_CHANNEL_MERGE: {
        const uint32_t *args = rbc_value_arguments(code, access);
        for (uint32_t p = 0; p < access.count; ++p) if (!rbc_value_flow_read(state, code, args[p], &incoming)) return false;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_STRING_RUNES:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_GENERATOR_NEW: {
        const uint32_t *args = rbc_value_arguments(code, access);
        for (uint32_t p = 0; p < access.count; ++p) {
            if (rbc_value_kind(state->module,code,args[p]) == XRT_VALUE_STRING) {
                if (!rbc_value_flow_read(state, code, args[p], &incoming)) return false;
            } else if (!rbc_value_flow_bits(state, code, args[p])) return false;
        }
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_TASK_OWNER_SPAWN: {
        uint32_t slot=code->locations[access.result].index;
        if (state->state[slot]!=RBC_EMPTY) return false;
        const XrRbcValueCode *worker=xr_rbc_module_value_code(state->module,access.index);
        if (worker && worker->task_parameter_errors && access.window) return false;
        const uint32_t *args = rbc_value_arguments(code, access);
        for (uint32_t p = 0; p < access.count; ++p) {
            if (rbc_task_argument(state->module, code, args[p])) {
                if (!rbc_value_flow_read(state, code, args[p], &incoming) ||
                    (rbc_value_kind(state->module, code, args[p]) == XRT_VALUE_FUNCTION &&
                     !incoming.worker_function)) return false;
            } else if (code->locations[args[p]].kind == XR_RBC_VALUE_REGISTER &&
                xr_rbc_task_handle(rbc_register_kind(state->function, code->locations[args[p]].index))) {
                if (!rbc_task_error_matches(state, code->locations[args[p]].index,
                    rbc_task_formal_error(worker, p))) return false;
            } else if (!rbc_value_flow_bits(state, code, args[p])) return false;
        }
        state->state[slot]=RBC_TASK_OWNED;
        /* An aggregate spawn is non-throwing. Track its exact success row instead. */
        state->origin[slot] = rbc_register_kind(state->function, slot) == XR_RBC_TASK_AGGREGATE ?
            rbc_result_value_type(worker) : worker ? worker->error_type : 0;
        return true;
    }
    case XR_RBC_VALUE_ARRAY_HELD_DROP:
    case XR_RBC_VALUE_ARRAY_HOLD: case XR_RBC_VALUE_ARRAY_UNHOLD: case XR_RBC_VALUE_ARRAY_HELD_WRITE: {
        uint32_t view=access.window;
        if (view>=state->function->register_count || rbc_register_kind(state->function,view)!=XR_RBC_BITS)
            return false;
        uint8_t held=rbc_value_kind(state->module,code,access.source)==XRT_VALUE_ARRAY_U8 ? RBC_HELD_BYTE : RBC_HELD_WIDE;
        if (access.operation==XR_RBC_VALUE_ARRAY_HELD_WRITE) return state->state[view]==held;
        if (access.operation==XR_RBC_VALUE_ARRAY_HELD_DROP) {
            if (state->state[view]!=held || !rbc_value_flow_read(state,code,access.source,&incoming)) return false;
            state->state[view]=RBC_EMPTY;
            return true;
        }
        if (!rbc_value_flow_read(state,code,access.source,&incoming) ||
            !rbc_value_flow_write(state,code,access.result,incoming)) return false;
        if (access.operation==XR_RBC_VALUE_ARRAY_UNHOLD) {
            if (state->state[view]!=held) return false;
            state->state[view]=RBC_EMPTY;
            return true;
        }
        if (!rbc_bits_destination(state,view)) return false;
        state->state[view]=held;
        return true;
    }
    case XR_RBC_VALUE_MAP_LITERAL:
        for (uint32_t p=0; p<access.count; ++p)
            if (!rbc_value_flow_read(state,code,code->arguments[access.first+p],&incoming)) return false;
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_CELL: {
        const XrLirHomeEvent *event=&code->homes->events[access.index-1];
        if (event->kind==XR_LIR_OWNERSHIP_RELEASE) return true;
        if (event->kind==XR_LIR_OWNERSHIP_CELL_VALUE || event->kind==XR_LIR_OWNERSHIP_CELL_SCOPE_EXIT) {
            if (access.source && !rbc_value_flow_read(state,code,access.source,&incoming)) return false;
            if (access.other && !rbc_callable_scope_transfer(state,(XrRbcAggregateAccess){
                .operation=event->kind==XR_LIR_OWNERSHIP_CELL_SCOPE_EXIT ? XR_RBC_FUNCTION_SCOPE_LEAVE : XR_RBC_FUNCTION_BIND,
                .destination=access.other})) return false;
            return !access.result || rbc_value_flow_write(state,code,access.result,incoming);
        }
        if (event->cell_operation==XR_LIR_CELL_OP_NEW)
            return rbc_value_flow_read(state,code,access.source,&incoming);
        if (!rbc_value_flow_read(state,code,access.source,&incoming)) return false;
        if (event->cell_operation==XR_LIR_CELL_OP_WRITE)
            return rbc_value_flow_read(state,code,access.other,&incoming);
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    }
    case XR_RBC_VALUE_STRING_APPEND_OWNED:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_read(state,code,access.other,&incoming) &&
            rbc_value_flow_write(state,code,access.result,incoming);
    case XR_RBC_VALUE_STRING_APPEND_BINDING:
        return rbc_value_flow_binding(state,code,access.source,true) &&
            rbc_value_flow_read(state,code,access.other,&incoming);
    case XR_RBC_VALUE_SLICE: {
        if (access.index==XR_LIR_SLICE_OP_CLEANUP) return true;
        const uint32_t *args=rbc_value_arguments(code,access);
        if (access.index == XR_LIR_SLICE_OP_BUFFER_MUT_NEW) {
            if (!rbc_value_flow_read(state, code, args[0], &incoming) ||
                !rbc_value_flow_read(state, code, args[1], &incoming) ||
                !rbc_value_flow_bits(state, code, args[2])) return false;
        } else if (access.index==XR_LIR_SLICE_OP_BUFFER_NEW) {
            if (!rbc_value_flow_read(state, code, args[0], &incoming)) return false;
        } else if (access.index==XR_LIR_SLICE_OP_NEW || access.index==XR_LIR_SLICE_OP_MUT_NEW) {
            bool string=rbc_value_slice_string(access);
            bool binding;
            if (access.source==XR_LIR_STATE_REF) {
                XrtValueKind kind=rbc_value_kind(state->module,code,access.result);
                binding=rbc_value_flow_reference(state,code,args[0],
                    string ? XRT_VALUE_STRING : kind==XRT_VALUE_SLICE_I64 ? XRT_VALUE_ARRAY_I64 : XRT_VALUE_ARRAY_U8,false);
            } else if (access.source==XR_LIR_STRING) {
                binding=rbc_value_flow_read(state,code,args[0],&incoming);
            } else binding=rbc_value_flow_binding(state,code,args[0],false);
            if (!binding || (!string &&
                (!rbc_value_flow_bits(state,code,args[1]) || !rbc_value_flow_bits(state,code,args[2])))) return false;
        } else {
            if (!rbc_value_flow_read(state,code,args[0],&incoming) || incoming.value.state!=RBC_SLICE_BORROWED) return false;
            for (uint32_t p=1;p<access.count;++p) if (!rbc_value_flow_bits(state,code,args[p])) return false;
        }
        if (xr_lir_slice_role_ends(access.index) || access.index==XR_LIR_SLICE_OP_MUT_SET) return true;
        bool construct=xr_lir_slice_role_creates(access.index);
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){
            .value={0,construct ? RBC_SLICE_BORROWED : RBC_BITS}});
    }
    case XR_RBC_VALUE_FUNCTION_NEW: {
        const XrRbcFunction *callee=&state->module->functions[access.index];
        for (uint32_t p=0;p<access.count;++p) {
            if (!rbc_value_flow_read(state,code,code->arguments[access.first+p],&incoming)) return false;
            if (p==callee->capture_count ? incoming.value.state!=RBC_STATE_BORROWED :
                callee->captures[p].kind==XR_RBC_CALLABLE_BINDING ? incoming.value.state!=RBC_CELL_BORROWED :
                callee->captures[p].kind==XR_RBC_CALLABLE_FUNCTION ? incoming.value.state!=RBC_FUNCTION :
                incoming.value.state!=RBC_BITS) return false;
        }
        if (access.window) {
            size_t home=state->function->aggregate_value_count+access.window-1;
            if (state->aggregates[home]) return false;
            state->aggregates[home]=1;
        }
        const XrRbcCallableEntry *entries = xr_rbc_module_callable_entries(state->module);
        bool worker_function = rbc_worker_callback_entry(state->module, &entries[access.index]) &&
            rbc_value_home(code, access.result)->transport == XR_LIR_CALLABLE_TRANSPORT_OWNED;
        return rbc_value_flow_write(state, code, access.result,
            (RbcValueEdgeState){.scope=access.window ? 3u : 1u, .worker_function=worker_function});
    }
    case XR_RBC_VALUE_FUNCTION_ALIAS:
        if (!rbc_value_flow_read(state,code,access.source,&incoming)) return false;
        if (access.other && !rbc_callable_scope_transfer(state,(XrRbcAggregateAccess){
                .operation=XR_RBC_FUNCTION_BIND,.destination=access.other})) return false;
        if (!rbc_value_flow_write(state,code,access.result,incoming)) return false;
        if (access.other) rbc_function_liveness(state)[access.result].scope=access.other;
        return true;
    case XR_RBC_VALUE_FUNCTION_SCOPE_EXIT: {
        if (access.source && !rbc_value_flow_read(state,code,access.source,&incoming)) return false;
        if (!rbc_callable_scope_transfer(state,(XrRbcAggregateAccess){
                .operation=XR_RBC_FUNCTION_SCOPE_LEAVE,.destination=access.other})) return false;
        return !access.source || rbc_value_flow_write(state,code,access.result,incoming);
    }
    case XR_RBC_VALUE_GUARDED_I64_CALL: case XR_RBC_VALUE_GUARDED_I64_READ_CALL:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_bits(state, code, code->arguments[access.window]) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_GUARDED_UNIT_CALL:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming);
    case XR_RBC_VALUE_FUNCTION_CALL:
        if (!rbc_value_flow_read(state,code,access.source,&incoming)) return false;
        for (uint32_t p=0;p<access.count;++p) {
            uint32_t actual = code->arguments[access.first+p];
            if (!rbc_value_flow_read(state,code,actual,&incoming)) return false;
            const XrRbcCallableType *signature = &state->module->callable_types[access.index - 1];
            if (signature->parameters[p].value.kind == XR_RBC_CALLABLE_I64_REF &&
                !rbc_value_i64_ref(state->module, code, actual) && incoming.value.state != RBC_CELL_BORROWED)
                return false;
            if (rbc_value_binding(code, actual) && rbc_value_kind(state->module, code, actual) == XRT_VALUE_CLASS &&
                !rbc_value_flow_binding(state, code, actual, true)) return false;
        }
        if (!access.result) return true;
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS},
            .scope=rbc_value_function(state->module,code,access.result,false) ? 2u : 0u});
    case XR_RBC_VALUE_DISPLAY: {
        XrtValueKind kind = rbc_value_kind(state->module, code, access.source);
        if (kind == XRT_VALUE_TUPLE || kind == XRT_VALUE_SUM)
            return rbc_value_flow_read(state, code, access.source, &incoming);
        return rbc_value_flow_bits(state,code,access.source);
    }
    case XR_RBC_VALUE_STRING_I64: case XR_RBC_VALUE_STRING_F64: case XR_RBC_VALUE_STRING_RUNE:
        return rbc_value_flow_bits(state,code,access.source);
    case XR_RBC_VALUE_STRING_EQUAL: case XR_RBC_VALUE_STRING_NOT_EQUAL:
        return rbc_value_flow_bits(state,code,access.source) &&
            rbc_value_flow_bits(state,code,access.other) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STRING_LENGTH:
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STRING_BYTE_LENGTH:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STRING_REPLACE:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_read(state,code,access.other,&incoming) &&
            rbc_value_flow_read(state,code,access.index,&incoming);
    case XR_RBC_VALUE_STRING_SLICE:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_bits(state,code,access.other) && rbc_value_flow_bits(state,code,access.index);
    case XR_RBC_VALUE_STRING_INDEX_OF:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_read(state,code,access.other,&incoming) &&
            rbc_value_flow_bits(state,code,access.index) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STRING_ORDER:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_read(state,code,access.other,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STRING_LAST_INDEX_OF:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_read(state,code,access.other,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STRING_TEST:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_read(state,code,access.other,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_UNICODE_PROPERTY_ID:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_UNICODE_HAS_PROPERTY:
        return rbc_value_flow_bits(state, code, access.source) && rbc_value_flow_bits(state, code, access.other) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_FILE_OPEN_WRITE: case XR_RBC_VALUE_HOST_FILE_READ:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_bits(state,code,access.other);
    case XR_RBC_VALUE_NET_CONNECT:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_bits(state, code, access.other) && rbc_value_flow_bits(state, code, access.window);
    case XR_RBC_VALUE_NET_TCP_READ_OWNED: case XR_RBC_VALUE_NET_TLS_READ_OWNED: case XR_RBC_VALUE_NET_STREAM_READ_OWNED:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_bits(state, code, access.other) && rbc_value_flow_bits(state, code, access.window);
    case XR_RBC_VALUE_NET_UDP_PEER_HOST:
        return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_NET_UDP_SEND:
        if (!rbc_value_flow_read(state, code, access.window, &incoming) ||
            !rbc_value_flow_bits(state, code, code->arguments[access.first]) ||
            !rbc_value_flow_bits(state, code, code->arguments[access.first + 1])) return false;
        /* fall through */
    case XR_RBC_VALUE_NET_WRITE:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_NET_READ_INTO:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_binding(state, code, access.other, true) && rbc_value_flow_bits(state, code, access.window) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_NET_TLS_HANDSHAKE:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_bits(state, code, access.window) &&
            (access.index == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT ||
                rbc_value_flow_read(state, code, code->arguments[access.first], &incoming)) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_BUFFER_BORROW_PTR:
        return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_BUFFER_PTR_READONLY: case XR_RBC_VALUE_BUFFER_PTR_OFFSET:
    case XR_RBC_VALUE_BUFFER_PTR_LOAD: case XR_RBC_VALUE_BUFFER_PTR_STORE:
        if (!rbc_value_flow_read(state, code, access.source, &incoming) ||
            (access.other && !rbc_value_flow_bits(state, code, access.other))) return false;
        if (access.operation == XR_RBC_VALUE_BUFFER_PTR_STORE)
            return rbc_value_flow_bits(state, code, access.window);
        return access.operation != XR_RBC_VALUE_BUFFER_PTR_LOAD ||
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_MEM_FENCE:
        return rbc_value_flow_bits(state, code, access.source);
    case XR_RBC_VALUE_BUFFER_PTR_COPY: case XR_RBC_VALUE_BUFFER_PTR_MOVE:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_bits(state, code, access.window);
    case XR_RBC_VALUE_BUFFER_RESIZE:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_bits(state, code, access.other) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_BUFFER_ALLOC:
        return rbc_value_flow_bits(state, code, access.source) &&
            (!access.other || rbc_value_flow_bits(state, code, access.other));
    case XR_RBC_VALUE_NET_LISTEN:
        return rbc_value_flow_bits(state, code, access.source) &&
            rbc_value_flow_bits(state, code, access.other) && rbc_value_flow_bits(state, code, access.window);
    case XR_RBC_VALUE_NET_UDP_BIND:
        return rbc_value_flow_bits(state, code, access.source) &&
            rbc_value_flow_read(state, code, access.other, &incoming);
    case XR_RBC_VALUE_NET_TLS_SERVER_CONTEXT: {
        const uint32_t *args = code->arguments + access.first;
        return rbc_value_flow_read(state, code, args[0], &incoming) && rbc_value_flow_read(state, code, args[1], &incoming) &&
            rbc_value_flow_read(state, code, args[2], &incoming) && rbc_value_flow_bits(state, code, args[3]) &&
            rbc_value_flow_read(state, code, args[4], &incoming);
    }
    case XR_RBC_VALUE_NET_UDP_MULTICAST_BIND: {
        const uint32_t *args = code->arguments + access.first;
        return rbc_value_flow_read(state, code, args[0], &incoming) &&
            rbc_value_flow_bits(state, code, args[1]) &&
            rbc_value_flow_bits(state, code, args[2]) &&
            rbc_value_flow_bits(state, code, args[3]);
    }
    case XR_RBC_VALUE_HOST_OPTIONAL_STRING_QUERY:
        return !access.source || rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_HOST_FILE_STANDARD:
        return rbc_value_flow_bits(state, code, access.source);
    case XR_RBC_VALUE_HOST_PATH_CLASS:
    case XR_RBC_VALUE_NET_RESOLVE: case XR_RBC_VALUE_HOST_TEXT_RESULT:
        return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_HOST_CHDIR: case XR_RBC_VALUE_HOST_CHMOD:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            (!access.other || rbc_value_flow_bits(state, code, access.other)) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_ENVIRONMENT_EDIT:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            (!access.other || rbc_value_flow_read(state, code, access.other, &incoming)) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_PROCESS_SIGNAL:
        return rbc_value_flow_bits(state, code, access.source) && rbc_value_flow_bits(state, code, access.other) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_EXEC_SHELL_SPAWN:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_bits(state, code, access.other) && rbc_value_flow_bits(state, code, access.window) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_PROCESS_SPAWN:
        for (uint32_t p = 0; p < access.count; ++p)
            if (!rbc_value_flow_read(state, code, code->arguments[access.first + p], &incoming)) return false;
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_PROCESS_EXIT:
        return rbc_value_flow_bits(state, code, access.source);
    case XR_RBC_VALUE_HOST_DIRECTORY:
        if (access.index == XR_NATIVE_CALLABLE_IO_DIR_NEXT)
            return rbc_value_flow_bits(state, code, access.source);
        return (access.index == XR_NATIVE_CALLABLE_IO_DIR_OPEN ?
                rbc_value_flow_read(state, code, access.source, &incoming) :
                rbc_value_flow_bits(state, code, access.source)) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_CLOSE:
        return rbc_value_flow_bits(state, code, access.source);
    case XR_RBC_VALUE_HOST_ONCE_GATE:
        return rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_ONCE_ACQUIRE:
        return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_HOST_PIPE_READ:
        return rbc_value_flow_bits(state, code, access.source) && rbc_value_flow_bits(state, code, access.other);
    case XR_RBC_VALUE_HOST_PIPE_WRITE:
        return rbc_value_flow_bits(state, code, access.source) && rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_PIPE_CLOSE:
        return rbc_value_flow_bits(state, code, access.source) &&
            (!access.other || rbc_value_flow_bits(state, code, access.other)) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_PIPE_CLEANUP_CLOSE:
        return rbc_value_flow_bits(state, code, access.source) && rbc_value_flow_bits(state, code, access.other);
    case XR_RBC_VALUE_HOST_STRING_QUERY: case XR_RBC_VALUE_HOST_LOAD_AVERAGE:
    case XR_RBC_VALUE_HOST_ENVIRONMENT_SNAPSHOT:
    case XR_RBC_VALUE_HOST_PIPE_OPEN:
    case XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_POLL:
    case XR_RBC_VALUE_HOST_PIPE_CLEANUP_FINISH:
    case XR_RBC_VALUE_HOST_DIRECTORY_FRAME:
        return true;
    case XR_RBC_VALUE_CHECKED_TASK_AGGREGATE:
        for (uint32_t i = 0; i < access.source; ++i)
            if (!rbc_task_state(state->state[code->locations[code->arguments[access.first + i]].index])) return false;
        if (!rbc_bits_destination(state,access.window) || state->state[code->locations[access.result].index] != RBC_EMPTY)
            return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP: case XR_RBC_VALUE_CHECKED_DIRECT_CALL:
    case XR_RBC_VALUE_CHECKED_STRING_RECV:
        if (!rbc_value_flow_read(state, code, access.source, &incoming) ||
            (access.operation == XR_RBC_VALUE_CHECKED_STRING_RECV && access.index &&
             !rbc_value_flow_bits(state, code, access.index)) ||
            !rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH: case XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64: {
        bool shift = access.operation == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64;
        XrRbcValueAccess edit;
        if (!rbc_value_checked_class_edit(code, access, &edit) ||
            !rbc_value_flow_read(state, code, edit.source, &incoming) ||
            (!shift && !rbc_value_flow_bits(state, code, edit.other)) ||
            !rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    }
    case XR_RBC_VALUE_CHECKED_PIPE_CALL:
        if (access.source) {
            const uint32_t *arguments = code->arguments + access.first;
            if (access.source == 3 && !rbc_value_flow_read(state, code, arguments[0], &incoming)) return false;
            uint32_t first_scalar = access.source == 3 ? 1u : 0u;
            for (uint32_t p = first_scalar; p < access.source; ++p)
                if (!rbc_value_flow_bits(state, code, arguments[p])) return false;
        }
        if (!rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_SCOPE_AWAIT_RESULT: {
        uint32_t group = code->locations[access.source].index;
        uint32_t mask = rbc_scope_observed_mask(state->state[group]), slot = 1u << access.index;
        bool scalar = rbc_value_scalar(code,state->function,access.result,XR_RBC_BITS);
        if (!(mask & slot) || (state->state[group] >= RBC_GROUP_I64_FIRST) != scalar || !rbc_bits_destination(state,access.window)) return false;
        state->state[group] = rbc_scope_observed_state(mask & ~slot,scalar);
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    }
    case XR_RBC_VALUE_CHECKED_PIPE_READ:
        if (!rbc_value_flow_bits(state, code, access.source) || !rbc_value_flow_bits(state, code, access.index) ||
            !rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_CHECKED_CAPTURE_NEW: {
        XrRbcValueAccess create = rbc_capture_new_access(access);
        for (uint32_t p = 0; p < create.count; ++p)
            if (!rbc_value_flow_read(state, code, code->arguments[create.first + p], &incoming)) return false;
        if (!rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    }
    case XR_RBC_VALUE_CHECKED_CAPTURE_BYTE:
        if (!rbc_value_flow_read(state, code, access.source, &incoming) ||
            !rbc_value_flow_bits(state, code, access.index) || !rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_CHECKED_PROCESS_WAIT:
        if (!rbc_value_flow_read(state,code,access.source,&incoming) ||
            !rbc_bits_destination(state,access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_CHECKED_CAPTURE_PUSH:
        if (!rbc_value_array_transfer(state, code, rbc_capture_push_access(access)) ||
            !rbc_bits_destination(state, access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED:
    case XR_RBC_VALUE_CHECKED_PIPE_OPEN:
    case XR_RBC_VALUE_CHECKED_EMPTY_ARRAY:
    case XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY:
        if ((access.source && !rbc_value_flow_bits(state,code,access.source)) ||
            access.window >= state->function->register_count ||
            !rbc_bits_destination(state,access.window)) return false;
        state->state[access.window] = RBC_BITS;
        state->origin[access.window] = index + 1;
        return true;
    case XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED:
        return rbc_value_flow_bits(state,code,access.source) &&
            (!access.other || rbc_value_flow_bits(state,code,access.other)) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={index+1,RBC_BITS}});
    case XR_RBC_VALUE_HOST_DIRECTORY_RETURN_GUARD: {
        if (access.source && !(rbc_value_binding(code,access.source) ?
            rbc_value_flow_binding(state,code,access.source,false) :
            rbc_value_flow_read(state,code,access.source,&incoming))) return false;
        if (!rbc_value_flow_read(state,code,access.other,&incoming) || incoming.value.state!=RBC_BITS)
            return false;
        uint32_t close = incoming.value.origin;
        return close && close<=code->access_count &&
            code->accesses[close-1].operation==XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED &&
            code->accesses[close-1].result==access.other;
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_FAIL:
        return !rbc_scope_current(state) && rbc_value_flow_bits(state,code,access.source) &&
            rbc_value_flow_bits(state,code,access.other);
    case XR_RBC_VALUE_CHECKED_ARRAY_PUSH:
        return rbc_value_array_transfer(state,code,access) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={index+1,RBC_BITS}});
    case XR_RBC_VALUE_MANAGED_FAILURE: {
        if (rbc_scope_current(state) || !rbc_value_flow_read(state,code,access.source,&incoming) ||
            incoming.value.state!=RBC_BITS) return false;
        uint32_t primary=incoming.value.origin;
        if (!access.other) {
            uint32_t mode = XR_LIR_MANAGED_STATUS;
            if (primary && primary <= code->access_count) {
                XrRbcValueAccess fault = code->accesses[primary - 1];
                if (fault.operation == XR_RBC_VALUE_CHECKED_ERROR && fault.result == access.source &&
                    fault.index < code->access_count) {
                    XrRbcValueOperation landed = code->accesses[fault.index].operation;
                    if (landed == XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64) mode = XR_LIR_MANAGED_SHIFT;
                    if (landed == XR_RBC_VALUE_CHECKED_DIRECT_CALL || landed == XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP) {
                        uint32_t expected = landed == XR_RBC_VALUE_CHECKED_DIRECT_CALL ?
                            XR_LIR_MANAGED_DIRECT : XR_LIR_MANAGED_NULL_UNWRAP;
                        return access.index == expected && code->homes &&
                            code->homes->owned_frame_needed && rbc_string_exit(state);
                    }
                    if (landed == XR_RBC_VALUE_CHECKED_PIPE_OPEN) {
                        uint32_t expected = code->accesses[fault.index].index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN ?
                            XR_LIR_MANAGED_PIPE_ROOT : XR_LIR_MANAGED_PIPE_OPEN;
                        return access.index == expected && rbc_string_exit(state);
                    }
                    if (landed == XR_RBC_VALUE_CHECKED_PIPE_CALL)
                        return access.index == XR_LIR_MANAGED_PIPE_CALL && rbc_string_exit(state);
                    if (landed == XR_RBC_VALUE_CHECKED_PIPE_READ)
                        return access.index == XR_LIR_MANAGED_PIPE_READ && rbc_string_exit(state);
                    if (landed == XR_RBC_VALUE_CHECKED_CAPTURE_NEW || landed == XR_RBC_VALUE_CHECKED_CAPTURE_BYTE ||
                        landed == XR_RBC_VALUE_CHECKED_PROCESS_WAIT || landed == XR_RBC_VALUE_CHECKED_CAPTURE_PUSH ||
                        landed == XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY)
                        return access.index == XR_LIR_MANAGED_PIPE_ROOT && rbc_string_exit(state);
                    if (landed == XR_RBC_VALUE_CHECKED_STRING_RECV)
                        return access.index == XR_LIR_MANAGED_STRING_RECV && rbc_string_exit(state);
                    if (landed == XR_RBC_VALUE_CHECKED_TASK_AGGREGATE)
                        return !access.index && rbc_string_exit(state);
                }
            }
            return access.index == mode && code->homes && code->homes->owned_frame_needed;
        }
        if (!primary || primary>code->access_count ||
            (code->accesses[primary-1].operation!=XR_RBC_VALUE_CHECKED_ERROR &&
             code->accesses[primary-1].operation!=XR_RBC_VALUE_CHECKED_ARRAY_PUSH) ||
            code->accesses[primary-1].result!=access.source) return false;
        if (!rbc_value_flow_read(state,code,access.other,&incoming) || incoming.value.state!=RBC_BITS)
            return false;
        uint32_t close=incoming.value.origin;
        return close && close<=code->access_count &&
            code->accesses[close-1].operation==XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED &&
            code->accesses[close-1].result==access.other;
    }
    case XR_RBC_VALUE_NET_TLS_PROTOCOL:
    case XR_RBC_VALUE_NET_CONN_CLOSE: case XR_RBC_VALUE_NET_LISTENER_CLOSE: case XR_RBC_VALUE_NET_ACCEPT:
        return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_NET_ACCEPT_DEADLINE: case XR_RBC_VALUE_NET_CONN_SET_DEADLINE:
    case XR_RBC_VALUE_NET_CONN_SHUTDOWN:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_bits(state, code, access.other) &&
            (access.operation != XR_RBC_VALUE_NET_CONN_SET_DEADLINE || rbc_value_flow_bits(state, code, access.window)) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_FILE_FLUSH:
    case XR_RBC_VALUE_HOST_PATH_BOOL: case XR_RBC_VALUE_HOST_FILE_CLOSE:
    case XR_RBC_VALUE_NET_UDP_PEER_PORT:
    case XR_RBC_VALUE_NET_SOCKET_FD: case XR_RBC_VALUE_NET_SOCKET_ERRNO:
    case XR_RBC_VALUE_NET_CONN_CODE: case XR_RBC_VALUE_NET_CONN_IS_TLS:
    case XR_RBC_VALUE_NET_LISTENER_PORT: case XR_RBC_VALUE_NET_LISTENER_CODE: case XR_RBC_VALUE_BUFFER_LENGTH:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            (!access.other || rbc_value_flow_read(state,code,access.other,&incoming)) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_HOST_FILE_WRITE:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_bits(state, code, code->arguments[access.first]) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_STATE_READ:
        return rbc_value_flow_reference(state,code,access.source,rbc_value_kind(state->module,code,access.result),false) &&
            (!rbc_value_module_array(state->module,code,state->function,access.result) ||
                rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}})) &&
            (!rbc_value_function(state->module,code,access.result,false) ||
                rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.scope=1}));
    case XR_RBC_VALUE_STATE_WRITE:
        return rbc_value_flow_reference(state,code,access.source,rbc_value_kind(state->module,code,access.other),true);
    case XR_RBC_VALUE_STATE_GROUP_INITIALIZE:
        return rbc_value_flow_read(state,code,access.source,&incoming) && incoming.value.state==RBC_STATE_BORROWED &&
            rbc_value_flow_read(state,code,access.other,&incoming);
    case XR_RBC_VALUE_STATE_CONSTRUCT: case XR_RBC_VALUE_STATE_INITIALIZE:
        if (!rbc_value_flow_read(state,code,access.source,&incoming) || incoming.value.state!=RBC_STATE_BORROWED)
            return false;
        return access.operation==XR_RBC_VALUE_STATE_INITIALIZE || rbc_value_flow_write(state,code,access.result,
            (RbcValueEdgeState){.value={xr_rbc_state_shape(state->module,access.index),RBC_STATE_REFERENCE}});
    case XR_RBC_VALUE_CALL: case XR_RBC_VALUE_INVOKE: case XR_RBC_VALUE_INVOKE_INDIRECT: {
        bool indirect=access.operation==XR_RBC_VALUE_INVOKE_INDIRECT;
        const XrRbcValueCode *callee=indirect ? NULL : xr_rbc_module_value_code(state->module,access.index);
        const XrRbcFunction *cleanup = access.operation == XR_RBC_VALUE_CALL ?
            &state->module->functions[access.index] : NULL;
        if (!rbc_scope_pipe_call(state,cleanup,callee)) return false;
        for (uint32_t p=0;p<access.count;++p) {
            uint32_t actual=code->arguments[access.first+p];
            if (!rbc_value_flow_read(state,code,actual,&incoming)) return false;
            XrRbcValueLocation location = code->locations[actual];
            if (location.kind == XR_RBC_VALUE_REGISTER &&
                xr_rbc_task_handle(rbc_register_kind(state->function, location.index)) &&
                !rbc_task_error_matches(state, location.index, rbc_task_formal_error(callee, p))) return false;
            if (callee && rbc_value_binding(callee, callee->parameters[p]) &&
                rbc_value_kind(state->module, callee, callee->parameters[p]) == XRT_VALUE_CLASS &&
                !rbc_value_flow_binding(state, code, actual, true)) return false;
            if (callee && rbc_value_i64_ref(state->module,callee,callee->parameters[p]) &&
                !rbc_value_i64_ref(state->module,code,actual) && incoming.value.state!=RBC_CELL_BORROWED &&
                !rbc_value_flow_reference(state,code,actual,XRT_VALUE_I64,true)) return false;
        }
        if (access.operation==XR_RBC_VALUE_INVOKE || indirect) {
            if (access.window>=state->function->register_count ||
                !rbc_bits_destination(state,access.window)) return false;
            state->state[access.window]=RBC_BITS;
            state->origin[access.window]=index+1;
            return true;
        }
        if (!access.result) return true;
        if (rbc_value_slice(state->module,code,access.result)) {
            return rbc_value_slice_call(state->module,code,callee,access) &&
                rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_SLICE_BORROWED}});
        }
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS},
            .scope=rbc_value_function(state->module,code,access.result,false) ? 2u : 0u});
    }
    case XR_RBC_VALUE_INVOKE_RESULT: case XR_RBC_VALUE_INVOKE_ERROR:
    case XR_RBC_VALUE_CHECKED_RESULT: case XR_RBC_VALUE_CHECKED_ERROR: {
        XrRbcValueAccess call=code->accesses[access.index];
        if (call.window>=state->function->register_count || state->state[call.window]!=RBC_BITS ||
            state->origin[call.window]!=access.index+1) return false;
        state->state[call.window]=RBC_EMPTY;
        state->origin[call.window]=0;
        if (access.operation == XR_RBC_VALUE_CHECKED_RESULT && call.operation == XR_RBC_VALUE_CHECKED_TASK_AGGREGATE) {
            uint32_t target = code->locations[access.result].index;
            if (state->state[target] != RBC_EMPTY) return false;
            state->state[target] = RBC_TASK_OWNED;
            state->origin[target] = 0;
            return true;
        }
        uint32_t producer=access.operation==XR_RBC_VALUE_CHECKED_ERROR &&
            rbc_value_checked_managed(call.operation) ? index+1 : 0;
        if (producer && call.operation == XR_RBC_VALUE_CHECKED_PROCESS_WAIT && rbc_group_live(state)) {
            if (state->scope_pipe_failure != RBC_SCOPE_PIPE_CLEAR) return false;
            state->scope_pipe_failure = RBC_SCOPE_PIPE_PROCESS;
        }
        return !access.result || rbc_value_flow_write(state,code,access.result,
            (RbcValueEdgeState){.value={producer,RBC_BITS}});
    }
    case XR_RBC_VALUE_UNCAUGHT_ERROR:
        return !rbc_scope_current(state) && rbc_value_flow_read(state,code,access.source,&incoming);
    case XR_RBC_VALUE_FAIL_REPLACE:
    case XR_RBC_VALUE_PANIC_ERROR: case XR_RBC_VALUE_REPLACED_ERROR:
        return rbc_value_flow_read(state,code,access.source,&incoming);
    case XR_RBC_VALUE_RETURN: case XR_RBC_VALUE_RETURN_ERROR: {
        if (rbc_scope_current(state)) return false;
        const XrLirValueHome *home=rbc_value_home(code,access.source);
        uint32_t result_type = rbc_result_value_type(code);
        if (access.operation==XR_RBC_VALUE_RETURN_ERROR) {
            if (!rbc_value_flow_read(state,code,access.source,&incoming)) return false;
            for (uint32_t r = 0; r < state->function->register_count; ++r)
                if (state->state[r] == RBC_TASK_OWNED) return false;
        } else if (rbc_callable_home_type(xr_rbc_module_value_image(state->module), result_type)) {
            if (!rbc_value_exact_home(state->module, code, access.source, result_type, false)) return false;
        } else if (rbc_value_slice(state->module,code,access.source)) {
            if (!rbc_value_slice_return_valid(state->module,code,access) ||
                !rbc_value_flow_read(state,code,access.source,&incoming) || incoming.value.state!=RBC_SLICE_BORROWED) return false;
        } else if (rbc_value_function(state->module,code,access.source,false)) {
            if (!rbc_value_flow_read(state,code,access.source,&incoming) || incoming.scope==3) return false;
        } else if (rbc_value_inline(state->module,code,access.source,false)) {
            if (!home || home->type!=result_type) return false;
        } else if (state->function->aggregate_result_type) {
            if (!rbc_value_flow_bits(state,code,access.source)) return false;
        } else if (rbc_managed_kind(state->function->result_kind)) {
            if (!home || !home->owner_count) return false;
        } else if (state->function->result_kind!=XR_RBC_BITS ||
            (access.source && !rbc_value_flow_bits(state,code,access.source))) return false;
        for (uint32_t r=0;r<state->function->register_count;++r)
            if (state->state[r]==RBC_STRING_OWNED || state->state[r]==RBC_CELL_OWNED ||
                state->state[r]==RBC_VIEW_FRAME || state->state[r]==RBC_VIEW_CELL ||
                state->state[r]==RBC_VIEW_SLICE || state->state[r]==RBC_VIEW_RETURNED) return false;
        return true;
    }
    case XR_RBC_VALUE_EDGE:
        if (access.count>state->value_edge_capacity || (access.count && !state->value_edges)) return false;
        for (uint32_t p=0;p<access.count;++p)
            if (!rbc_value_flow_read(state,code,code->arguments[access.first+(size_t)p*2],&state->value_edges[p])) return false;
        for (uint32_t p=0;p<access.count;++p)
            if (!rbc_value_flow_write(state,code,code->arguments[access.first+(size_t)p*2+1],state->value_edges[p])) return false;
        return true;
    case XR_RBC_VALUE_RECORD_NEW: case XR_RBC_VALUE_CLASS_NEW:
        for (uint32_t p=0;p<access.count;++p)
            if (!rbc_value_flow_read(state,code,code->arguments[access.first+p],&incoming)) return false;
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_SUM_NEW:
        for (uint32_t p=0;p<access.count;++p) {
            uint32_t value=code->arguments[access.first+p];
            if (!rbc_value_flow_read(state,code,value,&incoming) ||
                (rbc_value_function(state->module,code,value,false) && incoming.scope==3)) return false;
        }
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_SUM_TAG: case XR_RBC_VALUE_SUM_GET: case XR_RBC_VALUE_SUM_TAKE: case XR_RBC_VALUE_SUM_WIDEN:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS},
                .scope=access.operation==XR_RBC_VALUE_SUM_GET &&
                    rbc_value_function(state->module,code,access.result,false) ? 1u : 0u});
    case XR_RBC_VALUE_BOOL_TRY_PARSE:
    case XR_RBC_VALUE_I64_TRY_PARSE:
    case XR_RBC_VALUE_F64_TRY_PARSE:
    case XR_RBC_VALUE_GUARDED_CLASS_SLOT_READ:
    case XR_RBC_VALUE_PROTECTED_SLOT_READ: case XR_RBC_VALUE_PROTECTED_SLOT_NEW:
    case XR_RBC_VALUE_CLASS_ARRAY_SHIFT_I64:
    case XR_RBC_VALUE_RECORD_FIELD: case XR_RBC_VALUE_CLASS_FIELD: case XR_RBC_VALUE_NULLABLE_SOME:
    case XR_RBC_VALUE_NULLABLE_IS_SOME: case XR_RBC_VALUE_NULLABLE_UNWRAP:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_bits(state,code,access.other) &&
            rbc_value_flow_bits(state,code,code->arguments[access.first]);
    case XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS:
    case XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_bits(state, code, access.other) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE: case XR_RBC_VALUE_PROTECTED_I64_CALL:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_CLASS_I64_REF_CALL:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            (!access.result || rbc_value_flow_write(state, code, access.result, (RbcValueEdgeState){.value={0,RBC_BITS}}));
    case XR_RBC_VALUE_CLASS_REFERENCE_CLEAR:
    case XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR: case XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE:
        return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_CLASS_SCALAR_WRITE: case XR_RBC_VALUE_CLASS_STRING_WRITE:
    case XR_RBC_VALUE_CLASS_ARRAY_WRITE: case XR_RBC_VALUE_CLASS_ARRAY_PUSH:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_read(state,code,access.other,&incoming);
    case XR_RBC_VALUE_CLASS_ARRAY_SET:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming) &&
            rbc_value_flow_bits(state, code, code->arguments[access.first]);
    case XR_RBC_VALUE_NULLABLE_NONE:
        return rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_ARRAY: return rbc_value_array_transfer(state,code,access);
    case XR_RBC_VALUE_MAP: return rbc_value_map_transfer(state,code,access);
    case XR_RBC_VALUE_SET: return rbc_value_set_transfer(state,code,access);
    case XR_RBC_VALUE_BINDING_NEW: return rbc_value_flow_read(state,code,access.source,&incoming);
    case XR_RBC_VALUE_BINDING_READ: return rbc_value_flow_binding(state,code,access.source,false) &&
        rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_BINDING_WRITE: return rbc_value_flow_binding(state,code,access.source,true) &&
        rbc_value_flow_read(state,code,access.other,&incoming);
    case XR_RBC_VALUE_BINDING_DROP: return rbc_value_flow_binding(state,code,access.source,false);
    case XR_RBC_VALUE_PARAMETER_ADOPT: case XR_RBC_VALUE_STRING_HOLD: case XR_RBC_VALUE_STRING_UNHOLD:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_write(state,code,access.result,incoming);
    case XR_RBC_VALUE_STRING_HELD_APPEND:
        return rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_read(state,code,access.other,&incoming);
    case XR_RBC_VALUE_STRING_LITERAL: case XR_RBC_VALUE_STRING_CONCAT:
    case XR_RBC_VALUE_COPY: case XR_RBC_VALUE_MOVE:
        return !rbc_value_function(state->module,code,access.result,false) ||
            (rbc_value_flow_read(state,code,access.source,&incoming) && rbc_value_flow_write(state,code,access.result,incoming));
    case XR_RBC_VALUE_TASK_LOCAL_POP: return true;
    case XR_RBC_VALUE_CONTEXT_SPREAD: return rbc_value_flow_read(state, code, access.source, &incoming);
    case XR_RBC_VALUE_TASK_LOCAL_PUSH:
        return rbc_value_flow_read(state, code, access.source, &incoming) &&
            rbc_value_flow_read(state, code, access.other, &incoming);
    case XR_RBC_VALUE_TASK_LOCAL_LOOKUP:
    case XR_RBC_VALUE_CLASS_ADOPT:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_write(state,code,access.result,incoming);
    case XR_RBC_VALUE_CLASS_IS:
        return rbc_value_flow_read(state,code,access.source,&incoming) &&
            rbc_value_flow_write(state,code,access.result,(RbcValueEdgeState){.value={0,RBC_BITS}});
    case XR_RBC_VALUE_DROP:
        if (rbc_value_function(state->module,code,access.source,false))
            rbc_function_liveness(state)[access.source]=(RbcFunctionFlow){0};
        return true;
    case XR_RBC_VALUE_PRINT: {
        const uint32_t *line = code->arguments + access.first;
        for (uint32_t p = 0; p < access.count; ++p)
            if (line[access.count + p] != XR_RBC_PRINT_STRING && !rbc_value_flow_bits(state, code, line[p]))
                return false;
        return true;
    }
    case XR_RBC_VALUE_ASSERT_CONDITION:
        return rbc_value_flow_bits(state,code,access.source) &&
            rbc_value_flow_read(state,code,access.other,&incoming);
    default: return false;
    }
}
