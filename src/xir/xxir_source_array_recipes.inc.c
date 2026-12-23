/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_array_recipes.inc.c - Callback-taking Array members lowered to counting loops
 *
 * KEY CONCEPT:
 *   map, filter, reduce, forEach, find, findIndex, every and some evaluate the receiver once, walk its
 *   logical snapshot with a counter cell, and call the callback through an ordinary indirect call.
 */
static SourceArrayRecipe source_array_recipe(XrNativeOperation operation) {
    switch (operation) {
    case XR_NATIVE_OPERATION_ARRAY_MAP: return SOURCE_ARRAY_MAP;
    case XR_NATIVE_OPERATION_ARRAY_FILTER: return SOURCE_ARRAY_FILTER;
    case XR_NATIVE_OPERATION_ARRAY_REDUCE: return SOURCE_ARRAY_REDUCE;
    case XR_NATIVE_OPERATION_ARRAY_FOR_EACH: return SOURCE_ARRAY_FOR_EACH;
    case XR_NATIVE_OPERATION_ARRAY_FIND: return SOURCE_ARRAY_FIND;
    case XR_NATIVE_OPERATION_ARRAY_FIND_INDEX: return SOURCE_ARRAY_FIND_INDEX;
    case XR_NATIVE_OPERATION_ARRAY_EVERY: return SOURCE_ARRAY_EVERY;
    case XR_NATIVE_OPERATION_ARRAY_SOME: return SOURCE_ARRAY_SOME;
    case XR_NATIVE_OPERATION_ARRAY_CONTAINS: return SOURCE_ARRAY_CONTAINS;
    case XR_NATIVE_OPERATION_ARRAY_INDEX_OF: return SOURCE_ARRAY_INDEX_OF;
    case XR_NATIVE_OPERATION_ARRAY_JOIN: return SOURCE_ARRAY_JOIN;
    case XR_NATIVE_OPERATION_ARRAY_CLEAR: return SOURCE_ARRAY_CLEAR;
    case XR_NATIVE_OPERATION_ARRAY_REVERSE: return SOURCE_ARRAY_REVERSE;
    case XR_NATIVE_OPERATION_ARRAY_UNSHIFT: return SOURCE_ARRAY_UNSHIFT;
    case XR_NATIVE_OPERATION_ARRAY_POP: return SOURCE_ARRAY_POP;
    case XR_NATIVE_OPERATION_ARRAY_SHIFT: return SOURCE_ARRAY_SHIFT;
    case XR_NATIVE_OPERATION_ARRAY_RESIZE: return SOURCE_ARRAY_RESIZE;
    case XR_NATIVE_OPERATION_ARRAY_ENTRIES: return SOURCE_ARRAY_ENTRIES;
    case XR_NATIVE_OPERATION_ARRAY_FILL: return SOURCE_ARRAY_FILL;
    case XR_NATIVE_OPERATION_ARRAY_CONCAT: return SOURCE_ARRAY_CONCAT;
    case XR_NATIVE_OPERATION_ARRAY_SORT: return SOURCE_ARRAY_SORT;
    default: return SOURCE_ARRAY_NONE;
    }
}
/* An optional guarded region: the emitter is in the then block until the guard closes. */
static bool source_guard_open(SourceContext *ctx, SourceValue condition, bool when_false, SourceGuard *guard) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t yes = body->block_count;
    *guard = (SourceGuard) {body->count, 0, false, when_false};
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_BRANCH, XR_XIR_UNIT, {condition.id},
            {when_false ? 0 : yes, when_false ? yes : 0}, 0, {0}}, NULL) && begin_block(ctx);
}
static bool source_guard_close(SourceContext *ctx, SourceGuard *guard) {
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!ctx->returned) {
        guard->jump = body->count; guard->jumped = true;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_JUMP, XR_XIR_UNIT, {0}, {0}, 0, {0}}, NULL)) return false;
    }
    uint32_t join = body->block_count;
    if (!begin_block(ctx)) return false;
    body->recipes[guard->branch].instruction.targets[guard->when_false ? 0 : 1] = join;
    if (guard->jumped) body->recipes[guard->jump].instruction.targets[0] = join;
    return true;
}
/* The complete admitted native contract, rather than an expected result shape,
 * supplies the omitted-clause rule of these canonical callback declarations. */
static bool source_native_callback_error(SourceContext *ctx, SourceNode *node,
    const XrNativeTypeDeclaration *native, const XrNativeMemberDeclaration *member, XrXirType *output) {
    if (!native || !member || !source_native_admit(ctx,native)) return false;
    bool found=false;
    for (uint32_t i=0;i<native->member_count;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (&native->members[i]==member) { found=true;break; }
    }
    if (!found || !member->is_public || !member->is_method || member->is_static ||
        !member->parameter_count || !member->parameters || !member->signature)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"callback requires its admitted native declaration");
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (!xr_native_shape_is(member->parameters[0].type,XR_NATIVE_SHAPE_FUNCTION))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"native callback contract is not admitted");
    *output=XR_XIR_NEVER;return true;
}
typedef struct SourceArrayCallback { SourceValue value; uint32_t arity; } SourceArrayCallback;
#include "xxir_source_collection_callback_arguments.inc.c"
static bool source_array_append_snapshot(SourceContext *ctx,
    SourceValue candidate, SourceValue array, SourceValue zero);

static bool source_equal_admitted(SourceContext *ctx, SourceNode *node, XrXirType type) {
    XrXirDeclarations declarations;
    XrXirModule module = source_module_view(ctx, &declarations);
    XrXirProofContext proof = {&module, {XR_XIR_CONTEXT_FUNCTION, ctx->function, 0}};
    XrXirStatus status = xr_xir_compile_type_markers_prove(&ctx->compile, &proof, type, XR_XIR_CONSTRAINT_EQUAL);
    return status == XR_XIR_OK || source_fail(ctx, node, status, "equality requires its declaration predicate");
}
/* Join uses the same declaration-bound spelling as print for plain enums.
 * The display check excludes payloads, generic instances and interface tags. */
