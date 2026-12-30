/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_root_types.inc.c - Owned callable identities on value flow
 */
static XrXirType source_root_operand(SourceContext *ctx, uint32_t function, uint32_t id) {
    return xr_xir_operand_type(&ctx->functions[function],id);
}
static bool source_root_set(SourceContext *ctx, uint32_t function, uint32_t instruction,
    XrXirType type, bool *changed) {
    XrXirInstruction *op = (XrXirInstruction *)ctx->functions[function].instructions + instruction;
    if (op->type != type) { op->type = type; *changed = true; }
    return source_effect_value_refresh(ctx,function,instruction);
}
/* Refuses the program at what VALUE of FUNCTION was made from. */
static bool source_root_fail(SourceContext *ctx, uint32_t function, uint32_t value,
    XrXirStatus status, const char *message) {
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    SourceFunction *body = &ctx->bodies[function];
    ctx->function = function; ctx->module = body->module;
    source_fail(ctx,body->node,status,message);
    uint32_t parameters = ctx->functions[function].parameter_count;
    if (value >= parameters && value-parameters < ctx->functions[function].instruction_count && body->debug_points) {
        XrXirSourceRange range = body->debug_points[value-parameters].range;
        if (range.line > 0) {
            ctx->diagnostic.module = range.module;
            ctx->diagnostic.line = range.line; ctx->diagnostic.column = range.column;
        }
    }
    return false;
}
/* Whether TYPE names a function inside another type: in a container, or in the
 * result of a function. No conversion reaches that one, only the function that
 * the value itself is. */
static bool source_root_type_nested(SourceContext *ctx, XrXirType type) {
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types,type);
    return source_root_type(ctx,signature ? signature->result : type);
}
/* The type of what LEFT and RIGHT have in common, also inside other types.
 * A value that cannot convert to it is found once nothing changes any more. */
