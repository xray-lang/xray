/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_root_refine.inc.c - Joint value and root closure on prepared XIR
 *
 * KEY CONCEPT:
 *   Only owned Source value-flow identities select refinement. A fixed callable
 *   stays fixed, and no unclosed graph fact is published as permission.
 */
#include "xxir_source_root_types.inc.c"
/* Whether VALUE comes out of a call through a function value, up to the next
 * copy of a function. The callee decides the type of such a result. */
static bool source_root_from_call(SourceContext *ctx, const XrXirFunction *body, uint32_t value) {
    for (uint32_t step = 0; step < body->instruction_count; ++step) {
        if (value < body->parameter_count || value - body->parameter_count >= body->instruction_count) return false;
        const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
        switch (op->op) {
        case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT: return true;
        case XR_XIR_INVOKE_RESULT: value = body->parameter_count + (uint32_t)op->immediate; break;
        case XR_XIR_COPY:
            if (xr_xir_callable_signature(&ctx->types,op->type)) return false;
            value = op->args[0]; break;
        case XR_XIR_TUPLE_FIELD: case XR_XIR_VALUE_TAKE: case XR_XIR_NULLABLE_UNWRAP: value = op->args[0]; break;
        default: return false;
        }
    }
    return false;
}
/* Fixes what INPUT brings into a fixed value. A capture then keeps its type
 * too, which binds the function that made the closure. What a call returned
 * cannot be fixed here, so its copy weakens it instead. */
static bool source_root_lock_input(SourceContext *ctx, uint32_t f, uint32_t input) {
    const XrXirFunction *body = &ctx->functions[f];
    SourceFunction *source = &ctx->bodies[f];
    if (input < body->parameter_count) {
        if (input < source->root_capture_count) source->root_captures[input] = false;
        return false;
    }
    input -= body->parameter_count;
    if (input >= body->instruction_count || source->root_values[input].kind == 3) return false;
    const XrXirInstruction *op = &body->instructions[input];
    const bool weakens = op->op == XR_XIR_COPY && xr_xir_callable_signature(&ctx->types,op->type) &&
        source_root_from_call(ctx,body,op->args[0]);
    source->root_values[input].kind = weakens ? 1 : 3;
    return !weakens;
}
/* Nested identities cannot weaken. A fixed composite freezes its construction
 * dependencies; independent direct reference sites can still retain precision. */
static bool source_root_lock(SourceContext *ctx, uint32_t f) {
    const XrXirFunction *body = &ctx->functions[f];
    SourceRootValue *flow = ctx->bodies[f].root_values;
    bool changed = true;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirInstruction *op = &body->instructions[i];
        if (flow[i].kind == 1 && !xr_xir_type_is_callable(&ctx->types,op->type) && source_root_type(ctx,op->type))
            flow[i].kind = 3;
        if (op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_ARRAY_PUSH || op->op == XR_XIR_MAP_SET) {
            bool table = xr_xir_op_uses_operand_table(op->op);
            uint32_t count = table ? op->args[1] : 2;
            for (uint32_t a = 0; a < count; ++a) {
                uint32_t input = table ? body->operands[op->args[0] + a] : op->args[a];
                if (input < body->parameter_count + body->instruction_count &&
                    source_root_type(ctx,source_root_operand(ctx,f,input))) source_root_lock_input(ctx,f,input);
            }
        }
    }
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (flow[i].kind != 3) continue;
            const XrXirInstruction *op = &body->instructions[i];
            bool table = xr_xir_op_uses_operand_table(op->op);
            uint32_t count = table ? op->args[1] : source_recipe_roles[op->op].values;
            if (op->op == XR_XIR_RETURN)
                count = body->result != XR_XIR_UNIT && !(ctx->identities[f].promises & XR_XIR_FUNCTION_GENERATOR);
            for (uint32_t a = 0; a < count; ++a) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                if (op->op == XR_XIR_PHI && !(a % 2)) continue;
                changed |= source_root_lock_input(ctx,f,table ? body->operands[op->args[0] + a] : op->args[a]);
            }
        }
    }
    return ctx->diagnostic.status == XR_XIR_OK;
}
/* Captured values belong to this exact closure construction. Ordinary explicit
 * parameters have no such edge and therefore keep their declared upper bound. */