static bool source_array_join_piece(SourceContext *ctx, SourceNode *node, SourceValue element, SourceValue *piece) {
    if (element.type == XR_XIR_STRING) { *piece = element; return true; }
    if (xr_xir_type_is_enum(&ctx->types, element.type))
        return source_enum_text(ctx, node, element, SOURCE_ENUM_DISPLAY, piece);
    if (element.type == XR_XIR_BOOL || element.type == XR_XIR_RUNE || xr_xir_type_is_number(element.type))
        return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_TO_STRING, XR_XIR_STRING, {element.id, 0}, {0}, 0, {0}}, piece);
    return source_fail(ctx, node, XR_XIR_BAD_TYPE, "join requires string, number, bool, rune or plain enum elements");
}
static bool source_array_query_values(SourceContext *, SourceNode *, SourceArrayRecipe, SourceValue, SourceValue, SourceValue *);
/* contains, indexOf and join walk the snapshot; clear rebinds the named root to an empty Array. */
static bool source_array_query_call(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    const SourceValue *evaluated, SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    if (recipe == SOURCE_ARRAY_CLEAR) {
        SourceValue place, empty;uint32_t supplied;
        if (!source_value_place(ctx, access.object, &place)) return false;
        if (!xr_xir_type_is_array(&ctx->types, place.type))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "clear requires an Array place");
        if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=NULL,.minimum=0,.maximum=0,
        .values=NULL,.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
        if (!source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, place.type, {0}, {0}, 0, {0}}, NULL, 0, &empty) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {place.id, empty.id}, {0}, 0, {0}}, NULL))
            return false;
        if(!source_native_call_shape(ctx,shape,place.type,NULL,0))return false;
        *value = (SourceValue) {.id=UINT32_MAX, .type=XR_XIR_UNIT,.place={0}};
        return true;
    }
    SourceValue array;
    if (evaluated) array = *evaluated;
    else if (!expression(ctx, access.object, &array)) return false;
    if (!xr_xir_type_is_array(&ctx->types, array.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array method receiver is not an Array");
    XrXirType element_type = xr_xir_array_element(&ctx->types, array.type);
    SourceValue argument = {0};
    XrXirType parameter=recipe==SOURCE_ARRAY_JOIN ? XR_XIR_STRING : element_type;
    uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=recipe==SOURCE_ARRAY_JOIN ? 0u : 1u,.maximum=1,
        .values=&argument,.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    if (recipe == SOURCE_ARRAY_JOIN) {
        if (supplied) {
            if (argument.type != XR_XIR_STRING) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "join separator must be a string");
        } else if (!source_string_literal(ctx, node, "", 0, &argument)) return false;
    } else {
        if (argument.type != element_type)
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "searched value must have the element type");
        if (!source_equal_admitted(ctx, node, element_type)) return false;
    }
    return source_native_call_shape(ctx,shape,array.type,&argument.type,1) &&
        source_array_query_values(ctx,node,recipe,array,argument,value);
}
/* Bind string.join using its own declaration. Only the evaluated values enter the Array loop. */
static bool source_string_join_call(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    const XrNativeMemberDeclaration *member=NULL;
    XrXirType parameters[2]={0,XR_XIR_STRING};
    if (!source_string_join_signature(ctx,node,&member) ||
        !source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_STRING},parameters)) return false;
    SourceValue arguments[2]={0};
    bool present[2]={false};
    uint32_t supplied=0;
    SourceCallDisplayBinding display={0};
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=1,.maximum=2,
        .values=arguments,.supplied=&supplied,.present=present,.diagnostic="string.join requires parts and an optional separator",
        .native_owner=XR_NATIVE_DECLARATION_STRING,.display=&display})) return false;
    if (!present[0] || arguments[0].type!=parameters[0] || (present[1] && arguments[1].type!=XR_XIR_STRING))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"string.join requires Array<string> and an optional string separator");
    if (!present[1] && !source_string_literal(ctx,node,"",0,&arguments[1])) return false;
    return source_array_query_values(ctx,node,SOURCE_ARRAY_JOIN,arguments[0],arguments[1],value) &&
        source_string_static_reference(ctx,source_call_expr_form(ctx, node).callee,member,parameters,2) &&
        source_native_read_signature(ctx,node,XR_XIR_STRING,member,parameters,2,XR_XIR_STRING,&display);
}
static bool source_array_query_values(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    SourceValue array, SourceValue argument, SourceValue *value) {
    XrXirType element_type = xr_xir_array_element(&ctx->types, array.type);
    XrXirType store_type = recipe == SOURCE_ARRAY_CONTAINS ? XR_XIR_BOOL : recipe == SOURCE_ARRAY_INDEX_OF ? XR_XIR_I64 : XR_XIR_STRING;
    SourceValue seed, store;
    XrXirType store_cell;
    bool seeded = recipe == SOURCE_ARRAY_CONTAINS ?
            source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 0, {0}}, &seed) :
        recipe == SOURCE_ARRAY_INDEX_OF ?
            source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, -1, {0}}, &seed) :
            source_string_literal(ctx, node, "", 0, &seed);
    if (!seeded || !source_cell_type(ctx, store_type, &store_cell) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, store_cell, {seed.id}, {0}, 0, {0}}, &store)) return false;
    SourceValue length, zero;
    if (!source_native_array_declaration(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero)) return false;
    SourceCounter counter;
    SourceValue element;
    if (!source_counter_open(ctx, zero, length, false, &counter) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element_type, {array.id, counter.index.id}, {0}, 0, {0}}, &element))
        return false;
    SourceGuard guard;
    if (recipe == SOURCE_ARRAY_JOIN) {
        SourceValue later, piece;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_LT_INT, XR_XIR_BOOL, {zero.id, counter.index.id}, {0}, 0, {0}}, &later) ||
            !source_guard_open(ctx, later, false, &guard) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_STRING_APPEND, XR_XIR_UNIT, {store.id, argument.id}, {0}, 0, {0}}, NULL) ||
            !source_guard_close(ctx, &guard) ||
            !source_array_join_piece(ctx, node, element, &piece) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_STRING_APPEND, XR_XIR_UNIT, {store.id, piece.id}, {0}, 0, {0}}, NULL)) return false;
    } else {
        SourceValue same, decided;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_EQUAL, XR_XIR_BOOL, {element.id, argument.id}, {0}, 0, {0}}, &same) ||
            !source_guard_open(ctx, same, false, &guard)) return false;
        if (recipe == SOURCE_ARRAY_CONTAINS) {
            if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, 1, {0}}, &decided)) return false;
        } else decided = counter.index;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_WRITE, XR_XIR_UNIT, {store.id, decided.id}, {0}, 0, {0}}, NULL) ||
            !source_counter_break(ctx) || !source_guard_close(ctx, &guard)) return false;
    }
    return source_counter_close(ctx, &counter) &&
        source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, store_type, {store.id, 0}, {0}, 0, {0}}, value);
}
/* REF recipes prepare an owned replacement before publishing the current root once. */
static bool source_array_reorder_call(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    uint32_t arity = recipe == SOURCE_ARRAY_UNSHIFT ? 1u : 0u,supplied;
    SourceValue root, input = {0}, array, empty, store, candidate, length, zero;
    if (!source_value_place(ctx, access.object, &root)) return false;
    if (!xr_xir_type_is_array(&ctx->types, root.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array method receiver is not an Array place");
    XrXirType element_type = xr_xir_array_element(&ctx->types, root.type), cell_type;
    /* The input may rebind the root or suspend; only afterwards read its current value. */
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&element_type,.minimum=arity,.maximum=arity,
        .values=&input,.supplied=&supplied,.diagnostic="Array method requires its declared arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    if (arity && input.type != element_type)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array unshift input must have the element type");
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, root.type, {root.id}, {0}, 0, {0}}, &array) ||
        !source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, root.type, {0}, {0}, 0, {0}}, NULL, 0, &empty) ||
        !source_cell_type(ctx, root.type, &cell_type) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, cell_type, {empty.id}, {0}, 0, {0}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, root.type, {store.id}, {0}, 0, {0}}, &candidate))
        return false;
    if (arity && !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT,
        {candidate.id, input.id}, {0}, 0, {0}}, NULL)) return false;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero)) return false;
    if(!source_native_call_shape(ctx,shape,root.type,arity?&input.type:NULL,(uint32_t)arity))return false;
    SourceValue last = {0};
    if (recipe == SOURCE_ARRAY_REVERSE) {
        SourceValue one;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 1, {0}}, &one) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_SUB_INT, XR_XIR_I64, {length.id, one.id}, {0}, 0, {0}}, &last))
            return false;
    }
    SourceCounter counter;
    if (!source_counter_open(ctx, zero, length, false, &counter)) return false;
    SourceValue index = counter.index, element;
    if (recipe == SOURCE_ARRAY_REVERSE &&
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_SUB_INT, XR_XIR_I64, {last.id, counter.index.id}, {0}, 0, {0}}, &index))
        return false;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element_type, {array.id, index.id}, {0}, 0, {0}}, &element) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT, {candidate.id, element.id}, {0}, 0, {0}}, NULL) ||
        !source_counter_close(ctx, &counter)) return false;
    SourceValue result;
    /* The expression result is independently owned before the sole fallible root write. */
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, root.type, {store.id}, {0}, 0, {0}}, &result) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {root.id, result.id}, {0}, 0, {0}}, NULL))
        return false;
    *value = recipe == SOURCE_ARRAY_REVERSE ? result : (SourceValue) {.id=UINT32_MAX, .type=XR_XIR_UNIT,.place={0}};
    return true;
}

