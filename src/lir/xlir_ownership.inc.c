/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_ownership.inc.c - Cold collection within the existing verifier
 */
struct XrLirOwnershipPlan {
    XrLirOwnershipFunction *functions;
    XrLirOwnershipFact *facts;
    uint32_t function_count, fact_count, fact_capacity;
    XrLirOwnershipTypeFact *types;
    uint32_t type_count;
};

static XrLirStatus lir_verify(const XrLirModule *, XrLirDiagnostic *, XrLirCallableFacts **,
    XrLirBlockConstructionFacts *);
#include "xlir_cleanup_proof_internal.h"

static void *lir_plan_allocate(size_t count, size_t size) {
    return size && count && count <= SIZE_MAX / size ? xr_calloc(count, size) : NULL;
}

static const XrLirOwnershipTypeFact *lir_plan_type(const XrLirOwnershipPlan *plan, XrLirType type) {
    uint32_t first = 0, count = plan->type_count;
    while (count) {
        uint32_t middle = first + count / 2;
        if (plan->types[middle].type < type) {
            count -= middle - first + 1;
            first = middle + 1;
        } else count = middle - first;
    }
    return first < plan->type_count && plan->types[first].type == type ? &plan->types[first] : NULL;
}
static const XrLirTypeData *lir_plan_constructed_type(const XrLirModule *m, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT || !xr_lir_internal_type_valid(m, type, true)) return NULL;
    return &m->types[type - XR_LIR_TYPE_COUNT];
}
static bool lir_plan_constructed_value(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *value = lir_plan_constructed_type(m, type);
    return value && (value->shape.kind == XR_LIR_TYPE_RECORD || value->shape.kind == XR_LIR_TYPE_TUPLE ||
        value->shape.kind == XR_LIR_TYPE_NULLABLE || value->shape.kind == XR_LIR_TYPE_CLASS ||
        value->shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP || value->shape.kind == XR_LIR_TYPE_RECORD_MAP);
}
static uint32_t lir_plan_unmodeled(const XrLirModule *m, const XrLirOwnershipPlan *plan, XrLirType type) {
    switch (type) {
        case XR_LIR_I64_CELL: case XR_LIR_ARRAY_CELL:
        case XR_LIR_MAP_STRING_I64_CELL: case XR_LIR_MAP_JSON_CELL:
        case XR_LIR_SET_I64_CELL: return XR_LIR_OWNERSHIP_UNMODELED_CELL;
        case XR_LIR_STATE_REF: case XR_LIR_ARRAY_REF:
        case XR_LIR_MAP_STRING_I64_REF: case XR_LIR_SET_I64_REF: return XR_LIR_OWNERSHIP_UNMODELED_REFERENCE;
        case XR_LIR_STATE: return XR_LIR_OWNERSHIP_UNMODELED_STATE;
        case XR_LIR_VIEW_FRAME: case XR_LIR_VIEW_CELL: case XR_LIR_SLICE_I64:
            return XR_LIR_OWNERSHIP_UNMODELED_VIEW;
        case XR_LIR_FUNCTION_SCOPE: return XR_LIR_OWNERSHIP_UNMODELED_CALLABLE;
        default:
            if (type < XR_LIR_TYPE_COUNT || lir_plan_type(plan, type)) return 0;
            const XrLirTypeData *value = lir_plan_constructed_type(m, type);
            if (!value) return XR_LIR_OWNERSHIP_UNMODELED_CONSTRUCTED;
            if (value->shape.kind == XR_LIR_TYPE_CALLABLE)
                return XR_LIR_OWNERSHIP_UNMODELED_CALLABLE;
            if (value->shape.kind == XR_LIR_TYPE_CELL || value->shape.kind == XR_LIR_TYPE_LOCAL_MAP_BINDING)
                return XR_LIR_OWNERSHIP_UNMODELED_CELL;
            if (value->shape.kind == XR_LIR_TYPE_CLASS_REF) return XR_LIR_OWNERSHIP_UNMODELED_REFERENCE;
            if (value->shape.kind == XR_LIR_TYPE_SLICE) return 0;
            return XR_LIR_OWNERSHIP_UNMODELED_CONSTRUCTED;
    }
}

static bool lir_plan_function(XrLirOwnershipPlan *plan, const XrLirModule *m, const XrLirFunctionData *f,
    uint32_t function) {
    if (!plan) return true;
    XrLirOwnershipFunction *out = &plan->functions[function - 1];
    out->fact_offset = plan->fact_count;
    out->external = f->kind == XR_LIR_FUNCTION_EXTERNAL;
    if (lir_plan_constructed_value(m, f->result) && !lir_plan_type(plan, f->result)) return false;
    out->unmodeled = lir_plan_unmodeled(m, plan, f->result);
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        XrLirType type = f->parameter_types[p];
        if (lir_plan_constructed_value(m, type) && !lir_plan_type(plan, type)) return false;
        out->unmodeled |= lir_plan_unmodeled(m, plan, type);
    }
    for (uint32_t v = 0; v < f->value_count; ++v) {
        XrLirType type = f->values[v].type;
        if (lir_plan_constructed_value(m, type) && !lir_plan_type(plan, type)) return false;
        out->unmodeled |= lir_plan_unmodeled(m, plan, type);
    }
    return true;
}

static bool lir_plan_add(XrLirOwnershipPlan *plan, XrLirOwnershipFact fact) {
    if (!fact.view_storage) fact.view_parameter = UINT32_MAX;
    if (!plan) return true;
    const XrLirOwnershipTypeFact *type = lir_plan_type(plan, fact.type);
    if (type && !type->has_owned) return true;
    if (plan->fact_count == UINT32_MAX) return false;
    if (plan->fact_count == plan->fact_capacity) {
        uint32_t capacity = plan->fact_capacity > UINT32_MAX / 2 ? UINT32_MAX :
            plan->fact_capacity ? plan->fact_capacity * 2 : 32;
        XrLirOwnershipFact *facts = lir_plan_allocate(capacity, sizeof(*facts));
        if (!facts) return false;
        if (plan->fact_count)
            memcpy(facts, plan->facts, (size_t)plan->fact_count * sizeof(*facts));
        xr_free(plan->facts);
        plan->facts = facts;
        plan->fact_capacity = capacity;
    }
    plan->facts[plan->fact_count++] = fact;
    ++plan->functions[fact.function - 1].fact_count;
    return true;
}

