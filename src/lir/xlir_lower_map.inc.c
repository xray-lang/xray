/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_map.inc.c - Map values and actual bindings in the existing SSA graph
 *
 * KEY CONCEPT:
 *   The existing managed flow owns snapshots and selected-edge transfers.
 *   Mutations read the real binding after argument evaluation.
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
    XrLirType type = lower_value_type(f, receiver);
    if (xr_lir_map_value_type(f->owner->module, type)) { *output = receiver; return true; }
    XrLirCellType cell;
    bool captured = xr_lir_cell_type_view(f->owner->module, type, &cell) == XR_LIR_OK &&
        cell.payload == XR_LIR_MAP_STRING_I64;
    if (!captured && !xr_lir_map_local_cell(f->owner->module, type) && type != XR_LIR_MAP_STRING_I64_REF && type != XR_LIR_STATE_REF)
        return lower_unsupported(f->owner, "Map receiver without a typed binding");
    XrLirInstruction read = {.op=xr_lir_map_local_cell(f->owner->module, type) || captured ? XR_LIR_CELL_READ :
        type == XR_LIR_MAP_STRING_I64_REF ? XR_LIR_MAP_REF_READ : XR_LIR_STATE_READ,
        .type=payload,
        .operands=&receiver, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[block], &read, output));
}
static bool lower_map_instruction(LowerFunction *f, uint32_t block, uint32_t index, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[index];
    uint32_t result = f->source->parameter_count + index;
    *handled = false;
    if(op->op==XR_XIR_MAP_LITERAL) {
        *handled=true;
        XrLirType type = lower_type(c, op->type);
        if (!xr_lir_map_value_type(f->owner->module, type)) return lower_unsupported(c, "Map literal requires an admitted physical family");
        XrLirValue *args=lower_alloc(c,op->args[1],sizeof(*args));
        if(op->args[1] && !args)return false;
        bool good=true;
        for(uint32_t n=0;n<op->args[1] && good;++n)good=lower_value(f,f->source->operands[op->args[0]+n],&args[n]);
        XrLirInstruction literal={.op=XR_LIR_MAP_LITERAL_NEW,.type=type,
            .bits=(uint64_t)op->immediate+1,.operands=args,.operand_count=op->args[1],.source=lower_source(c)};
        if(good)good=lower_build(c,xr_lir_emit_value(c->module,f->blocks[block],&literal,&f->values[result]));
        xr_free(args);return good;
    }
    if (op->op == XR_XIR_CELL_PLACE || op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE) {
        XrXirType type = op->op == XR_XIR_PLACE_WRITE ? xr_xir_operand_type(f->source, op->args[0]) : op->type;
        if (!xr_lir_map_value_type(c->module, lower_type(c, type))) return true;
        *handled = true;
        if (op->op == XR_XIR_CELL_PLACE) {
            if (f->array_places && f->array_places[result] != UINT32_MAX) return true;
            return lower_value(f, op->args[0], &f->values[result]);
        }
        uint32_t cell = f->array_places ? f->array_places[op->args[0]] : UINT32_MAX;
        if (cell != UINT32_MAX) {
            if (op->op == XR_XIR_PLACE_READ) return lower_managed_copy(f, block, f->current[cell], &f->values[result]);
            XrLirValue input = {0};
            return lower_value(f, op->args[1], &input) && lower_managed_copy(f, block, input, &f->current[cell]);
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
    case XR_XIR_MAP_NEW: operation = XR_LIR_MAP_OP_NEW; break;
    case XR_XIR_MAP_GET: operation = XR_LIR_MAP_OP_GET; break;
    case XR_XIR_MAP_INDEX: operation = XR_LIR_MAP_OP_INDEX; break;
    case XR_XIR_MAP_SET: operation = XR_LIR_MAP_OP_SET; break;
    case XR_XIR_HASH_LEN: operation = XR_LIR_MAP_OP_LEN; break;
    case XR_XIR_HASH_CONTAINS: operation = XR_LIR_MAP_OP_CONTAINS; break;
    case XR_XIR_HASH_KEYS: operation = XR_LIR_MAP_OP_KEYS; break;
    case XR_XIR_HASH_VALUES: operation = XR_LIR_MAP_OP_VALUES; break;
    case XR_XIR_HASH_KEY_AT: operation = XR_LIR_MAP_OP_KEY_AT; break;
    case XR_XIR_MAP_VALUE_AT: operation = XR_LIR_MAP_OP_VALUE_AT; break;
    case XR_XIR_TO_STRING:
        if (!lower_map_type(c, xr_xir_operand_type(f->source, op->args[0]))) return true;
        operation = XR_LIR_MAP_OP_DISPLAY;
        break;
    case XR_XIR_HASH_DELETE: operation = XR_LIR_MAP_OP_REMOVE; break;
    case XR_XIR_HASH_CLEAR: operation = XR_LIR_MAP_OP_CLEAR; break;
    default: return true;
    }
    *handled = true;
    bool construct = operation == XR_LIR_MAP_OP_NEW;
    bool mutation = operation >= XR_LIR_MAP_OP_SET && operation <= XR_LIR_MAP_OP_CLEAR;
    bool grouped = op->op == XR_XIR_MAP_NEW || op->op == XR_XIR_MAP_SET;
    uint32_t count = grouped ? op->args[1] : lower_operand_count(f->source, op);
    uint32_t source = construct ? UINT32_MAX : lower_operand_at(f->source, op, 0);
    XrXirType type = construct ? op->type : xr_xir_operand_type(f->source, source);
    XrLirType family = lower_type(c, type);
    bool json = xr_lir_json_map_element(c->module, family) != XR_LIR_TYPE_INVALID;
    if (!xr_lir_map_value_type(c->module, family) ||
        (xr_lir_map_reads_position(operation) && !json) ||
        (json && (operation == XR_LIR_MAP_OP_DISPLAY || (construct && count))) ||
        (family == XR_LIR_MAP_STRING_STRING && operation != XR_LIR_MAP_OP_GET &&
         operation != XR_LIR_MAP_OP_INDEX && operation != XR_LIR_MAP_OP_LEN &&
         !xr_lir_map_is_snapshot(operation) && operation != XR_LIR_MAP_OP_SET &&
         !(construct && (!count || count == 2))))
        return lower_unsupported(c, "Map operation requires an admitted physical family");
    if (construct && xr_lir_record_map_element(c->module, family) && count)
        return lower_unsupported(c, "ordered record Map constructor requires zero arguments");
    if (construct && !count && (family == XR_LIR_MAP_STRING_STRING ||
        family == XR_LIR_MAP_STRING_BOOL || family == XR_LIR_MAP_STRING_F64 ||
        xr_lir_record_map_element(c->module, family))) {
        /* The empty literal publisher already binds the exact backing. */
        const XrLirMapLiteral empty = {0};
        uint32_t literal = 0;
        if (!lower_build(c, xr_lir_map_literal_add(c->module, &empty, &literal))) return false;
        const XrLirInstruction value = {.op=XR_LIR_MAP_LITERAL_NEW,.type=family,
            .bits=literal,.source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &value, &f->values[result]));
    }
    XrLirValue *args = lower_alloc(c, count, sizeof(*args));
    if (count && !args) return false;
    uint32_t cell = !construct && f->array_places ? f->array_places[source] : UINT32_MAX;
    bool good = true;
    for (uint32_t n = 0; n < count && good; ++n)
        if (!n && cell != UINT32_MAX) args[n] = f->current[cell];
        else good = lower_value(f, grouped ? f->source->operands[op->args[0] + n] : op->args[n], &args[n]);
    if (good && !construct) {
        XrLirType receiver = lower_value_type(f, args[0]);
        XrLirCellType captured;
        bool captured_cell = xr_lir_cell_type_view(c->module, receiver, &captured) == XR_LIR_OK &&
            captured.payload == XR_LIR_MAP_STRING_I64;
        if (!mutation) {
            good = lower_map_read(f, block, args[0], family, &args[0]);
            /* A snapshot read can fail before the lookup. Carry its key
             * and the new snapshot through the read's normal edge. */
            if (good && !xr_lir_map_value_type(c->module, receiver) &&
                lower_task_recovered(f) && lower_fail_point_blocks(f))
                good = lower_fail_edge_forward(f, block, args[0].id, args, count);
        } else if (json) {
            if (receiver != XR_LIR_STATE_REF && receiver != XR_LIR_MAP_JSON_CELL)
                good = lower_unsupported(c, "JSON Map mutation requires an admitted mutable binding");
        } else if (xr_lir_record_map_element(c->module, family)) {
            if (operation != XR_LIR_MAP_OP_SET)
                good = lower_unsupported(c, "record Map mutation other than set");
            else if (xr_lir_local_map_binding_payload(c->module, receiver) != family)
                good = lower_unsupported(c, "record Map set requires its exact local binding");
        } else if (family == XR_LIR_MAP_STRING_STRING ||
            family == XR_LIR_MAP_STRING_BOOL || family == XR_LIR_MAP_STRING_F64) {
            if (operation != XR_LIR_MAP_OP_SET || xr_lir_local_map_binding_payload(c->module, receiver) != family)
                good = lower_unsupported(c, "Map set requires its exact local binding");
        } else if (receiver == XR_LIR_STATE_REF || captured_cell) good = lower_map_borrow(f, block, &args[0]);
        else if (receiver != XR_LIR_MAP_STRING_I64_CELL && receiver != XR_LIR_MAP_STRING_I64_REF)
            good = lower_unsupported(c, "Map mutation requires its actual mutable binding");
    }
    uint32_t intrinsic = 0;
    if (good) good = lower_build(c, xr_lir_map_operation(c->module, operation,
        construct ? family : lower_value_type(f, args[0]), &intrinsic));
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=lower_type(c, op->type),
        .intrinsic=intrinsic, .operands=args, .operand_count=count, .source=lower_source(c)};
    if (good) good = lower_build(c, call.type == XR_LIR_UNIT ?
        xr_lir_emit_effect(c->module, f->blocks[block], &call) :
        xr_lir_emit_value(c->module, f->blocks[block], &call, &f->values[result]));
    xr_free(args);
    return good;
}
