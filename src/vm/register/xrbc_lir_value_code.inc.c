/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir_value_code.inc.c - Bind typed operations to the common receiving homes
 */
static void rbc_lir_value_code_free(XrRbcValueCode *code) {
    if (!code) return;
    xr_free((void *)code->locations);
    xr_free((void *)code->parameters);
    xr_free((void *)code->task_parameter_errors);
    xr_free((void *)code->task_value_errors);
    xr_free((void *)code->boolean_values);
    xr_free((void *)code->accesses);
    xr_free((void *)code->owner_plans);
    xr_free((void *)code->literals);
    xr_free((void *)code->call_plans);
    xr_free((void *)code->call_formals);
    xr_free((void *)code->arguments);
    xr_free((void *)code->displays);
    xr_free((void *)code->scope_values);
    xr_free(code);
}
static void rbc_lir_value_codes_free(XrRbcValueCode **codes, size_t count) {
    for (size_t f = 0; codes && f < count; ++f) rbc_lir_value_code_free(codes[f]);
    xr_free(codes);
}
static bool rbc_lir_scalar_ref_call(const RbcLirCompiler *c, const XrLirInstructionView *instruction) {
    if (instruction->op != XR_LIR_CALL) return false;
    const XrLirFunctionData *target = &c->input->functions[instruction->callee - 1];
    for (uint32_t p = 0; p < target->parameter_count; ++p)
        if (target->parameter_types[p] == XR_LIR_I64_REF) return true;
    return false;
}
static bool rbc_lir_value_call(RbcLirCompiler *c,const XrLirInstructionView *instruction) {
    if (instruction->op!=XR_LIR_CALL || !c->homes || c->value_call_cursor>=c->homes->call_count) return false;
    const XrLirHomeCall *row=&c->homes->calls[c->value_call_cursor];
    if (row->block!=c->diagnostic->block || row->instruction!=c->diagnostic->instruction) return false;
    ++c->value_call_cursor;
    bool typed=rbc_lir_scalar_ref_call(c,instruction) || (instruction->result &&
        c->homes->values[instruction->result].type && c->value_code->locations[instruction->result].kind==XR_RBC_VALUE_NOWHERE);
    for (size_t p=0;p<row->count;++p) {
        uint32_t value=c->homes->arguments[row->first+p];
        typed|=(c->homes->values[value].type && c->value_code->locations[value].kind==XR_RBC_VALUE_NOWHERE) ||
            (c->homes->bindings && c->homes->bindings[value].type &&
             !(c->homes->bindings[value].kind==XR_LIR_HOME_BINDING_STATE_BORROW && c->homes->bindings[value].source==value));
    }
    if (!typed) return false;
    XrLirFunctionView callee;
    return xr_lir_function_view(c->input,(XrLirFunction){c->input,instruction->callee},&callee)==XR_LIR_OK &&
        callee.kind==XR_LIR_FUNCTION_DEFINITION;
}
static bool rbc_lir_value_string_slot(RbcLirCompiler *c, uint64_t slot) {
    const XrtModuleLayoutSpec *state = c->literals->program->module.state_spec;
    if (!state || slot >= state->slot_count) return false;
    uint32_t type = state->slots[slot].type;
    XrLirStateLayout logical={0};
    bool inline_value=xr_lir_state_layout_view(c->input,&logical)==XR_LIR_OK && slot<logical.slot_count &&
        rbc_lir_inline_type(c->input,logical.slots[slot].payload);
    return type && type <= state->values->type_count && (state->values->types[type - 1].kind == XRT_VALUE_STRING ||
        state->values->types[type - 1].kind == XRT_VALUE_MAP_STRING_I64 ||
        state->values->types[type - 1].kind == XRT_VALUE_MAP_STRING_STRING ||
        xrt_value_kind_is_atomic(state->values->types[type - 1].kind) || state->values->types[type - 1].kind == XRT_VALUE_SET_I64 ||
        xrt_value_kind_has_fields(state->values->types[type - 1].kind) ||
        state->values->types[type - 1].kind == XRT_VALUE_FUNCTION ||
        inline_value ||
        xrt_value_kind_is_array(state->values->types[type - 1].kind));
}
static bool rbc_lir_value_needed(RbcLirCompiler *c) {
    /* A generator body parks its frame at each yield through a value word. */
    if (c->view.error || c->view.generator || c->input->functions[c->function.id - 1].task_parameter_errors) return true;
    XrLirClosureTarget target={0};
    if (xr_lir_closure_target_view(c->input,c->function,&target)==XR_LIR_OK && target.callable) return true;
    /* A failure snapshot needs a typed home whether caught here or passed
     * in by the handler, even if the only projection is its scalar code. */
    for (uint32_t v = 1; v <= c->view.value_count; ++v)
        if (xr_lir_failure_snapshot(rbc_lir_value_type(c, v)) ||
            xr_lir_string_binding(c->input,(XrLirValue){c->input,c->function.id,v}) ||
            xr_lir_class_ref_payload(c->input, rbc_lir_value_type(c, v)) ||
            rbc_lir_captured_cell(c->input,rbc_lir_value_type(c,v)) || rbc_lir_slice_type(c->input,rbc_lir_value_type(c,v)) || rbc_lir_callable_type(c->input,rbc_lir_value_type(c,v)) || rbc_lir_inline_type(c->input,rbc_lir_value_type(c,v)) || rbc_lir_value_type(c,v) == XR_LIR_STRING || rbc_lir_value_type(c,v) == XR_LIR_ARRAY ||
            rbc_lir_value_type(c,v) == XR_LIR_ARRAY_CELL || rbc_lir_value_type(c,v) == XR_LIR_ARRAY_REF ||
            xr_lir_atomic_handle(rbc_lir_value_type(c,v)) || xr_lir_iterator_handle(rbc_lir_value_type(c,v)) || xr_lir_channel_endpoint(rbc_lir_value_type(c,v)) || xr_lir_map_value_type(c->input,rbc_lir_value_type(c,v)) || rbc_lir_value_type(c,v) == XR_LIR_MAP_STRING_I64_CELL ||
            rbc_lir_value_type(c,v) == XR_LIR_MAP_STRING_I64_REF ||
            rbc_lir_value_type(c,v) == XR_LIR_SET_I64 || rbc_lir_value_type(c,v) == XR_LIR_SET_I64_CELL ||
            rbc_lir_value_type(c,v) == XR_LIR_SET_I64_REF || rbc_lir_value_type(c,v) == XR_LIR_I64_REF) return true;
    if (rbc_lir_captured_cell(c->input,c->view.result) || rbc_lir_callable_type(c->input,c->view.result) || rbc_lir_inline_type(c->input,c->view.result) || c->view.result == XR_LIR_STRING || c->view.result == XR_LIR_ARRAY || c->view.result == XR_LIR_MAP_STRING_I64 || c->view.result == XR_LIR_SET_I64) return true;
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block; XrLirBlockView view;
        xr_lir_block_at(c->input,c->function,b,&block); xr_lir_block_view(c->input,block,&view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView instruction; xr_lir_instruction_view(c->input,block,n,&instruction);
            /* A failed aggregate return must leave through the typed
             * activation, without delivering a value to the caller. */
            if (instruction.op == XR_LIR_FAIL_RETURN && c->view.recovered &&
                rbc_lir_aggregate_type(c->input, c->view.result)) return true;
            if (rbc_lir_owned_spawn(c, &instruction) || instruction.op == XR_LIR_HOST_PROCESS_EXIT ||
                instruction.op == XR_LIR_HOST_PROCESS_SIGNAL || instruction.op == XR_LIR_HOST_EXEC_SHELL_SPAWN ||
                instruction.op == XR_LIR_HOST_PROCESS_SPAWN ||
                instruction.op == XR_LIR_UNICODE_HAS_PROPERTY || instruction.op == XR_LIR_MEM_FENCE ||
                instruction.op == XR_LIR_HOST_DIRECTORY || instruction.op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE ||
                instruction.op == XR_LIR_HOST_PIPE_OPEN || instruction.op == XR_LIR_HOST_PIPE_CLOSE ||
                instruction.op == XR_LIR_HOST_PIPE_CLEANUP_CLOSE || instruction.op == XR_LIR_HOST_PIPE_CLEANUP_FINISH ||
                instruction.op == XR_LIR_HOST_PIPE_READ || instruction.op == XR_LIR_HOST_PIPE_WRITE ||
                instruction.op == XR_LIR_CHECKED_PIPE_READ ||
                instruction.op == XR_LIR_HOST_ONCE_GATE || instruction.op == XR_LIR_HOST_ONCE_ACQUIRE ||
                instruction.op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL ||
                (instruction.op >= XR_LIR_HOST_DIRECTORY_FRAME && instruction.op <= XR_LIR_HOST_DIRECTORY_FAIL) ||
                instruction.op == XR_LIR_CHECKED_EMPTY_ARRAY || instruction.op == XR_LIR_CHECKED_ARRAY_PUSH ||
                instruction.op == XR_LIR_CHECKED_TASK_AGGREGATE || instruction.op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH ||
                instruction.op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 || instruction.op == XR_LIR_TASK_LOCAL_POP ||
                instruction.op == XR_LIR_MANAGED_FAILURE || instruction.op == XR_LIR_SCOPE_AWAIT_RESULT ||
                instruction.op == XR_LIR_PARALLEL_PLAN_LIMIT ||
                rbc_lir_scalar_ref_call(c,&instruction)) return true;
            if ((instruction.op == XR_LIR_STATE_CONSTRUCT || instruction.op == XR_LIR_STATE_INITIALIZE) &&
                rbc_lir_value_string_slot(c,instruction.bits)) return true;
        }
    }
    return false;
}
static bool rbc_lir_error_row(RbcLirCompiler *c, XrLirType type, uint32_t *row) {
    const XrtValuePlan *plan = NULL;
    return (c->literals->layouts &&
        xr_lir_value_layouts_lookup(c->literals->layouts, (XrLirValueLayoutKey){type, 0, 0},
            &plan, row) == XR_LIR_VALUE_LAYOUT_OK) ||
        rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "business error has no receiving image row");
}

static XrLirType rbc_lir_task_value_error(const RbcLirCompiler *c, uint32_t value) {
    const XrLirFunctionData *function = &c->input->functions[c->function.id - 1];
    XrLirType type = function->values[value - 1].type;
    if (type == XR_LIR_ERASED_ERROR)
        return xr_lir_internal_task_error_projection(c->input, function, value);
    const XrLirTypeData *row = xr_lir_internal_constructed_data(c->input, type);
    if (!row) return XR_LIR_TYPE_INVALID;
    if (row->shape.kind == XR_LIR_TYPE_NULLABLE) type = row->shape.element;
    return xr_lir_internal_task_result_error(c->input, type);
}