static bool lir_plan_value(XrLirOwnershipPlan *plan, const XrLirFunctionData *f,
    XrLirOwnershipFactKind kind, uint32_t function, uint32_t block,
    uint32_t instruction, uint32_t value, uint32_t argument) {
    if (!plan) return true;
    XrLirOwnershipTransferMode mode = XR_LIR_OWNERSHIP_TRANSFER_NONE;
    if (kind == XR_LIR_OWNERSHIP_PARAMETER_BORROW || kind == XR_LIR_OWNERSHIP_OPERAND_BORROW ||
        kind == XR_LIR_OWNERSHIP_RESULT_BORROW)
        mode = XR_LIR_OWNERSHIP_TRANSFER_BORROW;
    else if (kind == XR_LIR_OWNERSHIP_APPEND_TRANSFER || kind == XR_LIR_OWNERSHIP_RETURN_TRANSFER ||
        kind == XR_LIR_OWNERSHIP_HOLD_TRANSFER || kind == XR_LIR_OWNERSHIP_CALL_TRANSFER ||
        kind == XR_LIR_OWNERSHIP_PAYLOAD_TRANSFER || kind == XR_LIR_OWNERSHIP_ERROR_TRANSFER)
        mode = XR_LIR_OWNERSHIP_TRANSFER_MOVE;
    return lir_plan_add(plan, (XrLirOwnershipFact){.kind=kind, .function=function,
        .block=block, .instruction=instruction, .value=value, .argument=argument,
        .type=f->values[value - 1].type, .array_element=f->values[value - 1].array_element,.transfer_mode=mode});
}

/* Both lifetime checking and event collection consume this transfer identity. */
static XrLirOwnershipFactKind lir_plan_transfer(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    if (v->operand_count && xr_lir_cell_value_type(m,f->values[v->operands[0] - 1].type,NULL)) return 0;
    if (v->op == XR_LIR_RET && v->operand_count && xr_lir_block_owner_type(m,f->result))
        return XR_LIR_OWNERSHIP_RETURN_TRANSFER;
    /* A landed assertion's failure edge carries its error to the landing. */
    if ((v->op == XR_LIR_RETURN_ERROR || (v->op == XR_LIR_PANIC_ERROR && !v->edge_count) ||
            v->op == XR_LIR_UNCAUGHT_ERROR) &&
        v->operand_count && xr_lir_block_owner_type(m, f->values[v->operands[0] - 1].type))
        return XR_LIR_OWNERSHIP_ERROR_TRANSFER;
    if (xr_lir_string_role(m,v) == XR_LIR_STRING_OP_APPEND_OWNED) return XR_LIR_OWNERSHIP_APPEND_TRANSFER;
    /* Hold and unhold move the same owner into and out of its held chain. */
    if (v->op == XR_LIR_ARRAY_HOLD || v->op == XR_LIR_ARRAY_UNHOLD ||
        v->op == XR_LIR_STRING_HOLD || v->op == XR_LIR_STRING_UNHOLD) return XR_LIR_OWNERSHIP_HOLD_TRANSFER;
    if (v->op == XR_LIR_STRING_HELD_DROP || v->op == XR_LIR_ARRAY_HELD_DROP ||
        v->op == XR_LIR_STRING_DROP || v->op == XR_LIR_ARRAY_DROP ||
        v->op == XR_LIR_VALUE_DROP || v->op == XR_LIR_MAP_DROP || v->op == XR_LIR_SET_DROP)
        return XR_LIR_OWNERSHIP_RELEASE;
    return 0;
}
/* A sum owns its payload: SUM_NEW moves every owner operand into it, and
 * SUM_WIDEN moves the whole narrower error into the larger union's payload. */
static bool lir_plan_payload_move(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, uint32_t a) {
    return (v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_WIDEN) &&
        xr_lir_block_owner_type(m, f->values[v->operands[a] - 1].type);
}
/* Reading an owner field borrows it from the sum instead of copying it. The
 * result is usable in its block while the sum stays owned, and never leaves. */
static bool lir_plan_result_borrow(const XrLirModule *m, const XrLirInstructionView *v) {
    return v->op == XR_LIR_SUM_GET && v->result && xr_lir_block_owner_type(m, v->type);
}

XR_FUNC void xr_lir_internal_block_live_owners(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirBlockData *block, uint32_t *owners) {
    for (uint32_t p = 0; p < block->parameter_count; ++p) {
        uint32_t id = block->parameters[p];
        owners[id-1] = xr_lir_block_owner_type(m, f->values[id-1].type);
    }
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        if (lir_plan_transfer(m, f, v)) owners[v->operands[0]-1] = 0;
        for (uint32_t a = 0; a < v->operand_count; ++a)
            if (lir_call_consumes(m, v, a) || lir_plan_payload_move(m, f, v, a))
                owners[v->operands[a]-1] = 0;
        if (v->result && !lir_plan_result_borrow(m,v) && xr_lir_block_owner_type(m,v->type))
            owners[v->result-1] = 1;
    }
}