/* Every result and replacement read precedes the only conditional publication. */
static bool source_array_remove_call(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    SourceValue root, array, length, zero, one, nonempty, empty, candidate_store, candidate;
    SourceValue none, result_store;
    XrXirType element_type, result_type, array_cell, result_cell;
    if (!source_value_place(ctx, access.object, &root)) return false;
    if (!xr_xir_type_is_array(&ctx->types, root.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array removal receiver is not an Array place");
    uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=NULL,.minimum=0,.maximum=0,
        .values=NULL,.supplied=&supplied,.diagnostic="Array removal requires no explicit arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    if(!source_native_call_shape(ctx,shape,root.type,NULL,0))return false;
    element_type = xr_xir_array_element(&ctx->types, root.type);
    if (!source_nullable_type(ctx, element_type, &result_type)) return false;
    const SourceFunction *body = &ctx->bodies[ctx->function];
    uint32_t parameters = ctx->functions[ctx->function].parameter_count;
    /* Preserve the transaction through specialization of a Class method.
     * The concrete LIR receiver still proves its exact element and landing. */
    uint32_t type_id = (uint32_t)element_type;
    bool checked_element = element_type == XR_XIR_I64 ||
        (type_id >= XR_XIR_TYPE_PARAMETER_BASE && type_id < XR_XIR_TYPE_PARAMETER_LIMIT);
    if (recipe == SOURCE_ARRAY_SHIFT && checked_element && body->frontier &&
        root.id >= parameters && root.id - parameters < body->count) {
        const XrXirInstruction *field = &body->recipes[root.id - parameters].instruction;
        if (field->op == XR_XIR_FIELD_PLACE && field->args[0] >= parameters &&
            field->args[0] - parameters < body->count && body->recipes[field->args[0] - parameters].instruction.op == XR_XIR_OBJECT_PLACE)
            return source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CLASS_ARRAY_SHIFT,
                result_type, {root.id}, {0}, 0, {0}}, value);
    }
    if (!source_cell_type(ctx, root.type, &array_cell) || !source_cell_type(ctx, result_type, &result_cell) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, root.type, {root.id}, {0}, 0, {0}}, &array) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 1, {0}}, &one) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_GT_INT, XR_XIR_BOOL, {length.id, zero.id}, {0}, 0, {0}}, &nonempty) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_NULLABLE_NONE, result_type, {0}, {0}, 0, {0}}, &none) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, result_cell, {none.id}, {0}, 0, {0}}, &result_store) ||
        !source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, root.type, {0}, {0}, 0, {0}}, NULL, 0, &empty) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, array_cell, {empty.id}, {0}, 0, {0}}, &candidate_store) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, root.type, {candidate_store.id}, {0}, 0, {0}}, &candidate))
        return false;
    /* Native temporaries retain the checked receiver element type. They are
     * declared storage bounds, rather than inferred user cells. */
    ctx->bodies[ctx->function].recipes[result_store.id-parameters].root.kind=1;
    ctx->bodies[ctx->function].recipes[candidate_store.id-parameters].root.kind=1;
    SourceGuard prepare;
    SourceValue last, removed, some;
    if (!source_guard_open(ctx, nonempty, false, &prepare) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_SUB_INT, XR_XIR_I64, {length.id, one.id}, {0}, 0, {0}}, &last) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element_type,
            {array.id, recipe == SOURCE_ARRAY_POP ? last.id : zero.id}, {0}, 0, {0}}, &removed) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_NULLABLE_SOME, result_type, {removed.id}, {0}, 0, {0}}, &some) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_WRITE, XR_XIR_UNIT, {result_store.id, some.id}, {0}, 0, {0}}, NULL))
        return false;
    SourceCounter counter;
    SourceValue first = recipe == SOURCE_ARRAY_POP ? zero : one;
    SourceValue bound = recipe == SOURCE_ARRAY_POP ? last : length;
    SourceValue element;
    if (!source_counter_open(ctx, first, bound, false, &counter) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element_type, {array.id, counter.index.id}, {0}, 0, {0}}, &element) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT, {candidate.id, element.id}, {0}, 0, {0}}, NULL) ||
        !source_counter_close(ctx, &counter) || !source_guard_close(ctx, &prepare)) return false;
    SourceValue result, replacement;
    SourceGuard publish;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, result_type, {result_store.id}, {0}, 0, {0}}, &result) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, root.type, {candidate_store.id}, {0}, 0, {0}}, &replacement) ||
        !source_guard_open(ctx, nonempty, false, &publish) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {root.id, replacement.id}, {0}, 0, {0}}, NULL) ||
        !source_guard_close(ctx, &publish)) return false;
    *value = result;
    return true;
}