static bool rbc_lir_value_code_prepare(RbcLirCompiler *c) {
    if (!c->typed_values) return true;
    if (c->homes && c->homes->value_count != c->view.value_count)
        return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"typed function has no common receiving homes");
    size_t count = (size_t)c->view.value_count + 1;
    if (count > SIZE_MAX / sizeof(XrRbcValueLocation))
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"typed value locations exceed address space");
    XrRbcValueCode *code = xr_calloc(1,sizeof(*code));
    if (!code) return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot own typed bytecode description");
    c->value_code = code;
    code->homes = c->homes; code->value_count = c->view.value_count;
    code->strict_utf8 = c->input->functions[c->function.id - 1].strict_utf8;
    if (c->view.error) {
        code->error_unit=c->view.result==XR_LIR_UNIT;
        if (!rbc_lir_error_row(c, c->view.error, &code->error_type)) return false;
    }
    if (c->view.scope_count) {
        uint32_t *scopes=xr_calloc(c->view.scope_count,sizeof(*scopes));
        if (!scopes) return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot own raw scope capabilities");
        code->scope_values=scopes; code->scope_count=c->view.scope_count;
        for (uint32_t v=1;v<=c->view.value_count;++v)
            if (c->scope_home[v]!=UINT32_MAX) scopes[c->scope_home[v]-1]=v;
    }
    if (c->homes && c->homes->edge_count) {
        if (c->homes->edge_count > UINT32_MAX ||
            (c->view.block_count && 2 * sizeof(*c->value_edges) > SIZE_MAX / c->view.block_count))
            return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"typed edge index exceeds address space");
        size_t edges = (size_t)c->view.block_count * 2;
        c->value_edges = xr_malloc(edges * sizeof(*c->value_edges));
        if (!c->value_edges) return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot index common selected edges");
        for (size_t n = 0; n < edges; ++n) c->value_edges[n] = UINT32_MAX;
        for (uint32_t n = 0; n < c->homes->edge_count; ++n) {
            const XrLirHomeEdge *edge = &c->homes->edges[n];
            if (!edge->block || edge->block > c->view.block_count || !edge->edge || edge->edge > 2)
                return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"common selected edge has no LIR position");
            c->value_edges[((size_t)edge->block - 1) * 2 + edge->edge - 1] = n;
        }
    }
    XrRbcValueLocation *locations = xr_calloc(count,sizeof(*locations));
    code->locations = locations;
    if (!locations) return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot own typed value locations");
    if (c->view.parameter_count) {
        uint32_t *parameters = xr_malloc((size_t)c->view.parameter_count * sizeof(*parameters));
        if (!parameters) return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot own typed logical parameters");
        code->parameters = parameters; code->parameter_count = c->view.parameter_count;
        memcpy(parameters,c->view.parameters,(size_t)code->parameter_count * sizeof(*parameters));
    }
    const XrLirType *errors = c->input->functions[c->function.id - 1].task_parameter_errors;
    if (errors) {
        uint32_t *rows = xr_calloc(code->parameter_count, sizeof(*rows));
        if (!rows) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own borrowed Task error rows");
        code->task_parameter_errors = rows;
        for (uint32_t p = 0; p < code->parameter_count; ++p)
            if (errors[p] && !rbc_lir_error_row(c, errors[p], &rows[p])) return false;
    }
    uint8_t *boolean_values = NULL;
    uint32_t *task_value_errors = NULL;
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        XrLirType error = rbc_lir_task_value_error(c, v);
        if (error) {
            if (!task_value_errors) {
                task_value_errors = xr_calloc(count, sizeof(*task_value_errors));
                if (!task_value_errors)
                    return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own TaskResult value error rows");
                code->task_value_errors = task_value_errors;
            }
            if (!rbc_lir_error_row(c, error, &task_value_errors[v])) return false;
        }
        code->string_binding_setup |= c->homes && c->homes->owned_frame_needed &&
            xr_lir_string_binding(c->input,(XrLirValue){c->input,c->function.id,v});
        if (rbc_lir_common_value(c, v)) continue;
        if (c->input->functions[c->function.id - 1].values[v - 1].type == XR_LIR_I1) {
            if (!boolean_values) {
                boolean_values = xr_calloc((size_t)c->view.value_count / 8u + 1u, 1);
                if (!boolean_values)
                    return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own boolean value identities");
                code->boolean_values = boolean_values;
            }
            boolean_values[v / 8u] |= (uint8_t)(1u << (v % 8u));
        }
        if (c->aggregate_home && c->aggregate_home[v] != UINT32_MAX)
            locations[v] = (XrRbcValueLocation){XR_RBC_VALUE_AGGREGATE,c->aggregate_home[v]};
        else if (c->spill_home[v] != UINT32_MAX)
            locations[v] = (XrRbcValueLocation){XR_RBC_VALUE_SPILL,c->spill_home[v]};
        else if (c->slots[v] != UINT32_MAX)
            locations[v] = (XrRbcValueLocation){XR_RBC_VALUE_REGISTER,c->slots[v]};
    }
    return true;
}
static bool rbc_lir_value_arguments(RbcLirCompiler *c, const uint32_t *values, uint32_t count, uint32_t *first) {
    XrRbcValueCode *code = c->value_code;
    if (code->argument_count > UINT32_MAX - count)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"typed arguments exceed indexed capacity");
    void *storage = (void *)code->arguments;
    if (!rbc_lir_grow(c,&storage,&c->value_argument_capacity,code->argument_count + count,sizeof(*code->arguments))) return false;
    code->arguments = storage; *first = (uint32_t)code->argument_count;
    if (count) memcpy((uint32_t *)storage + code->argument_count,values,(size_t)count * sizeof(*values));
    code->argument_count += count;
    return true;
}
static bool rbc_lir_value_append(RbcLirCompiler *c, XrRbcValueAccess access) {
    XrRbcValueCode *code = c->value_code;
    if (!code) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"typed operation has no receiving code description");
    if (code->access_count > UINT16_MAX)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"typed operation table exceeds bytecode encoding");
    void *storage = (void *)code->accesses;
    if (!rbc_lir_grow(c,&storage,&c->value_access_capacity,code->access_count + 1,sizeof(*code->accesses))) return false;
    code->accesses = storage;
    ((XrRbcValueAccess *)code->accesses)[code->access_count] = access;
    uint32_t index = (uint32_t)code->access_count++;
    XrRbcOp op = rbc_value_access_opcode(xr_lir_value_image_view(c->literals->program->value_image), code, index, NULL);
    if (!rbc_lir_emit(c, op, 0, 0, 0, (int64_t)index)) return false;
    if ((op == XR_RBC_MAP_READ || op == XR_RBC_OWNER_MAP_INDEX) && c->code_count - c->blocks[c->diagnostic->block] >= 2) {
        uint32_t *literal = &c->code[c->code_count - 2];
        if (xr_rbc_word_op(*literal) == XR_RBC_STRING_LITERAL_BORROW &&
            rbc_literal_map_pair(code, *literal, literal[1]))
            *literal = (*literal & ~255u) | XR_RBC_STRING_LITERAL_MAP_READ;
    }
    return true;
}
/* With owners_only, plain scalar pairs are left to the caller's parallel
 * register copies and the operation carries only the typed transfers. */
static bool rbc_lir_value_edge(RbcLirCompiler *c, XrLirEdgeView edge, uint32_t ordinal, uint32_t offset,
    bool owners_only) {
    XrRbcValueAccess access = {.operation=XR_RBC_VALUE_EDGE,.index=UINT32_MAX};
    if (c->value_edges) access.index = c->value_edges[((size_t)c->diagnostic->block - 1) * 2 + ordinal - 1];
    XrLirBlockView target;
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,edge.target},&target);
    if (edge.argument_count > UINT32_MAX / 2)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"selected edge arguments exceed indexed capacity");
    uint32_t first = 0;
    if (!rbc_lir_value_arguments(c,NULL,0,&first)) return false;
    access.first = first;
    for (uint32_t p = 0; p < edge.argument_count; ++p) {
        uint32_t pair[] = {edge.arguments[p],target.parameters[p + offset]};
        if (xr_lir_home_stationary_edge(c->homes, pair[0], pair[1])) continue;
        if (owners_only && !c->homes->values[pair[1]].type) continue;
        if (!rbc_lir_value_arguments(c,pair,2,&first)) return false;
        ++access.count;
    }
    return rbc_lir_value_append(c,access);
}

/* The ordinary packed comparison selects exactly one receiver. Both
 * receivers name the originating call access and that access's output SSA. */
static bool rbc_lir_value_invoke(RbcLirCompiler *c,const XrLirInstructionView *i) {
    XrLirBlockView normal,error;
    XrLirEdgeView failure=rbc_lir_error_edge(c,i->edges[1]);
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,i->edges[0].target},&normal);
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,failure.target},&error);
    uint32_t origin=(uint32_t)c->value_code->access_count;
    bool forwards=i->edges[0].argument_count!=0;
    bool indirect = i->op == XR_LIR_INVOKE_INDIRECT;
    XrRbcValueAccess access={.operation=indirect ? XR_RBC_VALUE_INVOKE_INDIRECT : XR_RBC_VALUE_INVOKE,
        .source=forwards, .result=i->type!=XR_LIR_UNIT ? normal.parameters[0] : 0,
        .other=error.parameters[0],.count=i->operand_count};
    if (indirect) {
        access.index = rbc_lir_callable_ordinal(c, rbc_lir_value_type(c, i->operands[0])) + 1;
        access.window = c->register_count - 1;
    } else {
        access.index = c->functions[i->callee - 1] - 1;
        access.window = c->register_count - rbc_lir_scalar_arguments(c->input, i) - 1;
    }
    XrRbcValueAccess failed={.operation=XR_RBC_VALUE_INVOKE_ERROR,.index=origin,.result=access.other};
    XrRbcValueAccess returned={.operation=XR_RBC_VALUE_INVOKE_RESULT,.index=origin,.result=access.result};
    c->invoke_edges=true;
    /* In a recovered function an error edge that reads the status first
     * lands the callee's other failures: they resume at the mark, which
     * forwards the error edge's owners as the business error path does and
     * then enters the landing the dispatch block's failure branch emits. */
    size_t mark=SIZE_MAX;
    if (c->view.recovered && error.instruction_count) {
        XrLirInstructionView read;
        xr_lir_instruction_view(c->input,(XrLirBlock){c->input,c->function.id,failure.target},0,&read);
        if (read.op==XR_LIR_FAIL_STATUS) {
            if (c->dispatch_marks[failure.target]!=SIZE_MAX)
                return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"dispatch block has two marked calls");
            mark=c->code_count+1;
            if (!rbc_lir_emit(c,XR_RBC_RECOVERY_MARK,0,0,0,0) || !rbc_lir_emit(c,XR_RBC_JMP,0,0,0,0)) return false;
        }
    }
    if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first) ||
        !rbc_lir_value_append(c,access) ||
        !rbc_lir_emit(c,XR_RBC_EQI,access.window,0,0,0) ||
        !rbc_lir_emit(c,XR_RBC_JMP,0,0,0,forwards ? 3 : 2) ||
        !rbc_lir_value_append(c,failed) ||
        (forwards && !rbc_lir_value_edge(c,failure,2,1,false)) ||
        !rbc_lir_jump(c,failure.target) ||
        !rbc_lir_value_append(c,returned) ||
        (forwards && !rbc_lir_value_edge(c,i->edges[0],1,xr_lir_edge_parameter_offset(i,0),false)) ||
        !rbc_lir_jump(c,i->edges[0].target)) return false;
    return mark == SIZE_MAX || rbc_lir_dispatch_landing(c, mark, failure);
}
/* A Thread handle is read without suspending. A String or Array result
 * reaches its home through the same value step as an awaited one. */
static bool rbc_lir_thread(RbcLirCompiler *c, const XrLirInstructionView *i, uint32_t result) {
    uint32_t handle = c->slots[i->operands[0]];
    if (i->op == XR_LIR_THREAD_DONE) return rbc_lir_emit(c, XR_RBC_THREAD_DONE, result, handle, 0, 0);
    if (i->type == XR_LIR_UNIT) return rbc_lir_emit(c, XR_RBC_THREAD_JOIN, 0, handle, XR_RBC_AWAIT_UNIT, 0);
    if (i->type != XR_LIR_STRING && i->type != XR_LIR_ARRAY)
        return rbc_lir_emit(c, XR_RBC_THREAD_JOIN, result, handle, 0, 0);
    XrRbcValueAccess take = {.operation=i->type == XR_LIR_ARRAY ? XR_RBC_VALUE_TASK_ARRAY_RESULT :
        XR_RBC_VALUE_TASK_STRING_RESULT, .result=i->result};
    return rbc_lir_emit(c, XR_RBC_THREAD_JOIN, 0, handle, XR_RBC_AWAIT_MANAGED, 0) && rbc_lir_value_append(c, take);
}

/* A worker that may return its business error is awaited to completion
 * first. Its error, when it returned one, takes the second edge; the value
 * path that follows finds the task done. */
static bool rbc_lir_task_error_edge(RbcLirCompiler *c, const XrLirInstructionView *i) {
    XrLirBlockView failed;
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,i->edges[1].target},&failed);
    bool forwards = i->edges[1].argument_count != 0;
    XrRbcValueAccess probe = {.operation=XR_RBC_VALUE_TASK_ERROR,.source=i->operands[0],
        .result=failed.parameters[0],.window=c->register_count-1};
    return rbc_lir_emit(c,XR_RBC_TASK_AWAIT,0,c->slots[i->operands[0]],XR_RBC_AWAIT_COMPLETION,0) &&
        rbc_lir_value_append(c,probe) &&
        rbc_lir_emit(c,XR_RBC_EQI,probe.window,0,0,0) &&
        rbc_lir_emit(c,XR_RBC_JMP,0,0,0,1 + forwards) &&
        (!forwards || rbc_lir_value_edge(c,i->edges[1],2,1,false)) &&
        rbc_lir_jump(c,i->edges[1].target);
}
/* A group whose members may throw: the join word leaves the first business
 * error's ordinal plus one in the window, the probe rebuilds the error into
 * the error edge's home, and the branch follows it. */