typedef struct SourceRootCaptureEdge { uint32_t function, instruction, next; } SourceRootCaptureEdge;
typedef struct SourceRootSlotEdge { uint32_t function, value, next; } SourceRootSlotEdge;
struct SourceRootFlow {
    uint32_t *capture_heads;
    SourceRootCaptureEdge *captures;
    uint32_t *slot_heads;
    SourceRootSlotEdge *slots;
    SourceName **slot_names;
    bool *slot_fixed; /* Lent somewhere, so it keeps its declared type. */
    bool solved; /* The equations have an answer for the inferred types. */
};
/* The type of a reference says what its target needs. It only ever grows. A
 * closure can call the variable that it is written to, and that variable can
 * have a fixed type. While the closure is known better than the type, writing it
 * is a conversion, and the call through the variable then makes the closure
 * known no better. That turns the conversion back into a copy, which must not
 * take the found type away again. */
static bool source_root_reference(SourceContext *ctx, uint32_t f, uint32_t i,
    const XrXirEffects *effects, bool *changed) {
    if (!ctx->root_flow->solved) return true;
    const XrXirInstruction *op = &ctx->functions[f].instructions[i];
    uint32_t target = (uint32_t)op->immediate;
    XrXirRootEffects copied={0};const XrXirRootEffects *facts=&copied;
    XrXirRootEffects contextual={0};
    XrXirStatus status=xir_effects_construction_root(&ctx->compile,effects,target,&copied);
    if (status!=XR_XIR_OK) return source_fail(ctx,NULL,status,"reference summary is unavailable");
    {
        uint32_t mask=0;
        status=xir_effects_construction_reference(&ctx->compile,effects,f,i,&mask);
        if (status==XR_XIR_OK) {
            contextual=(XrXirRootEffects){!!(mask&XR_XIR_CALLABLE_ROOT_REQUIRED),
                !!(mask&XR_XIR_CALLABLE_ROOT_UNRESOLVED),!!(mask&XR_XIR_CALLABLE_ROOT_PINNED)};facts=&contextual;
        } else return source_fail(ctx,NULL,status,"authentic reference context is unavailable");
    }
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types,op->type);
    if (!facts || !signature) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"inferred reference lost its authentic target");
    XrXirTypeNode refined = *signature;
    refined.flags &= ~XR_XIR_CALLABLE_ROOT_MASK;
    /* A declared transferable environment keeps its worker bound; verification
     * compares the actual target against it after the root equations settle. */
    const uint32_t found = signature->flags;
    refined.flags |= (found & XR_XIR_CALLABLE_SENDABLE) ? XR_XIR_CALLABLE_ROOT_NONE :
        xr_xir_callable_root_flags(facts->requires_root || (found & XR_XIR_CALLABLE_ROOT_REQUIRED) != 0,
            facts->unresolved || (found & XR_XIR_CALLABLE_ROOT_UNRESOLVED) != 0,
            facts->requires_pinned || (found & XR_XIR_CALLABLE_ROOT_PINNED) != 0);
    if (ctx->bodies[target].refines_result && (!ctx->has_generics || !ctx->generics[target].parameter_count))
        refined.result = ctx->functions[target].result;
    XrXirType type;
    return source_intern_type(ctx,refined,&type) && source_root_set(ctx,f,i,type,changed);
}
static bool source_root_tuple(SourceContext *ctx, uint32_t f, uint32_t i, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    XrXirTypedTupleView tuple={0};XrXirStatus status=xr_xir_typed_tuple_view(&ctx->types,op->type,ctx->request,&tuple,NULL);
    if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status,"tuple flow lost its ordered shape");
    XrXirCallableParameter *fields = tuple.count ? source_alloc(ctx,tuple.count,sizeof(*fields)) : NULL;
    if (tuple.count && !fields) return false;
    uint32_t a = 0; bool differs = false;
    for (uint32_t p = 0; p < tuple.count; ++p) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        fields[p] = tuple.fields[p];
        if (fields[p].type != XR_XIR_UNIT) fields[p].type = source_root_operand(ctx,f,body->operands[op->args[0] + a++]);
        if (fields[p].type != tuple.fields[p].type) differs = true;
    }
    if (!differs) return true;
    XrXirType type;
    return source_hir_tuple_type(ctx,fields,tuple.count,&type) && source_root_set(ctx,f,i,type,changed);
}
static bool source_root_instruction(SourceContext *ctx, uint32_t f, uint32_t i,
    const XrXirEffects *effects, bool *changed) {
    const XrXirFunction *body = &ctx->functions[f];
    XrXirInstruction *op = (XrXirInstruction *)body->instructions + i;
    SourceRootValue *flow = &ctx->bodies[f].root_values[i];
    if (op->op == XR_XIR_PLACE_WRITE && xr_xir_op_writes_binding(body, op)) return source_root_cell_write(ctx,f,i,changed);
    if (flow->kind == 3 || flow->kind == 4) return true;
    if (!source_root_type(ctx,flow->declared)) return ctx->diagnostic.status == XR_XIR_OK;
    if (op->op == XR_XIR_FUNCTION_REF || op->op==XR_XIR_CLASS_METHOD_REF) return source_root_reference(ctx,f,i,effects,changed);
    if (flow->kind == 1) {
        if (op->op == XR_XIR_COPY || op->op == XR_XIR_FUNCTION_WEAKEN)
            return source_root_copy_bound(ctx,f,body->parameter_count + i,flow->declared,changed);
        return true;
    }
    XrXirType type = op->type;
    switch (op->op) {
    case XR_XIR_COPY: case XR_XIR_FUNCTION_WEAKEN:
        if (flow->kind == 2 && flow->peer != UINT32_MAX) return true;
        type = source_root_operand(ctx,f,op->args[0]);
        if (flow->kind == 2 && op->op != XR_XIR_COPY) { op->op = XR_XIR_COPY; *changed = true; }
        break;
    case XR_XIR_PHI: case XR_XIR_ARRAY_NEW:
        return source_root_group(ctx,f,i,changed);
    case XR_XIR_LOCAL_NEW: return source_root_cell(ctx,f,i,changed);
    case XR_XIR_PLACE_BORROW:
        if (!xr_xir_op_borrows_binding(body, op)) return true;
        if (!source_cell_type(ctx,source_root_operand(ctx,f,op->args[0]),&type)) return false;
        break;
    case XR_XIR_VALUE_TAKE:
        type = source_root_operand(ctx,f,op->args[0]); break;
    case XR_XIR_PLACE_TAKE:
        type = xr_xir_contents(&ctx->types,source_root_operand(ctx,f,op->args[0])); break;
    case XR_XIR_NULLABLE_SOME: {
        XrXirTypeNode nullable = *xr_xir_type_node(&ctx->types,op->type);
        nullable.element = source_root_operand(ctx,f,op->args[0]);
        if (!source_intern_type(ctx, nullable, &type))
            return false;
        break;
    }
    case XR_XIR_NULLABLE_UNWRAP:
        type = xr_xir_nullable_element(&ctx->types,source_root_operand(ctx,f,op->args[0])); break;
    case XR_XIR_SLOT_PLACE:
        type = ctx->slots[op->immediate].type; break;
    case XR_XIR_PLACE_READ:
        type = source_root_operand(ctx,f,op->args[0]);
        if (xr_xir_op_reads_binding(body, op)) type = xr_xir_contents(&ctx->types, type);
        break;
    case XR_XIR_ARRAY_RESERVE:
        type = source_root_operand(ctx,f,op->args[0]); break;
    case XR_XIR_ARRAY_GET:
        type = xr_xir_array_element(&ctx->types,xr_xir_place_type(&ctx->types,body,op->args[0])); break;
    case XR_XIR_TUPLE_NEW: return source_root_tuple(ctx,f,i,changed);
    case XR_XIR_TUPLE_FIELD: {
        XrXirStatus status=op->immediate<0||op->immediate>UINT32_MAX?XR_XIR_BAD_STRUCTURE:
            xr_xir_typed_tuple_field_type(&ctx->types,source_root_operand(ctx,f,op->args[0]),(uint32_t)op->immediate,ctx->request,&type,NULL);
        if(status!=XR_XIR_OK)return source_fail(ctx,NULL,status==XR_XIR_BAD_TYPE?XR_XIR_BAD_STRUCTURE:status,"tuple flow lost its field");
        break;
    }
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT: {
        const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types,source_root_operand(ctx,f,(uint32_t)op->immediate));
        if (!signature) return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"callable flow lost its result");
        type = signature->result; break;
    }
    case XR_XIR_INVOKE_RESULT: type = body->instructions[op->immediate].type; break;
    default: return true;
    }
    return source_root_set(ctx,f,i,type,changed);
}
static bool source_root_results(SourceContext *ctx, uint32_t f, bool *changed) {
    XrXirFunction *body = &ctx->functions[f];
    if (!ctx->bodies[f].refines_result || body->result == XR_XIR_UNIT) return true;
    XrXirType result = XR_XIR_UNIT;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op != XR_XIR_RETURN) continue;
        XrXirType type = source_root_operand(ctx,f,op->args[0]);
        if (result == XR_XIR_UNIT) result = type;
        else if (!source_root_join_type(ctx,result,type,&result)) return false;
    }
    if (body->result != result) { body->result = result; *changed = true; }
    return true;
}
#include "xxir_source_root_slots.inc.c"
static bool source_root_value_bottom(SourceContext *ctx, uint32_t f, uint32_t i) {
    SourceRootValue *flow = &ctx->bodies[f].root_values[i];
    if (flow->kind == 1 || flow->kind == 3 || !source_root_type(ctx,flow->declared))
        return ctx->diagnostic.status == XR_XIR_OK;
    XrXirInstruction *op = (XrXirInstruction *)ctx->functions[f].instructions + i;
    switch (op->op) {
    case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF: case XR_XIR_COPY: case XR_XIR_FUNCTION_WEAKEN:
    case XR_XIR_PHI: case XR_XIR_LOCAL_NEW:
    case XR_XIR_PLACE_READ: case XR_XIR_PLACE_TAKE: case XR_XIR_VALUE_TAKE: case XR_XIR_NULLABLE_SOME: case XR_XIR_NULLABLE_UNWRAP:
    case XR_XIR_TUPLE_NEW: case XR_XIR_TUPLE_FIELD: case XR_XIR_ARRAY_NEW: case XR_XIR_ARRAY_GET:
    case XR_XIR_SLOT_PLACE: case XR_XIR_ARRAY_RESERVE:
        return source_root_bottom_type(ctx,flow->declared,0,&op->type);
    case XR_XIR_PLACE_BORROW:
        return !xr_xir_op_borrows_binding(&ctx->functions[f], op) || source_root_bottom_type(ctx,flow->declared,0,&op->type);
    default: return true;
    }
}
/* A captured binding is one place in all functions that reach it, and a captured
 * value has one type on both sides. When one of the functions keeps the type of
 * the declaration, because it lends the binding or puts the value in one that is
 * lent, the function that made it and every other closure of it do the same. */
