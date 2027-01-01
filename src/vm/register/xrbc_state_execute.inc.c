/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_state_execute.inc.c - Bound State caches and exact scalar transport
 *
 * KEY CONCEPT:
 *   Caches borrow the receiving Layout and State for one execution. Registers
 *   transport scalar bits or owner borrows, never independent owned fields.
 */
static XrtManagedStatus xr_rbc_state_caches(const XrtModuleLayout *layout, XrtModuleState *state,
    XrtModuleAccess **out) {
    if (!state || !out || *out) return XRT_MANAGED_ARGUMENT;
    XrtModuleLayoutView view = {0};
    XrtManagedStatus status = xrt_module_layout_view(layout,&view);
    if (status != XRT_MANAGED_OK || !view.slot_count) return status;
    size_t count = view.slot_count;
    if (count > SIZE_MAX / sizeof(XrtModuleAccess)) return XRT_MANAGED_OVERFLOW;
    XrtModuleAccess *accesses = xr_calloc(count,sizeof(*accesses));
    if (!accesses) return XRT_MANAGED_OOM;
    *out = accesses;
    return XRT_MANAGED_OK;
}

/* Binds every slot of a root, so that the work inside its execution can read
 * the same rows on any thread. An immutable member has one access, which the
 * state and the view of it for workers share. */
static XrtManagedStatus rbc_state_accesses_bind(XrRbcStack *stack, XrtModuleState *state) {
    XrtModuleLayoutView view = {0};
    XrtManagedStatus status = xrt_module_layout_view(stack->layout,&view);
    if (status == XRT_MANAGED_OK && !stack->module_accesses)
        status = xr_rbc_state_caches(stack->layout,state,&stack->module_accesses);
    for (uint32_t slot = 0; status == XRT_MANAGED_OK && slot < view.slot_count; ++slot)
        if (!stack->module_accesses[slot].reference)
            status = xrt_module_access(state,slot,&stack->module_accesses[slot]);
    return status;
}

/* Bind a published slot on its first instruction in this execution. A read
 * of a slot that is not ready still passes through the State guard. */
static XR_AINLINE XrtModuleAccess *rbc_published_slot(XrtModuleAccess *accesses,
    XrtModuleState *state, uint32_t slot, uint32_t source) {
    XrtModuleAccess *access = &accesses[slot];
    XR_DCHECK(!access->is_mutable || !xrt_module_state_read_only(state), "a worker only reaches immutable members");
    if (!access->reference) xrt_module_status(xrt_module_access(state, slot, access), source);
    return access;
}

/* Exact-width objects also make these transfers independent of host byte
 * order. A signed narrow load extends its value into the register lane. */