static bool rbc_lir_scope_error_join(RbcLirCompiler *c, const XrLirInstructionView *i) {
    XrLirBlockView failed;
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,i->edges[1].target},&failed);
    bool forwards = i->edges[1].argument_count != 0;
    XrRbcValueAccess probe = {.operation=XR_RBC_VALUE_SCOPE_ERROR,
        .result=failed.parameters[0],.window=c->register_count-1};
    return rbc_lir_emit(c,XR_RBC_SCOPE_JOIN_ERROR,c->slots[i->operands[0]],probe.window,0,0) &&
        rbc_lir_value_append(c,probe) &&
        rbc_lir_emit(c,XR_RBC_EQI,probe.window,0,0,0) &&
        rbc_lir_emit(c,XR_RBC_JMP,0,0,0,1 + forwards) &&
        (!forwards || rbc_lir_value_edge(c,i->edges[1],2,1,false)) &&
        rbc_lir_jump(c,i->edges[1].target) &&
        rbc_lir_edge(c,i->edges[0],1);
}
static bool rbc_lir_checked_primitive(RbcLirCompiler *c, const XrLirInstructionView *i,
    XrRbcValueAccess access) {
    XrLirBlockView normal, failed_block;
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,i->edges[0].target},&normal);
    xr_lir_block_view(c->input,(XrLirBlock){c->input,c->function.id,i->edges[1].target},&failed_block);
    uint32_t origin = (uint32_t)c->value_code->access_count;
    uint32_t result = xr_lir_edge_parameter_offset(i, 0);
    access.result = result ? normal.parameters[0] : 0;
    access.other = failed_block.parameters[0];
    access.window = c->register_count - 1;
    if (access.operation == XR_RBC_VALUE_CHECKED_EMPTY_ARRAY) {
        XrLirArrayIntrinsic constructor;
        XrLirArrayShape shape;
        XrLirValue array_value = {c->input, c->function.id, access.result};
        if (i->bits > UINT32_MAX || !c->homes || !c->homes->values[access.result].type ||
            xr_lir_array_intrinsic_view(c->input,(uint32_t)i->bits,&constructor)!=XR_LIR_OK ||
            constructor.operation!=XR_LIR_ARRAY_OP_NEW ||
            xr_lir_array_shape_view(c->input,array_value,&shape)!=XR_LIR_OK || shape.element!=constructor.result_element)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"checked empty Array requires its exact result home");
        access.index = c->homes->values[access.result].type;
    }
    if (access.operation == XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY) {
        if (!c->homes || !c->homes->values[access.result].type)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "capture buffer lost its byte Array home");
        access.index = c->homes->values[access.result].type;
    }
    bool forwards = i->edges[0].argument_count || i->edges[1].argument_count;
    access.count = forwards;
    XrRbcValueAccess failed = {.operation=XR_RBC_VALUE_CHECKED_ERROR,.index=origin,.result=access.other};
    XrRbcValueAccess returned = {.operation=XR_RBC_VALUE_CHECKED_RESULT,.index=origin,.result=access.result};
    c->invoke_edges = true;
    return rbc_lir_value_append(c,access) &&
        rbc_lir_emit(c,XR_RBC_EQI,access.window,0,0,0) && rbc_lir_emit(c,XR_RBC_JMP,0,0,0,2 + forwards) &&
        rbc_lir_value_append(c,failed) &&
        (!forwards || rbc_lir_value_edge(c,i->edges[1],2,1,false)) &&
        rbc_lir_jump(c,i->edges[1].target) &&
        rbc_lir_value_append(c,returned) &&
        (!forwards || rbc_lir_value_edge(c,i->edges[0],1,result,false)) &&
        rbc_lir_jump(c,i->edges[0].target);
}
static bool rbc_lir_value_display(RbcLirCompiler *c,const XrLirInstructionView *i,XrRbcValueAccess *access) {
    XrLirType type=rbc_lir_value_type(c,i->operands[0]);
    if (xr_lir_tuple_display_type(c->input, type) || xr_lir_json_scalar_type(c->input, type)) {
        access->operation = XR_RBC_VALUE_DISPLAY;
        return true;
    }
    XrLirTypeLayout layout={0};
    if (xr_lir_type_layout(c->input,type,&layout)!=XR_LIR_OK || layout.managed || layout.size>UINT32_MAX)
        return rbc_lir_fail(c,XR_RBC_COMPILE_UNSUPPORTED,"display value has no exact inline scalar layout");
    XrtPodDisplay display={.physical={(uint32_t)layout.size,layout.alignment,layout.scalar_count}};
    while (type>=XR_LIR_TYPE_COUNT) {
        XrLirTypeView shape={0};
        if (xr_lir_type_view(c->input,type,&shape)!=XR_LIR_OK || shape.kind!=XR_LIR_TYPE_NULLABLE || shape.element>=type ||
            display.nullable_depth==UINT32_MAX)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"display lost its closed Nullable scalar");
        ++display.nullable_depth; type=shape.element;
    }
    display.scalar=lir_pod_scalar(type);
    XrRbcValueCode *code=c->value_code;
    if (display.scalar>=XR_POD_SCALAR_COUNT || code->display_count>UINT32_MAX)
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"display description exceeds its scalar or index range");
    void *storage=(void *)code->displays;
    if (!rbc_lir_grow(c,&storage,&c->value_display_capacity,code->display_count+1,sizeof(display))) return false;
    code->displays=storage;
    access->index=(uint32_t)code->display_count;
    ((XrtPodDisplay *)storage)[code->display_count++]=display;
    access->operation=XR_RBC_VALUE_DISPLAY;
    return true;
}
#include "xrbc_lir_value_callable.inc.c"
#include "xrbc_lir_value_cell.inc.c"
static bool rbc_lir_slice_access(RbcLirCompiler *c, const XrLirInstructionView *instruction,
    XrLirSliceIntrinsic shape, XrRbcValueAccess *access) {
    *access=(XrRbcValueAccess){.operation=XR_RBC_VALUE_SLICE,.result=instruction->result,
        .source=shape.operation==XR_LIR_SLICE_OP_NEW &&
            (shape.binding_type==XR_LIR_STATE_REF || shape.binding_type==XR_LIR_STRING_CELL ||
             shape.binding_type==XR_LIR_STRING) ? shape.binding_type : 0,
        .index=(uint32_t)shape.operation,.count=instruction->operand_count};
    if (!rbc_lir_value_arguments(c,instruction->operands,instruction->operand_count,&access->first)) return false;
    bool construct=xr_lir_slice_role_creates(shape.operation);
    if (construct || xr_lir_slice_role_ends(shape.operation)) {
        uint32_t value=construct ? instruction->result : instruction->operands[0];
        access->window=rbc_lir_callable_event(c,construct ? XR_LIR_OWNERSHIP_VIEW_VALUE : XR_LIR_OWNERSHIP_VIEW_END,value);
        if (!access->window) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Slice operation lost its common loan event");
    }
    return true;
}
static bool rbc_lir_string_binding_operation(RbcLirCompiler *c,uint32_t role,XrRbcValueAccess *access) {
    if (role==XR_LIR_STRING_OP_READ_REF) access->operation=XR_RBC_VALUE_BINDING_READ;
    else if (role==XR_LIR_STRING_OP_WRITE_REF) access->operation=XR_RBC_VALUE_BINDING_WRITE;
    else if (role==XR_LIR_STRING_OP_APPEND_CELL || role==XR_LIR_STRING_OP_APPEND_STATE || role==XR_LIR_STRING_OP_APPEND_REF) {
        access->operation=XR_RBC_VALUE_STRING_APPEND_BINDING;
        /* The suffix and the destination can both be borrowed. Even a
         * function without local owner slots prepares the backing family. */
        c->value_code->string_binding_setup=true;
        access->index=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_STRING_OPERATION,access->source);
        if (!access->index) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"String binding append lost its common event");
    } else return rbc_lir_fail(c,XR_RBC_COMPILE_UNSUPPORTED,"String operation has no fixed binding receiver");
    return true;
}
static bool rbc_lir_fixed_binding(RbcLirCompiler *c,uint32_t value) {
    const XrLirHomeBinding *binding=c->homes && c->homes->bindings ? &c->homes->bindings[value] : NULL;
    const XrtValueImage *image=xr_lir_value_image_view(c->literals->program->value_image);
    return binding && image && binding->type && binding->type<=image->type_count &&
        (image->types[binding->type-1].kind==XRT_VALUE_STRING ||
         image->types[binding->type-1].kind==XRT_VALUE_MAP_STRING_I64 ||
         (binding->kind==XR_LIR_HOME_BINDING_LOCAL &&
          (image->types[binding->type-1].kind==XRT_VALUE_MAP_STRING_JSON_SCALAR ||
           image->types[binding->type-1].kind==XRT_VALUE_MAP_STRING_RECORD ||
           image->types[binding->type-1].kind==XRT_VALUE_MAP_STRING_STRING ||
           image->types[binding->type-1].kind==XRT_VALUE_MAP_STRING_BOOL ||
           image->types[binding->type-1].kind==XRT_VALUE_MAP_STRING_F64)) ||
         image->types[binding->type-1].kind==XRT_VALUE_SET_I64 ||
         image->types[binding->type-1].kind==XRT_VALUE_CLASS);
}
static bool rbc_lir_array_local_metadata(RbcLirCompiler *c,XrRbcValueAccess *access,uint32_t receiver) {
    const XrLirHomeBinding *binding=c->homes->bindings ? &c->homes->bindings[receiver] : NULL;
    const XrtValueImage *image=xr_lir_value_image_view(c->literals->program->value_image);
    if (!binding || binding->kind!=XR_LIR_HOME_BINDING_LOCAL || !binding->type || !image ||
        binding->type>image->type_count) return true;
    /* Inline edits and task pushes name their actual local operation. */
    const XrtValueImageType *type = &image->types[binding->type - 1];
    bool push = access->index == XR_LIR_ARRAY_OP_PUSH &&
        (type->kind == XRT_VALUE_ARRAY_INLINE || xrt_value_kind_is_task_array(type->kind));
    bool set = access->index == XR_LIR_ARRAY_OP_SET && type->kind == XRT_VALUE_ARRAY_INLINE &&
        type->element && (xrt_value_image_json_scalar_shape(image, type->element - 1) ||
            xrt_value_image_nested_array_element(image, type->element - 1) ||
            (type->element < binding->type &&
                (xrt_value_kind_is_scalar_map(image->types[type->element - 1].kind) ||
                xrt_value_image_array_row_set(image, type->element - 1))));
    if (!push && !set) return true;
    while (c->array_local_cursor<c->homes->event_count) {
        size_t n=c->array_local_cursor++;
        const XrLirHomeEvent *event=&c->homes->events[n];
        if (event->kind!=XR_LIR_OWNERSHIP_ARRAY_OPERATION) continue;
        if (event->block<c->diagnostic->block ||
            (event->block==c->diagnostic->block && event->instruction<c->diagnostic->instruction)) continue;
        if (event->block!=c->diagnostic->block || event->instruction!=c->diagnostic->instruction ||
            event->source!=receiver || event->operation!=access->index)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"local Array update lost its actual common operation");
        if (n>=UINT32_MAX) return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"local Array event exceeds typed code");
        /* ARRAY otherwise leaves other zero. This is a common event ordinal,
         * not mutation authority inferred from the live reference count. */
        access->other=(uint32_t)n+1;
        return true;
    }
    return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"local Array update lost its common operation");
}
static uint32_t rbc_lir_binding_event(RbcLirCompiler *c,uint32_t kind,uint32_t receiver) {
    while (c->binding_event_cursor<c->homes->event_count) {
        size_t n=c->binding_event_cursor++;
        const XrLirHomeEvent *event=&c->homes->events[n];
        if (event->kind<XR_LIR_OWNERSHIP_BINDING_NEW || event->kind>XR_LIR_OWNERSHIP_BINDING_WRITE ||
            event->kind==XR_LIR_OWNERSHIP_BINDING_BORROW || !event->source || !rbc_lir_fixed_binding(c,event->source)) continue;
        return event->kind==kind && event->block==c->diagnostic->block &&
            event->instruction==c->diagnostic->instruction && event->source==receiver && n<UINT32_MAX ? (uint32_t)n+1 : 0;
    }
    return 0;
}
static bool rbc_lir_binding_forwarding_metadata(RbcLirCompiler *c,XrRbcValueAccess *access) {
    bool create=access->operation==XR_RBC_VALUE_BINDING_NEW;
    if (!c->homes || (!create && access->operation!=XR_RBC_VALUE_BINDING_READ)) return true;
    uint32_t receiver=create ? access->result : access->source;
    uint32_t value=create ? access->source : access->result;
    /* Other event families can precede the ordered binding facts. Advance only
     * through forwarding candidates before comparing their real LIR positions. */
    while (c->binding_forwarding_cursor<c->homes->event_count) {
        size_t n=c->binding_forwarding_cursor;
        const XrLirHomeEvent *event=&c->homes->events[n];
        bool take=event->kind==XR_LIR_OWNERSHIP_BINDING_READ &&
            event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE;
        if (!take && !event->forwarding_mode && !event->forwarding_drop) { ++c->binding_forwarding_cursor; continue; }
        if (event->block>c->diagnostic->block || (event->block==c->diagnostic->block &&
                event->instruction>c->diagnostic->instruction)) break;
        ++c->binding_forwarding_cursor;
        if (event->block!=c->diagnostic->block || event->instruction!=c->diagnostic->instruction) continue;
        XrLirInstructionView drop={0};
        const XrLirHomeBinding *binding=c->homes->bindings ? &c->homes->bindings[receiver] : NULL;
        const XrtValueImage *image=xr_lir_value_image_view(c->literals->program->value_image);
        if (!binding || !binding->type || !image || binding->type>image->type_count)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"binding forwarding lost its admitted type");
        XrtValueKind kind=image->types[binding->type-1].kind;
        bool map=kind==XRT_VALUE_MAP_STRING_I64;
        if (take) {
            if (create || access->index || !xrt_value_kind_is_array(kind) || event->source!=receiver ||
                event->target!=value || event->edge!=1 || !event->target_block || n>=UINT32_MAX ||
                binding->kind!=XR_LIR_HOME_BINDING_LOCAL || event->forwarding_mode || event->forwarding_drop)
                return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Array read-back lost its checked owner move");
            access->index=(uint32_t)n+1;
            return true;
        }
        bool valid_index=map ? access->index==n+1 : access->index==0;
        XrLirOp release=map ? (create ? XR_LIR_MAP_DROP : XR_LIR_MAP_CELL_DROP) :
            (create ? XR_LIR_ARRAY_DROP : XR_LIR_ARRAY_CELL_DROP);
        if (event->kind!=(uint32_t)(create ? XR_LIR_OWNERSHIP_BINDING_NEW : XR_LIR_OWNERSHIP_BINDING_READ) ||
            event->source!=receiver || event->target!=value || event->forwarding_mode!=XR_LIR_OWNERSHIP_TRANSFER_MOVE ||
            event->instruction==UINT32_MAX || event->forwarding_drop!=event->instruction+1 ||
            binding->kind!=XR_LIR_HOME_BINDING_LOCAL || (!map && !xrt_value_kind_is_array(kind)) || !valid_index ||
            xr_lir_instruction_view(c->input,(XrLirBlock){c->input,c->function.id,c->diagnostic->block},
                c->diagnostic->instruction,&drop)!=XR_LIR_OK ||
            drop.op!=release || drop.result ||
            drop.operand_count!=1 || drop.operands[0]!=access->source || n>=UINT32_MAX)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"binding forwarding lost its actual adjacent release");
        access->index=(uint32_t)n+1;
        return true;
    }
    return true;
}
static bool rbc_lir_binding_metadata(RbcLirCompiler *c,XrRbcValueAccess *access) {
    bool binding=access->operation>=XR_RBC_VALUE_BINDING_NEW && access->operation<=XR_RBC_VALUE_BINDING_DROP;
    uint32_t receiver=access->operation==XR_RBC_VALUE_BINDING_NEW ? access->result : access->source;
    if ((binding && rbc_lir_fixed_binding(c,receiver)) ||
        access->operation==XR_RBC_VALUE_STRING_APPEND_BINDING) {
        if (binding) {
            XrLirOwnershipFactKind kind=access->operation==XR_RBC_VALUE_BINDING_NEW ? XR_LIR_OWNERSHIP_BINDING_NEW :
                access->operation==XR_RBC_VALUE_BINDING_READ ? XR_LIR_OWNERSHIP_BINDING_READ :
                access->operation==XR_RBC_VALUE_BINDING_WRITE ? XR_LIR_OWNERSHIP_BINDING_WRITE : XR_LIR_OWNERSHIP_BINDING_RELEASE;
            access->index=rbc_lir_binding_event(c,kind,receiver);
            if (!access->index) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"binding lost its common access event");
        }
        if (access->operation!=XR_RBC_VALUE_BINDING_READ && access->operation!=XR_RBC_VALUE_BINDING_DROP) {
            access->window=UINT32_MAX;
            uint32_t input=access->operation==XR_RBC_VALUE_BINDING_NEW ? access->source : access->other;
            bool staged=access->operation!=XR_RBC_VALUE_STRING_APPEND_BINDING && c->homes->values[input].parameter;
            if (staged) {
                while (c->binding_workspace_cursor<c->homes->workspace_count) {
                    size_t w=c->binding_workspace_cursor++;
                    const XrLirHomeWorkspace *workspace=&c->homes->workspaces[w];
                    if (workspace->kind!=XR_LIR_HOME_WORKSPACE_VALUE || !workspace->value ||
                        !rbc_lir_fixed_binding(c,workspace->value)) continue;
                    if (workspace->block!=c->diagnostic->block || workspace->instruction!=c->diagnostic->instruction ||
                        workspace->value!=receiver || workspace->type!=c->homes->bindings[receiver].type)
                        return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"binding copy lost its exact pending workspace");
                    if (w>=UINT32_MAX) return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"binding workspace ordinal exceeds typed code");
                    access->window=(uint32_t)w; break;
                }
            }
            if (staged && access->window==UINT32_MAX)
                return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"binding copy lost its pending workspace");
        }
    }
    return rbc_lir_binding_forwarding_metadata(c,access);
}
static bool rbc_lir_process_fields(const XrLirModule *module, uint32_t function, XrLirType payload) {
    XrLirFunctionView body;
    XrLirTypeView record;
    const XrLirRecordField *fields;
    uint32_t count;
    if (xr_lir_function_view(module, (XrLirFunction){module,function}, &body) != XR_LIR_OK ||
        body.kind != XR_LIR_FUNCTION_DEFINITION || body.result != payload || body.parameter_count != 2 ||
        body.parameter_types[0] != XR_LIR_I64 || body.parameter_types[1] != XR_LIR_I1 ||
        body.error || body.cleanup_owner || body.generator || body.initializer_module ||
        body.entry != 1 || !body.block_count || body.block_count > 3 ||
        xr_lir_type_view(module, payload, &record) != XR_LIR_OK ||
        (record.kind != XR_LIR_TYPE_TUPLE && record.kind != XR_LIR_TYPE_RECORD) ||
        xr_lir_aggregate_fields(module, payload, &fields, &count) != XR_LIR_OK ||
        count != 2 || fields[0].type != XR_LIR_I64 || fields[1].type != XR_LIR_I1 ||
        fields[0].flags || fields[1].flags) return false;
    for (uint32_t b = 1; b <= body.block_count; ++b) {
        XrLirBlock block = {module,function,b};
        XrLirBlockView view;
        if (xr_lir_block_view(module, block, &view) != XR_LIR_OK || view.instruction_count > 3) return false;
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView op;
            if (xr_lir_instruction_view(module, block, n, &op) != XR_LIR_OK) return false;
            switch (op.op) {
            case XR_LIR_CONST: case XR_LIR_ICMP:
                if (op.type != XR_LIR_I64 && op.type != XR_LIR_I1) return false;
                break;
            case XR_LIR_BR: case XR_LIR_CONDBR:
                for (uint32_t edge = 0; edge < op.edge_count; ++edge)
                    if (op.edges[edge].target <= b) return false;
                break;
            case XR_LIR_RECORD_NEW:
                if (op.type != payload) return false;
                break;
            case XR_LIR_RET: break;
            default: return false;
            }
        }
    }
    return true;
}