/* Resize prepares the exact-length replacement and owned result before one root write. */
static bool source_array_resize_call(SourceContext *ctx, SourceNode *node, SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    SourceValue root, length, fill, array, replacement, store, candidate, old_length, zero;
    if (!source_value_place(ctx, access.object, &root)) return false;
    if (!xr_xir_type_is_array(&ctx->types, root.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array resize receiver is not an Array place");
    XrXirType element_type = xr_xir_array_element(&ctx->types, root.type), array_cell, count_cell;
    XrXirType parameters[]={XR_XIR_I64,element_type};SourceValue arguments[2];uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=2,.maximum=2,
        .values=arguments,.supplied=&supplied,.diagnostic="Array resize requires length and fill",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    length=arguments[0];fill=arguments[1];
    if (length.type != XR_XIR_I64 || fill.type != element_type)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array resize arguments differ from length and element types");
    if(!source_native_call_shape(ctx,shape,root.type,(XrXirType[]){length.type,fill.type},2))return false;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, root.type, {root.id}, {0}, 0, {0}}, &array) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_REPEAT, root.type, {length.id, fill.id}, {0}, 0, {0}}, &replacement) ||
        !source_cell_type(ctx, root.type, &array_cell) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, array_cell, {replacement.id}, {0}, 0, {0}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, root.type, {store.id}, {0}, 0, {0}}, &candidate) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &old_length) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero)) return false;
    SourceValue bound_store, shorter, bound;
    SourceGuard limit;
    if (!source_cell_type(ctx, XR_XIR_I64, &count_cell) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, count_cell, {length.id}, {0}, 0, {0}}, &bound_store) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_LT_INT, XR_XIR_BOOL, {old_length.id, length.id}, {0}, 0, {0}}, &shorter) ||
        !source_guard_open(ctx, shorter, false, &limit) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_WRITE, XR_XIR_UNIT, {bound_store.id, old_length.id}, {0}, 0, {0}}, NULL) ||
        !source_guard_close(ctx, &limit) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, XR_XIR_I64, {bound_store.id}, {0}, 0, {0}}, &bound)) return false;
    SourceCounter counter;
    if (!source_counter_open(ctx, zero, bound, false, &counter)) return false;
    SourceValue element, assignment[3];
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element_type, {array.id, counter.index.id}, {0}, 0, {0}}, &element)) return false;
    assignment[0] = candidate; assignment[1] = counter.index; assignment[2] = element;
    if (!source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_SET, XR_XIR_UNIT, {0}, {0}, 0, {0}}, assignment, 3, NULL) ||
        !source_counter_close(ctx, &counter)) return false;
    SourceValue result;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, root.type, {store.id}, {0}, 0, {0}}, &result) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {root.id, result.id}, {0}, 0, {0}}, NULL)) return false;
    *value = result;
    return true;
}

