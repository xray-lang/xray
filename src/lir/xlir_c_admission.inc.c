/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_c_admission.inc.c - Admit the reachable call graph for C emission
 *
 * KEY CONCEPT:
 *   Each reachable function contributes its runtime requirements and
 *   source locations once. Task entry selection reads the admitted roles.
 */

static void c_admit_instruction(LirC *c, const XrLirInstructionView *v) {
    if (xr_lir_test_deadline_guard(v->op) && !xr_lir_test_deadlines_include(c->test_deadlines, c->function.id)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "automatic deadline guard requires its selected test action");
        return;
    }
    if (!c_request_poll(c))
        return;
    if (v->callee && v->callee <= c->request->module->function_count) c_admit_call_role(c, v);
    if (xr_lir_instruction_needs_main(c->request->module, v)) c->root_pinned = true;
    if (c->export_symbol && !c_export_instruction(v->op)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "scalar export requires a runtime-free call closure");
        return;
    }
    c_scalar(c, v->type);
    if (v->op == XR_LIR_PART) {
        c_part_admit(c, v);
        return;
    }
    if (c_cell_point(c,v)) {
        c->runtime = c->cells = true;
        if (c_located(&v->source)) {
            if (c->location_count == UINT32_MAX) c_error(c,XR_LIR_C_OVERFLOW,"C source inventory overflows");
            else ++c->location_count;
        }
        return;
    }
    if (v->op == XR_LIR_FUNCTION_REF) {
        for (uint32_t p = 0; p < v->operand_count; ++p) {
            XrLirType capture = c_value_type(c,v->operands[p]);
            if (capture == XR_LIR_STRING_CELL || capture == XR_LIR_STRING_REF) {
                c_error(c,XR_LIR_C_UNSUPPORTED,"String binding captures require an independent lifetime contract"); return;
            }
        }
    }
    if (c_callable_point(c,v)) {
        if (c_located(&v->source)) {
            if (c->location_count == UINT32_MAX) c_error(c,XR_LIR_C_OVERFLOW,"C source inventory overflows");
            else ++c->location_count;
        }
        (void)c_callable_admit(c,v); return;
    }
    if (c_callable_type(c,v->type,NULL) && v->op != XR_LIR_CALL && !xr_lir_typed_invoke(v->op) && v->op != XR_LIR_STATE_READ &&
        v->op != XR_LIR_SUM_GET && v->op != XR_LIR_SUM_TAKE && v->op != XR_LIR_VALUE_RETAIN && v->op != XR_LIR_OWNER_EMPTY &&
        v->op != XR_LIR_PARAMETER_ADOPT && v->op != XR_LIR_CLASS_FIELD && v->op != XR_LIR_CLASS_TAKE &&
        v->op != XR_LIR_RECORD_FIELD && v->op != XR_LIR_NULLABLE_UNWRAP && !c_array_point(c, v) &&
        !c_map_point(c, v) && !xr_lir_cell_load(v->op)) {
        c_error(c,XR_LIR_C_UNSUPPORTED,"callable result requires owned environment transport"); return;
    }
    uint32_t string_role = xr_lir_string_role(c->request->module, v);
    if (string_role && (string_role < XR_LIR_STRING_OP_APPEND_OWNED || string_role >= XR_LIR_STRING_OP_END)) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "String operation has no target execution binding");
        return;
    }
    if (v->op == XR_LIR_FUNCTION_REF || v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_FUNCTION_WEAKEN ||
        ((v->op == XR_LIR_CELL_NEW || xr_lir_cell_load(v->op) || v->op == XR_LIR_CELL_WRITE) &&
            !c_array_point(c, v) && !c_map_point(c, v) && !c_string_binding_point(c, v) &&
            !c_value_ref_point(c, v))) {
        c_error(c, XR_LIR_C_UNSUPPORTED, "value operation has no bound target C execution interface"); return;
    }
    /* Retiring a String uses the runtime, but neither a local drop nor
     * a frame clear consumes a location. A landing can share this release. */
    if (v->op == XR_LIR_STRING_DROP) c->runtime = true;
    if (c_string_point(c, v) || c_state_point(v) || c_array_point(c, v) || c_map_point(c, v) || c_record_point(c, v) || c_view_point(c, v) ||
        c_nullable_managed_point(c, v) || c_value_ref_point(c, v) ||
        (v->op == XR_LIR_FIXED_ARRAY_GET || v->op == XR_LIR_FIXED_ARRAY_UPDATE || v->op == XR_LIR_NULLABLE_UNWRAP)) {
        c->runtime = true;
        if (c_located(&v->source)) {
            if (c->location_count == UINT32_MAX)
                c_error(c, XR_LIR_C_UNSUPPORTED, "source map cannot represent another nonzero ID");
            else ++c->location_count;
        }
    }
    if (c_display_point(c, v)) {
        c->displays = true;
        XrLirType type = c_value_type(c, v->operands[0]);
        c->format_displays |= c_format_display(c, v->operands[0]);
        c->json_displays |= xr_lir_json_scalar_type(c->request->module, type);
        return;
    }
    if (xr_lir_range_point(c->request->module, v)) return;
    if (c_record_point(c, v)) {
        if (c->view.may_suspend && xr_lir_internal_task_wait(v)) {
            c->tasks = true;
            c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
        }
        return;
    }
    if (c_sum_point(v)) {
        /* A tag check can call the managed failure helper even for a
         * scalar-only union whose projection needs no source location. */
        c->sum_projection |= v->op == XR_LIR_SUM_GET || v->op == XR_LIR_SUM_TAKE;
        if (c_sum_location_point(c, v)) {
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                else
                    ++c->location_count;
            }
        }
        return;
    }
    if (c_map_point(c, v)) {
        c->maps = true;
        if (v->op == XR_LIR_MAP_LITERAL_NEW) (void)c_map_literal_admit(c, v);
        return;
    }
    if (string_role) return;
    if (c_view_point(c, v)) return;
    if (c_value_ref_point(c, v)) return;
    switch (v->op) {
        case XR_LIR_MODULE_BEGIN: case XR_LIR_MODULE_READY:
        case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_PUBLISH:
        case XR_LIR_STATE_INITIALIZE: case XR_LIR_STATE_REFERENCE:
        case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE:
            c->state = true;
            break;
        case XR_LIR_CELL_NEW: case XR_LIR_CELL_READ: case XR_LIR_CELL_WRITE: case XR_LIR_CELL_TAKE:
        case XR_LIR_STRING_I64: case XR_LIR_STRING_F64: case XR_LIR_STRING_RUNE: case XR_LIR_STRING_CONCAT: case XR_LIR_STRING_SLICE:
        case XR_LIR_STRING_REPLACE:
        case XR_LIR_STRING_RETAIN:
        case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP: case XR_LIR_PRINT:
        case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_STRING_EQUAL: case XR_LIR_ARRAY_EQUAL:
        case XR_LIR_STRING_INDEX_OF: case XR_LIR_STRING_LAST_INDEX_OF: case XR_LIR_STRING_TEST:
        case XR_LIR_STRING_ORDER:
        case XR_LIR_I64_TRY_PARSE: case XR_LIR_F64_TRY_PARSE: case XR_LIR_BOOL_TRY_PARSE:
        case XR_LIR_ASSERT_CONDITION:

        case XR_LIR_ARRAY_RETAIN: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
        case XR_LIR_ARRAY_BORROW: case XR_LIR_ARRAY_REF_READ: case XR_LIR_ARRAY_REF_WRITE: case XR_LIR_ARRAY_CUT:
        case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_ARRAY_HELD_GET:
        case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH: case XR_LIR_ARRAY_HELD_LEN:
        case XR_LIR_HELD_DROP:
        case XR_LIR_MAP_DROP: case XR_LIR_MAP_CELL_DROP:
            break;
        case XR_LIR_PARAMETER_ADOPT:
        case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_APPEND: case XR_LIR_STRING_HELD_LEN:
            break;
        case XR_LIR_CALL_INTRINSIC: {
            XrLirArrayIntrinsic shape = {0};
            if (!c_array_intrinsic(c, v, &shape))
                c_error(c, XR_LIR_C_UNSUPPORTED, "intrinsic has no native implementation");
            break;
        }
        case XR_LIR_STRING_LITERAL:
            c->used_literals[v->bits - 1] |= C_LITERAL_BYTES;
            c->literal_set = true;
            break;
        case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME:
        case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP:
        case XR_LIR_FIXED_ARRAY_NEW: case XR_LIR_FIXED_ARRAY_GET:
        case XR_LIR_FIXED_ARRAY_UPDATE:
        case XR_LIR_CLASS_IS: case XR_LIR_OWNER_EMPTY:
        case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
        case XR_LIR_SHL: case XR_LIR_SHR:
        case XR_LIR_NEG: case XR_LIR_ICMP: case XR_LIR_INTCAST:
        case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
            break;
        case XR_LIR_RETURN_ERROR:
            if (c->view.task_error_literal)
                c->used_literals[c->view.task_error_literal - 1] |= C_LITERAL_ERROR_METADATA;
            break;
        case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN: case XR_LIR_STRING_DECODE:
            c->runtime = true;
            break;
        case XR_LIR_REPLACED_ERROR_LEAVE:
        case XR_LIR_UNWIND_BEGIN: case XR_LIR_UNWIND_CONTINUE: case XR_LIR_UNWIND_END:
            c->runtime=true;
            break;
        case XR_LIR_EDIT_MARK:
            c->runtime = c->state = true;
            break;
        case XR_LIR_CANCEL_MASK: case XR_LIR_CANCEL_UNMASK:
            c->runtime = c->tasks = true;
            break;
        case XR_LIR_PANIC_ERROR: case XR_LIR_UNCAUGHT_ERROR: case XR_LIR_REPLACED_ERROR_ENTER:
            c->runtime=true;
            if (v->bits) {
                c->error_metadata=true;
                c->used_literals[v->bits-1]|=C_LITERAL_ERROR_METADATA;
            }
            if (v->op==XR_LIR_PANIC_ERROR) {
                if (c->location_count==UINT32_MAX)
                    c_error(c,XR_LIR_C_OVERFLOW,"C source inventory overflows");
                else ++c->location_count;
            }
            break;
        case XR_LIR_RUNE_ORDINAL:
            break;
        case XR_LIR_RUNE_IS:
        case XR_LIR_RUNE_FROM_I64:
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                else
                    ++c->location_count;
            }
            break;
        case XR_LIR_DIV: case XR_LIR_REM:
            if (v->type != XR_LIR_I64)
                c_error(c, XR_LIR_C_UNSUPPORTED, "division requires i64 operands");
            else if (c_arithmetic_point(c, v)) {
                c->runtime = true;
                if (c_located(&v->source)) {
                    if (c->location_count == UINT32_MAX)
                        c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                    else
                        ++c->location_count;
                }
            }
            break;
        case XR_LIR_FNEG:
            if (v->type == XR_LIR_F32)
                c->f32_arithmetic = true;
            else if (v->type != XR_LIR_F64)
                c_error(c, XR_LIR_C_UNSUPPORTED, "floating negation requires f32 or f64");
            break;
        case XR_LIR_FCAST:
            if (v->type == c_value_type(c, v->operands[0]))
                c_error(c, XR_LIR_C_UNSUPPORTED, "operation has no admitted portable C implementation");
            else if (v->type == XR_LIR_F32)
                c->f32_narrow = true;
            break;
        case XR_LIR_ITOF:
            /* Every verified integer fits the exponent range of either target. */
            break;
        case XR_LIR_FTOI:
            if (c_value_type(c, v->operands[0]) != XR_LIR_F64) {
                c_error(c, XR_LIR_C_UNSUPPORTED, "conversion to an integer requires binary64");
                break;
            }
            c->runtime_header = true;
            c->runtime = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_OVERFLOW, "source location count exceeds 32 bits");
                else ++c->location_count;
            }
            break;
        case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV:
        case XR_LIR_FCMP:
            if (v->type == XR_LIR_F32)
                c->f32_arithmetic = true;
            if (!c->export_symbol)
                c->runtime = true;
            break;
        case XR_LIR_ATOMIC_NEW: case XR_LIR_ATOMIC_LOAD: case XR_LIR_ATOMIC_STORE:
        case XR_LIR_ATOMIC_TOGGLE: case XR_LIR_ATOMIC_COMPARE_EXCHANGE:
        case XR_LIR_ATOMIC_FETCH_ADD: case XR_LIR_ATOMIC_SWAP:
            c->runtime = c->atomics = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "atomic source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_PARALLEL_LANES:
            c->runtime = c->tasks = true;
            break;
        case XR_LIR_PARALLEL_RANGE: case XR_LIR_PARALLEL_FILL: {
            const bool fill = v->op == XR_LIR_PARALLEL_FILL;
            const XrLirType callable = c_value_type(c, v->operands[xr_lir_batch_callback(v->op)]);
            c->runtime = c->tasks = true;
            c->arrays |= fill;
            XR_CHECK(callable >= XR_LIR_TYPE_COUNT && callable - XR_LIR_TYPE_COUNT < c->constructed_count,
                "a batch callback has a constructed type");
            c->constructed_types[callable - XR_LIR_TYPE_COUNT].batch_callable = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "parallel source map overflow");
                else ++c->location_count;
            }
            break;
        }
        case XR_LIR_CHANNEL_NEW: case XR_LIR_CHANNEL_TRY_SEND: case XR_LIR_CHANNEL_TRY_RECV:
        case XR_LIR_CHANNEL_CAPACITY: case XR_LIR_CHANNEL_IS_CLOSED: case XR_LIR_CHANNEL_CLOSE:
        case XR_LIR_CHANNEL_PRODUCE: case XR_LIR_CHANNEL_MERGE:
            c->runtime = c->channels = true;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "channel source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_BUFFER_PTR_READONLY: case XR_LIR_BUFFER_PTR_OFFSET:
        case XR_LIR_BUFFER_PTR_LOAD: case XR_LIR_BUFFER_PTR_STORE:
        case XR_LIR_BUFFER_PTR_COPY:
            c->runtime = c->arrays = true;
            if (c_located(&v->source)) ++c->location_count;
            break;
        case XR_LIR_CHANNEL_SEND_TIMEOUT: case XR_LIR_CHANNEL_RECV_TIMEOUT:
        case XR_LIR_SLEEP: case XR_LIR_CHANNEL_SELECT: case XR_LIR_CHANNEL_SEND: case XR_LIR_CHANNEL_RECV: case XR_LIR_CHANNEL_RECV_OR:
        case XR_LIR_SCOPE_BEGIN: case XR_LIR_SCOPED_GO: case XR_LIR_SCOPE_WAIT: case XR_LIR_SCOPE_JOIN:
        case XR_LIR_TASK_TIMEOUT:
        case XR_LIR_ERROR_IS: case XR_LIR_ERROR_NARROW:
        case XR_LIR_ERROR_SNAPSHOT: case XR_LIR_TASK_ERROR_EXACT:
        case XR_LIR_TASK_LOCAL_LOOKUP: case XR_LIR_TASK_LOCAL_PUSH: case XR_LIR_TASK_LOCAL_POP:
        case XR_LIR_CONTEXT_CAPTURE: case XR_LIR_CONTEXT_SPREAD:
        case XR_LIR_TASK_WAIT_RESULT: case XR_LIR_TASK_POLL: case XR_LIR_GO: case XR_LIR_TASK_AWAIT: case XR_LIR_TASK_CANCEL: case XR_LIR_TEST_DEADLINE: case XR_LIR_TASK_GATHER: case XR_LIR_TASK_QUERY:
        case XR_LIR_THREAD_JOIN: case XR_LIR_THREAD_DONE:
            if (v->op == XR_LIR_ERROR_IS || v->op == XR_LIR_ERROR_NARROW ||
                v->op == XR_LIR_ERROR_SNAPSHOT || (v->op == XR_LIR_TASK_ERROR_EXACT && v->bits)) {
                c->error_metadata = true;
                c->used_literals[(uint32_t)v->bits - 1] |= C_LITERAL_ERROR_METADATA;
            }
            if ((v->op == XR_LIR_SCOPE_JOIN || v->op == XR_LIR_TASK_AWAIT) && xr_lir_received_error_literal(v)) {
                c->error_metadata = true;
                c->used_literals[xr_lir_received_error_literal(v) - 1] |= C_LITERAL_ERROR_METADATA;
            }
            if ((v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO) && xr_lir_spawn_name(v))
                c->used_literals[xr_lir_spawn_name(v) - 1] |= C_LITERAL_BYTES;
            if (v->op == XR_LIR_TASK_TIMEOUT) c->task_timeouts = true;
            if (xr_lir_channel_may_suspend(v->op)) {
                c->channels = true;
                if (xr_lir_channel_wait(v->op)) c->seen[c->function.id - 1] |= LIR_C_CHANNEL_WAIT;
            }
            c->runtime = true;
            c->tasks |= !xr_lir_test_deadline_guard(v->op);
            if (v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO) {
                c_visit(c, v->callee);
                c->seen[v->callee - 1] |= (v->bits & XR_LIR_GO_MAY_SUSPEND) ? LIR_C_STEP_WORKER : LIR_C_TASK_WORKER;
            }
            if (c->view.may_suspend && xr_lir_internal_task_wait(v))
                c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_UNSUPPORTED, "task source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_STRING_RUNES: case XR_LIR_GENERATOR_NEW: case XR_LIR_GENERATOR_YIELD:
        case XR_LIR_ITERATOR_ADVANCE: case XR_LIR_ITERATOR_ANSWERED: case XR_LIR_ITERATOR_TAKE:
        case XR_LIR_ITERATOR_CLOSE:
            /* A generator body is a step function its Iterator drives. It
             * stops at each yield, and a pull stops where the body waits.
             * Its frames and its cleanups belong to the scheduler. */
            c->runtime = c->iterators = true;
            c->tasks |= v->op == XR_LIR_GENERATOR_NEW || xr_lir_internal_suspends(v);
            if (v->op == XR_LIR_GENERATOR_NEW) {
                c_visit(c, v->callee);
                c->seen[v->callee - 1] |= LIR_C_STEP_WORKER;
            }
            if (xr_lir_internal_suspends(v)) c->seen[c->function.id - 1] |= LIR_C_TASK_BODY;
            if (c_located(&v->source)) {
                if (c->location_count == UINT32_MAX) c_error(c, XR_LIR_C_OVERFLOW, "iterator source map overflow");
                else ++c->location_count;
            }
            break;
        case XR_LIR_CALL: case XR_LIR_INVOKE:
            c_visit(c, v->callee);
            c->seen[v->callee - 1] |= LIR_C_CALLED_BY_NAME;
            if (c_runtime_call(c, v) && c_located(&v->source)) {
                if (c->location_count == UINT32_MAX)
                    c_error(c, XR_LIR_C_UNSUPPORTED, "source map cannot represent another nonzero ID");
                else
                    ++c->location_count;
            }
            break;
        default:
            c_error(c, XR_LIR_C_UNSUPPORTED, "operation has no admitted portable C implementation");
            break;
    }
}
/* A generic callee may suspend in other uses while this caller supplies
 * synchronous arguments. Only their common cancellation path needs a check. */