/* C allocates this constructor's frame at CLASS_NEW. A pure prefix lets
 * the earlier register-frame reservation report failure at that site. */
static bool rbc_lir_process_constructor(const RbcLirCompiler *c, const XrLirInstructionView *creation) {
    if (c->view.result != creation->type || !xr_lir_sys_process_class(c->input, creation->type) ||
        c->view.block_count != 1 || c->view.parameter_count != 2 || c->view.error ||
        c->view.parameter_types[0] != XR_LIR_I64 || c->view.parameter_types[1] != XR_LIR_I1) return false;
    XrLirBlock block = {c->input,c->function.id,c->view.entry};
    XrLirInstructionView fields, id, open, construct;
    return xr_lir_instruction_view(c->input, block, 0, &fields) == XR_LIR_OK &&
        xr_lir_instruction_view(c->input, block, 1, &id) == XR_LIR_OK &&
        xr_lir_instruction_view(c->input, block, 2, &open) == XR_LIR_OK &&
        xr_lir_instruction_view(c->input, block, 3, &construct) == XR_LIR_OK &&
        fields.op == XR_LIR_CALL && fields.operand_count == 2 &&
        fields.operands[0] == c->view.parameters[0] && fields.operands[1] == c->view.parameters[1] &&
        id.op == XR_LIR_RECORD_FIELD && id.operands[0] == fields.result && id.bits == 0 &&
        open.op == XR_LIR_RECORD_FIELD && open.operands[0] == fields.result && open.bits == 1 &&
        construct.op == XR_LIR_CLASS_NEW && construct.result == creation->result &&
        creation->operand_count == 2 && creation->operands[0] == id.result && creation->operands[1] == open.result &&
        rbc_lir_process_fields(c->input, fields.callee, fields.type);
}

