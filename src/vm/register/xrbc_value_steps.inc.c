/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_steps.inc.c - One execution step for each typed operation
 *
 * KEY CONCEPT:
 *   A generic value word runs through one table lookup: xr_rbc_values_step
 *   finds the access row in the current activation and jumps to the step that
 *   xrbc_value_ops.def names for its operation. Steps that serve several
 *   operations read the row to tell them apart. Nothing runs before the step,
 *   so an operation never pays for the ones listed before it.
 */
typedef XrRbcStatus (*RbcValueStep)(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    const XrRbcValueAccess *access, size_t pc, uint32_t source);

#define RBC_VALUE_STEP(name) \
    static XR_NOINLINE XrRbcStatus rbc_value_step_##name(XR_UNUSED const XrRbcModule *module, XrRbcStack *stack, \
        XR_UNUSED RbcValueActivation *activation, XR_UNUSED const XrRbcValueAccess *access, XR_UNUSED size_t pc, \
        XR_UNUSED uint32_t source)

/* The common ends of a step. A managed failure is fatal, a failure that the
 * execution state holds is pending, and otherwise the frame goes on at PC.
 * CHECKED looks at the pending failure first and SETTLED at the fatal one. */
static XR_AINLINE XrRbcStatus rbc_value_step_done(XrRbcStack *stack, XrtManagedStatus status, size_t pc,
    uint32_t source) {
    if (XR_UNLIKELY(status != XRT_MANAGED_OK)) xrt_fatal_managed(xrt_exec_current(), status, source);
    stack->frames[stack->depth - 1].pc = pc;
    return XR_RBC_OK;
}
static XR_AINLINE XrRbcStatus rbc_value_step_checked(XrRbcStack *stack, XrtManagedStatus status, size_t pc,
    uint32_t source) {
    if (XR_UNLIKELY(xrt_exec_current()->status != XRT_STATUS_OK)) return rbc_failure_pending;
    return rbc_value_step_done(stack, status, pc, source);
}
static XR_AINLINE XrRbcStatus rbc_value_step_settled(XrRbcStack *stack, XrtManagedStatus status, size_t pc,
    uint32_t source) {
    if (XR_UNLIKELY(status != XRT_MANAGED_OK)) xrt_fatal_managed(xrt_exec_current(), status, source);
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}