/* Bind once, evaluate inputs, check the current range, then publish the owned replacement. */
static bool source_array_fill_call(SourceContext *ctx, SourceNode *node, SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    SourceValue root, fill, start = {0}, end = {0}, array, length;
    if (!source_value_place(ctx, access.object, &root)) return false;
    if (!xr_xir_type_is_array(&ctx->types, root.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array fill receiver is not an Array place");
    XrXirType element = xr_xir_array_element(&ctx->types, root.type), cell;
    XrXirType parameters[]={element,XR_XIR_I64,XR_XIR_I64};SourceValue arguments[3];uint32_t supplied;bool present[3];
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=1,.maximum=3,
        .values=arguments,.supplied=&supplied,.present=present,.diagnostic="Array fill requires value and optional start and end",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    fill=arguments[0];
    if (fill.type != element) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array fill value differs from its element type");
    if (present[1]) {
        start=arguments[1];
        if (start.type != XR_XIR_I64) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array fill start must be i64");
    }
    if (present[2]) {
        end=arguments[2];
        if (end.type != XR_XIR_I64) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array fill end must be i64");
    }
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_READ, root.type, {root.id}, {0}, 0, {0}}, &array) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &length)) return false;
    if (!present[1] &&
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &start)) return false;
    if (!present[2]) end = length;
    if(!source_native_call_shape(ctx,shape,root.type,(XrXirType[]){fill.type,start.type,end.type},3))return false;
    SourceValue bounds[3] = {start, end, length};
    if (!source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_RANGE_CHECK, XR_XIR_UNIT, {0}, {0}, 0, {0}}, bounds, 3, NULL)) return false;
    SourceValue store, candidate;
    if (!source_cell_type(ctx, root.type, &cell) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, cell, {array.id}, {0}, 0, {0}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, root.type, {store.id}, {0}, 0, {0}}, &candidate)) return false;
    SourceCounter counter;
    if (!source_counter_open(ctx, start, end, false, &counter)) return false;
    SourceValue assignment[3] = {candidate, counter.index, fill};
    if (!source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_SET, XR_XIR_UNIT, {0}, {0}, 0, {0}}, assignment, 3, NULL) ||
        !source_counter_close(ctx, &counter)) return false;
    SourceValue result;
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, root.type, {store.id}, {0}, 0, {0}}, &result) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_PLACE_WRITE, XR_XIR_UNIT, {root.id, result.id}, {0}, 0, {0}}, NULL)) return false;
    *value = result;
    return true;
}

/* The immutable receiver snapshot owns every element until the completed result is retained. */
static bool source_array_entries_call(SourceContext *ctx, SourceNode *node,
    const SourceValue *evaluated, SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceValue array;
    if (evaluated) array = *evaluated;
    else if (!expression(ctx, source_member_access_form(ctx, call.callee).object, &array)) return false;
    if (!xr_xir_type_is_array(&ctx->types, array.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array entries receiver is not an Array");
    uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=NULL,.minimum=0,.maximum=0,
        .values=NULL,.supplied=&supplied,.diagnostic="Array entries takes no arguments",.native_owner=XR_NATIVE_DECLARATION_ARRAY})) return false;
    if(!source_native_call_shape(ctx,shape,array.type,NULL,0))return false;
    XrXirType element = xr_xir_array_element(&ctx->types, array.type), tuple, result_type, cell_type;
    XrXirCallableParameter *fields = source_alloc(ctx, 2, sizeof(*fields));
    if (!fields) return false;
    fields[0] = (XrXirCallableParameter) {XR_XIR_I64, 0,0};
    fields[1] = (XrXirCallableParameter) {element, 0,0};
    if (!source_hir_tuple_type(ctx,fields,2,&tuple) ||
        !source_array_element_type(ctx, tuple, &result_type) ||
        !source_cell_type(ctx, result_type, &cell_type)) return false;
    SourceValue seed, store, candidate, length, zero;
    if (!source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, result_type, {0}, {0}, 0, {0}}, NULL, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, cell_type, {seed.id}, {0}, 0, {0}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, result_type, {store.id}, {0}, 0, {0}}, &candidate) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero)) return false;
    SourceCounter counter;
    if (!source_counter_open(ctx, zero, length, false, &counter)) return false;
    SourceValue payload, entry, pair[2];
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element,
            {array.id, counter.index.id}, {0}, 0, {0}}, &payload)) return false;
    pair[0] = counter.index; pair[1] = payload;
    if (!source_tuple_construct(ctx,node,tuple,pair,2,NULL,&entry) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT,
            {candidate.id, entry.id}, {0}, 0, {0}}, NULL) ||
        !source_counter_close(ctx, &counter)) return false;
    return source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_READ, result_type,
        {store.id}, {0}, 0, {0}}, value);
}

/* Capture every input before constructing output so later argument effects cannot replace a snapshot. */
static bool source_array_concat_call(SourceContext *ctx, SourceNode *node,
    const SourceValue *evaluated, SourceValue *value, SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceValue receiver;
    if (evaluated) receiver = *evaluated;
    else if (!expression(ctx, source_member_access_form(ctx, call.callee).object, &receiver)) return false;
    if (!xr_xir_type_is_array(&ctx->types, receiver.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array concat receiver is not an Array");
    uint32_t count=0;SourceValue *arrays=NULL;
    if (!source_native_variadic_read_arguments(ctx,node,&(SourceNativeVariadicReadInput){
        .parameter=receiver.type,.native_owner=XR_NATIVE_DECLARATION_ARRAY,.values=&arrays,.supplied=&count,
        .diagnostic="Array concat takes ordinary trailing Array arguments"})) return false;
    if(!source_native_call_shape(ctx,shape,receiver.type,&receiver.type,1))return false;
    XrXirType cell_type;
    SourceValue seed, store, candidate, zero;
    if (!source_cell_type(ctx, receiver.type, &cell_type) ||
        !source_recipe_group(ctx, (XrXirInstruction){XR_XIR_ARRAY_NEW, receiver.type, {0}, {0}, 0, {0}}, NULL, 0, &seed) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CELL_NEW, cell_type, {seed.id}, {0}, 0, {0}}, &store) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CELL_PLACE, receiver.type, {store.id}, {0}, 0, {0}}, &candidate) ||
        !source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero)) return false;
    if (!source_array_append_snapshot(ctx,candidate,receiver,zero)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_array_append_snapshot(ctx,candidate,arrays[i],zero)) return false;
    }
    return source_recipe_record(ctx, (XrXirInstruction){XR_XIR_CELL_READ, receiver.type,
        {store.id}, {0}, 0, {0}}, value);
}