static bool source_root_join_types(SourceContext *ctx, XrXirType left, XrXirType right,
    uint32_t depth, XrXirType *output) {
    if (left == right) { *output = left; return true; }
    if (ctx->diagnostic.status != XR_XIR_OK) return false;
    if (depth >= 128) return source_fail(ctx,NULL,XR_XIR_BUDGET,"inferred function types are nested too deeply");
    const XrXirTypeNode *a = xr_xir_type_node(&ctx->types,left), *b = xr_xir_type_node(&ctx->types,right);
    if (!a || !b || a->kind != b->kind || a->parameter_count != b->parameter_count) return false;
    XrXirTypeNode joined = *a, other = *b;
    switch (joined.kind) {
    case XR_XIR_TYPE_CALLABLE:
        for (uint32_t p = 0; p < joined.parameter_count; ++p)
            if (joined.parameters[p].type != other.parameters[p].type || joined.parameters[p].mode != other.parameters[p].mode ||
                joined.parameters[p].escaping != other.parameters[p].escaping) return false;
        if (joined.element != other.element) {
            XrXirCallableParameter errors[] = {{.type = joined.element}, {.type = other.element}};
            if (!source_intern_type(ctx, (XrXirTypeNode){.kind = XR_XIR_TYPE_UNION,
                .parameters = errors, .parameter_count = 2}, &joined.element)) return false;
        }
        if (!xr_xir_callable_flags_join(joined.flags,other.flags,&joined.flags) ||
            !source_root_join_types(ctx,joined.result,other.result,depth + 1,&joined.result)) return false;
        break;
    case XR_XIR_TYPE_TUPLE: {
        XrXirCallableParameter *fields = joined.parameter_count ? source_alloc(ctx,joined.parameter_count,sizeof(*fields)) : NULL;
        if (joined.parameter_count && !fields) return false;
        for (uint32_t p = 0; p < joined.parameter_count; ++p) {
            fields[p] = joined.parameters[p];
            if (!source_root_join_types(ctx,fields[p].type,other.parameters[p].type,depth + 1,&fields[p].type)) return false;
        }
        joined.parameters = fields;
        break;
    }
    case XR_XIR_TYPE_MAP:
        if (!source_root_join_types(ctx,joined.result,other.result,depth + 1,&joined.result)) return false;
        /* fall through */
    case XR_XIR_TYPE_CELL: case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_SET:
        if (!source_root_join_types(ctx,joined.element,other.element,depth + 1,&joined.element)) return false;
        break;
    default: return false;
    }
    return source_intern_type(ctx,joined,output);
}
static bool source_root_differs(SourceContext *ctx, uint32_t function, uint32_t value) {
    return source_root_fail(ctx,function,value,XR_XIR_BAD_TYPE,"the function values that meet here have different types");
}
/* As above, for what meets at VALUE of FUNCTION. */
static bool source_root_join(SourceContext *ctx, uint32_t function, uint32_t value,
    XrXirType left, XrXirType right, XrXirType *output) {
    return source_root_join_types(ctx,left,right,0,output) || source_root_differs(ctx,function,value);
}
/* Turns the copy INSTRUCTION into OPERATION, whose result has the type BOUND. */
static bool source_root_copy_as(SourceContext *ctx, uint32_t f, uint32_t instruction,
    XrXirOp operation, XrXirType bound, bool *changed) {
    XrXirInstruction *op = (XrXirInstruction *)ctx->functions[f].instructions + instruction;
    if (op->op != operation) { op->op = operation; *changed = true; }
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types,bound);
    if (signature) {
        XirEffectConversion conversion = {operation,
            signature->flags & XR_XIR_CALLABLE_ROOT_FACTS,
            !(signature->flags & XR_XIR_CALLABLE_NO_SUSPEND)};
        XrXirStatus status = xir_effects_construction_conversion(&ctx->compile,ctx->root_refinement,f,instruction,&conversion);
        if (status != XR_XIR_OK) return source_fail(ctx,NULL,status,"callable conversion metadata is unavailable");
    }
    return source_root_set(ctx,f,instruction,bound,changed);
}
/* Gives the private copy VALUE the type BOUND. A copy that no conversion takes
 * there keeps the type of its input for now, see source_root_settle. */
static bool source_root_copy_bound(SourceContext *ctx, uint32_t f, uint32_t value,
    XrXirType bound, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    if (ctx->bodies[f].checked_library || value < body->parameter_count ||
        value - body->parameter_count >= body->instruction_count) return true;
    uint32_t i = value - body->parameter_count;
    uint8_t kind = ctx->bodies[f].root_values[i].kind;
    const XrXirInstruction *op = &body->instructions[i];
    if ((kind != 1 && kind != 2 && kind != 4) || (op->op != XR_XIR_COPY && op->op != XR_XIR_FUNCTION_WEAKEN)) return true;
    XrXirType actual = source_root_operand(ctx,f,op->args[0]);
    XrXirOp operation = XR_XIR_COPY;
    if (actual != bound || (kind == 1 && xr_xir_callable_signature(&ctx->types,bound))) {
        XrXirStatus status = xr_xir_compile_callable_weakening(&ctx->compile,&ctx->types,actual,bound);
        if (status == XR_XIR_OK) operation = XR_XIR_FUNCTION_WEAKEN;
        else if (status == XR_XIR_BAD_TYPE && source_root_type_nested(ctx,bound)) bound = actual;
        else return source_root_fail(ctx,f,value,status,"inferred value cannot satisfy its fixed or joined bound");
    }
    return source_root_copy_as(ctx,f,i,operation,bound,changed);
}
/* A join's private copy exposes its original input to the equation and receives
 * the common bound only after all predecessors have been considered. */