static bool source_root_fix_capture(SourceContext *ctx, const SourceRootFlow *flow,
    uint32_t target, uint32_t parameter, bool *changed) {
    SourceFunction *closure = &ctx->bodies[target];
    for (uint32_t e = flow->capture_heads[target]; e != UINT32_MAX; e = flow->captures[e].next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        SourceRootCaptureEdge edge = flow->captures[e];
        const XrXirFunction *caller = &ctx->functions[edge.function];
        SourceFunction *owner = &ctx->bodies[edge.function];
        const uint32_t binding = xr_xir_borrowed_binding(caller,
            caller->operands[caller->instructions[edge.instruction].args[0] + parameter]);
        const bool fixed = source_root_cell_fixed(ctx,edge.function,binding);
        if (fixed == !closure->root_captures[parameter]) continue;
        *changed = true;
        if (fixed) closure->root_captures[parameter] = false;
        else if (binding < caller->parameter_count) owner->root_captures[binding] = false;
        else {
            owner->root_values[binding - caller->parameter_count].kind = 3;
            if (!source_root_lock(ctx,edge.function)) return false;
        }
    }
    return true;
}
static bool source_root_fix_captures(SourceContext *ctx, const SourceRootFlow *flow) {
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t target = 0; target < ctx->function_count; ++target)
            for (uint32_t p = 0; p < ctx->bodies[target].root_capture_count; ++p) {
                XrXirType held = ctx->functions[target].parameters[p];
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                if (source_root_type(ctx,held) &&
                    !source_root_fix_capture(ctx,flow,target,p,&changed)) return false;
            }
    }
    return true;
}
static bool source_root_prepare(SourceContext *ctx) {
    if (ctx->root_flow) return true;
    SourceRootFlow *flow = source_alloc(ctx,1,sizeof(*flow));
    if (!flow) return false;
    uint32_t count = 0;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (ctx->bodies[f].root_values && !source_root_lock(ctx,f)) return false;
        for (uint32_t i = 0; i < ctx->functions[f].instruction_count; ++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            const XrXirInstruction *op = &ctx->functions[f].instructions[i];
            if (op->op == XR_XIR_FUNCTION_REF && op->args[1]) {
                if (count == UINT32_MAX) return source_fail(ctx,NULL,XR_XIR_BUDGET,"capture flow count exhausted");
                ++count;
            }
        }
    }
    flow->capture_heads = source_alloc(ctx,ctx->function_count,sizeof(*flow->capture_heads));
    flow->captures = count ? source_alloc(ctx,count,sizeof(*flow->captures)) : NULL;
    if (!flow->capture_heads || (count && !flow->captures)) return false;
    for (uint32_t f = 0; f < ctx->function_count; ++f) flow->capture_heads[f] = UINT32_MAX;
    uint32_t at = 0;
    for (uint32_t f = 0; f < ctx->function_count; ++f)
        for (uint32_t i = 0; i < ctx->functions[f].instruction_count; ++i) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            const XrXirInstruction *op = &ctx->functions[f].instructions[i];
            if (op->op != XR_XIR_FUNCTION_REF || !op->args[1]) continue;
            if (op->immediate<0 || (uint64_t)op->immediate>=ctx->function_count)
                return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"capture edge lost its lexical owner");
            uint32_t target = (uint32_t)op->immediate;
            flow->captures[at] = (SourceRootCaptureEdge){f,i,flow->capture_heads[target]};
            flow->capture_heads[target] = at++;
        }
    if (!source_root_fix_captures(ctx,flow) || !source_root_fix_slots(ctx,flow)) return false;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        for (uint32_t i = 0; ctx->bodies[f].root_values && i < ctx->functions[f].instruction_count; ++i)
            if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_root_value_bottom(ctx,f,i)) return false;
        XrXirType *parameters = (XrXirType *)ctx->functions[f].parameters;
        for (uint32_t p = 0; p < ctx->bodies[f].root_capture_count; ++p)
            if (ctx->bodies[f].root_captures[p] && !source_root_bottom_type(ctx,parameters[p],0,&parameters[p])) return false;
    }
    ctx->root_flow = flow; return source_root_slots_prepare(ctx);
}
static bool source_root_captures(SourceContext *ctx, bool *changed) {
    SourceRootFlow *flow = ctx->root_flow;
    for (uint32_t target = 0; target < ctx->function_count; ++target) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!ctx->bodies[target].root_values) continue;
        XrXirType *parameters = (XrXirType *)ctx->functions[target].parameters;
        for (uint32_t p = 0; p < ctx->bodies[target].root_capture_count; ++p) {
            if (!ctx->bodies[target].root_captures[p]) continue;
            XrXirType common = xr_xir_type_is_cell(&ctx->types,parameters[p]) ? parameters[p] : XR_XIR_UNIT;
            for (uint32_t e = flow->capture_heads[target]; e != UINT32_MAX; e = flow->captures[e].next) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                SourceRootCaptureEdge edge = flow->captures[e];
                const XrXirFunction *caller = &ctx->functions[edge.function];
                const XrXirInstruction *reference = &caller->instructions[edge.instruction];
                XrXirType actual = source_root_operand(ctx,edge.function,caller->operands[reference->args[0] + p]);
                if (common == XR_XIR_UNIT) common = actual;
                else if (!source_root_capture_join(ctx,common,actual,0,&common)) return false;
            }
            if (common != XR_XIR_UNIT && parameters[p] != common) { parameters[p] = common; *changed = true; }
        }
    }
    return true;
}
static bool source_root_query_sync(SourceContext *ctx) {
    for (SourceRootQuery *query = ctx->root_queries; query; query = query->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        ctx->function = query->function; ctx->module = ctx->bodies[query->function].module;
        /* A binding that arrives as a reference shows the type of what it holds. */
        XrXirType type = xr_xir_contents(&ctx->types,source_root_operand(ctx,query->function,query->value));
        if (query->expression)
            ((XrXirSourceExpression *)ctx->query.expressions)[query->record].type = source_query_type(ctx,type);
        else
            ((XrXirSourceDeclaration *)ctx->query.declarations)[query->record].type = source_query_type(ctx,type);
    }
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!ctx->bodies[f].refines_result || !ctx->bodies[f].declaration) continue;
        ctx->function = f; ctx->module = ctx->bodies[f].module;
        ((XrXirSourceDeclaration *)ctx->query.declarations)[ctx->bodies[f].declaration - 1].type = source_query_type(ctx,ctx->functions[f].result);
    }
    return true;
}
/* Every inferred type starts at its bottom. The first round decides from those
 * types which copies convert, so the equations never see a function that a
 * conversion hides. A later round can only add to a type or end the loop. */