typedef struct SourceArrayLiteralPart { SourceValue value; bool spread; } SourceArrayLiteralPart;
static bool source_array_spread_literal(SourceContext *ctx, SourceNode *node,
    SourceExpectedType expected, SourceValue *value) {
    SourceArrayLiteralForm literal = source_array_literal_form(ctx, node);
    SourceArrayLiteralPart *parts = source_recipe_storage(ctx,(size_t)literal.count,sizeof(*parts));
    XrXirTypedCollectionEntry *entries=source_alloc(ctx,(size_t)literal.count,sizeof(*entries));
    if (!parts || !entries) return false;
    SourceExpectedType element = {expected.present,XR_XIR_UNIT,false,expected.inferred};
    XrXirType array = expected.present ? expected.type : XR_XIR_UNIT;
    if (expected.present) element.type = xr_xir_array_element(&ctx->types,array);
    for (int i = 0; i < literal.count; ++i) {
        SourceNode *child = literal.elements[i];
        if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Array literal entry is missing");
        parts[i].spread = source_form(ctx, child) == AST_SPREAD_EXPR;
        SourceExpectedType hint = element;
        if (parts[i].spread) {
            child = source_spread_expr_form(ctx, child).expr;
            if (!child) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Array literal spread source is missing");
            hint = (SourceExpectedType){element.present,array,false,element.inferred};
        }
        if (!source_collection_expression(ctx,child,hint,!expected.present || expected.inferred,&parts[i].value)) return false;
        entries[i]=(XrXirTypedCollectionEntry){.value=parts[i].value.type,.spread=parts[i].spread};
        XrXirType actual = parts[i].value.type;
        if (parts[i].spread) {
            if (!xr_xir_type_is_array(&ctx->types,actual))continue;
            actual = xr_xir_array_element(&ctx->types,actual);
        }
        if (!element.present || (!i && expected.inferred && actual!=element.type)) {
            element = (SourceExpectedType){true,actual,false,true};
            if (!source_array_element_type(ctx,actual,&array)) return false;
            if(expected.inferred)expected.present=false;
        }
        if ((!expected.present || expected.inferred) && !source_root_join_record(ctx,&parts[i].value)) return false;
    }
    XrXirTypedCollectionInput input={.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=expected.type,.has_expected=expected.present,
        .entries=entries,.count=(uint32_t)literal.count};
    XrXirTypedCollection checked={0};XrXirTypedCollectionError error={0};
    XrXirStatus status=xr_xir_typed_collection_check(&ctx->compile,&ctx->types,&input,ctx->request,&checked,&error);
    if(status==XR_XIR_BAD_TYPE && (!expected.present || expected.inferred) && error.kind==XR_XIR_TYPED_COLLECTION_VALUE_TYPE)
        return source_collection_type_failure(ctx,node,&input,error);
    if(status==XR_XIR_BAD_TYPE && error.kind==XR_XIR_TYPED_COLLECTION_SPREAD_SOURCE) {
        SourceNode *site=literal.elements[error.second];
        if(site && source_form(ctx, site)==AST_SPREAD_EXPR)site=source_spread_expr_form(ctx, site).expr;
        return source_fail(ctx,site,XR_XIR_BAD_TYPE,"Array literal spread requires an Array value");
    }
    if(status!=XR_XIR_OK)return source_fail(ctx,node,status,"Array literal elements require one exact type");
    if(!source_array_element_type(ctx,checked.value,&array))return false;
    XrXirTypedCollectionInput seed_input={.kind=XR_XIR_TYPED_COLLECTION_ARRAY,.expected=array,.has_expected=true};
    XrXirType cell_type; SourceValue seed, store, candidate, zero;
    if (!source_native_array_declaration(ctx) || !source_cell_type(ctx,array,&cell_type) ||
        !source_collection_construct(ctx,node,&seed_input,array,NULL,0,0,&seed) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_NEW,cell_type,{seed.id},{0},0,{0}},&store) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_PLACE,array,{store.id},{0},0,{0}},&candidate) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&zero)) return false;
    for (int i = 0; i < literal.count; ++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (parts[i].spread) {
            if (!source_array_append_snapshot(ctx,candidate,parts[i].value,zero)) return false;
        } else if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_PUSH,XR_XIR_UNIT,
            {candidate.id,parts[i].value.id},{0},0,{0}},NULL)) return false;
    }
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_READ,array,{store.id},{0},0,{0}},value) &&
        source_query_target_token_reference(ctx,node,ctx->array_declaration,XR_XIR_SOURCE_TYPE_USE);
}