static bool lir_plan_binding(XrLirOwnershipPlan *plan, const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, uint32_t function, uint32_t block, uint32_t instruction) {
    XrLirOwnershipFact fact = {.function=function,.block=block,.instruction=instruction};
    switch (v->op) {
    case XR_LIR_CELL_NEW:
        if (!lir_cfg_cell(m, v->type) && !xr_lir_class_ref_payload(m, v->type) && v->type != XR_LIR_STRING_CELL) return true;
        fact.kind=XR_LIR_OWNERSHIP_BINDING_NEW; fact.value=v->result; fact.target_value=v->operands[0]; break;
    case XR_LIR_CLASS_CELL_DROP:
    case XR_LIR_ARRAY_CELL_DROP: case XR_LIR_MAP_CELL_DROP: case XR_LIR_STRING_CELL_DROP: case XR_LIR_SET_CELL_DROP:
        fact.kind=XR_LIR_OWNERSHIP_BINDING_RELEASE; fact.value=v->operands[0]; break;
    case XR_LIR_ARRAY_BORROW: case XR_LIR_MAP_BORROW: case XR_LIR_SET_BORROW: case XR_LIR_CLASS_REF_STATE:
        fact.kind=XR_LIR_OWNERSHIP_BINDING_BORROW; fact.value=v->result; fact.target_value=v->operands[0]; break;
    case XR_LIR_CELL_READ:
        if (!lir_cfg_cell(m, f->values[v->operands[0] - 1].type) &&
            f->values[v->operands[0] - 1].type != XR_LIR_STRING_CELL &&
            !xr_lir_class_ref_payload(m, f->values[v->operands[0] - 1].type)) return true;
        fact.kind=XR_LIR_OWNERSHIP_BINDING_READ; fact.value=v->operands[0]; fact.target_value=v->result; break;
    case XR_LIR_ARRAY_REF_READ: case XR_LIR_MAP_REF_READ: case XR_LIR_SET_REF_READ:
        fact.kind=XR_LIR_OWNERSHIP_BINDING_READ; fact.value=v->operands[0]; fact.target_value=v->result; break;
    case XR_LIR_CELL_WRITE:
        if (!lir_cfg_cell(m, f->values[v->operands[0] - 1].type) &&
            f->values[v->operands[0] - 1].type != XR_LIR_STRING_CELL &&
            !xr_lir_class_ref_payload(m, f->values[v->operands[0] - 1].type)) return true;
        fact.kind=XR_LIR_OWNERSHIP_BINDING_WRITE; fact.value=v->operands[0]; fact.target_value=v->operands[1]; break;
    case XR_LIR_ARRAY_REF_WRITE: case XR_LIR_MAP_REF_WRITE: case XR_LIR_SET_REF_WRITE:
        fact.kind=XR_LIR_OWNERSHIP_BINDING_WRITE; fact.value=v->operands[0]; fact.target_value=v->operands[1]; break;
    default: return true;
    }
    fact.type=f->values[fact.value - 1].type;
    fact.array_element=f->values[fact.value - 1].array_element;
    return lir_plan_add(plan,fact);
}
static bool lir_plan_payload_binding(XrLirOwnershipPlan *plan, const XrLirModule *m,
    const XrLirFunctionData *f, const XrLirInstructionView *v, XrLirOwnershipFact fact) {
    XrLirStringOperation role = (XrLirStringOperation)xr_lir_string_role(m,v);
    fact.string_operation = role;
    if (role == XR_LIR_STRING_OP_BORROW_CELL || role == XR_LIR_STRING_OP_BORROW_STATE) {
        fact.kind = XR_LIR_OWNERSHIP_BINDING_BORROW; fact.value = v->result; fact.target_value = v->operands[0];
    } else if (role == XR_LIR_STRING_OP_READ_REF) {
        fact.kind = XR_LIR_OWNERSHIP_BINDING_READ; fact.value = v->operands[0]; fact.target_value = v->result;
    } else if (role == XR_LIR_STRING_OP_WRITE_REF) {
        fact.kind = XR_LIR_OWNERSHIP_BINDING_WRITE; fact.value = v->operands[0]; fact.target_value = v->operands[1];
    } else if (role == XR_LIR_STRING_OP_APPEND_CELL || role == XR_LIR_STRING_OP_APPEND_STATE ||
        role == XR_LIR_STRING_OP_APPEND_REF) {
        fact.kind = XR_LIR_OWNERSHIP_STRING_OPERATION; fact.value = v->operands[0]; fact.target_value = v->operands[1];
        fact.transfer_mode = XR_LIR_OWNERSHIP_TRANSFER_BORROW;
    } else if ((v->op == XR_LIR_STATE_READ || v->op == XR_LIR_STATE_WRITE) &&
        (f->values[v->operands[0] - 1].state_reference.payload == XR_LIR_STRING ||
         f->values[v->operands[0] - 1].state_reference.payload == XR_LIR_MAP_STRING_I64 ||
         f->values[v->operands[0] - 1].state_reference.payload == XR_LIR_SET_I64)) {
        fact.kind = v->op == XR_LIR_STATE_READ ? XR_LIR_OWNERSHIP_BINDING_READ : XR_LIR_OWNERSHIP_BINDING_WRITE;
        fact.value = v->operands[0]; fact.target_value = v->op == XR_LIR_STATE_READ ? v->result : v->operands[1];
    } else return true;
    fact.type = f->values[fact.value - 1].type;
    return lir_plan_add(plan,fact);
}
static bool lir_plan_callable_row(const XrLirCallableFunctionFacts *facts, uint32_t value) {
    return value && value <= facts->value_count && facts->values[value].kind == XR_LIR_SCOPED_VALUE_FUNCTION;
}
static bool lir_plan_callable_owned(const XrLirCallableFunctionFacts *facts, uint32_t value) {
    return lir_plan_callable_row(facts,value) && facts->values[value].transport == XR_LIR_CALLABLE_TRANSPORT_OWNED;
}
static XrLirOwnershipTransferMode lir_plan_callable_mode(XrLirCallableTransport transport,
    XrLirOwnershipTransferMode owned, XrLirOwnershipTransferMode borrowed) {
    if (transport == XR_LIR_CALLABLE_TRANSPORT_OWNED) return owned;
    if (transport == XR_LIR_CALLABLE_TRANSPORT_FRAME || transport == XR_LIR_CALLABLE_TRANSPORT_BORROW) return borrowed;
    return XR_LIR_OWNERSHIP_TRANSFER_NONE;
}
static XrLirStatus lir_plan_callable_events(XrLirOwnershipPlan *plan, const XrLirFunctionData *f,
    uint32_t function, XrLirCallableFunctionFacts facts, const uint32_t *scope_heads, const uint32_t *next) {
    for (uint32_t i = 0; i < f->value_count; ++i) {
        uint32_t value = i + 1;
        if (!lir_plan_callable_row(&facts,value)) continue;
        XrLirCallableValueFact row = facts.values[value];
        XrLirOwnershipTransferMode mode = XR_LIR_OWNERSHIP_TRANSFER_NONE;
        if (row.operation == XR_LIR_FUNCTION_BIND || row.operation == XR_LIR_FUNCTION_WEAKEN)
            mode = lir_plan_callable_mode(row.transport,XR_LIR_OWNERSHIP_TRANSFER_COPY,XR_LIR_OWNERSHIP_TRANSFER_BORROW);
        else if (row.operation == XR_LIR_FUNCTION_SCOPE_LEAVE)
            mode = lir_plan_callable_mode(row.transport,XR_LIR_OWNERSHIP_TRANSFER_MOVE,XR_LIR_OWNERSHIP_TRANSFER_BORROW);
        XrLirOwnershipFact fact = {.kind=XR_LIR_OWNERSHIP_CALLABLE_VALUE,.function=function,
            .block=row.block,.instruction=row.instruction,.value=value,
            .argument=row.parameter ? row.parameter - 1 : row.instruction ? 0 : f->values[value - 1].instruction,
            .target_value=row.alias_source,.type=row.type,.callable_transport=row.transport,.callable_operation=row.operation,
            .callable_function=row.operation == XR_LIR_FUNCTION_REF ? row.known_target : 0,
            .callable_scope=row.owner_scope,.callable_materialize=row.materialize,.transfer_mode=mode};
        if (!lir_plan_add(plan,fact)) return XR_LIR_OUT_OF_MEMORY;
        if (row.parameter && !lir_plan_value(plan,f,XR_LIR_OWNERSHIP_PARAMETER_BORROW,function,0,0,value,row.parameter - 1))
            return XR_LIR_OUT_OF_MEMORY;
        if (row.transport == XR_LIR_CALLABLE_TRANSPORT_OWNED) {
            fact.kind = row.instruction ? XR_LIR_OWNERSHIP_RESULT_OWNER : XR_LIR_OWNERSHIP_BLOCK_OWNER;
            if (!lir_plan_add(plan,fact)) return XR_LIR_OUT_OF_MEMORY;
        }
        if (row.materialize) {
            fact.kind = XR_LIR_OWNERSHIP_CALLABLE_MATERIALIZE;
            if (!lir_plan_add(plan,fact)) return XR_LIR_OUT_OF_MEMORY;
        }
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t n = 0; n < block->instruction_count; ++n) {
            const XrLirInstructionView *v = &block->instructions[n].view;
            for (uint32_t p = 0; p < v->operand_count; ++p) {
                uint32_t value = v->operands[p];
                if (!lir_plan_callable_row(&facts,value)) continue;
                XrLirOwnershipFactKind kind = v->op == XR_LIR_RET ?
                    XR_LIR_OWNERSHIP_RETURN_TRANSFER : XR_LIR_OWNERSHIP_OPERAND_BORROW;
                XrLirCallableTransport transport = facts.values[value].transport;
                XrLirOwnershipTransferMode mode = kind == XR_LIR_OWNERSHIP_RETURN_TRANSFER ?
                    lir_plan_callable_mode(transport,XR_LIR_OWNERSHIP_TRANSFER_MOVE,XR_LIR_OWNERSHIP_TRANSFER_COPY) :
                    XR_LIR_OWNERSHIP_TRANSFER_BORROW;
                if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=kind,.function=function,.block=b + 1,.instruction=n + 1,
                    .value=value,.argument=p,.type=f->values[value - 1].type,.callable_transport=transport,.transfer_mode=mode}))
                    return XR_LIR_OUT_OF_MEMORY;
            }
            if (v->op == XR_LIR_FUNCTION_SCOPE_LEAVE) {
                uint32_t scope = v->operands[0];
                uint32_t keep = v->operand_count == 2 ? v->operands[1] : 0;
                XrLirOwnershipTransferMode mode = !keep ? XR_LIR_OWNERSHIP_TRANSFER_NONE :
                    lir_plan_callable_mode(facts.values[keep].transport,XR_LIR_OWNERSHIP_TRANSFER_MOVE,XR_LIR_OWNERSHIP_TRANSFER_BORROW);
                if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_CALLABLE_SCOPE_EXIT,
                    .function=function,.block=b + 1,.instruction=n + 1,
                    .value=keep,.target_value=v->result,
                    .callable_scope=scope,.callable_operation=v->op,.transfer_mode=mode})) return XR_LIR_OUT_OF_MEMORY;
                for (uint32_t value = scope_heads[scope]; value; value = next[value])
                    if (!lir_plan_value(plan,f,XR_LIR_OWNERSHIP_RELEASE,function,b + 1,n + 1,value,0)) return XR_LIR_OUT_OF_MEMORY;
            }
        }
        const XrLirInstructionView *end = &block->instructions[block->instruction_count - 1].view;
        for (uint32_t e = 0; e < end->edge_count; ++e) {
            const XrLirEdgeView *edge = &end->edges[e];
            for (uint32_t p = 0; p < edge->argument_count; ++p) {
                uint32_t value = edge->arguments[p];
                if (!lir_plan_callable_row(&facts,value)) continue;
                if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER,
                    .function=function,.block=b + 1,.instruction=block->instruction_count,.value=value,.argument=p,
                    .edge=e + 1,.target_block=edge->target,
                    .target_value=f->blocks[edge->target - 1].parameters[p + xr_lir_edge_parameter_offset(end, e)],
                    .type=f->values[value - 1].type,.callable_transport=facts.values[value].transport,
                    .transfer_mode=lir_plan_callable_mode(facts.values[value].transport,
                        XR_LIR_OWNERSHIP_TRANSFER_COPY,XR_LIR_OWNERSHIP_TRANSFER_BORROW)})) return XR_LIR_OUT_OF_MEMORY;
            }
        }
    }
    return XR_LIR_OK;
}
static XrLirStatus lir_plan_callables(XrLirOwnershipPlan *plan, const XrLirFunctionData *f,
    uint32_t function, const XrLirCallableFacts *callables) {
    XrLirCallableFunctionFacts facts = {0};
    if (!callables || xr_lir_callable_facts_function(callables,function,&facts) != XR_LIR_OK || !facts.values) return XR_LIR_OK;
    if (facts.value_count != f->value_count) return XR_LIR_VERIFY_ERROR;
    size_t count = (size_t)f->value_count + 1;
    if (!count || count > SIZE_MAX / (2 * sizeof(uint32_t))) return XR_LIR_OUT_OF_MEMORY;
    uint32_t *heads = xr_calloc(count,2 * sizeof(*heads));
    if (!heads) return XR_LIR_OUT_OF_MEMORY;
    uint32_t *next = heads + count;
    for (uint32_t i = 0; i < f->value_count; ++i) {
        uint32_t value = i + 1;
        if (!lir_plan_callable_owned(&facts,value)) continue;
        uint32_t scope = facts.values[value].owner_scope;
        if (scope > f->value_count) { xr_free(heads); return XR_LIR_VERIFY_ERROR; }
        next[value] = heads[scope]; heads[scope] = value;
    }
    XrLirStatus status = lir_plan_callable_events(plan,f,function,facts,heads,next);
    xr_free(heads);
    return status;
}
/* The verifier establishes ownership once. This one deterministic producer
 * records already checked positions without rebuilding graphs or owner sets. */