/* Values in place: records, tuples, class fields, nullables and sums. */
RBC_VALUE_STEP(inline) {
    return rbc_value_step_done(stack, rbc_value_inline_step(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(inline_checked) {
    return rbc_value_step_checked(stack, rbc_value_inline_step(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(lent_item) {
    return rbc_value_step_done(stack, rbc_value_lent_item(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(part_field) {
    return rbc_value_step_done(stack, rbc_value_part_field(module, stack, activation, *access), pc, source);
}
RBC_VALUE_STEP(part_item) {
    return rbc_value_step_done(stack, rbc_value_part_item(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(part_whole) {
    return rbc_value_step_done(stack, rbc_value_part_whole(module, stack, activation, *access, source), pc, source);
}
/* The containers in RESULT get storage of their own. */
static XrtManagedStatus rbc_value_separate(const XrRbcModule *module, XrRbcStack *stack, RbcValueOrigin result,
    uint32_t source) {
    RbcValuePayload value;
    const XrtBackingTypes *types = NULL;
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = rbc_value_payload(module, stack, result, &value);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status == XRT_MANAGED_OK)
        status = rbc_value_image_plan(module, stack, rbc_value_home(result.activation->code, result.value)->type, &plan);
    return status == XRT_MANAGED_OK ? xrt_value_separate(types, plan, value.address) : status;
}
RBC_VALUE_STEP(copy) {
    RbcValueOrigin result = {activation, access->result};
    const XrLirValueHome *from = rbc_value_home(activation->code, access->source);
    if (from && from->borrow_source && activation->code->locations[access->source].kind == XR_RBC_VALUE_REGISTER) {
        /* The register holds the address of the field, still owned by its sum. */
        const XrRbcRegister *field = rbc_value_register(stack, activation, access->source);
        const void *address = field ? (const void *)(uintptr_t)field->bits : NULL;
        XrtManagedStatus status = address ? rbc_value_inline_replace(module, stack, result, address) :
            XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK && access->index) status = rbc_value_separate(module, stack, result, source);
        return rbc_value_step_done(stack, status, pc, source);
    }
    XrtManagedStatus status = rbc_value_replace(module, stack, activation, result,
        rbc_value_origin(activation, access->source), true);
    if (status == XRT_MANAGED_OK && access->index) status = rbc_value_separate(module, stack, result, source);
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(move) {
    return rbc_value_step_done(stack, rbc_value_replace(module, stack, activation,
        (RbcValueOrigin){activation, access->result}, rbc_value_origin(activation, access->source), false), pc, source);
}
RBC_VALUE_STEP(drop) {
    XrtManagedStatus status = (activation->places[access->source].flags & XR_RBC_PLACE_INLINE) ?
        rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access->source}, NULL) :
        xrt_managed_slot_drop(activation->frame, rbc_value_home(activation->code, access->source)->first_owner);
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(held_drop) {
    /* The failure word in the caller releases its result landing. */
    if (rbc_value_home(activation->code, access->source)->landing)
        return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
    return rbc_value_step_drop(module, stack, activation, access, pc, source);
}
RBC_VALUE_STEP(edge) {
    return rbc_value_step_done(stack, rbc_value_edge(module, stack, activation, *access), pc, source);
}
RBC_VALUE_STEP(parameter_adopt) {
    /* Every owner of the value moves from the caller's actual home into
     * this empty one. */
    RbcValueOrigin result = {activation, access->result}, actual = rbc_value_origin(activation, access->source);
    const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
    XrtManagedStatus status;
    if (home && (home->value_home || home->owner_count != 1 || home->byte_count)) {
        const XrtValuePlan *plan = NULL;
        RbcValuePayload output, input;
        status = rbc_value_payload(module, stack, result, &output);
        if (status == XRT_MANAGED_OK) status = rbc_value_payload(module, stack, actual, &input);
        if (status == XRT_MANAGED_OK) status = rbc_value_image_plan(module, stack, home->type, &plan);
        if (status == XRT_MANAGED_OK) status = xrt_value_move_empty(plan, input.address, output.address);
        if (status == XRT_MANAGED_OK && activation->task_arguments) {
            /* A task keeps the owner of a function beside the value. */
            uint32_t parameter = rbc_value_home(activation->code, access->source)->parameter;
            RbcTaskArgument *argument = &activation->task_arguments[parameter - 1];
            if (argument->callable) argument->owner = NULL;
        }
        return rbc_value_step_done(stack, status, pc, source);
    }
    XrtPlace to = {0}, from = {0};
    status = rbc_value_place(result, 0, &to);
    if (status == XRT_MANAGED_OK) status = rbc_value_place(actual, 0, &from);
    if (status == XRT_MANAGED_OK) status = xrt_place_move_replace(to, from, NULL);
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(class_adopt) {
    /* Retaining retag: the destination acquires a new reference to the same
     * nominal handle, so later DROP on either side stays balanced. */
    const XrtManagedHeader *header = NULL;
    XrtManagedStatus status = rbc_value_header(activation, access->source, &header);
    if (status == XRT_MANAGED_OK)
        status = rbc_value_inline_replace(module, stack, (RbcValueOrigin){activation, access->result}, &header);
    return rbc_value_step_done(stack, status, pc, source);
}
/* Whether the live handle's class is TARGET or descends from it. The dynamic
 * class row comes from the live Ops identity under the plan authority that
 * constructed the instance, and the walk goes UP from there: walking from the
 * target instead would invert the predicate. */
static XrtManagedStatus rbc_value_class_is(XrRbcStack *stack, const XrtValueImage *image, uint32_t target,
    const XrtManagedHeader *header, bool *matched) {
    XrRbcValueClassResolver resolve = {stack};
    XrtBoundClass wanted = {0};
    XrtManagedStatus status = rbc_value_class_binding(&resolve, target, &wanted);
    uint32_t current = 0;
    for (uint32_t id = 1; status == XRT_MANAGED_OK && !current && id <= image->type_count; ++id) {
        if (image->types[id - 1].kind != XRT_VALUE_CLASS) continue;
        XrtBoundClass row = {0};
        status = rbc_value_class_binding(&resolve, id, &row);
        if (status == XRT_MANAGED_OK && row.ops == header->ops) current = id;
    }
    while (status == XRT_MANAGED_OK && current) {
        XrtBoundClass row = {0};
        status = rbc_value_class_binding(&resolve, current, &row);
        if (status == XRT_MANAGED_OK && row.ops == wanted.ops) {
            *matched = true;
            break;
        }
        current = current <= image->type_count ? image->types[current - 1].class_parent : 0;
    }
    return status;
}
RBC_VALUE_STEP(class_is) {
    const XrtManagedHeader *header = NULL;
    bool matched = false;
    XrtManagedStatus status = rbc_value_header(activation, access->source, &header);
    if (status == XRT_MANAGED_OK)
        status = rbc_value_class_is(stack, activation->image, access->index, header, &matched);
    XrRbcRegister *output = status == XRT_MANAGED_OK ? rbc_value_register(stack, activation, access->result) : NULL;
    if (status == XRT_MANAGED_OK && !output) status = XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) output->bits = matched ? 1u : 0u;
    return rbc_value_step_done(stack, status, pc, source);
}

/* Module state, bindings and Cells. */
RBC_VALUE_STEP(state) {
    return rbc_value_step_done(stack, rbc_value_state(module, stack, activation, *access), pc, source);
}
RBC_VALUE_STEP(binding) {
    return rbc_value_step_done(stack, rbc_value_binding_step(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(binding_forward) {
    /* A forwarded owner needs no release, so the frame skips that word. */
    if (rbc_value_binding_forward(activation, *access))
        return rbc_value_step_done(stack, XRT_MANAGED_OK, pc + 1, source);
    return rbc_value_step_binding(module, stack, activation, access, pc, source);
}
RBC_VALUE_STEP(cell) {
    return rbc_value_step_done(stack, rbc_value_cell_step(module, stack, activation, *access), pc, source);
}

/* Containers and views. */
RBC_VALUE_STEP(array) {
    XrtManagedStatus status = rbc_value_array_step(module, stack, activation, *access, source);
    /* Negative lengths are arithmetic errors. Element indices keep
     * their distinct bounds diagnostic. */
    if (XR_UNLIKELY(status == XRT_MANAGED_BOUNDS) && (access->index == XR_LIR_ARRAY_OP_REPEAT ||
        access->index == XR_LIR_ARRAY_OP_WITH_CAPACITY || access->index == XR_LIR_ARRAY_OP_RESERVE))
        xrt_fatal_typed(xrt_exec_current(), 422, source);
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(array_held) {
    return rbc_value_step_done(stack, rbc_value_array_held(module, stack, activation, *access, pc, source), pc, source);
}
RBC_VALUE_STEP(array_equal) {
    const XrtManagedHeader *left = NULL, *right = NULL;
    const XrLirValueHome *home = rbc_value_home(activation->code, access->source);
    XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
    if (!output || !home) return XR_RBC_INVALID;
    bool equal = false;
    XrtManagedStatus status = rbc_value_array_borrow(stack, activation, access->source, &left);
    if (status == XRT_MANAGED_OK) status = rbc_value_array_borrow(stack, activation, access->other, &right);
    if (status == XRT_MANAGED_OK)
        status = xrt_native_array_equal(activation->image, home->type, left, right, &equal, source);
    if (status == XRT_MANAGED_OK) output->bits = access->index ? !equal : equal;
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(slice) {
    return rbc_value_step_done(stack, rbc_value_slice_step(module, stack, activation, *access, source), pc, source);
}
/* A Map that fails ends the program. A cancelled wait puts a lent value back
 * here while its own status is still pending. */
RBC_VALUE_STEP(map) {
    return rbc_value_step_done(stack, rbc_value_map_step(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(map_literal) {
    return rbc_value_step_done(stack, rbc_value_map_literal(module, stack, activation, *access, source), pc, source);
}

/* Strings. */
RBC_VALUE_STEP(factory) {
    return rbc_value_step_done(stack, rbc_value_factory(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(string_decode) {
    return rbc_value_step_done(stack, rbc_value_string_decode(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(string_append_binding) {
    return rbc_value_step_done(stack, rbc_value_string_binding_append(module, stack, activation, *access, source),
        pc, source);
}
RBC_VALUE_STEP(string_append_owned) {
    return rbc_value_step_checked(stack, rbc_value_string_append(activation, *access, source), pc, source);
}
RBC_VALUE_STEP(string_held) {
    return rbc_value_step_done(stack, rbc_value_string_held(activation, *access, source), pc, source);
}
RBC_VALUE_STEP(string_slice) {
    XrRbcStatus result = rbc_value_string_slice(stack, activation, *access, source);
    return result == XR_RBC_OK ? rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source) : result;
}
RBC_VALUE_STEP(string_replace) {
    XrRbcStatus result = rbc_value_string_replace(activation, *access, source);
    return result == XR_RBC_OK ? rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source) : result;
}
RBC_VALUE_STEP(string_length) {
    const XrtStringBacking *string = NULL;
    XrtManagedStatus status = rbc_value_string_borrow(activation, access->source, &string);
    if (status == XRT_MANAGED_OK) {
        XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
        size_t length = access->operation == XR_RBC_VALUE_STRING_BYTE_LENGTH ? string->length : string->runes;
        if (!output) status = XRT_MANAGED_ARGUMENT;
        else if (length > INT64_MAX) status = XRT_MANAGED_OVERFLOW;
        else output->bits = (uint64_t)length;
    }
    return rbc_value_step_done(stack, status, pc, source);
}
/* Borrows both String operands of a two-operand query with its result. */
static XrtManagedStatus rbc_value_string_pair(XrRbcStack *stack, RbcValueActivation *activation,
    const XrRbcValueAccess *access, const XrtStringBacking **left, const XrtStringBacking **right,
    XrRbcRegister **output) {
    XrtManagedStatus status = rbc_value_string_borrow(activation, access->source, left);
    if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, access->other, right);
    if (status == XRT_MANAGED_OK && !(*output = rbc_value_register(stack, activation, access->result)))
        status = XRT_MANAGED_ARGUMENT;
    return status;
}
RBC_VALUE_STEP(string_equal) {
    const XrtStringBacking *left = NULL, *right = NULL;
    XrRbcRegister *output = NULL;
    XrtManagedStatus status = rbc_value_string_pair(stack, activation, access, &left, &right, &output);
    if (status == XRT_MANAGED_OK) {
        bool equal = left->length == right->length &&
            (!left->length || !memcmp(left->bytes, right->bytes, left->length));
        output->bits = access->operation == XR_RBC_VALUE_STRING_NOT_EQUAL ? !equal : equal;
    }
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(string_order) {
    const XrtStringBacking *left = NULL, *right = NULL;
    XrRbcRegister *output = NULL;
    XrtManagedStatus status = rbc_value_string_pair(stack, activation, access, &left, &right, &output);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    int32_t order = xrt_native_string_order(xrt_exec_current(), left, right, source);
    output->bits = (access->index == XR_LIR_LT ? order < 0 : access->index == XR_LIR_LE ? order <= 0 :
        access->index == XR_LIR_GT ? order > 0 : order >= 0) ? 1u : 0u;
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(string_index_of) {
    const XrtStringBacking *text = NULL, *search = NULL;
    XrRbcRegister *output = NULL;
    XrtManagedStatus status = rbc_value_string_pair(stack, activation, access, &text, &search, &output);
    const XrRbcRegister *start = status == XRT_MANAGED_OK ? rbc_value_register(stack, activation, access->index) : NULL;
    if (status == XRT_MANAGED_OK && !start) status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    output->bits = (uint64_t)xrt_native_string_index_of(xrt_exec_current(), text, search, xr_rbc_signed(start->bits),
        source);
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(string_last_index_of) {
    const XrtStringBacking *text = NULL, *search = NULL;
    XrRbcRegister *output = NULL;
    XrtManagedStatus status = rbc_value_string_pair(stack, activation, access, &text, &search, &output);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    output->bits = (uint64_t)xrt_native_string_last_index_of(xrt_exec_current(), text, search, source);
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(string_test) {
    const XrtStringBacking *text = NULL, *pattern = NULL;
    XrRbcRegister *output = NULL;
    XrtManagedStatus status = rbc_value_string_pair(stack, activation, access, &text, &pattern, &output);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    output->bits = xrt_native_string_test(xrt_exec_current(), text, pattern, access->index, source) ? 1u : 0u;
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(try_parse) {
    const XrtStringBacking *string = NULL;
    RbcValuePayload destination;
    XrtManagedStatus status = rbc_value_string_borrow(activation, access->source, &string);
    if (status == XRT_MANAGED_OK)
        status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access->result}, &destination);
    if (status == XRT_MANAGED_OK) {
        int64_t parsed_i64 = 0;
        double parsed_f64 = 0.0;
        bool parsed_bool = false;
        const void *parsed = &parsed_i64;
        bool some;
        if (access->operation == XR_RBC_VALUE_BOOL_TRY_PARSE) {
            some = xrt_native_string_try_parse_bool(string, &parsed_bool);
            parsed = &parsed_bool;
        } else if (access->operation == XR_RBC_VALUE_I64_TRY_PARSE) {
            some = xrt_native_string_try_parse_i64(string, &parsed_i64);
        } else {
            some = xrt_native_string_try_parse_f64(string, &parsed_f64);
            parsed = &parsed_f64;
        }
        /* The optional payload is exactly the element scalar of the
         * admitted home. Deriving the copy width from that layout keeps the
         * one-byte bool payload (at offset one of a two-byte value) from
         * being written as an eight-byte scalar. */
        size_t alignment = destination.packed.physical.alignment;
        memset(destination.address, 0, destination.size);
        if (some) {
            memcpy(destination.address + alignment, parsed, destination.packed.physical.size - alignment);
            destination.address[0] = 1;
        }
    }
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(display) {
    return rbc_value_step_done(stack, rbc_value_display(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(print) {
    return rbc_value_step_done(stack, rbc_value_print(stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(assert_condition) {
    const XrtStringBacking *message = NULL;
    XrtManagedStatus status = rbc_value_string_borrow(activation, access->other, &message);
    const XrRbcRegister *condition = rbc_value_register(stack, activation, access->source);
    if (status == XRT_MANAGED_OK && (!condition || condition->bits > 1)) status = XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK && xrt_assert_check(xrt_exec_current(), (uint8_t)condition->bits, message, source))
        return rbc_failure_pending;
    return rbc_value_step_done(stack, status, pc, source);
}

/* Function values, calls and returns. */
RBC_VALUE_STEP(function_new) {
    return rbc_value_step_done(stack, rbc_value_function_new(module, stack, activation, *access), pc, source);
}
RBC_VALUE_STEP(function_alias) {
    return rbc_value_step_done(stack, rbc_value_function_alias(module, stack, activation, *access), pc, source);
}
RBC_VALUE_STEP(call) {
    return rbc_value_call(module, stack, activation, *access, pc, source);
}
RBC_VALUE_STEP(call_i64_reference) {
    return rbc_value_call_i64_reference(module, stack, activation, *access, pc, source);
}
RBC_VALUE_STEP(return) {
    return rbc_value_return(module, stack, activation, *access, source);
}
/* An INVOKE's caller resumes at its mark and never reads the status the
 * leave writes. */
RBC_VALUE_STEP(fail_return) {
    if (rbc_guard_armed(activation->guard) || xrt_exec_current()->status != XRT_STATUS_CANCEL) return XR_RBC_INVALID;
    XrRbcFrame frame = stack->frames[stack->depth - 1];
    XrRbcStatus result = rbc_value_leave(stack, activation, &frame, true, source);
    return result == XR_RBC_OK ? rbc_failure_pending : result;
}
RBC_VALUE_STEP(invoke_landing) {
    stack->frames[stack->depth - 1].landing = 0;
    return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(call_native) {
    if (stack->guarded_wait) {
        stack->resuming_wait = false;
        xrt_native_wait_resume(&stack->native_wait, stack->guarded_dependency);
        stack->guarded_dependency = (XrtTaskResult){0};
    } else if ((xr_native_entry(access->index)->flags & XR_NATIVE_ENTRY_SUSPENDS) && rbc_cancel_point(stack, source))
        return rbc_failure_pending;
    XrtManagedStatus status = stack->native_wait.ready ? XRT_MANAGED_OK :
        rbc_value_native_call(module, stack, activation, *access, source);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) {
        stack->guarded_wait = false;
        return rbc_failure_pending;
    }
    stack->guarded_wait = stack->native_wait.ready != NULL;
    if (!stack->guarded_wait) return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
    /* The task waits with the frame still at this word. */
    stack->scheduler = xrt_execution_tasks();
    stack->task_wait = stack->native_wait.ready;
    stack->task_wait_source = source;
    return rbc_value_step_done(stack, XRT_MANAGED_OK, pc - 1, source);
}

/* Errors. */
RBC_VALUE_STEP(replaced_error) {
    if (!access->other) {
        const XrtManagedHeader *error = NULL;
        XrtManagedStatus read = rbc_value_header(activation, access->source, &error);
        if (read != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), read, source);
        xrt_native_erased_replaced_enter(error);
        return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
    }
    RbcValuePayload value = {0};
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, access->source), &value);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    const XrRbcLiteral *metadata = &module->literals[access->index];
    XrRbcValueClassResolver resolver = {stack};
    XrtErrorClassPlans plans = {&resolver, rbc_error_class_plan, rbc_error_sum_plan};
    xrt_execution_replaced_error_enter(xr_rbc_module_value_image(module), (const uint8_t *)metadata->bytes,
        metadata->length, value.address, value.size, &plans);
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(raise_error) {
    bool panic = access->operation == XR_RBC_VALUE_PANIC_ERROR;
    if ((panic && !source) || (!panic && stack->depth != 1)) return XR_RBC_INVALID;
    if (!access->other) {
        const XrtManagedHeader *error = NULL;
        XrtManagedStatus read = rbc_value_header(activation, access->source, &error);
        if (read != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), read, source);
        if (panic) xrt_native_erased_try_assert(xrt_exec_current(), error, source);
        (void)xrt_native_erased_uncaught(xrt_exec_current(), error);
        return rbc_failure_pending;
    }
    RbcValuePayload value = {0};
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, access->source), &value);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    const XrRbcLiteral *metadata = &module->literals[access->index];
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    XrRbcValueClassResolver resolver = {stack};
    XrtErrorClassPlans plans = {&resolver, rbc_error_class_plan, rbc_error_sum_plan};
    if (panic) xrt_fatal_typed_try_assert(xrt_exec_current(), image, (const uint8_t *)metadata->bytes,
        metadata->length, value.address, value.size, source, &plans);
    (void)xrt_fail_typed_error(xrt_exec_current(), image, (const uint8_t *)metadata->bytes, metadata->length,
        value.address, value.size, &plans);
    return rbc_failure_pending;
}
RBC_VALUE_STEP(error_snapshot) {
    RbcValuePayload value;
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, access->source), &value);
    if (status == XRT_MANAGED_OK) status = rbc_value_plan_set(module, stack);
    if (status == XRT_MANAGED_OK) {
        const XrRbcLiteral *metadata = &module->literals[access->index];
        XrRbcValueClassResolver resolver = {stack};
        XrtErrorClassPlans plans = {&resolver, rbc_error_class_plan, rbc_error_sum_plan};
        XrtManagedHeader *snapshot = xrt_error_snapshot(activation->image, (const uint8_t *)metadata->bytes,
            metadata->length, value.address, value.size, source, &plans);
        status = rbc_value_store_owner(activation, rbc_value_home(activation->code, access->result)->first_owner,
            XRT_MANAGED_OK, snapshot);
    }
    return rbc_value_step_done(stack, status, pc, source);
}
/* Queries over a stored error: ERROR_IS tests its exact type, and the other
 * two read the payload of that type. */
RBC_VALUE_STEP(stored_error) {
    const XrtManagedHeader *owner = NULL;
    XrtManagedStatus status = rbc_value_header(activation, access->source, &owner);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    if (access->operation == XR_RBC_VALUE_TASK_ERROR_EXACT && !access->other) {
        status = rbc_value_task_error_ordinal(module, stack, activation, *access, owner, source);
        return rbc_value_step_done(stack, status, pc, source);
    }
    bool test = access->operation == XR_RBC_VALUE_ERROR_IS;
    const XrRbcLiteral *metadata = &module->literals[access->index];
    size_t required = test ? 0 :
        activation->image->types[rbc_value_home(activation->code, access->result)->type - 1].size;
    if (access->operation == XR_RBC_VALUE_TASK_ERROR_EXACT) {
        xrt_native_task_error_read(owner, activation->image, (const uint8_t *)metadata->bytes, metadata->length,
            activation->snapshots, required, source);
        status = rbc_value_inline_replace(module, stack, rbc_value_origin(activation, access->result),
            activation->snapshots);
        return rbc_value_step_done(stack, status, pc, source);
    }
    const void *saved = xrt_native_error_payload(owner, (const uint8_t *)metadata->bytes, metadata->length, required,
        source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    if (test) {
        XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
        if (!output) return XR_RBC_INVALID;
        output->bits = saved != NULL;
    } else status = rbc_value_inline_replace(module, stack, rbc_value_origin(activation, access->result), saved);
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(task_error) {
    return rbc_value_step_done(stack, rbc_value_task_error(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(scope_error) {
    return rbc_value_step_done(stack, rbc_value_scope_error(module, stack, activation, *access, source), pc, source);
}

/* Tasks and task-local values. */
RBC_VALUE_STEP(task_spawn) {
    const XrRbcFunction *function = &module->functions[stack->frames[stack->depth - 1].function];
    RbcTaskGroup *group = NULL;
    if (!rbc_spawn_group(stack, function, pc, &group)) return XR_RBC_INVALID;
    XrtTaskHandle task = NULL;
    XrtManagedStatus status = rbc_submit_task(stack, activation, *access, source, group ? group->handle : NULL, &task);
    status = rbc_value_store_owner(activation, rbc_value_home(activation->code, access->result)->first_owner, status, task);
    return rbc_value_step_done(stack, status, pc + (group != NULL), source);
}
RBC_VALUE_STEP(task_poll) {
    XrtTaskHandle task = rbc_value_task(stack, activation, access->source, source);
    const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
    const XrtValuePlan *plan = NULL;
    RbcValuePayload output;
    XrtManagedStatus status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access->result}, &output);
    if (status == XRT_MANAGED_OK) status = rbc_value_image_plan(module, stack, home->type, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_sched_poll_into(stack->scheduler, task,
        activation->image, home->type, plan, output.address);
    return rbc_value_step_done(stack, status, pc, source);
}
/* Waits with the frame at this word, which runs again when the task is done. */
RBC_VALUE_STEP(task_await) {
    XrtTaskHandle task = rbc_value_task(stack, activation, access->source, source);
    if (rbc_cancel_point(stack, source)) return rbc_failure_pending;
    XrtTaskResult value = {0};
    bool ready = false;
    rbc_check_task(xrt_sched_poll(stack->scheduler, task, &ready, &value), source);
    if (!ready) {
        stack->task_wait = task;
        stack->await_result = access->index != 0;
        stack->task_wait_source = source;
        return rbc_value_step_done(stack, XRT_MANAGED_OK, pc - 1, source);
    }
    /* A business-error probe and the value await can share a mark. The
     * completion probe alone must not retire it before the value is read. */
    if (access->index) return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
    if (xrt_native_task_result_status(value, source)) return rbc_failure_pending;
    stack->frames[stack->depth - 1].landing = 0;
    return rbc_value_step_done(stack, rbc_value_task_keep(module, stack, activation, access->source, value, false), pc, source);
}
/* A Thread is joined without suspending: the runtime lends this worker's
 * place to another thread while the caller blocks. */
RBC_VALUE_STEP(thread_join) {
    XrtTaskResult value = xrt_native_thread_join(rbc_value_task(stack, activation, access->source, source), source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    return rbc_value_step_done(stack, rbc_value_task_keep(module, stack, activation, access->source, value, true), pc, source);
}
RBC_VALUE_STEP(task_result) {
    XrRbcRegister *word = rbc_value_register(stack, activation, access->result);
    if (word) {
        memcpy(&word->bits, &activation->awaited_word, sizeof(word->bits));
        return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
    }
    XrtManagedHeader *owner = xrt_managed_home_take(&activation->awaited_owner);
    XrtManagedStatus status = rbc_value_store_owner(activation, rbc_value_home(activation->code, access->result)->first_owner,
        owner ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT, owner);
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(thread_done) {
    bool done = xrt_native_thread_done(rbc_value_task(stack, activation, access->source, source), source);
    rbc_value_register(stack, activation, access->result)->bits = done;
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(task_cancel) {
    XrtTaskHandle task = rbc_value_task(stack, activation, access->source, source);
    return rbc_value_step_done(stack, xrt_sched_cancel(stack->scheduler, task, source), pc, source);
}
RBC_VALUE_STEP(task_drop_delivered) {
    XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
        rbc_value_home(activation->code, access->source)->first_owner);
    XrtTaskHandle task = home ? xrt_managed_home_take(home) : NULL;
    if (!task) return rbc_value_step_done(stack, XRT_MANAGED_ARGUMENT, pc, source);
    xrt_native_task_release_delivered(task, source);
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(task_group) {
    const XrtManagedHeader *tasks = NULL;
    const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
    XrtTaskHandle task = NULL;
    XrtManagedStatus status = rbc_value_header(activation, access->source, &tasks);
    if (!stack->scheduler) stack->scheduler = xrt_execution_tasks();
    if (status == XRT_MANAGED_OK && access->operation == XR_RBC_VALUE_TASK_FIRST)
        status = xrt_sched_task_first(stack->scheduler, (XrtManagedHeader *)tasks, source, &task);
    else if (status == XRT_MANAGED_OK) {
        XrtManagedOps *output = NULL;
        status = rbc_value_array_ops(module, stack, activation, activation->image->types[home->type - 1].element, source, &output);
        if (status == XRT_MANAGED_OK)
            status = xrt_sched_task_all(stack->scheduler, (XrtManagedHeader *)tasks, output, source, &task);
    }
    return rbc_value_step_checked(stack, rbc_value_store_owner(activation, home->first_owner, status, task), pc, source);
}
/* Waits with the frame at this word, which runs again when the wait is over. */
RBC_VALUE_STEP(task_timeout) {
    XrtTaskHandle task = rbc_value_task(stack, activation, access->source, source);
    XrRbcRegister *duration = rbc_value_register(stack, activation, access->other);
    if (!duration) return XR_RBC_INVALID;
    if (rbc_cancel_point(stack, source)) return rbc_failure_pending;
    XrtTaskResult result = {0};
    if (!rbc_timeout_poll(stack, task, duration->bits, source, &result))
        return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc - 1, source);
    XrtTaskHandle observation = stack->timeout_wait;
    stack->timeout_wait = 0;
    uint8_t expired = xrt_native_task_timeout_finish(observation, result, source);
    rbc_value_register(stack, activation, access->result)->bits = expired;
    return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(task_binding) {
    return rbc_value_step_done(stack, rbc_value_task_binding(module, stack, activation, *access), pc, source);
}

/* Channels, streams and Iterators. A channel operation that has to wait
 * leaves the frame at this word, which runs again when the task continues. */
static XR_AINLINE XrRbcStatus rbc_value_channel_done(XrRbcStack *stack, XrtManagedStatus status, size_t pc,
    uint32_t source) {
    return rbc_value_step_settled(stack, status, stack->task_wait ? pc - 1 : pc, source);
}
RBC_VALUE_STEP(channel) {
    return rbc_value_channel_done(stack, rbc_channel_step(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(channel_wait) {
    if (rbc_cancel_point(stack, source)) return rbc_failure_pending;
    return rbc_value_channel_done(stack, rbc_channel_step(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(channel_select) {
    if (rbc_cancel_point(stack, source)) return rbc_failure_pending;
    return rbc_value_channel_done(stack, rbc_channel_select(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(stream) {
    return rbc_value_step_settled(stack, rbc_value_stream(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(iterator) {
    return rbc_value_step_done(stack, rbc_value_iterator(stack, activation, *access, source), pc, source);
}
/* A body that waits parks the task of its consumer with the frame at this
 * word, which then passes what woke it on to the body. */
RBC_VALUE_STEP(iterator_advance) {
    XrtNativeWait *wait = (access->index & XR_LIR_PULL_WAITS) ? &stack->native_wait : NULL;
    if (stack->guarded_wait) {
        stack->resuming_wait = false;
        xrt_native_wait_resume(wait, stack->guarded_dependency);
        stack->guarded_dependency = (XrtTaskResult){0};
    }
    if (!stack->native_wait.ready) {
        const XrtManagedHeader *iterator = NULL;
        XrtManagedStatus status = rbc_value_header(activation, access->source, &iterator);
        if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
        const XrtIteratorPull pull = (XrtIteratorPull)(access->index & ~(uint32_t)XR_LIR_PULL_WAITS);
        int64_t skip = 0;
        if (pull == XRT_ITERATOR_NTH) memcpy(&skip, &rbc_value_register(stack, activation, access->other)->bits, sizeof(skip));
        const bool found = xrt_native_iterator_advance(wait, (XrtManagedHeader *)iterator, pull, skip, source);
        rbc_value_register(stack, activation, access->result)->bits = found;
    }
    stack->guarded_wait = stack->native_wait.ready != NULL;
    if (!stack->guarded_wait) return rbc_value_step_checked(stack, XRT_MANAGED_OK, pc, source);
    stack->scheduler = xrt_execution_tasks();
    stack->task_wait = stack->native_wait.ready;
    stack->await_result = stack->native_wait.completion_only;
    stack->task_wait_source = stack->native_wait.source_id ? stack->native_wait.source_id : source;
    return rbc_value_step_done(stack, XRT_MANAGED_OK, pc - 1, source);
}
/* The body goes on behind this word, or stops there if its consumer abandons
 * it, as a cancelled task does. */
RBC_VALUE_STEP(generator_yield) {
    XrtTaskResult produced = {.kind=XRT_TASK_VALUE};
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (access->source && activation->code->locations[access->source].kind == XR_RBC_VALUE_NOWHERE) {
        produced.kind = access->index == XR_LIR_ITERATOR_ERROR ? XRT_TASK_ERROR : XRT_TASK_OWNER;
        status = rbc_channel_message_take(activation, access->source, &produced.managed);
    } else if (access->source)
        memcpy(&produced.value, &rbc_value_register(stack, activation, access->source)->bits, sizeof(produced.value));
    stack->produced = produced;
    stack->scheduler = xrt_execution_tasks();
    stack->task_wait = XRT_TASK_PRODUCED;
    stack->task_wait_source = source;
    return rbc_value_step_done(stack, status, pc, source);
}

/* Atomics, protected slots and Buffer pointers. */
RBC_VALUE_STEP(atomic) {
    return rbc_value_step_done(stack, rbc_value_atomic(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(protected_slot_read) {
    const XrtManagedHeader *owner = NULL;
    XrtManagedStatus status = rbc_value_header(activation, access->source, &owner);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    XrtValueKind kind = rbc_value_type_kind(activation, access->result);
    if (kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64) {
        XrtManagedHeader *made = NULL;
        status = xrt_protected_owner_snapshot((XrtManagedHeader *)owner, kind, &made);
        status = rbc_value_store_owner(activation, rbc_value_home(activation->code, access->result)->first_owner,
            status, made);
        return rbc_value_step_done(stack, status, pc, source);
    }
    XrRbcRegister *result = rbc_value_register(stack, activation, access->result);
    if (!result) return XR_RBC_INVALID;
    int64_t value = xrt_native_protected_i64_read((XrtManagedHeader *)owner, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    memcpy(&result->bits, &value, sizeof(value));
    return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
}
RBC_VALUE_STEP(protected_slot_new) {
    const XrLirValueHome *home = rbc_value_home(activation->code, access->result);
    if (!home) return XR_RBC_INVALID;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = stack->layout ? xrt_module_layout_class(stack->layout, home->type, &binding) :
        xrt_value_image_class(rbc_value_plan_owner(stack)->plans, home->type, &binding);
    if (status != XRT_MANAGED_OK) return rbc_value_step_done(stack, status, pc, source);
    XrtValueKind kind = rbc_value_type_kind(activation, access->source);
    XrtManagedHeader *made = NULL;
    if (kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64) {
        const XrtManagedHeader *initial = NULL;
        if (kind == XRT_VALUE_STRING) {
            const XrtStringBacking *string = NULL;
            status = rbc_value_string_borrow(activation, access->source, &string);
            if (status == XRT_MANAGED_OK) initial = &string->managed;
        } else status = rbc_value_array_borrow(stack, activation, access->source, &initial);
        if (status == XRT_MANAGED_OK)
            status = xrt_protected_owner_create(binding.ops, kind, (XrtManagedHeader *)initial, &made);
    } else {
        const XrRbcRegister *input = rbc_value_register(stack, activation, access->source);
        if (!input) return XR_RBC_INVALID;
        status = xrt_protected_i64_create(binding.ops, xr_rbc_signed(input->bits), &made);
    }
    status = rbc_value_store_owner(activation, home->first_owner, status, made);
    return rbc_value_step_done(stack, status, pc, source);
}
/* Borrows the Buffer pointer in source with the byte offset in other. */
static XrtManagedStatus rbc_value_buffer_pointer(XrRbcStack *stack, RbcValueActivation *activation,
    const XrRbcValueAccess *access, const XrtManagedHeader **pointer, int64_t *offset) {
    *offset = access->other ? xr_rbc_signed(rbc_value_register(stack, activation, access->other)->bits) : 0;
    return rbc_value_header(activation, access->source, pointer);
}
RBC_VALUE_STEP(buffer_pointer_make) {
    const XrtManagedHeader *pointer = NULL;
    int64_t offset;
    XrtManagedStatus status = rbc_value_buffer_pointer(stack, activation, access, &pointer, &offset);
    if (status == XRT_MANAGED_OK) {
        const XrLirValueHome *result = rbc_value_home(activation->code, access->result);
        XrtManagedHeader *made = NULL;
        if (access->operation == XR_RBC_VALUE_BUFFER_PTR_READONLY) {
            XrRbcValueClassResolver classes = {.stack = stack};
            XrtBoundClass readonly = {0};
            status = rbc_value_class_binding(&classes, result->type, &readonly);
            if (status == XRT_MANAGED_OK) status = xrt_buffer_pointer_readonly(readonly, pointer, &made);
        } else status = xrt_buffer_pointer_offset(pointer, offset, &made);
        status = rbc_value_store_owner(activation, result->first_owner, status, made);
    }
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(buffer_pointer_load) {
    const XrtManagedHeader *pointer = NULL;
    int64_t offset;
    uint8_t value = 0;
    XrtManagedStatus status = rbc_value_buffer_pointer(stack, activation, access, &pointer, &offset);
    if (status == XRT_MANAGED_OK) status = xrt_buffer_pointer_load(pointer, offset, &value);
    if (status == XRT_MANAGED_OK) rbc_value_register(stack, activation, access->result)->bits = value;
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(buffer_pointer_store) {
    const XrtManagedHeader *pointer = NULL;
    int64_t offset;
    XrtManagedStatus status = rbc_value_buffer_pointer(stack, activation, access, &pointer, &offset);
    if (status == XRT_MANAGED_OK) {
        uint64_t value = rbc_value_register(stack, activation, access->window)->bits;
        status = value <= UINT8_MAX ? xrt_buffer_pointer_store(pointer, offset, (uint8_t)value) : XRT_MANAGED_ARGUMENT;
    }
    return rbc_value_step_done(stack, status, pc, source);
}
RBC_VALUE_STEP(buffer_pointer_copy) {
    const XrtManagedHeader *writer = NULL, *reader = NULL;
    XrtManagedStatus status = rbc_value_header(activation, access->source, &writer);
    if (status == XRT_MANAGED_OK) status = rbc_value_header(activation, access->other, &reader);
    if (status == XRT_MANAGED_OK) status = xrt_buffer_pointer_copy(writer, reader,
        xr_rbc_signed(rbc_value_register(stack, activation, access->window)->bits), false);
    return rbc_value_step_done(stack, status, pc, source);
}

/* A batch, whose arguments start at first. The callback runs other code, so
 * the frame stands at PC before it starts. */
RBC_VALUE_STEP(parallel_batch) {
    stack->frames[stack->depth - 1].pc = pc;
    return rbc_value_step_done(stack, rbc_parallel_batch(module, stack, activation, *access, source), pc, source);
}
RBC_VALUE_STEP(parallel_lanes) {
    const int64_t lanes = xrt_sched_lanes(xrt_execution_tasks(),
        xr_rbc_signed(rbc_value_register(stack, activation, access->source)->bits));
    memcpy(&rbc_value_register(stack, activation, access->result)->bits, &lanes, sizeof(lanes));
    return rbc_value_step_done(stack, XRT_MANAGED_OK, pc, source);
}
#undef RBC_VALUE_STEP

static const RbcValueStep rbc_value_steps[XR_RBC_VALUE_OPERATION_COUNT] = {
#define XR_RBC_VALUE_OP(name, step) [XR_RBC_VALUE_##name] = rbc_value_step_##step,
#include "xrbc_value_ops.def"
#undef XR_RBC_VALUE_OP
};
/* Emission writes only operations of the list, and admission refuses every
 * other value in a program that was loaded. */
static XR_AINLINE XrRbcStatus rbc_value_step_run(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t index, size_t pc, uint32_t source) {
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    XR_DCHECK((unsigned)access->operation < XR_RBC_VALUE_OPERATION_COUNT, "every row names a listed operation");
    return rbc_value_steps[access->operation](module, stack, activation, access, pc, source);
}
/* The first value word of a frame enters its activation. */
static XR_NOINLINE XrRbcStatus rbc_values_step_open(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc, uint32_t source) {
    RbcValueActivation *activation = NULL;
    XrRbcStatus opened = rbc_values_current(module, stack, source, &activation);
    if (opened != XR_RBC_OK) return opened;
    if (index >= activation->code->access_count) return XR_RBC_INVALID;
    return rbc_value_step_run(module, stack, activation, index, pc, source);
}
static XR_NOINLINE XrRbcStatus xr_rbc_values_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc, uint32_t source) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if (XR_UNLIKELY(!activation || activation->depth != stack->depth ||
        index >= activation->code->access_count)) return rbc_values_step_open(module, stack, index, pc, source);
    return rbc_value_step_run(module, stack, activation, index, pc, source);
}