static bool source_array_recipe_callbacks(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    const SourceValue *evaluated, SourceValue *value,SourceNativeCallShape *observed) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    SourceMemberAccessForm access = source_member_access_form(ctx, call.callee);
    SourceValue array;
    if (evaluated) array = *evaluated;
    else if (!expression(ctx, access.object, &array)) return false;
    if (!xr_xir_type_is_array(&ctx->types, array.type))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "Array method receiver is not an Array");
    XrXirType element_type = xr_xir_array_element(&ctx->types, array.type);
    SourceArrayCallback callback = {0};
    SourceValue initial = {0};
    XrXirType accumulator = XR_XIR_UNIT;
    if (!source_collection_callback_arguments(ctx,node,recipe,array,&callback,&initial)) return false;
    if (recipe==SOURCE_ARRAY_REDUCE) accumulator=initial.type;
    const XrXirTypeNode *signature = xr_xir_callable_signature(&ctx->types, callback.value.type);
    if(!source_native_call_shape(ctx,observed,array.type,(XrXirType[]){callback.value.type,initial.type},
        recipe==SOURCE_ARRAY_REDUCE?2u:1u))return false;
    XrXirType result_type = signature->result, store_type = XR_XIR_UNIT, store_cell = XR_XIR_UNIT;
    /* The accumulating cell holds the output array, the running value, or the lookup result. */
    SourceValue store = {0};
    switch (recipe) {
    case SOURCE_ARRAY_MAP:
        if (result_type == XR_XIR_UNIT) return source_fail(ctx, node, XR_XIR_BAD_TYPE, "map callback must produce a value");
        if (!source_array_element_type(ctx, result_type, &store_type)) return false;
        break;
    case SOURCE_ARRAY_FILTER: store_type = array.type; break;
    case SOURCE_ARRAY_REDUCE: store_type = accumulator; break;
    case SOURCE_ARRAY_FIND:
        if (!source_nullable_type(ctx, element_type, &store_type)) return false;
        break;
    case SOURCE_ARRAY_FIND_INDEX: store_type = XR_XIR_I64; break;
    case SOURCE_ARRAY_EVERY: case SOURCE_ARRAY_SOME: store_type = XR_XIR_BOOL; break;
    default: break;
    }
    if (store_type != XR_XIR_UNIT) {
        SourceValue seed;
        bool ok;
        switch (recipe) {
        case SOURCE_ARRAY_MAP: case SOURCE_ARRAY_FILTER:
            ok = source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_ARRAY_NEW, store_type, {0}, {0}, 0, {0}}, NULL, 0, &seed); break;
        case SOURCE_ARRAY_REDUCE: seed = initial; ok = true; break;
        case SOURCE_ARRAY_FIND:
            ok = source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_NULLABLE_NONE, store_type, {0}, {0}, 0, {0}}, &seed); break;
        case SOURCE_ARRAY_FIND_INDEX:
            ok = source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, -1, {0}}, &seed); break;
        default:
            ok = source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, recipe == SOURCE_ARRAY_EVERY, {0}}, &seed); break;
        }
        if (!ok || !source_cell_type(ctx, store_type, &store_cell) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_NEW, store_cell, {seed.id}, {0}, 0, {0}}, &store)) return false;
    }
    SourceValue length, zero;
    if (!source_native_array_declaration(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_LEN, XR_XIR_I64, {array.id}, {0}, 0, {0}}, &length) ||
        !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &zero)) return false;
    SourceCounter counter;
    if (!source_counter_open(ctx, zero, length, false, &counter)) return false;
    SourceValue element, called, arguments[2];
    if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_GET, element_type, {array.id, counter.index.id}, {0}, 0, {0}}, &element))
        return false;
    uint32_t used = 0;
    if (recipe == SOURCE_ARRAY_REDUCE) {
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_TAKE, accumulator, {store.id}, {0}, 0, {0}}, &arguments[used++])) return false;
        arguments[used++] = element;
    } else {
        arguments[used++] = element;
        if (callback.arity == 2) arguments[used++] = counter.index;
    }
    if (!source_recipe_group(ctx, (XrXirInstruction) {XR_XIR_CALL_INDIRECT, result_type, {0}, {0}, callback.value.id, {0}}, arguments, used, &called))
        return false;
    SourceGuard guard;
    SourceValue place;
    switch (recipe) {
    case SOURCE_ARRAY_MAP:
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, store_type, {store.id, 0}, {0}, 0, {0}}, &place) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT, {place.id, called.id}, {0}, 0, {0}}, NULL)) return false;
        break;
    case SOURCE_ARRAY_FILTER:
        if (!source_guard_open(ctx, called, false, &guard) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_PLACE, store_type, {store.id, 0}, {0}, 0, {0}}, &place) ||
            !source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_ARRAY_PUSH, XR_XIR_UNIT, {place.id, element.id}, {0}, 0, {0}}, NULL) ||
            !source_guard_close(ctx, &guard)) return false;
        break;
    case SOURCE_ARRAY_REDUCE:
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_WRITE, XR_XIR_UNIT, {store.id, called.id}, {0}, 0, {0}}, NULL)) return false;
        break;
    case SOURCE_ARRAY_FIND: case SOURCE_ARRAY_FIND_INDEX: case SOURCE_ARRAY_SOME: case SOURCE_ARRAY_EVERY: {
        /* The first element that decides the answer records it and leaves the loop. */
        SourceValue decided;
        if (!source_guard_open(ctx, called, recipe == SOURCE_ARRAY_EVERY, &guard)) return false;
        if (recipe == SOURCE_ARRAY_FIND) {
            if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_NULLABLE_SOME, store_type, {element.id, 0}, {0}, 0, {0}}, &decided)) return false;
        } else if (recipe == SOURCE_ARRAY_FIND_INDEX) decided = counter.index;
        else if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_BOOL, XR_XIR_BOOL, {0}, {0}, recipe == SOURCE_ARRAY_SOME, {0}}, &decided))
            return false;
        if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CELL_WRITE, XR_XIR_UNIT, {store.id, decided.id}, {0}, 0, {0}}, NULL) ||
            !source_counter_break(ctx) || !source_guard_close(ctx, &guard)) return false;
        break;
    }
    default: break;
    }
    if (!source_counter_close(ctx, &counter)) return false;
    if (store_type == XR_XIR_UNIT) { *value = called; return true; }
    return source_recipe_record(ctx, (XrXirInstruction) {recipe == SOURCE_ARRAY_REDUCE ? XR_XIR_CELL_TAKE : XR_XIR_CELL_READ,
        store_type, {store.id, 0}, {0}, 0, {0}}, value);
}

/* Sorting constructs a private logical replacement. Fallible comparisons and
 * writes cannot publish a partially sorted caller root. No callback is invoked. */
