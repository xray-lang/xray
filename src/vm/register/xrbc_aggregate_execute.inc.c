/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_aggregate_execute.inc.c - Indexed activation storage for physical values
 *
 * KEY CONCEPT:
 *   The existing spill allocation also holds the activation's aggregate area.
 *   A frame stores an index plus one, never an address into its movable bank.
 *   Repeated construction reuses that area and each RET retires it with spills.
 */
static bool xr_rbc_aggregate_reserve(XrRbcStack *stack, XrRbcFrame *frame, const XrRbcFunction *f) {
    if (frame->aggregate_base) return true;
    size_t environment, bytes;
    if (!xr_rbc_activation_size(f, &environment, &bytes)) return false;
    size_t slots = bytes / sizeof(*stack->spills) + (bytes % sizeof(*stack->spills) != 0);
    if (!slots || slots > SIZE_MAX - stack->spill_count || stack->spill_count == SIZE_MAX) return false;
    if ((uint64_t)(stack->spill_count + slots) > (UINT64_MAX >> 2) - 1u) return false;
    void *storage = stack->spills;
    if (!xr_rbc_grow(&storage, &stack->spill_capacity, stack->spill_count + slots, sizeof(*stack->spills)))
        return false;
    stack->spills = storage;
    frame->aggregate_base = stack->spill_count + 1;
    stack->spill_count += slots;
    return true;
}

static XrRbcRegister *xr_rbc_aggregate_scalar(XrRbcStack *stack, const XrRbcFrame *frame,
    XrRbcArrayLocation location) {
    return location.spill ? &stack->spills[frame->spill_base + location.index] :
        &stack->slots[frame->base + location.index];
}

static uint8_t *xr_rbc_aggregate_value(XrRbcStack *stack, const XrRbcFrame *frame,
    XrRbcAggregateValue value) {
    return (uint8_t *)(stack->spills + frame->aggregate_base - 1) + value.offset;
}

#include "xrbc_nullable_execute.inc.c"

static XrRbcStatus xr_rbc_aggregate_state_step(const XrRbcModule *module, XrRbcStack *stack,
    XrRbcFrame *frame, const XrRbcFunction *f, uint32_t index, uint32_t source) {
    XrRbcAggregateAccess access = f->aggregate_accesses[index];
    bool read = access.operation == XR_RBC_AGGREGATE_STATE_READ;
    bool construct = access.operation == XR_RBC_AGGREGATE_STATE_CONSTRUCT;
    bool initialize = access.operation == XR_RBC_AGGREGATE_STATE_INITIALIZE;
    XrRbcArrayLocation operand = f->aggregate_operands[access.first];
    XrtModuleAccess *reference = NULL;
    if (!construct && !initialize) {
        reference = xr_rbc_aggregate_scalar(stack, frame, operand)->state_ref;
        if (!xrt_module_reference_ready(reference->reference)) xrt_fatal_typed(xrt_exec_current(), XR_ERR_MOD_UNINITIALIZED, source);
    }
    if (!xr_rbc_aggregate_reserve(stack, frame, f)) return XR_RBC_OUT_OF_MEMORY;
    XrRbcAggregateValue value = f->aggregate_values[read ? access.destination : access.source];
    XrPodType type = module->aggregate_types[value.type];
    uint8_t *bytes = xr_rbc_aggregate_value(stack, frame, value);
    /* One lane is one eight-byte scalar. A wider element repeats inside the
     * same lane count, so the physical scratch spans the whole extent and the
     * State kernel's alignment check sees an eight-byte-aligned buffer. */
    _Alignas(8) uint8_t lanes[XR_RBC_AGGREGATE_INLINE_SCALARS * sizeof(uint64_t)];
    bool packed = type.kind == XR_POD_FIXED_INT && type.count <= XR_RBC_AGGREGATE_INLINE_SCALARS;
    void *payload = packed ? lanes : bytes;
    if (read) {
        /* Admission and capability flow prove this is a POD-only plan. The
         * receiving State kernel snapshots it without creating owner leaves. */
        { XrtModuleStatus xrl_required = xrt_module_copy(reference->reference,payload);
        if (xrl_required != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), xrl_required, source); }
        if (packed) xr_rbc_aggregate_unpack(type,lanes,bytes);
        return XR_RBC_OK;
    }
    if (packed) xr_rbc_aggregate_pack(type, bytes, lanes);
    XrtManagedStatus status;
    if (construct || initialize) {
        XrtModuleState *state = xr_rbc_aggregate_scalar(stack, frame, operand)->state;
        if (initialize) status = xrt_module_initialize(state, access.slot, payload);
        else {
            XrtModuleRef *created = NULL;
            status = xrt_module_construct(state, access.slot, payload, &created);
            if (status == XRT_MANAGED_OK) {
                reference = &stack->module_accesses[(size_t)access.slot * 2];
                status = xrt_module_reference_access(created, reference);
                if (status == XRT_MANAGED_OK) xr_rbc_aggregate_scalar(stack, frame, access.result)->state_ref = reference;
            }
        }
    } else status = xrt_module_replace(reference->reference, payload);
    { XrtModuleStatus xrl_required = status;
    if (xrl_required != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), xrl_required, source); }
    return XR_RBC_OK;
}