static XR_AINLINE bool rbc_state_scalar_load(XrtValueKind kind, const void *payload, uint64_t *bits) {
#define RBC_STATE_LOAD(k,t,convert) case k: { t value; memcpy(&value,payload,sizeof(value)); *bits = (convert); return true; }
    switch (kind) {
    case XRT_VALUE_UNIT: return true;
    RBC_STATE_LOAD(XRT_VALUE_BOOL,uint8_t,(uint64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_I8,int8_t,(uint64_t)(int64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_I16,int16_t,(uint64_t)(int64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_I32,int32_t,(uint64_t)(int64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_U8,uint8_t,(uint64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_U16,uint16_t,(uint64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_U32,uint32_t,(uint64_t)value)
    RBC_STATE_LOAD(XRT_VALUE_F32,uint32_t,(uint64_t)value)
    case XRT_VALUE_RUNE: {
        uint32_t value;
        memcpy(&value, payload, sizeof(value));
        if (!xr_text_rune_is_scalar(value)) return false;
        *bits = value;
        return true;
    }
    case XRT_VALUE_I64: case XRT_VALUE_U64: case XRT_VALUE_F64:
        memcpy(bits,payload,sizeof(*bits)); return true;
    default: return false;
    }
#undef RBC_STATE_LOAD
}

static XR_AINLINE bool rbc_state_scalar_store(XrtValueKind kind, uint64_t bits, void *payload) {
    int64_t signed_value;
    memcpy(&signed_value,&bits,sizeof(signed_value));
#define RBC_STATE_STORE(k,t,check,convert) case k: { if (!(check)) return false; \
    t value = (convert); memcpy(payload,&value,sizeof(value)); return true; }
    switch (kind) {
    case XRT_VALUE_UNIT: return true;
    RBC_STATE_STORE(XRT_VALUE_BOOL,uint8_t,bits <= 1,(uint8_t)bits)
    RBC_STATE_STORE(XRT_VALUE_I8,int8_t,signed_value >= INT8_MIN && signed_value <= INT8_MAX,(int8_t)signed_value)
    RBC_STATE_STORE(XRT_VALUE_I16,int16_t,signed_value >= INT16_MIN && signed_value <= INT16_MAX,(int16_t)signed_value)
    RBC_STATE_STORE(XRT_VALUE_I32,int32_t,signed_value >= INT32_MIN && signed_value <= INT32_MAX,(int32_t)signed_value)
    RBC_STATE_STORE(XRT_VALUE_U8,uint8_t,bits <= UINT8_MAX,(uint8_t)bits)
    RBC_STATE_STORE(XRT_VALUE_U16,uint16_t,bits <= UINT16_MAX,(uint16_t)bits)
    RBC_STATE_STORE(XRT_VALUE_U32,uint32_t,bits <= UINT32_MAX,(uint32_t)bits)
    RBC_STATE_STORE(XRT_VALUE_F32,uint32_t,bits <= UINT32_MAX,(uint32_t)bits)
    RBC_STATE_STORE(XRT_VALUE_RUNE,uint32_t,xr_text_rune_is_scalar(bits),(uint32_t)bits)
    case XRT_VALUE_I64: case XRT_VALUE_U64: case XRT_VALUE_F64:
        memcpy(payload,&bits,sizeof(bits)); return true;
    default: return false;
    }
#undef RBC_STATE_STORE
}

static XR_AINLINE XrRbcStatus xr_rbc_state_read(const XrtModuleAccess *access,
    XrRbcRegister *registers, uint32_t word) {
    uint32_t destination = (word >> 8) & 255, kind = word >> 24;
    if ((uint32_t)access->kind != kind ||
        !rbc_state_scalar_load(access->kind,access->payload,&registers[destination].bits)) return XR_RBC_INVALID;
    return XR_RBC_OK;
}

/* Metadata references do not observe publication. Fused reads check readiness
 * at their own source point, and use the same scalar receiver as plain reads. */
static XR_AINLINE XrRbcStatus xr_rbc_state_access(const XrRbcFunction *function,
    XrRbcRegister *registers, XrtModuleAccess *accesses, uint32_t word, uint32_t source,
    size_t *pc) {
    uint32_t op = xr_rbc_word_op(word), a = (word >> 8) & 255, b = (word >> 16) & 255, c = word >> 24;
    if (op == XR_RBC_STATE_REFERENCE) {
        XrRbcStateAccess row = function->state_accesses[word >> 16];
        XrtModuleAccess *published = rbc_published_slot(accesses, registers[row.state].state, row.slot, source);
        if (!published) return rbc_failure_pending;
        registers[a].state_ref = published;
        if (*pc < function->code_count) {
            uint32_t next = function->code[*pc];
            if (xr_rbc_word_op(next) == XR_RBC_STATE_READ && ((next >> 16) & 255) == a) {
                uint32_t read_source = function->source_ids ? function->source_ids[*pc] : 0;
                ++*pc;
                if (!xrt_module_reference_ready(published->reference))
                    xrt_fatal_typed(xrt_exec_current(), XR_ERR_MOD_UNINITIALIZED, read_source);
                return xr_rbc_state_read(published,registers,next);
            }
        }
        return XR_RBC_OK;
    }
    XrtModuleAccess *access = registers[op == XR_RBC_STATE_READ ? b : a].state_ref;
    if ((uint32_t)access->kind != c) return XR_RBC_INVALID;
    if (!xrt_module_reference_ready(access->reference)) xrt_fatal_typed(xrt_exec_current(), XR_ERR_MOD_UNINITIALIZED, source);
    if (op == XR_RBC_STATE_READ) return xr_rbc_state_read(access,registers,word);
    if (!access->is_mutable) return XR_RBC_INVALID;
    if (c == XRT_VALUE_STRING) {
        /* The register lends an owner kept alive by its actual SSA home. The
         * transactional State kernel retains before changing the binding. */
        XrtManagedHeader *borrow;
        memcpy(&borrow,&registers[b].bits,sizeof(borrow));
        { XrtModuleStatus xrl_required = xrt_module_replace(access->reference,&borrow);
        if (xrl_required != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), xrl_required, source); }
    } else if (!rbc_state_scalar_store(access->kind,registers[b].bits,access->payload)) return XR_RBC_INVALID;
    return XR_RBC_OK;
}

/* The local payload contains only scalar bytes or an owner borrow. Any real
 * reference acquired by construction belongs to State before failure exits. */
static XR_NOINLINE XrRbcStatus xr_rbc_state_step(const XrRbcFunction *function,
    XrRbcRegister *registers, XrtModuleAccess *accesses, uint32_t word, uint32_t source) {
    uint32_t op = xr_rbc_word_op(word), a = (word >> 8) & 255;
    XrtManagedStatus status;
    if (op == XR_RBC_MODULE_BEGIN || op == XR_RBC_MODULE_READY) {
        status = op == XR_RBC_MODULE_BEGIN ? xrt_module_begin(registers[a].state,word >> 16) :
            xrt_module_ready(registers[a].state,word >> 16);
    } else if (op == XR_RBC_STATE_RELEASE) {
        status = xrt_module_release(registers[a].state,word >> 16);
    } else if (op == XR_RBC_STATE_GIVE) {
        status = xrt_module_give(registers[a].state,word >> 16);
    } else {
        XrRbcStateAccess row = function->state_accesses[word >> 16];
        XrtModuleState *state = registers[a].state;
        XrtModuleAccess *published = rbc_published_slot(accesses, state, row.slot, source);
        if (!published) return rbc_failure_pending;
        union { uint64_t bits; XrtManagedHeader *borrow; } payload = {0};
        const void *value = &payload;
        if (published->kind == XRT_VALUE_UNIT) value = NULL;
        else if (published->kind == XRT_VALUE_STRING)
            memcpy(&payload.borrow,&registers[row.value].bits,sizeof(payload.borrow));
        else if (!rbc_state_scalar_store(published->kind,registers[row.value].bits,&payload)) return XR_RBC_INVALID;
        status = xrt_module_initialize(state,row.slot,value);
    }
    { XrtModuleStatus xrl_required = status;
    if (xrl_required != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), xrl_required, source); }
    return XR_RBC_OK;
}