#include "xlir_cell_ownership.inc.c"
static XrLirSliceStorage lir_plan_slice_storage(const XrLirFunctionData *f, uint32_t value) {
    const XrLirValueData *row = &f->values[value - 1];
    return row->parameter && !row->block ? XR_LIR_SLICE_STORAGE_BORROWED_FORMAL : XR_LIR_SLICE_STORAGE_LOCAL_KEEPER;
}
static bool lir_plan_slice_boundary(XrLirOwnershipPlan *plan, const XrLirModule *m,
    const XrLirFunctionData *f, const XrLirInstructionView *v, XrLirBlockConstructionFacts blocks,
    XrLirOwnershipFact fact) {
    uint32_t value = 0;
    fact.view_parameter = UINT32_MAX;
    if (v->op == XR_LIR_SLICE_CLEANUP || v->op == XR_LIR_SLICE_FORMAL_CLEANUP) {
        fact.kind = XR_LIR_OWNERSHIP_VIEW_END; value = (uint32_t)v->bits;
        fact.view_operation = v->op == XR_LIR_SLICE_FORMAL_CLEANUP ? XR_LIR_SLICE_OP_FORMAL_CLEANUP : XR_LIR_SLICE_OP_CLEANUP;
        if (v->op==XR_LIR_SLICE_CLEANUP &&
            lir_cleanup_unconstructed(m,f,blocks,fact.block,fact.instruction,value))
            fact.view_cleanup=XR_LIR_SLICE_CLEANUP_UNCONSTRUCTED;
    } else if (v->op == XR_LIR_CALL && xr_lir_internal_slice_type(m, v->type)) {
        XrLirSliceFunctionFact callee;
        if (xr_lir_slice_function_fact(m, v->callee, &callee) != XR_LIR_OK ||
            !callee.available || callee.result_parameter >= v->operand_count) return false;
        fact.kind = XR_LIR_OWNERSHIP_VIEW_VALUE; value = v->result;
        fact.view_operation = XR_LIR_SLICE_OP_CALL; fact.view_parameter = callee.result_parameter;
        fact.target_value = v->operands[callee.result_parameter];
        fact.transfer_mode = XR_LIR_OWNERSHIP_TRANSFER_BORROW;
        fact.hold_transfer_mode = XR_LIR_OWNERSHIP_TRANSFER_COPY;
    } else if (v->op == XR_LIR_RET && v->operand_count &&
        xr_lir_internal_slice_type(m, f->values[v->operands[0] - 1].type)) {
        XrLirSliceFunctionFact own;
        if (xr_lir_slice_function_fact(m, fact.function, &own) != XR_LIR_OK || !own.available) return false;
        fact.kind = XR_LIR_OWNERSHIP_RETURN_TRANSFER; value = v->operands[0];
        fact.view_operation = XR_LIR_SLICE_OP_RETURN; fact.view_parameter = own.result_parameter;
        fact.transfer_mode = XR_LIR_OWNERSHIP_TRANSFER_BORROW;
        fact.hold_transfer_mode = XR_LIR_OWNERSHIP_TRANSFER_COPY;
    } else return true;
    fact.value = value; fact.type = f->values[value - 1].type;
    fact.view_storage = lir_plan_slice_storage(f, value);
    if (fact.view_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL && fact.view_parameter == UINT32_MAX)
        fact.view_parameter = f->values[value - 1].instruction;
    return lir_plan_add(plan, fact);
}
#include "xlir_binding_forwarding.inc.c"
static XrLirStatus lir_plan_collect(const XrLirModule *m, XrLirOwnershipPlan *plan,
    const XrLirCallableFacts *callables, const XrLirBlockConstructionFacts *fresh,
    const uint32_t *functions, uint32_t function_count, XrLirDiagnostic *d) {
    uint32_t selected_count = functions ? function_count : m->function_count;
    for (uint32_t index = 0; index < selected_count; ++index) {
        uint32_t function = functions ? functions[index] : index + 1;
        XR_DCHECK(function && function <= m->function_count, "ownership collection follows verified function IDs");
        const XrLirFunctionData *f = &m->functions[function - 1];
        /* Only the private, already-finished receiver uses its immutable cache.
         * Public collection supplies the maps from its own full verification. */
        XrLirBlockConstructionFacts blocks=fresh ? fresh[function-1] :
            (XrLirBlockConstructionFacts){f->block_multiplicity,f->block_cleanup_rank,f->block_multiplicity_count};
        if (!lir_plan_function(plan,m,f,function)) {
            lir_status_error(d,XR_LIR_INVALID_ARGUMENT,"constructed ownership facts are missing");
            if (d) d->function = function;
            return XR_LIR_INVALID_ARGUMENT;
        }
        if (f->kind == XR_LIR_FUNCTION_EXTERNAL) continue;
        XrLirStatus callable_status = lir_plan_callables(plan,f,function,callables);
        if (callable_status != XR_LIR_OK) return callable_status;
        XrLirStatus cell_status = lir_plan_cells(plan,f,function,callables);
        if (cell_status != XR_LIR_OK) return cell_status;
        for (uint32_t p = 0; p < f->parameter_count; ++p)
            if ((xr_lir_block_owner_type(m,f->parameter_types[p]) || f->parameter_types[p] == XR_LIR_STRING_CELL ||
                f->parameter_types[p] == XR_LIR_STRING_REF) && !lir_plan_value(plan,f,
                XR_LIR_OWNERSHIP_PARAMETER_BORROW,function,0,0,f->parameters[p],p)) return XR_LIR_OUT_OF_MEMORY;
        for (uint32_t p = 0; p < f->parameter_count; ++p)
            if (xr_lir_internal_slice_type(m, f->parameter_types[p]) &&
                !lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_VIEW_VALUE,
                    .function=function,.value=f->parameters[p],.argument=p,.type=f->parameter_types[p],
                    .transfer_mode=XR_LIR_OWNERSHIP_TRANSFER_BORROW,
                    .view_storage=XR_LIR_SLICE_STORAGE_BORROWED_FORMAL,.view_parameter=p})) return XR_LIR_OUT_OF_MEMORY;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t p = 0; p < block->parameter_count; ++p)
                if (xr_lir_block_owner_type(m,f->values[block->parameters[p] - 1].type) && !lir_plan_value(plan,f,
                    XR_LIR_OWNERSHIP_BLOCK_OWNER,function,b + 1,0,block->parameters[p],p)) return XR_LIR_OUT_OF_MEMORY;
            for (uint32_t p = 0; p < block->parameter_count; ++p) {
                uint32_t value = block->parameters[p];
                if (xr_lir_internal_slice_type(m, f->values[value - 1].type) &&
                    !lir_plan_add(plan, (XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_VIEW_VALUE,
                        .function=function,.block=b + 1,.value=value,.argument=p,
                        .type=f->values[value - 1].type,.transfer_mode=XR_LIR_OWNERSHIP_TRANSFER_BORROW,
                        .hold_transfer_mode=XR_LIR_OWNERSHIP_TRANSFER_COPY,
                        .view_storage=XR_LIR_SLICE_STORAGE_LOCAL_KEEPER,.view_parameter=UINT32_MAX})) return XR_LIR_OUT_OF_MEMORY;
            }
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (!lir_plan_slice_boundary(plan,m,f,v,blocks,(XrLirOwnershipFact){.function=function,
                    .block=b + 1,.instruction=i + 1})) return XR_LIR_OUT_OF_MEMORY;
                if (!lir_plan_binding(plan,m,f,v,function,b + 1,i + 1)) return XR_LIR_OUT_OF_MEMORY;
                if (!lir_plan_payload_binding(plan,m,f,v,(XrLirOwnershipFact){.function=function,
                    .block=b + 1,.instruction=i + 1})) return XR_LIR_OUT_OF_MEMORY;
                XrLirOwnershipFactKind transfer = lir_plan_transfer(m,f,v);
                for (uint32_t a = 0; a < v->operand_count; ++a) {
                    uint32_t id = v->operands[a];
                    if (!xr_lir_block_owner_type(m,f->values[id - 1].type) || (a == 0 && transfer)) continue;
                    XrLirOwnershipFactKind use = lir_call_consumes(m, v, a) ? XR_LIR_OWNERSHIP_CALL_TRANSFER :
                        lir_plan_payload_move(m, f, v, a) ? XR_LIR_OWNERSHIP_PAYLOAD_TRANSFER :
                        XR_LIR_OWNERSHIP_OPERAND_BORROW;
                    if (!lir_plan_value(plan,f,use,function,b + 1,i + 1,id,a)) return XR_LIR_OUT_OF_MEMORY;
                }
                if (transfer && !lir_plan_value(plan,f,transfer,function,b + 1,i + 1,v->operands[0],0))
                    return XR_LIR_OUT_OF_MEMORY;
                if (lir_plan_result_borrow(m, v)) {
                    if (plan && !lir_plan_add(plan, (XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_RESULT_BORROW,
                        .function=function,.block=b + 1,.instruction=i + 1,.value=v->result,
                        .target_value=v->operands[0],.type=v->type,.array_element=f->values[v->result - 1].array_element,
                        .transfer_mode=XR_LIR_OWNERSHIP_TRANSFER_BORROW})) return XR_LIR_OUT_OF_MEMORY;
                } else if (v->result && xr_lir_block_owner_type(m,v->type) && !lir_plan_value(plan,f,
                    XR_LIR_OWNERSHIP_RESULT_OWNER,function,b + 1,i + 1,v->result,0)) return XR_LIR_OUT_OF_MEMORY;
                if (v->op == XR_LIR_CLASS_ARRAY_SHIFT_I64 || v->op == XR_LIR_CLASS_ARRAY_PUSH || v->op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES ||
                    v->op == XR_LIR_CLASS_ARRAY_SET || v->op == XR_LIR_CHECKED_CLASS_ARRAY_PUSH ||
                    v->op == XR_LIR_CHECKED_CLASS_ARRAY_SHIFT_I64 || v->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS) {
                    XrLirType payload;
                    const XrLirRecordField *fields;
                    uint32_t count;
                    XR_CHECK(xr_lir_class_payload(m, f->values[v->operands[0] - 1].type, &payload) &&
                        xr_lir_aggregate_fields(m, payload, &fields, &count) == XR_LIR_OK && v->bits < count,
                        "Class Array edit has a verified field");
                    if (!lir_plan_add(plan, (XrLirOwnershipFact){
                            .kind=XR_LIR_OWNERSHIP_CLASS_ARRAY_EDIT,.function=function,.block=b+1,.instruction=i+1,
                            .value=v->operands[0],.type=XR_LIR_ARRAY,
                            .array_element=fields[v->bits].array_element})) return XR_LIR_OUT_OF_MEMORY;
                }
                if (v->op >= XR_LIR_SET_NEW && v->op <= XR_LIR_SET_CLEAR) {
                    uint32_t receiver = v->op == XR_LIR_SET_NEW ? 0 : v->operands[0];
                    if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_SET_OPERATION,
                        .function=function,.block=b + 1,.instruction=i + 1,.value=receiver,
                        .type=receiver ? f->values[receiver - 1].type : XR_LIR_TYPE_INVALID,
                        .set_operation=v->op})) return XR_LIR_OUT_OF_MEMORY;
                }
                if ((v->op == XR_LIR_CHECKED_ARRAY_PUSH || v->op == XR_LIR_CHECKED_CAPTURE_PUSH) &&
                    !lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_ARRAY_OPERATION,
                        .function=function,.block=b + 1,.instruction=i + 1,.value=v->operands[0],
                        .type=XR_LIR_ARRAY_CELL,.array_element=f->values[v->operands[0] - 1].array_element,
                        .array_operation=XR_LIR_ARRAY_OP_PUSH,.array_item=v->operands[1]}))
                    return XR_LIR_OUT_OF_MEMORY;
                if (xr_lir_parallel_map_into(v->op)) {
                    uint32_t output = v->operands[v->operand_count - 1];
                    if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_ARRAY_OPERATION,
                        .function=function,.block=b + 1,.instruction=i + 1,.value=output,
                        .type=XR_LIR_ARRAY_REF,.array_element=f->values[output - 1].array_element,
                        .array_operation=XR_LIR_ARRAY_OP_REPLACE_BATCH}))
                        return XR_LIR_OUT_OF_MEMORY;
                }
                if (v->op == XR_LIR_CALL_INTRINSIC) {
                    XrLirSliceIntrinsic slice;
                    if (xr_lir_slice_intrinsic_view(m, v->intrinsic, &slice) == XR_LIR_OK &&
                        (xr_lir_slice_role_creates(slice.operation) || xr_lir_slice_role_ends(slice.operation))) {
                        bool end = xr_lir_slice_role_ends(slice.operation);
                        uint32_t value = end ? v->operands[0] : v->result;
                        if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=end ? XR_LIR_OWNERSHIP_VIEW_END : XR_LIR_OWNERSHIP_VIEW_VALUE,
                            .function=function,.block=b + 1,.instruction=i + 1,.value=value,
                            .target_value=end ? 0 : v->operands[0],.type=f->values[value - 1].type,
                            .array_element=slice.element,.view_operation=slice.operation,
                            .view_storage=lir_plan_slice_storage(f,value),
                            .view_parameter=f->values[value - 1].parameter && !f->values[value - 1].block ?
                                f->values[value - 1].instruction : UINT32_MAX,
                            .transfer_mode=end ? XR_LIR_OWNERSHIP_TRANSFER_NONE : XR_LIR_OWNERSHIP_TRANSFER_BORROW,
                            .hold_transfer_mode=end ? XR_LIR_OWNERSHIP_TRANSFER_NONE : XR_LIR_OWNERSHIP_TRANSFER_COPY}))
                            return XR_LIR_OUT_OF_MEMORY;
                    }
                    const XrLirArrayIntrinsic *shape = xr_lir_internal_array_intrinsic(m,v->intrinsic);
                    if (shape) {
                        bool constructor = shape->operation == XR_LIR_ARRAY_OP_NEW || shape->operation == XR_LIR_ARRAY_OP_REPEAT ||
                            shape->operation == XR_LIR_ARRAY_OP_COPY_STRING_BYTES ||
                            shape->operation == XR_LIR_ARRAY_OP_WITH_CAPACITY;
                        uint32_t receiver = constructor ? 0 : v->operands[0];
                        if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_ARRAY_OPERATION,
                            .function=function,.block=b + 1,.instruction=i + 1,.value=receiver,
                            .type=receiver ? f->values[receiver - 1].type : XR_LIR_TYPE_INVALID,
                            .array_element=constructor ? shape->result_element : shape->parameter_elements[0],
                            .array_operation=shape->operation,.array_result=v->result,
                            .array_index=shape->operation == XR_LIR_ARRAY_OP_GET || shape->operation == XR_LIR_ARRAY_OP_SET ?
                                v->operands[1] : 0,
                            .array_item=shape->operation == XR_LIR_ARRAY_OP_SET ? v->operands[2] :
                                shape->operation == XR_LIR_ARRAY_OP_PUSH ? v->operands[1] : 0})) return XR_LIR_OUT_OF_MEMORY;
                    }
                    XrLirIntrinsic entry;
                    if (xr_lir_intrinsic_view(m,v->intrinsic,&entry) == XR_LIR_OK && xr_lir_map_intrinsic_valid(m,&entry)) {
                        uint32_t receiver=entry.operation == XR_LIR_MAP_OP_NEW ? 0 : v->operands[0];
                        if (!lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_MAP_OPERATION,
                            .function=function,.block=b + 1,.instruction=i + 1,.value=receiver,
                            .type=receiver ? f->values[receiver - 1].type : XR_LIR_TYPE_INVALID,
                            .map_operation=(XrLirMapOperation)entry.operation})) return XR_LIR_OUT_OF_MEMORY;
                    }
                }
            }
            const XrLirInstructionView *term = lir_terminator(f,b);
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                const XrLirEdgeView *edge = &term->edges[e];
                uint32_t offset = xr_lir_edge_parameter_offset(term, e);
                for (uint32_t a = 0; a < edge->argument_count; ++a) {
                    uint32_t id = edge->arguments[a];
                    if (xr_lir_internal_slice_type(m, f->values[id - 1].type) &&
                        !lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER,
                            .function=function,.block=b + 1,.instruction=block->instruction_count,.value=id,
                            .argument=a,.edge=e + 1,.target_block=edge->target,
                            .target_value=f->blocks[edge->target - 1].parameters[a + offset],.type=f->values[id - 1].type,
                            .view_storage=lir_plan_slice_storage(f,id),
                            .view_parameter=f->values[id - 1].parameter && !f->values[id - 1].block ?
                                f->values[id - 1].instruction : UINT32_MAX,
                            .transfer_mode=XR_LIR_OWNERSHIP_TRANSFER_BORROW,
                            .hold_transfer_mode=XR_LIR_OWNERSHIP_TRANSFER_COPY})) return XR_LIR_OUT_OF_MEMORY;
                    if (xr_lir_block_owner_type(m,f->values[id - 1].type) &&
                        !lir_plan_add(plan,(XrLirOwnershipFact){.kind=XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER,
                            .function=function,.block=b + 1,.instruction=block->instruction_count,.value=id,
                            .argument=a,.edge=e + 1,.target_block=edge->target,
                            .target_value=f->blocks[edge->target - 1].parameters[a + offset],
                            .type=f->values[id - 1].type,.array_element=f->values[id - 1].array_element,
                            .transfer_mode=lir_borrowed_set_formal(f,id) ?
                                XR_LIR_OWNERSHIP_TRANSFER_COPY : XR_LIR_OWNERSHIP_TRANSFER_MOVE}))
                        return XR_LIR_OUT_OF_MEMORY;
                }
            }
        }
        XrLirStatus forwarding_status=lir_plan_binding_forwarding(plan,m,f,function);
        if (forwarding_status!=XR_LIR_OK) return forwarding_status;
    }
    return XR_LIR_OK;
}