static uint32_t source_root_join_origin(SourceContext *ctx, uint32_t f, uint32_t id) {
    const XrXirFunction *body = &ctx->functions[f];
    if (ctx->bodies[f].checked_library) return id;
    if (id >= body->parameter_count && id - body->parameter_count < body->instruction_count &&
        (ctx->bodies[f].root_values[id - body->parameter_count].kind == 2 ||
        ctx->bodies[f].root_values[id - body->parameter_count].kind == 4)) {
        const XrXirInstruction *op = &body->instructions[id - body->parameter_count];
        if (op->op == XR_XIR_COPY || op->op == XR_XIR_FUNCTION_WEAKEN) return op->args[0];
    }
    return id;
}
static bool source_root_group(SourceContext *ctx, uint32_t f, uint32_t i, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    XrXirInstruction *op = (XrXirInstruction *)body->instructions + i;
    if (!op->args[1]) return true;
    uint32_t first = op->op == XR_XIR_PHI ? 1 : 0, step = op->op == XR_XIR_PHI ? 2 : 1;
    XrXirType common = source_root_operand(ctx,f,source_root_join_origin(ctx,f,body->operands[op->args[0] + first]));
    for (uint32_t a = first + step; a < op->args[1]; a += step)
        if (!source_root_join(ctx,f,body->parameter_count + i,common,source_root_operand(ctx,f,
            source_root_join_origin(ctx,f,body->operands[op->args[0] + a])),&common)) return false;
    for (uint32_t a = first; a < op->args[1]; a += step)
        if (!source_root_copy_bound(ctx,f,body->operands[op->args[0] + a],common,changed)) return false;
    XrXirType result = common;
    if (op->op == XR_XIR_ARRAY_NEW) {
        XrXirTypeNode array = *xr_xir_type_node(&ctx->types,op->type);
        array.element = common;
        if (!source_intern_type(ctx,array,&result)) return false;
    }
    return source_root_set(ctx,f,i,result,changed);
}
/* The type of the binding or Cell VALUE when it holds CONTENTS. */
static bool source_root_holder_type(SourceContext *ctx, uint32_t f, uint32_t value, XrXirType contents, XrXirType *output) {
    const XrXirFunction *body = &ctx->functions[f];
    if (!xr_xir_place_is_binding(xr_xir_place_kind(body, value)))
        return source_cell_type(ctx, contents, output);
    *output = contents; return true;
}
static bool source_root_cell(SourceContext *ctx, uint32_t f, uint32_t i, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    uint32_t id = body->parameter_count + i;
    XrXirType common = source_root_operand(ctx,f,source_root_join_origin(ctx,f,op->args[0]));
    XrXirType current = op->type;
    if (xr_xir_callable_signature(&ctx->types,current) &&
        !source_root_join(ctx,f,id,current,common,&common)) return false;
    for (uint32_t a = 0; a < body->instruction_count; ++a) {
        const XrXirInstruction *write = &body->instructions[a];
        if (write->op == XR_XIR_PLACE_WRITE && write->args[0] == id &&
            !source_root_join(ctx,f,body->parameter_count + a,common,source_root_operand(ctx,f,
                source_root_join_origin(ctx,f,write->args[1])),&common)) return false;
    }
    if (!source_root_copy_bound(ctx,f,op->args[0],common,changed)) return false;
    for (uint32_t a = 0; a < body->instruction_count; ++a) {
        const XrXirInstruction *write = &body->instructions[a];
        if (write->op == XR_XIR_PLACE_WRITE && write->args[0] == id &&
            !source_root_copy_bound(ctx,f,write->args[1],common,changed)) return false;
    }
    XrXirType result;
    return source_root_holder_type(ctx,f,id,common,&result) && source_root_set(ctx,f,i,result,changed);
}

static bool source_root_cell_fixed(SourceContext *ctx, uint32_t function, uint32_t value) {
    const XrXirFunction *body = &ctx->functions[function];
    const SourceFunction *source = &ctx->bodies[function];
    if (source->checked_library || !source->root_values) return true;
    if (value < body->parameter_count)
        return value >= source->root_capture_count || !source->root_captures[value];
    uint8_t kind = source->root_values[value - body->parameter_count].kind;
    return kind == 1 || kind == 3;
}