static XR_NOINLINE XrRbcStatus xr_rbc_aggregate_step(const XrRbcModule *module, XrRbcStack *stack,
    XrRbcFrame *frame, const XrRbcFunction *f, uint32_t index, uint32_t source) {
    if (f->aggregate_accesses[index].operation == XR_RBC_RANGE_CHECK ||
        f->aggregate_accesses[index].operation == XR_RBC_INDEX_CHECK) {
        XrRbcAggregateAccess access = f->aggregate_accesses[index];
        int64_t arguments[3];
        for (uint32_t p = 0; p < access.count; ++p) {
            uint64_t bits = xr_rbc_aggregate_scalar(stack, frame, f->aggregate_operands[access.first + p])->bits;
            memcpy(&arguments[p], &bits, sizeof(bits));
        }
        if (access.operation == XR_RBC_INDEX_CHECK)
            xrt_require_range_index(xrt_exec_current(), arguments[0], arguments[1], source);
        else
            xrt_require_range(arguments[0], arguments[1], arguments[2], source);
        return XR_RBC_OK;
    }
    XrRbcAggregateAccess access = f->aggregate_accesses[index];
    if (access.operation >= XR_RBC_AGGREGATE_STATE_READ && access.operation <= XR_RBC_AGGREGATE_STATE_INITIALIZE)
        return xr_rbc_aggregate_state_step(module, stack, frame, f, index, source);
    if (access.operation != XR_RBC_AGGREGATE_NEW && access.operation != XR_RBC_AGGREGATE_GET &&
        access.operation != XR_RBC_AGGREGATE_COPY && access.operation != XR_RBC_AGGREGATE_UPDATE &&
        !xr_rbc_nullable_operation(access.operation)) return XR_RBC_INVALID;
    if (!xr_rbc_aggregate_reserve(stack, frame, f)) return XR_RBC_OUT_OF_MEMORY;
    if (xr_rbc_nullable_operation(access.operation))
        return xr_rbc_nullable_step(module, stack, frame, f, access, source);
    XrRbcAggregateValue value = f->aggregate_values[access.operation == XR_RBC_AGGREGATE_GET ?
        access.source : access.destination];
    XrPodType type = module->aggregate_types[value.type];
    XrRbcAggregateLayout layout;
    XR_CHECK(xr_rbc_aggregate_layout(type, &layout), "prepared aggregate has an exact physical layout");
    uint8_t *bytes = xr_rbc_aggregate_value(stack, frame, value);
    if (access.operation == XR_RBC_AGGREGATE_NEW) {
        uint32_t width = xr_rbc_pod_scalar_size(type.element);
        for (uint32_t n = 0; type.kind == XR_POD_FIXED_INT && n < access.count; ++n) {
            XrRbcArrayLocation operand = f->aggregate_operands[access.first + n];
            if (width < 8 && xr_rbc_aggregate_scalar(stack, frame, operand)->bits >=
                (UINT64_C(1) << (width * 8)))
                xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT,source);
        }
        for (uint32_t n = 0; n < access.count; ++n) {
            uint64_t bits = xr_rbc_aggregate_scalar(stack, frame, f->aggregate_operands[access.first + n])->bits;
            if (layout.scalar_slots)
                memcpy(bytes + (size_t)n * sizeof(bits), &bits, sizeof(bits));
            else xr_rbc_fixed_store(bytes + (size_t)n * width, width, bits);
        }
    } else if (access.operation == XR_RBC_AGGREGATE_GET) {
        uint64_t offset = xr_rbc_aggregate_scalar(stack, frame, f->aggregate_operands[access.first])->bits;
        if (offset >= type.count) xrt_fatal_index(xrt_exec_current(), source, xr_rbc_signed(offset), type.count);
        uint64_t bits = 0;
        if (layout.scalar_slots)
            memcpy(&bits, bytes + (size_t)offset * sizeof(bits), sizeof(bits));
        else bits = xr_rbc_fixed_load(bytes + (size_t)offset * xr_rbc_pod_scalar_size(type.element),
            xr_rbc_pod_scalar_size(type.element));
        xr_rbc_aggregate_scalar(stack, frame, access.result)->bits = bits;
    } else if (access.operation == XR_RBC_AGGREGATE_UPDATE) {
        uint64_t offset = xr_rbc_aggregate_scalar(stack, frame, f->aggregate_operands[access.first])->bits;
        if (offset >= type.count) xrt_fatal_index(xrt_exec_current(), source, xr_rbc_signed(offset), type.count);
        uint64_t bits = xr_rbc_aggregate_scalar(stack, frame, f->aggregate_operands[access.first + 1])->bits;
        uint32_t width = xr_rbc_pod_scalar_size(type.element);
        if (width < 8 && bits >= (UINT64_C(1) << (width * 8)))
            xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT,source);
        uint8_t *original = xr_rbc_aggregate_value(stack, frame, f->aggregate_values[access.source]);
        memmove(bytes, original, layout.size);
        if (layout.scalar_slots)
            memcpy(bytes + (size_t)offset * sizeof(bits), &bits, sizeof(bits));
        else xr_rbc_fixed_store(bytes + (size_t)offset * width, width, bits);
    } else {
        uint8_t *original = xr_rbc_aggregate_value(stack, frame, f->aggregate_values[access.source]);
        memmove(bytes, original, layout.size);
    }
    return XR_RBC_OK;
}