static XrXirStatus source_root_refine(void *opaque, const XrXirEffects *effects, bool *changed) {
    SourceContext *ctx = opaque;
    uint32_t function = ctx->function, module = ctx->module;
    bool again = true;
    *changed = false;
    ctx->root_refinement = effects;
    if (!source_root_prepare(ctx)) goto failure;
    while (again) {
        again = false;
        for (uint32_t f = 0; f < ctx->function_count; ++f) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) goto failure;
            if (!ctx->bodies[f].root_values) continue;
            ctx->function = f; ctx->module = ctx->bodies[f].module;
            for (uint32_t i = 0; i < ctx->functions[f].instruction_count; ++i)
                if (!((ctx)->diagnostic.status == XR_XIR_OK) || !source_root_instruction(ctx,f,i,effects,&again)) goto failure;
            if (!source_root_results(ctx,f,&again)) goto failure;
        }
        if (!source_root_captures(ctx,&again) || !source_root_cell_identities(ctx,effects,&again) ||
            !source_root_slots(ctx,&again)) goto failure;
        XrXirStatus status = xir_effects_construction_close(&ctx->compile,effects,ctx->request);
        if (status != XR_XIR_OK) {source_fail(ctx,NULL,status,"the functions these values may call could not be determined"); goto failure;}
        if (again) *changed = true;
        if (!ctx->root_flow->solved) again = ctx->root_flow->solved = true;
    }
    if (!source_effect_sync(ctx,effects,changed) || !source_root_query_sync(ctx)) goto failure;
    ctx->root_refinement = NULL;
    ctx->function = function; ctx->module = module;
    return XR_XIR_OK;
failure:
    ctx->root_refinement = NULL;
    ctx->function = function; ctx->module = module;
    return ctx->diagnostic.status == XR_XIR_OK ? XR_XIR_BAD_TYPE : ctx->diagnostic.status;
}
