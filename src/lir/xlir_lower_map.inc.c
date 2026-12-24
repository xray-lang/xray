/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_map.inc.c - Map and Set values and their bindings in the SSA graph
 *
 * KEY CONCEPT:
 *   The managed flow owns snapshots and selected-edge transfers. A change takes
 *   the real binding, by reference, after its arguments were evaluated. A Set
 *   is a table of keys, so it uses the operations of a Map without values.
 */
static bool lower_map_literals(Lower *c) {
    const XrXirDeclarations *declarations=c->source->declarations;
    for(uint32_t n=0;n<declarations->map_literal_count;++n) {
        XrXirMapLiteral source=declarations->map_literals[n];
        XrLirMapLiteralOrigin *items=source.count?lower_alloc(c,source.count,sizeof(*items)):NULL;
        if(source.count && !items)return false;
        for(uint32_t p=0;p<source.count;++p)items[p]=(XrLirMapLiteralOrigin){source.items[p].kind,source.items[p].line,source.items[p].column};
        XrLirMapLiteral literal={source.file.bytes,source.file.length,items,source.count};uint32_t ordinal=0;
        bool good=lower_build(c,xr_lir_map_literal_add(c->module,&literal,&ordinal));xr_free(items);
        if(!good)return false;
        if(ordinal!=n+1)return lower_error(c,XR_LIR_VERIFY_ERROR,"Map provenance ordinal changed"),false;
    }
    return true;
}
static bool lower_map_read(LowerFunction *f, uint32_t block, XrLirValue receiver,
    XrLirType payload, XrLirValue *output) {
    const XrLirModule *module = f->owner->module;
    XrLirType type = lower_value_type(f, receiver);
    if (xr_lir_hash_type(module, type)) { *output = receiver; return true; }
    XrLirCellType cell;
    const bool builtin = type == XR_LIR_MAP_STRING_I64_CELL || (xr_lir_cell_type_view(module, type, &cell) == XR_LIR_OK &&
        cell.payload == XR_LIR_MAP_STRING_I64);
    if (!builtin && !xr_lir_collection_ref(module, type) && type != XR_LIR_STATE_REF)
        return lower_unsupported(f->owner, "Map receiver without a typed binding");
    XrLirInstruction read = {.op=type == XR_LIR_MAP_STRING_I64_REF ? XR_LIR_MAP_REF_READ :
        type == XR_LIR_STATE_REF ? XR_LIR_STATE_READ : XR_LIR_CELL_READ, .type=payload,
        .operands=&receiver, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[block], &read, output));
}
/* Turns the binding that a change names into the reference its operation takes. */
static bool lower_map_binding(LowerFunction *f, uint32_t block, XrLirType table, XrLirValue *binding) {
    Lower *c = f->owner;
    const XrLirType type = lower_value_type(f, *binding);
    XrLirCellType cell;
    if (table != XR_LIR_MAP_STRING_I64) {
        if (xr_lir_value_ref_payload(c->module, type) == table) return true;
        XrLirType reference = XR_LIR_TYPE_INVALID;
        XrLirValue state = *binding;
        if (type != XR_LIR_STATE_REF) return lower_unsupported(c, "a change of a Map or Set needs its binding");
        if (!lower_build(c, xr_lir_value_ref_type(c->module, table, &reference))) return false;
        XrLirInstruction borrow = {.op=XR_LIR_VALUE_REF_STATE, .type=reference, .operands=&state, .operand_count=1,
            .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &borrow, binding));
    }
    if (type == XR_LIR_MAP_STRING_I64_CELL || type == XR_LIR_MAP_STRING_I64_REF) return true;
    if (type == XR_LIR_STATE_REF || (xr_lir_cell_type_view(c->module, type, &cell) == XR_LIR_OK &&
        cell.payload == XR_LIR_MAP_STRING_I64)) return lower_map_borrow(f, block, binding);
    return lower_unsupported(c, "a change of a Map or Set needs its binding");
}
static bool lower_map_instruction(LowerFunction *f, uint32_t block, uint32_t index, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[index];
    uint32_t result = f->source->parameter_count + index;
    *handled = false;
    if(op->op==XR_XIR_MAP_LITERAL) {
        *handled=true;
        XrLirType type = lower_type(c, op->type);
        if (!xr_lir_map_value_type(c->module, type)) return lower_unsupported(c, "Map literal of this type");
        XrLirValue *args=lower_alloc(c,op->args[1],sizeof(*args));
        if(op->args[1] && !args)return false;
        bool good=true;
        for(uint32_t n=0;n<op->args[1] && good;++n)good=lower_value(f,f->source->operands[op->args[0]+n],&args[n]);
        XrLirInstruction literal={.op=XR_LIR_MAP_LITERAL_NEW,.type=type,
            .bits=(uint64_t)op->immediate+1,.operands=args,.operand_count=op->args[1],.source=lower_source(c)};
        if(good)good=lower_build(c,xr_lir_emit_value(c->module,f->blocks[block],&literal,&f->values[result]));
        xr_free(args);return good;
    }
    if ((op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE) &&
        !lower_state_read(f->source, op) && !lower_state_write(f->source, op)) {
        XrXirType type = op->op == XR_XIR_PLACE_WRITE ? xr_xir_operand_type(f->source, op->args[0]) : op->type;
        if (!xr_lir_hash_type(c->module, lower_type(c, type))) return true;
        *handled = true;
        uint32_t cell = f->array_places ? f->array_places[op->args[0]] : UINT32_MAX;
        if (cell != UINT32_MAX) {
            if (op->op == XR_XIR_PLACE_READ) return lower_managed_copy(f, block, f->current[cell], &f->values[result]);
            return lower_state_assign(f, block, cell, op->args[1]);
        }
        XrLirValue args[2] = {{0}};
        if (!lower_value(f, op->args[0], &args[0])) return false;
        if (op->op == XR_XIR_PLACE_READ) return lower_map_read(f, block, args[0], lower_type(c, type), &f->values[result]);
        if (!lower_value(f, op->args[1], &args[1])) return false;
        XrLirType receiver = lower_value_type(f, args[0]);
        XrLirInstruction write = {.op=receiver == XR_LIR_STATE_REF ? XR_LIR_STATE_WRITE :
            receiver == XR_LIR_MAP_STRING_I64_REF ? XR_LIR_MAP_REF_WRITE : XR_LIR_CELL_WRITE,
            .type=XR_LIR_UNIT, .operands=args, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &write));
    }
    XrLirMapOperation operation;
    switch (op->op) {
    case XR_XIR_MAP_NEW: case XR_XIR_SET_NEW: operation = XR_LIR_MAP_OP_NEW; break;
    case XR_XIR_MAP_GET: operation = XR_LIR_MAP_OP_GET; break;
    case XR_XIR_MAP_INDEX: operation = XR_LIR_MAP_OP_INDEX; break;
    case XR_XIR_MAP_SET: case XR_XIR_SET_ADD: operation = XR_LIR_MAP_OP_SET; break;
    case XR_XIR_HASH_LEN: operation = XR_LIR_MAP_OP_LEN; break;
    case XR_XIR_HASH_CONTAINS: operation = XR_LIR_MAP_OP_CONTAINS; break;
    case XR_XIR_HASH_KEYS: operation = XR_LIR_MAP_OP_KEYS; break;
    case XR_XIR_HASH_VALUES: operation = XR_LIR_MAP_OP_VALUES; break;
    case XR_XIR_HASH_KEY_AT: operation = XR_LIR_MAP_OP_KEY_AT; break;
    case XR_XIR_MAP_VALUE_AT: operation = XR_LIR_MAP_OP_VALUE_AT; break;
    case XR_XIR_TO_STRING:
        if (!xr_lir_hash_type(c->module, lower_type(c, xr_xir_operand_type(f->source, op->args[0])))) return true;
        operation = XR_LIR_MAP_OP_DISPLAY;
        break;
    case XR_XIR_HASH_DELETE: operation = XR_LIR_MAP_OP_REMOVE; break;
    case XR_XIR_HASH_CLEAR: operation = XR_LIR_MAP_OP_CLEAR; break;
    default: return true;
    }
    *handled = true;
    const bool construct = operation == XR_LIR_MAP_OP_NEW;
    const bool mutation = operation >= XR_LIR_MAP_OP_SET && operation <= XR_LIR_MAP_OP_CLEAR;
    const bool grouped = op->op == XR_XIR_MAP_NEW || op->op == XR_XIR_SET_NEW || op->op == XR_XIR_MAP_SET;
    const uint32_t count = grouped ? op->args[1] : lower_operand_count(f->owner, f->source, op);
    const uint32_t source = construct ? UINT32_MAX : lower_operand_at(f->source, op, 0);
    const XrLirType table = lower_type(c, construct ? op->type : xr_xir_place_type(c->source->types, f->source, source));
    /* The values of a Set are its elements, which the table keeps as keys. */
    if (operation == XR_LIR_MAP_OP_VALUES && !xr_lir_map_value_type(c->module, table)) operation = XR_LIR_MAP_OP_KEYS;
    if (!xr_lir_hash_type(c->module, table)) return lower_unsupported(c, "an operation on a Map or Set of this type");
    XrLirValue *args = lower_alloc(c, count, sizeof(*args));
    if (count && !args) return false;
    const uint32_t cell = construct ? UINT32_MAX : lower_receiver_state(f, source);
    bool good = true;
    for (uint32_t n = 0; n < count && good; ++n)
        if (!n && cell != UINT32_MAX) args[n] = f->current[cell];
        else good = lower_value(f, grouped ? f->source->operands[op->args[0] + n] : op->args[n], &args[n]);
    const XrLirValue binding = count ? args[0] : (XrLirValue){0};
    if (good && !construct) good = mutation ? lower_map_binding(f, block, table, &args[0]) :
        lower_map_read(f, block, args[0], table, &args[0]);
    uint32_t intrinsic = 0;
    if (good && xr_lir_map_operation(c->module, operation, construct ? table : lower_value_type(f, args[0]),
            count, &intrinsic) != XR_LIR_OK)
        good = lower_unsupported(c, "this operation on a Map or Set of this type");
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=lower_type(c, op->type),
        .intrinsic=intrinsic, .operands=args, .operand_count=count, .source=lower_source(c)};
    if (good) good = lower_build(c, call.type == XR_LIR_UNIT ?
        xr_lir_emit_effect(c->module, f->blocks[block], &call) :
        xr_lir_emit_value(c->module, f->blocks[block], &call, &f->values[result]));
    if (good && !construct && !mutation) good = lower_snapshot_end(f, block, binding, args[0]);
    xr_free(args);
    return good;
}