static bool rbc_lir_value_instruction(RbcLirCompiler *c, const XrLirInstructionView *i, bool *handled) {
    *handled = false;
    if (!c->typed_values) return true;
    if (!rbc_lir_cell_access(c,i,handled)) return false;
    if (*handled) return true;
    XrRbcValueAccess access = {.result=i->result,.source=i->operand_count ? i->operands[0] : 0,
        .other=i->operand_count > 1 ? i->operands[1] : 0};
    /* The landing formal already lives where its chain does: no adopt word,
     * and a String hold or unhold on that chain has nothing to move. */
    if ((i->op == XR_LIR_PARAMETER_ADOPT || i->op == XR_LIR_STRING_HOLD || i->op == XR_LIR_STRING_UNHOLD) &&
        c->homes && i->result && i->result <= c->homes->value_count && c->homes->values[i->result].landing) {
        *handled = true; return true;
    }
    /* A landing Map's Cell is the caller's landing: binding the adopted owner,
     * releasing it, reading the Cell for the return and releasing the Cell
     * leave the one owner where it is. */
    if (c->homes && c->homes->landing_parameter) {
        const XrLirHomeBinding *bindings = c->homes->bindings;
        bool landing_cell = bindings && ((i->op == XR_LIR_CELL_NEW && i->type == XR_LIR_MAP_STRING_I64_CELL &&
                bindings[i->result].kind == XR_LIR_HOME_BINDING_LANDING) ||
            (i->op == XR_LIR_MAP_CELL_DROP && bindings[i->operands[0]].kind == XR_LIR_HOME_BINDING_LANDING));
        bool landing_owner = (i->op == XR_LIR_MAP_DROP && c->homes->values[i->operands[0]].landing) ||
            (i->op == XR_LIR_CELL_READ && i->type == XR_LIR_MAP_STRING_I64 && c->homes->values[i->result].landing);
        if (landing_cell || landing_owner) { *handled = true; return true; }
    }
    switch (i->op) {
    case XR_LIR_ASSERT_CONDITION: access.operation = XR_RBC_VALUE_ASSERT_CONDITION; break;
    case XR_LIR_PANIC_TAKE:
        if (!i->result) return true;
        access = (XrRbcValueAccess){.operation=XR_RBC_VALUE_PANIC_TAKE,.result=i->result};
        break;
    /* A typed frame leaves through its activation; the status stays pending. */
    case XR_LIR_FAIL_RETURN:
        if (!c->view.recovered) return true;
        access = (XrRbcValueAccess){.operation=XR_RBC_VALUE_FAIL_RETURN};
        break;
    case XR_LIR_SET_NEW: case XR_LIR_SET_LEN: case XR_LIR_SET_CONTAINS:
    case XR_LIR_SET_DISPLAY:
    case XR_LIR_SET_ADD: case XR_LIR_SET_REMOVE: case XR_LIR_SET_CLEAR:
        access=(XrRbcValueAccess){.operation=XR_RBC_VALUE_SET,.result=i->result,
            .index=(uint32_t)i->op,.count=i->operand_count,.window=UINT32_MAX,
            .other=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_SET_OPERATION,i->op!=XR_LIR_SET_NEW && i->operand_count ? i->operands[0] : 0)};
        if (!access.other) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Set operation lost its exact common event");
        if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first)) return false;
        break;
    case XR_LIR_MAP_LITERAL_NEW:
        if (!i->bits || i->bits > c->literals->program->module.map_literal_count)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Map literal lost its owned provenance");
        access = (XrRbcValueAccess){.operation=XR_RBC_VALUE_MAP_LITERAL,.result=i->result,
            .index=(uint32_t)i->bits,.count=i->operand_count,.window=UINT32_MAX};
        if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first)) return false;
        break;
    case XR_LIR_SLICE_FORMAL_CLEANUP:
        /* The common verifier ends only this independent formal loan. */
        *handled=true; return true;
    case XR_LIR_SLICE_CLEANUP:
        if (!i->bits || i->bits>UINT32_MAX || !c->homes || !c->homes->values || i->bits>c->homes->value_count)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Slice cleanup lost its resource target");
        access=(XrRbcValueAccess){.operation=XR_RBC_VALUE_SLICE,.index=XR_LIR_SLICE_OP_CLEANUP,
            .window=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_VIEW_END,(uint32_t)i->bits)};
        if (!access.window)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Slice cleanup lost its common keeper event");
        {
            const XrLirHomeEvent *event=&c->homes->events[access.window-1];
            const XrLirValueHome *home=&c->homes->values[(uint32_t)i->bits];
            if (event->view_operation!=XR_LIR_SLICE_OP_CLEANUP || event->target ||
                event->view_storage!=XR_LIR_SLICE_STORAGE_LOCAL_KEEPER ||
                event->view_workspace!=home->view_workspace ||
                event->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE ||
                event->hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_NONE ||
                (uint32_t)event->view_cleanup>XR_LIR_SLICE_CLEANUP_UNCONSTRUCTED)
                return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Slice cleanup disagrees with its common keeper event");
            /* The verified common plan still ends the loan.
             * Its private keeper cannot exist on this path, so emit no access
             * instead of publishing a runtime flag that could skip a clear. */
            if (event->view_cleanup==XR_LIR_SLICE_CLEANUP_UNCONSTRUCTED) {
                *handled=true; return true;
            }
        }
        break;
    case XR_LIR_GUARDED_CLASS_SLOT_WRITE: {
        XrLirInstructionView release;
        if (!xr_lir_class_guard_cleanup(c->input, i->callee, false, &release))
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "protected slot edit lost its writer lock release");
        access.operation = XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE;
        access.index = rbc_lir_callable_ordinal(c, rbc_lir_value_type(c, i->operands[0])) + 1;
        access.first = (uint32_t)i->bits;
        access.count = (uint32_t)release.bits;
        access.window = (uint32_t)(release.bits >> 32);
        break;
    }
    case XR_LIR_PROTECTED_I64_CALL:
        access.operation = XR_RBC_VALUE_PROTECTED_I64_CALL;
        access.index = rbc_lir_callable_ordinal(c, rbc_lir_value_type(c, i->operands[0])) + 1;
        break;
    case XR_LIR_CLASS_I64_REF_CALL:
        access.operation = XR_RBC_VALUE_CLASS_I64_REF_CALL;
        access.index = c->functions[i->callee - 1] - 1;
        access.first = (uint32_t)i->bits;
        break;
    case XR_LIR_GUARDED_UNIT_CALL: case XR_LIR_GUARDED_I64_CALL: {
        XrLirInstructionView cleanup;
        if (!xr_lir_class_guard_cleanup(c->input, i->callee, i->op == XR_LIR_GUARDED_I64_CALL, &cleanup))
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "guarded callback lost its registered release");
        access.operation = XR_RBC_VALUE_GUARDED_UNIT_CALL;
        access.index = rbc_lir_callable_ordinal(c, rbc_lir_value_type(c, i->operands[0])) + 1;
        access.first = (uint32_t)cleanup.bits;
        access.count = (uint32_t)(cleanup.bits >> 32);
        access.window = 0;
        if (i->op == XR_LIR_GUARDED_I64_CALL) {
            access.operation = cleanup.op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ? XR_RBC_VALUE_GUARDED_I64_READ_CALL
                : XR_RBC_VALUE_GUARDED_I64_CALL;
            if (!rbc_lir_value_arguments(c, i->operands + 2, 1, &access.window)) return false;
        }
        break;
    }
    case XR_LIR_FUNCTION_REF: case XR_LIR_FUNCTION_WEAKEN: case XR_LIR_FUNCTION_BIND:
    case XR_LIR_FUNCTION_SCOPE_LEAVE: case XR_LIR_CALL_INDIRECT:
        if (i->op==XR_LIR_FUNCTION_BIND && !rbc_lir_callable_type(c->input,i->type)) return true;
        if (i->op==XR_LIR_FUNCTION_SCOPE_LEAVE && !rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_CALLABLE_SCOPE_EXIT,0)) return true;
        if (!rbc_lir_function_access(c,i,&access)) return false;
        *handled=true;
        return rbc_lir_value_append(c,access) &&
            (i->op!=XR_LIR_FUNCTION_SCOPE_LEAVE || rbc_lir_function_releases(c));
    case XR_LIR_STRING_LITERAL:
        access.operation = XR_RBC_VALUE_STRING_LITERAL;
        if (!rbc_lir_literal(c,(uint32_t)i->bits,&access.index)) return false;
        /* A borrowed literal reads the execution's literal table by index. */
        if (c->homes && i->result && i->result <= c->homes->value_count &&
            c->homes->values[i->result].literal_borrow) {
            XrRbcValueCode *code = c->value_code;
            if (!code->literals) {
                uint32_t *literals = xr_calloc((size_t)code->value_count + 1, sizeof(*literals));
                if (!literals) return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot own borrowed literal indexes");
                code->literals = literals;
            }
            ((uint32_t *)code->literals)[i->result] = access.index + 1;
        }
        break;
    case XR_LIR_CHANNEL_SELECT:
        access = (XrRbcValueAccess){.operation=XR_RBC_VALUE_CHANNEL_SELECT, .result=i->result,
            .index=(uint32_t)i->bits, .count=i->operand_count};
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        break;
    case XR_LIR_ATOMIC_TOGGLE: access.operation=XR_RBC_VALUE_ATOMIC_TOGGLE; access.index=(uint32_t)i->bits; break;
    case XR_LIR_ATOMIC_COMPARE_EXCHANGE:
        access.operation = XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE;
        access.index = (uint32_t)i->bits;
        access.count = 1;
        if (!rbc_lir_value_arguments(c, i->operands + 2, 1, &access.first)) return false;
        break;
    case XR_LIR_ATOMIC_FETCH_ADD: access.operation=XR_RBC_VALUE_ATOMIC_FETCH_ADD; access.index=(uint32_t)i->bits; break;
    case XR_LIR_ATOMIC_FETCH_SUB: access.operation=XR_RBC_VALUE_ATOMIC_FETCH_SUB; access.index=(uint32_t)i->bits; break;
    case XR_LIR_ATOMIC_SWAP: access.operation=XR_RBC_VALUE_ATOMIC_SWAP; access.index=(uint32_t)i->bits; break;
    case XR_LIR_ATOMIC_NEW: access.operation=XR_RBC_VALUE_ATOMIC_NEW; break;
    case XR_LIR_GENERATOR_NEW:
        access = (XrRbcValueAccess){.operation=XR_RBC_VALUE_GENERATOR_NEW, .result=i->result,
            .index=c->functions[i->callee-1]-1, .count=i->operand_count};
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        break;
    case XR_LIR_STRING_RUNES: access.operation=XR_RBC_VALUE_STRING_RUNES; break;
    case XR_LIR_GENERATOR_YIELD: access.operation=XR_RBC_VALUE_GENERATOR_YIELD; break;
    case XR_LIR_ITERATOR_HAS_NEXT: access.operation=XR_RBC_VALUE_ITERATOR_HAS_NEXT; break;
    case XR_LIR_ITERATOR_NEXT: access.operation=XR_RBC_VALUE_ITERATOR_NEXT; break;
    case XR_LIR_ITERATOR_NTH: access.operation=XR_RBC_VALUE_ITERATOR_NTH; break;
    case XR_LIR_PARALLEL_PLAN_LIMIT:
        access.operation = XR_RBC_VALUE_PARALLEL_PLAN_LIMIT;
        break;
    case XR_LIR_PARALLEL_PLAN_RANGE: case XR_LIR_PARALLEL_PLAN_REDUCE: case XR_LIR_PARALLEL_PLAN_MAP:
        access = (XrRbcValueAccess){
            .operation=i->op == XR_LIR_PARALLEL_PLAN_REDUCE ?
                XR_RBC_VALUE_PARALLEL_PLAN_REDUCE : i->op == XR_LIR_PARALLEL_PLAN_MAP ?
                XR_RBC_VALUE_PARALLEL_PLAN_MAP : XR_RBC_VALUE_PARALLEL_PLAN_RANGE,
            .result=i->result, .count=i->operand_count,
            .index=i->op == XR_LIR_PARALLEL_PLAN_REDUCE ? (uint32_t)lir_pod_scalar(i->type) : 0
        };
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        break;
    case XR_LIR_PARALLEL_MAP_INTO: case XR_LIR_PARALLEL_PLAN_MAP_INTO: {
        bool plan = i->op == XR_LIR_PARALLEL_PLAN_MAP_INTO;
        access = (XrRbcValueAccess){
            .operation=plan ? XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO : XR_RBC_VALUE_PARALLEL_MAP_INTO,
            .count=i->operand_count
        };
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        access.index = rbc_lir_callable_event(c, XR_LIR_OWNERSHIP_ARRAY_OPERATION, i->operands[plan ? 5 : 4]);
        if (!access.index) return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "parallel Array replacement lost its operation");
        break;
    }
    case XR_LIR_PARALLEL_RANGE: case XR_LIR_PARALLEL_MAP: case XR_LIR_PARALLEL_REDUCE:
        access = (XrRbcValueAccess){
            .operation=i->op == XR_LIR_PARALLEL_REDUCE ? XR_RBC_VALUE_PARALLEL_REDUCE :
                i->op == XR_LIR_PARALLEL_MAP ? XR_RBC_VALUE_PARALLEL_MAP : XR_RBC_VALUE_PARALLEL_RANGE,
            .result=i->result, .count=i->operand_count,
            .index=i->op == XR_LIR_PARALLEL_REDUCE ? (uint32_t)lir_pod_scalar(i->type) : 0
        };
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        break;
    case XR_LIR_ITERATOR_CLOSE: access.operation=XR_RBC_VALUE_ITERATOR_CLOSE; break;
    case XR_LIR_CHANNEL_PRODUCE: access.operation=XR_RBC_VALUE_CHANNEL_PRODUCE; break;
    case XR_LIR_CHANNEL_MERGE:
        access = (XrRbcValueAccess){.operation=XR_RBC_VALUE_CHANNEL_MERGE, .result=i->result, .count=i->operand_count};
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        break;
    case XR_LIR_ATOMIC_LOAD: access.operation=XR_RBC_VALUE_ATOMIC_LOAD; access.index=(uint32_t)i->bits; break;
    case XR_LIR_ATOMIC_STORE: access.operation=XR_RBC_VALUE_ATOMIC_STORE; access.index=(uint32_t)i->bits; break;
    case XR_LIR_CHANNEL_NEW: access.operation=XR_RBC_VALUE_CHANNEL_NEW; break;
    case XR_LIR_CHANNEL_SEND_GUARD: access.operation=XR_RBC_VALUE_CHANNEL_SEND_GUARD; break;
    case XR_LIR_CHANNEL_RECV_DISCARD_GUARD: access.operation=XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD; break;
    case XR_LIR_CHANNEL_SEND: access.operation=XR_RBC_VALUE_CHANNEL_SEND; break;
    case XR_LIR_CHANNEL_RECV: access.operation=XR_RBC_VALUE_CHANNEL_RECV; break;
    case XR_LIR_CHANNEL_RECV_OR: access.operation=XR_RBC_VALUE_CHANNEL_RECV_OR; break;
    case XR_LIR_CHANNEL_RECV_TIMEOUT: access.operation=XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT; break;
    case XR_LIR_CHANNEL_SEND_TIMEOUT:
        access.operation=XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT;
        access.index=i->operands[2];
        break;
    case XR_LIR_CHANNEL_TRY_SEND: access.operation=XR_RBC_VALUE_CHANNEL_TRY_SEND; break;
    case XR_LIR_PANIC_INFO_CODE: access.operation=XR_RBC_VALUE_PANIC_INFO_CODE; break;
    case XR_LIR_PANIC_INFO_MESSAGE: access.operation=XR_RBC_VALUE_PANIC_INFO_MESSAGE; break;
    case XR_LIR_PANIC_INFO_REPLACED_ERROR: access.operation=XR_RBC_VALUE_PANIC_INFO_REPLACED_ERROR; break;
    case XR_LIR_ERROR_IS: case XR_LIR_ERROR_NARROW:
        access.operation = i->op == XR_LIR_ERROR_IS ? XR_RBC_VALUE_ERROR_IS : XR_RBC_VALUE_ERROR_NARROW;
        access.other = (uint32_t)(i->bits >> 32);
        if (!rbc_lir_error_literal(c, (uint32_t)i->bits, &access.index)) return false;
        break;
    case XR_LIR_TASK_ERROR_EXACT: access.operation=XR_RBC_VALUE_TASK_ERROR_EXACT; break;
    case XR_LIR_TASK_LOCAL_LOOKUP: access.operation = XR_RBC_VALUE_TASK_LOCAL_LOOKUP; break;
    case XR_LIR_TASK_LOCAL_PUSH: access.operation = XR_RBC_VALUE_TASK_LOCAL_PUSH; break;
    case XR_LIR_TASK_LOCAL_POP: access.operation = XR_RBC_VALUE_TASK_LOCAL_POP; break;
    case XR_LIR_CONTEXT_SPREAD: access.operation = XR_RBC_VALUE_CONTEXT_SPREAD; access.result = 0; break;
    case XR_LIR_TASK_POLL:
        access.operation = XR_RBC_VALUE_TASK_POLL;
        if (i->bits && !rbc_lir_error_row(c, (XrLirType)i->bits, &access.index)) return false;
        break;
    case XR_LIR_TASK_TIMEOUT_I64: access.operation=XR_RBC_VALUE_TASK_TIMEOUT_I64; break;
    case XR_LIR_TASK_TIMEOUT_ERROR:
        access.operation=XR_RBC_VALUE_TASK_TIMEOUT_ERROR;
        if (!xr_lir_typed_timeout_shape(c->input,&c->input->functions[c->function.id-1],i,&access.index)) return false;
        break;
    case XR_LIR_CHANNEL_TRY_RECV: access.operation=XR_RBC_VALUE_CHANNEL_TRY_RECV; break;
    case XR_LIR_CHANNEL_CAPACITY: access.operation=XR_RBC_VALUE_CHANNEL_CAPACITY; break;
    case XR_LIR_CHANNEL_IS_CLOSED: access.operation=XR_RBC_VALUE_CHANNEL_IS_CLOSED; break;
    case XR_LIR_CHANNEL_CLOSE: access.operation=XR_RBC_VALUE_CHANNEL_CLOSE; break;
    case XR_LIR_STRING_I64: access.operation = XR_RBC_VALUE_STRING_I64; break;
    case XR_LIR_STRING_F64: access.operation = XR_RBC_VALUE_STRING_F64; break;
    case XR_LIR_STRING_RUNE: access.operation = XR_RBC_VALUE_STRING_RUNE; break;
    case XR_LIR_STRING_CONCAT: access.operation = XR_RBC_VALUE_STRING_CONCAT; break;
    case XR_LIR_STRING_REPLACE:
        access.operation = XR_RBC_VALUE_STRING_REPLACE;
        access.index = i->operands[2];
        access.first = (uint32_t)i->bits;
        break;
    case XR_LIR_STRING_SLICE:
        access.operation = XR_RBC_VALUE_STRING_SLICE;
        access.index = i->operands[2];
        break;
    case XR_LIR_VALUE_RETAIN:
    case XR_LIR_SET_RETAIN: case XR_LIR_MAP_RETAIN: case XR_LIR_ARRAY_RETAIN:
    case XR_LIR_STRING_RETAIN: access.operation = XR_RBC_VALUE_COPY; break;
    case XR_LIR_PARAMETER_ADOPT: access.operation = XR_RBC_VALUE_PARAMETER_ADOPT; break;
    case XR_LIR_CLASS_ADOPT:
        /* Retaining retag into the union's nominal class row. */
        access.operation = XR_RBC_VALUE_CLASS_ADOPT; break;
    case XR_LIR_CLASS_IS: {
        /* Translate the verified target class LIR type to its one-based image id. */
        const XrtValuePlan *plan = NULL; uint32_t target = 0;
        if (!c->literals || !c->literals->layouts ||
            xr_lir_value_layouts_lookup(c->literals->layouts,
                (XrLirValueLayoutKey){(XrLirType)i->bits, 0, 0}, &plan, &target) != XR_LIR_VALUE_LAYOUT_OK)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Class test target has no receiving class identity");
        access.operation = XR_RBC_VALUE_CLASS_IS;
        access.index = target;
        break;
    }
    case XR_LIR_STRING_HELD_DROP:
        if (c->homes && c->homes->values[access.source].landing) {
            *handled = true;
            return true;
        }
        access.operation = XR_RBC_VALUE_DROP;
        break;
    case XR_LIR_STRING_DROP:
        if (c->homes && c->homes->values[access.source].literal_borrow) {
            *handled=true;
            return true;
        }
        /* An ordinary String still owns its logical home. */
        access.operation=XR_RBC_VALUE_DROP; break;
    case XR_LIR_ARRAY_DROP:
        if (c->homes && c->homes->values[access.source].module_array_slot) {
            *handled=true;
            return true;
        }
        access.operation=XR_RBC_VALUE_DROP; break;
    case XR_LIR_VALUE_DROP:
    case XR_LIR_SET_DROP: case XR_LIR_MAP_DROP:
        access.operation=XR_RBC_VALUE_DROP; break;
    case XR_LIR_ARRAY_HOLD:
        if (i->bits > 1 || c->slots[i->result] == UINT32_MAX)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"held Array has no view register");
        access.operation=XR_RBC_VALUE_ARRAY_HOLD;
        access.index=(uint32_t)i->bits;
        access.window=c->slots[i->result];
        break;
    case XR_LIR_ARRAY_HELD_DROP:
    case XR_LIR_ARRAY_UNHOLD:
        /* The view register is named only so admission can end the view. */
        if (c->slots[i->operands[0]] == UINT32_MAX)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"held Array has no view register");
        access.operation=i->op==XR_LIR_ARRAY_HELD_DROP ? XR_RBC_VALUE_ARRAY_HELD_DROP : XR_RBC_VALUE_ARRAY_UNHOLD;
        access.window=c->slots[i->operands[0]];
        break;
    case XR_LIR_PRINT: {
        /* Only a line with a String operand needs typed code; a line of
         * scalars is one PRINT word. The span holds ids, then kinds. */
        bool text = false;
        for (uint32_t a = 0; a < i->operand_count; ++a)
            text |= rbc_lir_value_type(c, i->operands[a]) == XR_LIR_STRING;
        if (!text) return true;
        if (i->operand_count > UINT32_MAX / 2)
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "print operands exceed typed arguments");
        uint32_t *line = xr_malloc((size_t)i->operand_count * 2 * sizeof(*line));
        if (!line) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate print operands");
        for (uint32_t a = 0; a < i->operand_count; ++a) {
            line[a] = i->operands[a];
            line[i->operand_count + a] = rbc_lir_print_kind(rbc_lir_value_type(c, i->operands[a]));
        }
        access = (XrRbcValueAccess){.operation = XR_RBC_VALUE_PRINT, .count = i->operand_count};
        bool stored = rbc_lir_value_arguments(c, line, i->operand_count * 2, &access.first);
        xr_free(line);
        if (!stored) return false;
        break;
    }
    case XR_LIR_STRING_LEN: case XR_LIR_STRING_HELD_LEN: access.operation = XR_RBC_VALUE_STRING_LENGTH; break;
    case XR_LIR_STRING_HOLD: access.operation = XR_RBC_VALUE_STRING_HOLD; break;
    case XR_LIR_STRING_UNHOLD: access.operation = XR_RBC_VALUE_STRING_UNHOLD; break;
    case XR_LIR_STRING_HELD_APPEND: access.operation = XR_RBC_VALUE_STRING_HELD_APPEND; break;
    case XR_LIR_STRING_BYTE_LEN: access.operation = XR_RBC_VALUE_STRING_BYTE_LENGTH; break;
    case XR_LIR_STRING_INDEX_OF:
        access.operation = XR_RBC_VALUE_STRING_INDEX_OF;
        access.index = i->operands[2];
        break;
    case XR_LIR_STRING_ORDER:
        access.operation = XR_RBC_VALUE_STRING_ORDER;
        access.index = (uint32_t)i->predicate;
        break;
    case XR_LIR_STRING_LAST_INDEX_OF:
        access.operation = XR_RBC_VALUE_STRING_LAST_INDEX_OF;
        break;
    case XR_LIR_STRING_TEST:
        access.operation = XR_RBC_VALUE_STRING_TEST;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_RESOLVE:
        access.operation = XR_RBC_VALUE_NET_RESOLVE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_UNICODE_PROPERTY_ID:
        access.operation = XR_RBC_VALUE_UNICODE_PROPERTY_ID;
        break;
    case XR_LIR_UNICODE_HAS_PROPERTY:
        access.operation = XR_RBC_VALUE_UNICODE_HAS_PROPERTY;
        break;
    case XR_LIR_BUFFER_ALLOC: case XR_LIR_BUFFER_LENGTH: case XR_LIR_BUFFER_BORROW_PTR:
        access.operation = i->op == XR_LIR_BUFFER_ALLOC ? XR_RBC_VALUE_BUFFER_ALLOC :
            i->op == XR_LIR_BUFFER_LENGTH ? XR_RBC_VALUE_BUFFER_LENGTH : XR_RBC_VALUE_BUFFER_BORROW_PTR;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_BUFFER_RESIZE:
        access.operation = XR_RBC_VALUE_BUFFER_RESIZE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_BUFFER_PTR_READONLY:
        access.operation = XR_RBC_VALUE_BUFFER_PTR_READONLY;
        break;
    case XR_LIR_BUFFER_PTR_OFFSET:
        access.operation = XR_RBC_VALUE_BUFFER_PTR_OFFSET;
        break;
    case XR_LIR_BUFFER_PTR_LOAD:
        access.operation = XR_RBC_VALUE_BUFFER_PTR_LOAD;
        break;
    case XR_LIR_BUFFER_PTR_STORE:
        access.operation = XR_RBC_VALUE_BUFFER_PTR_STORE;
        access.window = i->operands[2];
        break;
    case XR_LIR_MEM_FENCE:
        access.operation = XR_RBC_VALUE_MEM_FENCE;
        break;
    case XR_LIR_BUFFER_PTR_COPY: case XR_LIR_BUFFER_PTR_MOVE:
        access.operation = i->op == XR_LIR_BUFFER_PTR_COPY ? XR_RBC_VALUE_BUFFER_PTR_COPY : XR_RBC_VALUE_BUFFER_PTR_MOVE;
        access.window = i->operands[2];
        break;
    case XR_LIR_NET_LISTEN:
        access.operation = XR_RBC_VALUE_NET_LISTEN;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        break;
    case XR_LIR_NET_UDP_BIND:
        access.operation = XR_RBC_VALUE_NET_UDP_BIND;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_UDP_MULTICAST_BIND: case XR_LIR_NET_TLS_SERVER_CONTEXT:
        access.operation = i->op == XR_LIR_NET_TLS_SERVER_CONTEXT ?
            XR_RBC_VALUE_NET_TLS_SERVER_CONTEXT : XR_RBC_VALUE_NET_UDP_MULTICAST_BIND;
        access.index = (uint32_t)i->bits;
        access.source = access.other = 0;
        access.count = i->operand_count;
        if (!rbc_lir_value_arguments(c, i->operands, access.count, &access.first)) return false;
        break;
    case XR_LIR_NET_CONN_SET_DEADLINE:
        access.operation = XR_RBC_VALUE_NET_CONN_SET_DEADLINE;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        break;
    case XR_LIR_NET_ACCEPT: case XR_LIR_NET_ACCEPT_DEADLINE:
        access.operation = i->op == XR_LIR_NET_ACCEPT ? XR_RBC_VALUE_NET_ACCEPT : XR_RBC_VALUE_NET_ACCEPT_DEADLINE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_CONN_IS_TLS: case XR_LIR_NET_CONN_SHUTDOWN:
        access.operation = i->op == XR_LIR_NET_CONN_IS_TLS ? XR_RBC_VALUE_NET_CONN_IS_TLS :
            XR_RBC_VALUE_NET_CONN_SHUTDOWN;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_UDP_PEER_HOST: case XR_LIR_NET_UDP_PEER_PORT:
        access.operation = i->op == XR_LIR_NET_UDP_PEER_HOST ? XR_RBC_VALUE_NET_UDP_PEER_HOST : XR_RBC_VALUE_NET_UDP_PEER_PORT;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_SOCKET_FD: case XR_LIR_NET_SOCKET_ERRNO:
        access.operation = i->op == XR_LIR_NET_SOCKET_FD ? XR_RBC_VALUE_NET_SOCKET_FD : XR_RBC_VALUE_NET_SOCKET_ERRNO;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_TLS_PROTOCOL:
        access.operation = XR_RBC_VALUE_NET_TLS_PROTOCOL;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_LISTENER_CODE:
        access.operation = XR_RBC_VALUE_NET_LISTENER_CODE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_CONN_CLOSE: case XR_LIR_NET_LISTENER_PORT: case XR_LIR_NET_LISTENER_CLOSE:
        access.operation = i->op == XR_LIR_NET_CONN_CLOSE ? XR_RBC_VALUE_NET_CONN_CLOSE :
            i->op == XR_LIR_NET_LISTENER_PORT ? XR_RBC_VALUE_NET_LISTENER_PORT : XR_RBC_VALUE_NET_LISTENER_CLOSE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_TCP_READ_OWNED: case XR_LIR_NET_TLS_READ_OWNED: case XR_LIR_NET_STREAM_READ_OWNED:
        access.operation = i->op == XR_LIR_NET_TCP_READ_OWNED ? XR_RBC_VALUE_NET_TCP_READ_OWNED :
            i->op == XR_LIR_NET_TLS_READ_OWNED ? XR_RBC_VALUE_NET_TLS_READ_OWNED : XR_RBC_VALUE_NET_STREAM_READ_OWNED;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        break;
    case XR_LIR_NET_READ_INTO:
        access.operation = XR_RBC_VALUE_NET_READ_INTO;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        for (size_t w = 0; w < c->homes->workspace_count; ++w) {
            const XrLirHomeWorkspace *stage = &c->homes->workspaces[w];
            if (stage->kind != XR_LIR_HOME_WORKSPACE_NET_READ_INTO || stage->block != c->diagnostic->block ||
                stage->instruction != c->diagnostic->instruction || stage->value != i->operands[1]) continue;
            if (w >= UINT32_MAX) return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "Net readInto workspace index exceeds typed code");
            access.first = (uint32_t)w + 1;
            break;
        }
        if (!access.first) return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "Net readInto lost its caller workspace");
        break;
    case XR_LIR_NET_UDP_SEND:
        access.operation = XR_RBC_VALUE_NET_UDP_SEND;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        access.count = 2;
        if (!rbc_lir_value_arguments(c, i->operands + 3, access.count, &access.first)) return false;
        break;
    case XR_LIR_NET_WRITE:
        access.operation = XR_RBC_VALUE_NET_WRITE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_NET_TLS_HANDSHAKE:
        access.operation = XR_RBC_VALUE_NET_TLS_HANDSHAKE;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        if (i->bits == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE) {
            access.count = 1;
            if (!rbc_lir_value_arguments(c, i->operands + 3, access.count, &access.first)) return false;
        }
        break;
    case XR_LIR_NET_CONNECT: case XR_LIR_NET_CONN_CODE:
        access.operation = i->op == XR_LIR_NET_CONNECT ? XR_RBC_VALUE_NET_CONNECT : XR_RBC_VALUE_NET_CONN_CODE;
        access.index = (uint32_t)i->bits;
        if (i->op == XR_LIR_NET_CONNECT) access.window = i->operands[2];
        break;
    case XR_LIR_HOST_PATH_BOOL:
        access.operation = XR_RBC_VALUE_HOST_PATH_BOOL;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_FILE_STANDARD: case XR_LIR_HOST_FILE_FLUSH:
        access.operation = i->op == XR_LIR_HOST_FILE_STANDARD ? XR_RBC_VALUE_HOST_FILE_STANDARD : XR_RBC_VALUE_HOST_FILE_FLUSH;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_FILE_OPEN_WRITE: case XR_LIR_HOST_FILE_CLOSE:
        access.operation = i->op == XR_LIR_HOST_FILE_OPEN_WRITE ? XR_RBC_VALUE_HOST_FILE_OPEN_WRITE : XR_RBC_VALUE_HOST_FILE_CLOSE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_PATH_CLASS: case XR_LIR_HOST_FILE_READ:
        access.operation = i->op == XR_LIR_HOST_PATH_CLASS ? XR_RBC_VALUE_HOST_PATH_CLASS : XR_RBC_VALUE_HOST_FILE_READ;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_LOAD_AVERAGE:
        access.operation = XR_RBC_VALUE_HOST_LOAD_AVERAGE;
        break;
    case XR_LIR_HOST_OPTIONAL_STRING_QUERY:
        access.operation = XR_RBC_VALUE_HOST_OPTIONAL_STRING_QUERY;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_STRING_QUERY:
        access.operation = XR_RBC_VALUE_HOST_STRING_QUERY;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_CHDIR: case XR_LIR_HOST_CHMOD:
        access.operation = i->op == XR_LIR_HOST_CHMOD ? XR_RBC_VALUE_HOST_CHMOD : XR_RBC_VALUE_HOST_CHDIR;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_ENVIRONMENT_SNAPSHOT:
        access.operation = XR_RBC_VALUE_HOST_ENVIRONMENT_SNAPSHOT;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_ENVIRONMENT_EDIT:
        access.operation = XR_RBC_VALUE_HOST_ENVIRONMENT_EDIT;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_PROCESS_SIGNAL:
        access.operation = XR_RBC_VALUE_HOST_PROCESS_SIGNAL;
        break;
    case XR_LIR_HOST_EXEC_SHELL_SPAWN:
        access.operation = XR_RBC_VALUE_HOST_EXEC_SHELL_SPAWN;
        access.index = (uint32_t)i->bits;
        access.window = i->operands[2];
        break;
    case XR_LIR_HOST_PROCESS_SPAWN:
        access.operation = XR_RBC_VALUE_HOST_PROCESS_SPAWN;
        access.index = (uint32_t)i->bits;
        access.source = access.other = 0;
        access.count = i->operand_count;
        if (!rbc_lir_value_arguments(c, i->operands, access.count, &access.first)) return false;
        break;
    case XR_LIR_HOST_PROCESS_EXIT:
        access.operation = XR_RBC_VALUE_HOST_PROCESS_EXIT;
        break;
    case XR_LIR_HOST_ONCE_GATE: case XR_LIR_HOST_ONCE_ACQUIRE:
        access.operation = i->op == XR_LIR_HOST_ONCE_GATE ?
            XR_RBC_VALUE_HOST_ONCE_GATE : XR_RBC_VALUE_HOST_ONCE_ACQUIRE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_PIPE_OPEN: case XR_LIR_HOST_PIPE_CLOSE:
        access.operation = i->op == XR_LIR_HOST_PIPE_OPEN ? XR_RBC_VALUE_HOST_PIPE_OPEN : XR_RBC_VALUE_HOST_PIPE_CLOSE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_PIPE_CLEANUP_CLOSE: case XR_LIR_HOST_PIPE_CLEANUP_FINISH:
        access.operation = i->op == XR_LIR_HOST_PIPE_CLEANUP_CLOSE ?
            XR_RBC_VALUE_HOST_PIPE_CLEANUP_CLOSE : XR_RBC_VALUE_HOST_PIPE_CLEANUP_FINISH;
        break;
    case XR_LIR_HOST_PIPE_READ: case XR_LIR_HOST_PIPE_WRITE:
        access.operation = i->op == XR_LIR_HOST_PIPE_READ ? XR_RBC_VALUE_HOST_PIPE_READ : XR_RBC_VALUE_HOST_PIPE_WRITE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_TEXT_RESULT:
        access.operation = XR_RBC_VALUE_HOST_TEXT_RESULT;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_DIRECTORY:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_CLOSE;
        break;
    case XR_LIR_HOST_DIRECTORY_CLEANUP_POLL:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_POLL;
        break;
    case XR_LIR_HOST_DIRECTORY_FRAME:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY_FRAME;
        c->value_code->directory_frame_source = c->current_source_id;
        break;
    case XR_LIR_CHECKED_PIPE_CALL: case XR_LIR_CHECKED_EXEC_SPAWN:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_PIPE_CALL;
        access.index = c->functions[i->callee - 1] - 1;
        access.source = i->operand_count;
        if (access.source && !rbc_lir_value_arguments(c, i->operands, access.source, &access.first)) return false;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_PIPE_OPEN: case XR_LIR_CHECKED_EXEC_PIPE_OPEN:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_PIPE_OPEN;
        access.index = (uint32_t)i->bits;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_CHANNEL_NEW: case XR_LIR_CHECKED_CHANNEL_FIELD:
        *handled = true;
        access.operation = i->op == XR_LIR_CHECKED_CHANNEL_FIELD ? XR_RBC_VALUE_CHECKED_CHANNEL_FIELD :
            XR_RBC_VALUE_CHECKED_CHANNEL_NEW;
        access.index = (uint32_t)i->bits;
        return rbc_lir_checked_primitive(c,i,access);
    case XR_LIR_CHECKED_STRING_RECV:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_STRING_RECV;
        if (i->operand_count == 2) access.index = i->operands[1];
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_NULLABLE_I64_UNWRAP:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_DIRECT_CALL:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_DIRECT_CALL;
        access.index = c->functions[i->callee - 1] - 1;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CLASS_ARRAY_PUSH_STATUS:
        access.operation = XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_CHECKED_CLASS_ARRAY_PUSH: case XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64: {
        *handled = true;
        bool shift = i->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64;
        access.operation = shift ? XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64 : XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH;
        access.index = (uint32_t)i->bits;
        if (shift) return rbc_lir_checked_primitive(c, i, access);
        const uint32_t operands[] = {i->operands[1]};
        return rbc_lir_value_arguments(c, operands, 1, &access.first) && rbc_lir_checked_primitive(c, i, access);
    }
    case XR_LIR_CHECKED_TASK_AGGREGATE:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_TASK_AGGREGATE;
        access.index = (uint32_t)i->bits;
        access.source = i->operand_count;
        return rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first) &&
            rbc_lir_checked_primitive(c,i,access);
    case XR_LIR_HOST_DIRECTORY_NEXT_CHECKED:
    case XR_LIR_CHECKED_EMPTY_ARRAY:
        *handled = true;
        access.operation = i->op == XR_LIR_CHECKED_EMPTY_ARRAY ?
            XR_RBC_VALUE_CHECKED_EMPTY_ARRAY : XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED;
        return rbc_lir_checked_primitive(c,i,access);
    case XR_LIR_SCOPE_AWAIT_RESULT:
        *handled = true;
        access.operation = XR_RBC_VALUE_SCOPE_AWAIT_RESULT;
        access.source = i->operands[0];
        access.index = (uint32_t)i->bits;
        return rbc_lir_checked_primitive(c,i,access);
    case XR_LIR_CHECKED_PIPE_READ:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_PIPE_READ;
        access.source = i->operands[0];
        access.index = i->operands[1];
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_CAPTURE_NEW:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_CAPTURE_NEW;
        access.source = 0;
        access.index = i->operand_count == 5 ? 5 : 0;
        return rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first) &&
            rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_CAPTURE_BYTE:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_CAPTURE_BYTE;
        access.index = i->operands[1];
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_PROCESS_WAIT:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_PROCESS_WAIT;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_CAPTURE_EMPTY:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_CHECKED_CAPTURE_PUSH:
        *handled = true;
        access.operation = XR_RBC_VALUE_CHECKED_CAPTURE_PUSH;
        access.source = 0;
        /* The append builds its replacement in the binding's own pending
         * backing, like every array binding update: no frame row. */
        access.index = UINT32_MAX;
        if (!rbc_lir_value_arguments(c, i->operands, i->operand_count, &access.first)) return false;
        return rbc_lir_checked_primitive(c, i, access);
    case XR_LIR_MANAGED_FAILURE:
        access.operation = XR_RBC_VALUE_MANAGED_FAILURE;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED;
        break;
    case XR_LIR_HOST_DIRECTORY_RETURN_GUARD:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY_RETURN_GUARD;
        if (i->operand_count == 1) {
            access.other = access.source;
            access.source = 0;
        }
        break;
    case XR_LIR_HOST_DIRECTORY_FAIL:
        access.operation = XR_RBC_VALUE_HOST_DIRECTORY_FAIL;
        break;
    case XR_LIR_HOST_FILE_WRITE:
        access.operation = XR_RBC_VALUE_HOST_FILE_WRITE;
        access.index = (uint32_t)i->bits;
        access.count = 1;
        if (!rbc_lir_value_arguments(c, i->operands + 2, access.count, &access.first)) return false;
        break;
    case XR_LIR_STRING_EQUAL:
        access.operation = i->predicate == XR_LIR_NE ? XR_RBC_VALUE_STRING_NOT_EQUAL :
                                                       XR_RBC_VALUE_STRING_EQUAL;
        break;
    case XR_LIR_I64_TRY_PARSE: access.operation = XR_RBC_VALUE_I64_TRY_PARSE; break;
    case XR_LIR_BOOL_TRY_PARSE: access.operation = XR_RBC_VALUE_BOOL_TRY_PARSE; break;
    case XR_LIR_F64_TRY_PARSE: access.operation = XR_RBC_VALUE_F64_TRY_PARSE; break;
    case XR_LIR_SET_BORROW: case XR_LIR_MAP_BORROW: case XR_LIR_ARRAY_BORROW: *handled=true; return true;
    case XR_LIR_CLASS_REF_STATE: *handled=true; return true;
    case XR_LIR_CLASS_CELL_DROP:
    case XR_LIR_SET_CELL_DROP: case XR_LIR_MAP_CELL_DROP: case XR_LIR_ARRAY_CELL_DROP: case XR_LIR_STRING_CELL_DROP:
        access.operation=XR_RBC_VALUE_BINDING_DROP; break;
    case XR_LIR_SET_REF_READ: case XR_LIR_MAP_REF_READ: case XR_LIR_ARRAY_REF_READ: access.operation=XR_RBC_VALUE_BINDING_READ; break;
    case XR_LIR_SET_REF_WRITE: case XR_LIR_MAP_REF_WRITE: case XR_LIR_ARRAY_REF_WRITE: access.operation=XR_RBC_VALUE_BINDING_WRITE; break;
    case XR_LIR_CELL_NEW: case XR_LIR_CELL_READ: case XR_LIR_CELL_WRITE: {
        uint32_t binding=i->op==XR_LIR_CELL_NEW ? i->result : access.source;
        if (!c->homes || !c->homes->bindings || !c->homes->bindings[binding].type) return true;
        access.operation=i->op==XR_LIR_CELL_NEW ? XR_RBC_VALUE_BINDING_NEW :
            i->op==XR_LIR_CELL_READ ? XR_RBC_VALUE_BINDING_READ : XR_RBC_VALUE_BINDING_WRITE;
        break;
    }
    case XR_LIR_CHECKED_ARRAY_PUSH:
    case XR_LIR_CALL_INTRINSIC: {
        uint32_t string_role=xr_lir_string_role(c->input,i);
        if (string_role && string_role!=XR_LIR_STRING_OP_APPEND_OWNED) {
            if (string_role==XR_LIR_STRING_OP_BORROW_CELL || string_role==XR_LIR_STRING_OP_BORROW_STATE) {
                *handled=true; return true;
            }
            if (!rbc_lir_string_binding_operation(c,string_role,&access)) return false;
            break;
        }
        if (string_role==XR_LIR_STRING_OP_APPEND_OWNED) {
            access.operation=XR_RBC_VALUE_STRING_APPEND_OWNED;
            access.index=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_APPEND_TRANSFER,access.source);
            if (!access.index) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"String append lost its common transfer event");
            break;
        }
        XrLirSliceIntrinsic slice={0};
        if (xr_lir_slice_intrinsic_view(c->input,i->intrinsic,&slice)==XR_LIR_OK && slice.id) {
            if (!rbc_lir_slice_access(c,i,slice,&access)) return false;
            break;
        }
        if (xr_lir_display_point(c->input,i)) {
            if (!rbc_lir_value_display(c,i,&access)) return false;
            break;
        }
        XrLirArrayIntrinsic shape={0};
        bool checked = i->op == XR_LIR_CHECKED_ARRAY_PUSH;
        uint32_t map = checked ? 0 : rbc_lir_map_role(c->input,i);
        if (checked) shape.operation = XR_LIR_ARRAY_OP_PUSH;
        else if (!map && (xr_lir_array_intrinsic_view(c->input,i->intrinsic,&shape)!=XR_LIR_OK || !shape.id)) return true;
        access.operation = checked ? XR_RBC_VALUE_CHECKED_ARRAY_PUSH :
            map ? XR_RBC_VALUE_MAP : XR_RBC_VALUE_ARRAY;
        access.index=map ? map : (uint32_t)shape.operation;
        access.source=access.other=0; access.count=i->operand_count; access.window=UINT32_MAX;
        if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first)) return false;
        if (map ? map==XR_LIR_MAP_OP_SET || map==XR_LIR_MAP_OP_REMOVE || map==XR_LIR_MAP_OP_CLEAR :
            xr_lir_array_binding_update(shape.operation)) {
            if (!map && shape.operation==XR_LIR_ARRAY_OP_RANDOM_BYTES) {
                access.other=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_ARRAY_OPERATION,i->operands[0]);
                if (!access.other) return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"random byte fill lost its common operation");
            } else if (!map && !checked && !rbc_lir_array_local_metadata(c,&access,i->operands[0])) return false;
            if (map == XR_LIR_MAP_OP_SET || map == XR_LIR_MAP_OP_REMOVE) {
                const XrtValueImage *image = xr_lir_value_image_view(c->literals->program->value_image);
                access.source = rbc_local_map_binding_slot(image, c->homes, i->operands[0]);
                if (access.source) access.other = rbc_local_borrow_operand(c->value_code, i->operands[1]);
            }
        } else if (map && xr_lir_map_reads_key(map) && i->operand_count == 2) {
            access.source = rbc_local_borrow_slot(c->homes, i->operands[0]);
            access.other = rbc_local_borrow_operand(c->value_code, i->operands[1]);
            access.window = rbc_map_formal(c->value_code, i->operands[0]);
            if (access.window != UINT32_MAX) c->value_code->map_formal_reads = true;
        }
        break;
    }
    case XR_LIR_GUARDED_CLASS_SLOT_READ: {
        XrLirInstructionView cleanup;
        if (!xr_lir_class_guard_cleanup(c->input, i->callee, true, &cleanup))
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "guarded slot read lost its registered release");
        access.operation = XR_RBC_VALUE_GUARDED_CLASS_SLOT_READ;
        access.index = (uint32_t)i->bits;
        access.first = (uint32_t)cleanup.bits;
        access.other = (uint32_t)(cleanup.bits >> 32);
        access.count = cleanup.op == XR_LIR_CLEANUP_CLASS_READ_RELEASE;
        break;
    }
    case XR_LIR_PROTECTED_SLOT_READ: case XR_LIR_PROTECTED_SLOT_NEW:
        access.operation = i->op == XR_LIR_PROTECTED_SLOT_READ ? XR_RBC_VALUE_PROTECTED_SLOT_READ : XR_RBC_VALUE_PROTECTED_SLOT_NEW;
        break;
    case XR_LIR_RECORD_NEW: case XR_LIR_CLASS_NEW:
        access.operation=i->op==XR_LIR_CLASS_NEW ? XR_RBC_VALUE_CLASS_NEW : XR_RBC_VALUE_RECORD_NEW;
        if (i->op == XR_LIR_CLASS_NEW && c->current_source_id && rbc_lir_process_constructor(c, i))
            c->value_code->process_constructor_source = c->current_source_id;
        access.source=access.other=0; access.count=i->operand_count;
        if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first)) return false;
        break;
    case XR_LIR_SUM_NEW:
        access.operation = XR_RBC_VALUE_SUM_NEW;
        access.index = (uint32_t)i->bits;
        access.source = access.other = 0;
        access.count = i->operand_count;
        if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first)) return false;
        break;
    case XR_LIR_SUM_TAG:
        access.operation = XR_RBC_VALUE_SUM_TAG; break;
    case XR_LIR_SUM_GET: case XR_LIR_SUM_TAKE:
        access.operation = i->op == XR_LIR_SUM_TAKE ? XR_RBC_VALUE_SUM_TAKE : XR_RBC_VALUE_SUM_GET;
        access.index = (uint32_t)i->bits; break;
    case XR_LIR_SUM_WIDEN: {
        /* A member enters its own variant (index); a smaller error union
         * carries a tag map (arguments), so execution never consults types. */
        XrLirType from = rbc_lir_value_type(c, i->operands[0]);
        access.operation = XR_RBC_VALUE_SUM_WIDEN;
        access.other = 0;
        if (!xr_lir_error_union(c->input, from)) {
            if (!xr_lir_sum_widen_variant(c->input, from, i->type, 0, &access.index))
                return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "error widening lost its member variant");
            break;
        }
        const XrLirRecordField *fields = NULL; const XrLirSumVariant *variants = NULL;
        uint32_t field_count = 0, variant_count = 0;
        if (!xr_lir_sum_variants(c->input, from, &fields, &field_count, &variants, &variant_count) || !variant_count)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "error widening lost its source union");
        uint32_t *map = xr_malloc((size_t)variant_count * sizeof(*map));
        if (!map) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own an error widening map");
        bool mapped = true;
        for (uint32_t s = 0; mapped && s < variant_count; ++s)
            mapped = xr_lir_sum_widen_variant(c->input, from, i->type, s, &map[s]);
        bool stored = mapped && rbc_lir_value_arguments(c, map, variant_count, &access.first);
        xr_free(map);
        if (!mapped) return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "error widening lost a source variant");
        if (!stored) return false;
        access.other = 1;
        access.count = variant_count;
        break;
    }
    case XR_LIR_RECORD_FIELD: case XR_LIR_CLASS_FIELD:
        access.operation=i->op==XR_LIR_CLASS_FIELD ? XR_RBC_VALUE_CLASS_FIELD : XR_RBC_VALUE_RECORD_FIELD;
        access.index=(uint32_t)i->bits; break;
    case XR_LIR_CLASS_ATOMIC_I64_RMW:
        access.operation = XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW;
        access.index = (uint32_t)(i->bits >> 32);
        access.first = xr_lir_class_rmw_order(i->bits);
        access.count = xr_lir_class_rmw_subtract(i->bits);
        break;
    case XR_LIR_CLEANUP_CLASS_BOOL_CLEAR: case XR_LIR_CLEANUP_CLASS_READ_RELEASE:
        access.operation = i->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ? XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE
            : XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR;
        access.index=(uint32_t)i->bits; access.other=(uint32_t)(i->bits >> 32);
        break;
    case XR_LIR_CLASS_SCALAR_WRITE:
        access.operation=XR_RBC_VALUE_CLASS_SCALAR_WRITE;
        access.index=(uint32_t)i->bits; break;
    case XR_LIR_CLASS_REFERENCE_CLEAR:
        access.operation=XR_RBC_VALUE_CLASS_REFERENCE_CLEAR;
        access.index=(uint32_t)i->bits; break;
    case XR_LIR_CLASS_STRING_WRITE:
        access.operation=XR_RBC_VALUE_CLASS_STRING_WRITE;
        access.index=(uint32_t)i->bits; break;
    case XR_LIR_CLASS_ARRAY_SHIFT_I64:
        access.operation = XR_RBC_VALUE_CLASS_ARRAY_SHIFT_I64;
        access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_CLASS_ARRAY_WRITE: case XR_LIR_CLASS_ARRAY_PUSH:
    case XR_LIR_CLASS_ARRAY_REPEAT_BYTES: case XR_LIR_CLASS_ARRAY_SET:
        access.operation=i->op==XR_LIR_CLASS_ARRAY_WRITE ? XR_RBC_VALUE_CLASS_ARRAY_WRITE :
            i->op==XR_LIR_CLASS_ARRAY_PUSH ? XR_RBC_VALUE_CLASS_ARRAY_PUSH :
            i->op==XR_LIR_CLASS_ARRAY_SET ? XR_RBC_VALUE_CLASS_ARRAY_SET : XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES;
        access.index=(uint32_t)i->bits;
        if (i->op==XR_LIR_CLASS_ARRAY_SET) {
            access.other = i->operands[2];
            access.count = 1;
            if (!rbc_lir_value_arguments(c, &i->operands[1], access.count, &access.first)) return false;
        } else if (i->op==XR_LIR_CLASS_ARRAY_REPEAT_BYTES) {
            access.count=1;
            if (!rbc_lir_value_arguments(c,i->operands+2,1,&access.first)) return false;
        }
        break;
    case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME:
    case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP: {
        XrLirType type=(i->op==XR_LIR_NULLABLE_NONE || i->op==XR_LIR_NULLABLE_SOME) ? i->type : rbc_lir_value_type(c,access.source);
        if (!rbc_lir_inline_type(c->input,type)) return true;
        access.operation=i->op==XR_LIR_NULLABLE_NONE ? XR_RBC_VALUE_NULLABLE_NONE :
            i->op==XR_LIR_NULLABLE_SOME ? XR_RBC_VALUE_NULLABLE_SOME :
            i->op==XR_LIR_NULLABLE_IS_SOME ? XR_RBC_VALUE_NULLABLE_IS_SOME : XR_RBC_VALUE_NULLABLE_UNWRAP;
        break;
    }
    case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE: {
        if (rbc_lir_fixed_binding(c,access.source)) {
            access.operation=i->op==XR_LIR_STATE_READ ? XR_RBC_VALUE_BINDING_READ : XR_RBC_VALUE_BINDING_WRITE;
            break;
        }
        XrLirStateReference shape = {0};
        xr_lir_state_reference_view(c->input,(XrLirValue){c->input,c->function.id,access.source},&shape);
        if (!xr_lir_channel_endpoint(shape.payload) && !xr_lir_atomic_handle(shape.payload) && shape.payload != XR_LIR_STRING && shape.payload != XR_LIR_ARRAY &&
            shape.payload != XR_LIR_MAP_STRING_I64 && shape.payload != XR_LIR_MAP_STRING_STRING &&
            shape.payload != XR_LIR_SET_I64 &&
            !rbc_lir_inline_type(c->input,shape.payload) && !rbc_lir_callable_type(c->input,shape.payload)) return true;
        access.operation = i->op == XR_LIR_STATE_READ ? XR_RBC_VALUE_STATE_READ : XR_RBC_VALUE_STATE_WRITE;
        break;
    }
    case XR_LIR_STATE_GROUP_INITIALIZE:
        access.operation = XR_RBC_VALUE_STATE_GROUP_INITIALIZE; access.index = (uint32_t)i->bits;
        break;
    case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_INITIALIZE:
        if (!rbc_lir_value_string_slot(c,i->bits)) return true;
        access.operation = i->op == XR_LIR_STATE_CONSTRUCT ? XR_RBC_VALUE_STATE_CONSTRUCT : XR_RBC_VALUE_STATE_INITIALIZE;
        access.index = (uint32_t)i->bits; break;
    case XR_LIR_CALL:
        {
            XrLirInstructionView leaf;
            if (xr_lir_class_guard_cleanup(c->input, i->callee, true, &leaf)) {
                access.operation = leaf.op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ? XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE
                    : XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR;
                access.index = (uint32_t)leaf.bits;
                access.other = (uint32_t)(leaf.bits >> 32);
                break;
            }
            XrLirFunctionView target;
            if (xr_lir_function_view(c->input,(XrLirFunction){c->input,i->callee},&target)==XR_LIR_OK &&
                target.kind==XR_LIR_FUNCTION_EXTERNAL && target.extern_kind==XR_LIR_EXTERN_ASSERT_CONDITION) {
                access=(XrRbcValueAccess){.operation=XR_RBC_VALUE_ASSERT_CONDITION,
                    .source=i->operands[0],.other=i->operands[1]};
                break;
            }
        }
        if (!rbc_lir_value_call(c,i)) return true;
        access.operation = XR_RBC_VALUE_CALL; access.source = access.other = 0;
        if (rbc_lir_slice_type(c->input,i->type)) {
            if (c->value_call_cursor>UINT32_MAX)
                return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"Slice call ordinal exceeds typed code");
            access.other=(uint32_t)c->value_call_cursor;
        }
        access.index = c->functions[i->callee - 1] - 1; access.count = i->operand_count;
        access.window = c->register_count - rbc_lir_window_arguments(rbc_lir_scalar_arguments(c->input,i)) - 1;
        if (!rbc_lir_value_arguments(c,i->operands,i->operand_count,&access.first)) return false;
        break;
    case XR_LIR_RET:
        access.operation = XR_RBC_VALUE_RETURN;
        if (i->operand_count && (rbc_lir_callable_type(c->input,rbc_lir_value_type(c,i->operands[0])) ||
                rbc_lir_captured_cell(c->input,rbc_lir_value_type(c,i->operands[0])) ||
                rbc_lir_slice_type(c->input,rbc_lir_value_type(c,i->operands[0]))))
            access.index=rbc_lir_callable_event(c,XR_LIR_OWNERSHIP_RETURN_TRANSFER,i->operands[0]);
        break;
    case XR_LIR_INVOKE: case XR_LIR_INVOKE_INDIRECT:
        *handled=true;
        return rbc_lir_value_invoke(c,i);
    case XR_LIR_RETURN_ERROR:
        c->invoke_edges=true;
        access.operation=XR_RBC_VALUE_RETURN_ERROR;
        break;
    case XR_LIR_FAIL_DOUBLE: case XR_LIR_REPLACED_ERROR_ENTER:
        if (!i->bits) return true;
        access.operation=i->op==XR_LIR_FAIL_DOUBLE ? XR_RBC_VALUE_FAIL_REPLACE : XR_RBC_VALUE_REPLACED_ERROR;
        access.other=rbc_lir_value_type(c,i->operands[0]);
        if (!rbc_lir_error_literal(c,(uint32_t)i->bits,&access.index)) return false;
        break;
    case XR_LIR_PANIC_ERROR: case XR_LIR_UNCAUGHT_ERROR:
        c->invoke_edges=true;
        access.operation=i->op==XR_LIR_PANIC_ERROR ? XR_RBC_VALUE_PANIC_ERROR : XR_RBC_VALUE_UNCAUGHT_ERROR;
        access.other=rbc_lir_value_type(c,i->operands[0]);
        if (!rbc_lir_error_literal(c,(uint32_t)i->bits,&access.index)) return false;
        break;
    default: return true;
    }
    *handled = true;
    return rbc_lir_binding_metadata(c,&access) && rbc_lir_value_append(c,access);
}