static bool source_array_sort_type(SourceContext *ctx,SourceNode *node,XrXirType array) {
    XrXirType element=xr_xir_type_is_array(&ctx->types,array)?xr_xir_array_element(&ctx->types,array):XR_XIR_UNIT;
    return element==XR_XIR_I64 || element==XR_XIR_STRING || element==XR_XIR_RUNE ||
        source_fail(ctx,node,XR_XIR_BAD_TYPE,"sort currently requires exact Array<i64>, Array<string> or Array<rune> and no comparator");
}
static bool source_array_sort_less(SourceContext *ctx,SourceValue left,SourceValue right,SourceValue *less) {
    /* Only the ordering keys are code points. The array still exchanges runes. */
    if (left.type==XR_XIR_RUNE) {
        if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RUNE_TO_INTEGER,XR_XIR_I64,{left.id},{0},0,{0}},&left) ||
            !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RUNE_TO_INTEGER,XR_XIR_I64,{right.id},{0},0,{0}},&right)) return false;
    }
    XrXirOp order=left.type==XR_XIR_STRING?XR_XIR_LT_STRING:XR_XIR_LT_INT;
    return source_recipe_record(ctx,(XrXirInstruction){order,XR_XIR_BOOL,{left.id,right.id},{0},0,{0}},less);
}
static bool source_array_sort_call(SourceContext *ctx,SourceNode *node,SourceValue *value,SourceNativeCallShape *shape) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count || call.type_arg_count || call.default_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"sort currently accepts no comparator arguments");
    SourceValue root,array,store,place,length,zero,one;
    XrXirType cell_type;
    if (!source_value_place(ctx,source_member_access_form(ctx, call.callee).object,&root) ||
        !source_array_sort_type(ctx,node,root.type) || !source_cell_type(ctx,root.type,&cell_type) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,root.type,{root.id},{0},0,{0}},&array) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_NEW,cell_type,{array.id},{0},0,{0}},&store) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_PLACE,root.type,{store.id},{0},0,{0}},&place) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_LEN,XR_XIR_I64,{array.id},{0},0,{0}},&length) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},0,{0}},&zero) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CONST_INT,XR_XIR_I64,{0},{0},1,{0}},&one)) return false;
    XrXirType element=xr_xir_array_element(&ctx->types,root.type);
    SourceCounter outer,inner;SourceValue first;
    if (!source_counter_open(ctx,zero,length,false,&outer) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ADD_INT,XR_XIR_I64,{outer.index.id,one.id},{0},0,{0}},&first) ||
        !source_counter_open(ctx,first,length,false,&inner)) return false;
    SourceValue current,left,right,less;SourceGuard swap;
    if (!source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_READ,root.type,{place.id},{0},0,{0}},&current) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_GET,element,{current.id,outer.index.id},{0},0,{0}},&left) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_ARRAY_GET,element,{current.id,inner.index.id},{0},0,{0}},&right) ||
        !source_array_sort_less(ctx,right,left,&less) ||
        !source_guard_open(ctx,less,false,&swap)) return false;
    SourceValue left_write[]={place,outer.index,right},right_write[]={place,inner.index,left};
    if (!source_recipe_group(ctx,(XrXirInstruction){XR_XIR_ARRAY_SET,XR_XIR_UNIT,{0},{0},0,{0}},left_write,3,NULL) ||
        !source_recipe_group(ctx,(XrXirInstruction){XR_XIR_ARRAY_SET,XR_XIR_UNIT,{0},{0},0,{0}},right_write,3,NULL) ||
        !source_guard_close(ctx,&swap) || !source_counter_close(ctx,&inner) || !source_counter_close(ctx,&outer) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_CELL_READ,root.type,{store.id},{0},0,{0}},value) ||
        !source_recipe_record(ctx,(XrXirInstruction){XR_XIR_PLACE_WRITE,XR_XIR_UNIT,{root.id,value->id},{0},0,{0}},NULL)) return false;
    /* The omitted parameter is declaration metadata, not a fabricated callable
     * value. Its concrete signature remains visible to ordinary Source queries. */
    XrXirCallableParameter *parameters=source_alloc(ctx,2,sizeof(*parameters));
    if (!parameters) return false;
    parameters[0]=(XrXirCallableParameter){element,XR_PARAM_READ,0};parameters[1]=parameters[0];
    XrXirType comparator;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,
        .result=XR_XIR_I64,.parameters=parameters,.parameter_count=2,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED},&comparator) &&
        source_native_call_shape(ctx,shape,root.type,&comparator,1);
}

static bool source_array_recipe_call(SourceContext *ctx, SourceNode *node, SourceArrayRecipe recipe,
    const SourceValue *evaluated, SourceValue *value) {
    SourceNativeCallShape shape={0};bool ok=false;
    switch(recipe) {
    case SOURCE_ARRAY_SORT:ok=source_array_sort_call(ctx,node,value,&shape);break;
    case SOURCE_ARRAY_CONCAT:ok=source_array_concat_call(ctx,node,evaluated,value,&shape);break;
    case SOURCE_ARRAY_ENTRIES:ok=source_array_entries_call(ctx,node,evaluated,value,&shape);break;
    case SOURCE_ARRAY_RESIZE:ok=source_array_resize_call(ctx,node,value,&shape);break;
    case SOURCE_ARRAY_FILL:ok=source_array_fill_call(ctx,node,value,&shape);break;
    case SOURCE_ARRAY_POP:case SOURCE_ARRAY_SHIFT:ok=source_array_remove_call(ctx,node,recipe,value,&shape);break;
    case SOURCE_ARRAY_REVERSE:case SOURCE_ARRAY_UNSHIFT:ok=source_array_reorder_call(ctx,node,recipe,value,&shape);break;
    default:ok=recipe>=SOURCE_ARRAY_CONTAINS?source_array_query_call(ctx,node,recipe,evaluated,value,&shape):
        source_array_recipe_callbacks(ctx,node,recipe,evaluated,value,&shape);break;
    }
    return ok&&source_array_call_signature(ctx,node,&shape,value->type);
}