XR_FUNC void xr_lir_ownership_plan_destroy(XrLirOwnershipPlan *plan) {
    if (!plan) return;
    xr_free(plan->facts);
    xr_free(plan->types);
    xr_free(plan->functions);
    xr_free(plan);
}

static XrLirStatus lir_plan_receive(const XrLirOwnershipRequest *request,
    const XrLirCallableFacts *callables, const XrLirBlockConstructionFacts *fresh,
    const uint32_t *functions, uint32_t function_count, XrLirOwnershipPlan **output, XrLirDiagnostic *d) {
    if (d) memset(d, 0, sizeof(*d));
    const XrLirModule *m = request ? request->module : NULL;
    if (!request || !output || *output || !xr_lir_module_is_readable(m) ||
        ((request->type_count != 0) != (request->types != NULL)) || request->type_count > m->type_count ||
        m->function_count > m->function_capacity || (m->function_count && !m->functions))
        return lir_status_error(d, XR_LIR_INVALID_ARGUMENT, "invalid ownership plan request");
    for (uint32_t i = 0; i < request->type_count; ++i) {
        XrLirTypeView view;
        if (xr_lir_type_view(m, request->types[i].type, &view) != XR_LIR_OK ||
            (view.kind != XR_LIR_TYPE_RECORD && view.kind != XR_LIR_TYPE_TUPLE && view.kind != XR_LIR_TYPE_NULLABLE &&
                view.kind != XR_LIR_TYPE_CLASS && view.kind != XR_LIR_TYPE_SUM && view.kind != XR_LIR_TYPE_JSON_SCALAR_MAP &&
                view.kind != XR_LIR_TYPE_RECORD_MAP &&
                !xr_lir_cell_value_type(m,request->types[i].type,NULL)) ||
            ((view.kind == XR_LIR_TYPE_CELL || view.kind == XR_LIR_TYPE_CLASS) && !request->types[i].has_owned) ||
            (i && request->types[i - 1].type >= request->types[i].type))
            return lir_status_error(d, XR_LIR_INVALID_ARGUMENT, "invalid constructed ownership facts");
    }
    XrLirOwnershipPlan *plan = lir_plan_allocate(1, sizeof(*plan));
    if (!plan) return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "ownership plan allocation failed");
    plan->function_count = m->function_count;
    plan->type_count = request->type_count;
    if (plan->type_count) {
        plan->types = lir_plan_allocate(plan->type_count, sizeof(*plan->types));
        if (!plan->types) {
            xr_lir_ownership_plan_destroy(plan);
            return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "ownership type facts allocation failed");
        }
        memcpy(plan->types, request->types, (size_t)plan->type_count * sizeof(*plan->types));
    }
    if (plan->function_count) {
        plan->functions = lir_plan_allocate(plan->function_count, sizeof(*plan->functions));
        if (!plan->functions) {
            xr_lir_ownership_plan_destroy(plan);
            return lir_status_error(d, XR_LIR_OUT_OF_MEMORY, "ownership plan allocation failed");
        }
    }
    XrLirStatus status = lir_plan_collect(m, plan, callables, fresh, functions, function_count, d);
    if (status != XR_LIR_OK) {
        xr_lir_ownership_plan_destroy(plan);
        if (d && d->status == XR_LIR_OK) lir_status_error(d,status,"ownership event collection failed");
        return status;
    }
    *output = plan;
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_internal_ownership_collect(const XrLirOwnershipRequest *request,
    const uint32_t *functions, uint32_t function_count, XrLirOwnershipPlan **output, XrLirDiagnostic *d) {
    return lir_plan_receive(request,request && request->module ? request->module->callable_facts : NULL,
        NULL, functions, function_count, output, d);
}
XR_FUNC XrLirStatus xr_lir_ownership_plan_create(const XrLirOwnershipRequest *request,
    XrLirOwnershipPlan **output, XrLirDiagnostic *d) {
    if (d) memset(d,0,sizeof(*d));
    if (!request || !output || *output || !xr_lir_module_is_readable(request->module))
        return lir_status_error(d,XR_LIR_INVALID_ARGUMENT,"invalid ownership plan request");
    XrLirCallableFacts *callables = NULL;
    const XrLirModule *m=request->module;
    bool cleanup=lir_cleanup_module_rank_needed(m);
    XrLirBlockConstructionFacts *fresh=cleanup ? lir_plan_allocate(m->function_count,sizeof(*fresh)) : NULL;
    if (cleanup && !fresh) return lir_status_error(d,XR_LIR_OUT_OF_MEMORY,"cannot own cleanup construction facts");
    XrLirStatus status = lir_verify(m,d,&callables,fresh);
    if (status == XR_LIR_OK) status = lir_plan_receive(request,callables,fresh,NULL,0,output,d);
    for (uint32_t f=0;fresh && f<m->function_count;++f)
        xr_lir_internal_block_multiplicity_free(fresh[f].may_repeat);
    xr_free(fresh);
    xr_lir_callable_facts_destroy(callables);
    return status;
}

XR_FUNC uint32_t xr_lir_ownership_function_count(const XrLirOwnershipPlan *plan) {
    return plan ? plan->function_count : 0;
}
XR_FUNC uint32_t xr_lir_ownership_fact_count(const XrLirOwnershipPlan *plan) {
    return plan ? plan->fact_count : 0;
}
XR_FUNC XrLirStatus xr_lir_ownership_function_at(const XrLirOwnershipPlan *plan,
    uint32_t function, XrLirOwnershipFunction *out) {
    if (out) *out = (XrLirOwnershipFunction){0};
    if (!plan || !out || !function || function > plan->function_count) return XR_LIR_INVALID_ARGUMENT;
    *out = plan->functions[function - 1];
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_ownership_fact_at(const XrLirOwnershipPlan *plan,
    uint32_t ordinal, XrLirOwnershipFact *out) {
    if (out) *out = (XrLirOwnershipFact){0};
    if (!plan || !out || ordinal >= plan->fact_count) return XR_LIR_INVALID_ARGUMENT;
    *out = plan->facts[ordinal];
    return XR_LIR_OK;
}