static bool source_root_cell_set(SourceContext *ctx, uint32_t function, uint32_t value,
    XrXirType type, bool *changed) {
    const XrXirFunction *body = &ctx->functions[function];
    if (source_root_operand(ctx,function,value) == type) return true;
    if (source_root_cell_fixed(ctx,function,value))
        return source_root_fail(ctx,function,value,XR_XIR_BAD_TYPE,"shared Cell type conflicts with its fixed input");
    if (value >= body->parameter_count) return source_root_set(ctx,function,value-body->parameter_count,type,changed);
    ((XrXirType *)body->parameters)[value] = type; *changed = true;
    return true;
}

/* Whether VALUE names a whole binding, also through a name given `ref` to it. */
static bool source_root_is_binding(SourceContext *ctx, uint32_t function, uint32_t value) {
    const XrXirFunction *body = &ctx->functions[function];
    return xr_xir_is_root(&ctx->types,body,xr_xir_lent_place(body,value));
}
static bool source_root_cell_write(SourceContext *ctx, uint32_t function, uint32_t instruction, bool *changed) {
    const XrXirFunction *body = &ctx->functions[function];
    const XrXirInstruction *write = &body->instructions[instruction];
    const uint32_t binding = xr_xir_lent_place(body,write->args[0]);
    XrXirType common = xr_xir_contents(&ctx->types,source_root_operand(ctx,function,binding));
    if (!xr_xir_callable_signature(&ctx->types,common)) return true;
    XrXirType value = source_root_operand(ctx,function,source_root_join_origin(ctx,function,write->args[1]));
    if (!source_root_cell_fixed(ctx,function,binding) &&
        !source_root_join(ctx,function,body->parameter_count + instruction,common,value,&common)) return false;
    XrXirType joined;
    if (!source_root_holder_type(ctx,function,binding,common,&joined) || !source_root_cell_set(ctx,function,binding,joined,changed)) return false;
    return source_root_copy_bound(ctx,function,write->args[1],common,changed);
}

/* An inferred Cell and every captured handle share one invariant payload type.
 * Storage already owns their identity relation; only the advertised callable
 * bound is joined here, independently of reaching contents or permissions. */