static bool c_call_may_cancel(LirC *c, const XrLirInstructionView *v) {
    if (!c->view.may_suspend) return false;
    if (v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT) {
        XrLirCallableType signature;
        XR_CHECK(c_callable_type(c, c_value_type(c, v->operands[0]), &signature),
            "an indirect call retains its verified callable type");
        return !(signature.flags & XR_LIR_CALLABLE_NO_SUSPEND);
    }
    return c->request->module->functions[v->callee - 1].may_suspend;
}
static void c_admit(LirC *c) {
    uint32_t count = xr_lir_function_count(c->request->module);
    if ((uint64_t) count * sizeof(uint32_t) > SIZE_MAX) {
        c_error(c, XR_LIR_C_OVERFLOW, "C function closure exceeds machine capacity");
        return;
    }
    void *queue = NULL, *seen = NULL;
    if (!c_resource(c, xr_compile_resources_alloc(c->request->resources,
                                                  (size_t) count * sizeof(uint32_t), &queue)))
        return;
    c->closure = queue;
    if (!c_resource(c, xr_compile_resources_calloc(c->request->resources, count, sizeof(*c->seen), &seen)))
        return;
    c->seen = seen;
    c->direct_step_calls = true;
    c_visit(c, c->request->entry.id);
    if (c->json_host_reader) c_visit(c, c->json_host_reader->id);
    for (uint32_t i = 0; i < c->test_action_count; ++i)
        c_visit(c, c->test_actions[i].id);
    for (uint32_t cursor = 0; cursor < c->closure_count && c->status == XR_LIR_C_OK; ++cursor) {
        c->block = c->instruction = 0;
        c->source = (XrLirSource) {0};
        c->function = (XrLirFunction) {c->request->module, c->closure[cursor]};
        c->seen[c->function.id - 1] |= LIR_C_SCANNED;
        c->step_successor = false;
        xr_lir_function_view(c->request->module, c->function, &c->view);
        if (c->export_symbol && (c->view.kind != XR_LIR_FUNCTION_DEFINITION ||
                c->view.error)) {
            c_error(c, XR_LIR_C_UNSUPPORTED, "scalar export requires a runtime-free call closure");
            return;
        }
        if (!c_request_poll(c))
            return;
        c->error_metadata |= c->view.task_error_literal != 0;
        c_view_admit_signature(c);
        c_array_admit_shapes(c);
        if (!lir_definition_cell_captures(c->request->module,c->function,&c->view)) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"Cell values require a verified capture formal; Cell result and host ABI remain closed");
            return;
        }
        if (c->view.kind == XR_LIR_FUNCTION_EXTERNAL) {
            if (c->view.extern_kind == XR_LIR_EXTERN_LIBRARY_F64_TERNARY) {
#if !defined(XR_LIR_C_HAS_STDLIB_MATH)
                c_error(c, XR_LIR_C_UNSUPPORTED, "compiled library functions are unavailable for this build");
#endif
                continue;
            }
            const XrNativeEntry *native = xr_native_entry(c->view.native_entry);
            c->track_live_values |= native && (native->flags & XR_NATIVE_ENTRY_COUNTS_VALUES) != 0;
            c->overflow_checks |= c->view.extern_kind == XR_LIR_EXTERN_OVERFLOW_CHECK;
            c->runtime = true;
            continue;
        }
        if (c->view.result == XR_LIR_I64_CELL) {
            c_error(c,XR_LIR_C_UNSUPPORTED,"borrowed callable or Cell cannot leave its activation without owned transport");
            return;
        }
        c_scalar(c, c->view.result);
        if (c->view.error) c_scalar(c,c->view.error);
        for (uint32_t p = 0; p < c->view.parameter_count && c->status == XR_LIR_C_OK; ++p)
            c_scalar(c, c->view.parameter_types[p]);
        if (c->view.value_count >= UINT32_C(8388607))
            c_error(c, XR_LIR_C_UNSUPPORTED, "C temporary index exceeds the W4 limit");
        if (c->status == XR_LIR_C_OK)
            c_prepare_divisors(c);
        for (uint32_t b = 0; b < c->view.block_count && c->status == XR_LIR_C_OK; ++b) {
            XrLirBlock block;
            XrLirBlockView view;
            xr_lir_block_at(c->request->module, c->function, b, &block);
            xr_lir_block_view(c->request->module, block, &view);
            c->block = block.id;
            if (!c_request_poll(c))
                return;
            for (uint32_t p = 0; p < view.parameter_count && c->status == XR_LIR_C_OK; ++p)
                c_scalar(c, c_value_type(c, view.parameters[p]));
            for (uint32_t i = 0; i < view.instruction_count && c->status == XR_LIR_C_OK; ++i) {
                XrLirInstructionView v;
                xr_lir_instruction_view(c->request->module, block, i, &v);
                c->instruction = i + 1;
                c->source = v.source;
                c_admit_instruction(c, &v);
            }
        }
        /* A declaration is an upper bound. Each non-root waiting function
         * needs a local wait or an edge to a later such function or a
         * known wait. A cycle of declarations alone cannot certify itself. */
        if (c->view.may_suspend && c->function.id != c->request->entry.id && !c->step_successor &&
            !(c->seen[c->function.id - 1] & LIR_C_TASK_BODY)) c->direct_step_calls = false;
    }

}