static bool source_root_cell_identities(SourceContext *ctx, const XrXirEffects *effects, bool *changed) {
    XirStorageFlowView view = {0};
    XrXirStatus status = xir_storage_flow_view(xir_effects_prepared_storage(effects),&view);
    if (status != XR_XIR_OK) return source_fail(ctx,NULL,status,"shared Cell identities are unavailable");
    for (uint32_t e = 0; e < view.identity_count; ++e) {
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        XirStorageIdentity edge = view.identities[e];
        if (edge.source_function >= ctx->function_count || edge.target_function >= ctx->function_count ||
            edge.source >= view.functions[edge.source_function].physical_values ||
            edge.target >= view.functions[edge.target_function].physical_values)
            return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"shared Cell identity left its physical owner");
        edge.source = xr_xir_lent_place(&ctx->functions[edge.source_function],edge.source);
        edge.target = xr_xir_lent_place(&ctx->functions[edge.target_function],edge.target);
        XrXirType left = source_root_operand(ctx,edge.source_function,edge.source);
        XrXirType right = source_root_operand(ctx,edge.target_function,edge.target);
        if (!xr_xir_is_root(&ctx->types,&ctx->functions[edge.source_function],edge.source) ||
            !xr_xir_is_root(&ctx->types,&ctx->functions[edge.target_function],edge.target)) continue;
        XrXirType a = xr_xir_contents(&ctx->types,left), b = xr_xir_contents(&ctx->types,right);
        if (!xr_xir_callable_signature(&ctx->types,a) || !xr_xir_callable_signature(&ctx->types,b)) continue;
        bool fixed_left = source_root_cell_fixed(ctx,edge.source_function,edge.source);
        bool fixed_right = source_root_cell_fixed(ctx,edge.target_function,edge.target);
        XrXirType common;
        if (fixed_left || fixed_right) {
            common = fixed_left ? a : b;
            /* A captured Cell is another handle to the same binding. Once
             * the binding is frozen its writes must stop growing that type. */
            if (fixed_left != fixed_right) {
                uint32_t owner = fixed_left ? edge.target_function : edge.source_function;
                uint32_t value = fixed_left ? edge.target : edge.source;
                if (value < ctx->bodies[owner].root_capture_count &&
                    xr_xir_contents(&ctx->types,ctx->bodies[owner].root_capture_types[value]) == common &&
                    !source_root_freeze_value(ctx,owner,value,changed)) return false;
            }
            status = xr_xir_compile_callable_weakening(&ctx->compile,&ctx->types,fixed_left ? b : a,common);
            if (status != XR_XIR_OK && (status != XR_XIR_BAD_TYPE || !source_root_type_nested(ctx,common)))
                return source_root_fail(ctx,fixed_left ? edge.source_function : edge.target_function, fixed_left ? edge.source : edge.target,
                status,"shared Cell cannot satisfy its fixed callable bound");
        } else if (!source_root_join(ctx,edge.source_function,edge.source,a,b,&common)) return false;
        XrXirType source, target;
        if (!source_root_holder_type(ctx,edge.source_function,edge.source,common,&source) ||
            !source_root_holder_type(ctx,edge.target_function,edge.target,common,&target) ||
            !source_root_cell_set(ctx,edge.source_function,edge.source,source,changed) ||
            !source_root_cell_set(ctx,edge.target_function,edge.target,target,changed)) return false;
    }
    return true;
}

/* Only an inferred capture receives a private bottom. Explicit callable
 * parameters remain declared upper bounds, including a fixed UNKNOWN. */
static bool source_root_bottom_type(SourceContext *ctx, XrXirType original,
    uint32_t depth, XrXirType *output) {
    const XrXirTypeNode *node = xr_xir_type_node(&ctx->types,original);
    *output = original;
    if (!node) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK) || depth >= 128)
        return source_fail(ctx,NULL,XR_XIR_BUDGET,"inferred capture nesting exhausted");
    XrXirTypeNode bottom = *node;
    if (bottom.kind == XR_XIR_TYPE_CALLABLE) {
        bottom.flags = (bottom.flags & ~XR_XIR_CALLABLE_ROOT_MASK) | XR_XIR_CALLABLE_ROOT_NONE;
        if (!source_root_bottom_type(ctx,bottom.result,depth + 1,&bottom.result)) return false;
    } else if (bottom.kind == XR_XIR_TYPE_MAP) {
        if (!source_root_bottom_type(ctx,bottom.element,depth + 1,&bottom.element) ||
            !source_root_bottom_type(ctx,bottom.result,depth + 1,&bottom.result)) return false;
    } else if (bottom.kind == XR_XIR_TYPE_CELL || bottom.kind == XR_XIR_TYPE_SET ||
               bottom.kind == XR_XIR_TYPE_ARRAY || bottom.kind == XR_XIR_TYPE_NULLABLE) {
        if (!source_root_bottom_type(ctx,bottom.element,depth + 1,&bottom.element)) return false;
    } else if (bottom.kind == XR_XIR_TYPE_TUPLE) {
        XrXirCallableParameter *fields = bottom.parameter_count ? source_alloc(ctx,bottom.parameter_count,sizeof(*fields)) : NULL;
        if (bottom.parameter_count && !fields) return false;
        for (uint32_t p = 0; p < bottom.parameter_count; ++p) {
            fields[p] = bottom.parameters[p];
            if (!source_root_bottom_type(ctx,fields[p].type,depth + 1,&fields[p].type)) return false;
        }
        bottom.parameters = fields;
    } else return true;
    return source_intern_type(ctx,bottom,output);
}
