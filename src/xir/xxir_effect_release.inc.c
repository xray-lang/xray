/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_release.inc.c - Where a function may end an Iterator
 *
 * KEY CONCEPT:
 *   A generator that its consumer gives up at a yield runs its cleanups where
 *   the last owner of its Iterator goes: at a release, or at a write over the
 *   value that held it. Nothing there names the generator. So a function has
 *   the type of each value that it may end as a term of its own, and a loan
 *   conflicts with that term if a generator that such a value can hold uses the
 *   same storage in a cleanup. Only types that can hold an Iterator count, and
 *   only in a program with a generator that leaves something to do at a yield.
 *   The function that makes an Iterator uses all that the generator uses, so
 *   the end of an Iterator that is known adds nothing to it.
 *   What a function puts through a ref formal is in its place before the old
 *   contents end. So if the function does not use the formal again, a cleanup
 *   may use that very place, and the caller is told which formal it was.
 */
static bool effect_release_yields(const XrXirModule *module, uint32_t f) {
    const XrXirFunction *body = &module->functions[f];
    for (uint32_t b = 0; b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; block->unwind && i < block->first + block->count; ++i)
            if (body->instructions[i].op == XR_XIR_GENERATOR_YIELD) return true;
    }
    return false;
}

static XirReachTarget effect_release_target(const EffectCheckedRoots *roots, XrXirType iterator) {
    return (XirReachTarget) {.declaration = XIR_REACH_ITERATOR, .element = iterator,
        .functions = roots->functions_hold, .parameters = roots->parameters_hold};
}

static bool effect_release_holds(const EffectCheckBuild *build, XirTypeReach *reach, XrXirType type) {
    return !xir_type_plain(type) && xir_type_reaches(reach, effect_release_target(build->roots, XR_XIR_NEVER), type);
}

/* Whether a function that is a value captures an Iterator in the body of F. */
static bool effect_release_captures(EffectCheckBuild *build, XirTypeReach *reach, uint32_t f) {
    const XrXirFunction *body = &build->module->functions[f];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_CLASS_METHOD_REF &&
            effect_release_holds(build, reach, xr_xir_operand_type(body, op->args[0]))) return true;
        for (uint32_t a = 0; op->op == XR_XIR_FUNCTION_REF && a < op->args[1] && op->args[0] + a < body->operand_count; ++a)
            if (effect_release_holds(build, reach, xr_xir_contents(build->module->types,
                xr_xir_operand_type(body, body->operands[op->args[0] + a])))) return true;
    }
    return false;
}

/* The type of a function hides what it captures, and a type parameter what it
 * stands for. Each counts as soon as one in the program holds an Iterator. */
static bool effect_release_hidden(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    const XrXirModule *module = build->module;
    XirTypeReach *reach = xir_type_reach(build->memory, module->types, roots->reach, &build->status);
    if (!reach) return false;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t f = 0; f < roots->functions; ++f) {
            if (!effect_check_poll(build)) return false;
            const XrXirGeneric *generic = module->generics ? &module->generics[f] : NULL;
            for (uint32_t a = 0; !roots->parameters_hold && generic && a < generic->argument_count; ++a)
                changed |= roots->parameters_hold = effect_release_holds(build, reach, generic->arguments[a]);
            if (!roots->functions_hold) changed |= roots->functions_hold = effect_release_captures(build, reach, f);
        }
    }
    return true;
}

static bool effect_release_closers(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    const XrXirModule *module = build->module;
    if (!roots->module_access || !module->types) return true;
    uint32_t count = 0;
    for (uint32_t f = 0; f < roots->functions; ++f)
        count += xr_xir_function_is_generator(module, f) && effect_release_yields(module, f);
    if (!count) return true;
    roots->closer = xir_compile_calloc(build->memory, count, sizeof(*roots->closer), &build->status);
    if (!roots->closer) return false;
    for (uint32_t f = 0; f < roots->functions; ++f)
        if (xr_xir_function_is_generator(module, f) && effect_release_yields(module, f))
            roots->closer[roots->closers++].function = f;
    return effect_release_hidden(build);
}

/* The type of what OP ends or writes over, or XR_XIR_NEVER. HOLDER is the value
 * or the place that owned it, or UINT32_MAX if that was a part of another value. */
static XrXirType effect_release_type(const XrXirTypes *types, const XrXirFunction *body, const XrXirInstruction *op,
    uint32_t *holder) {
    *holder = UINT32_MAX;
    uint32_t value = op->args[0], part = 0;
    switch (op->op) {
    case XR_XIR_RELEASE: case XR_XIR_PLACE_WRITE:
        *holder = value;
        return xr_xir_contents(types, xr_xir_operand_type(body, xr_xir_borrowed_binding(body, value)));
    case XR_XIR_CLASS_SET: case XR_XIR_STRUCT_SET: return xr_xir_operand_type(body, op->args[1]);
    case XR_XIR_HASH_DELETE: case XR_XIR_HASH_CLEAR: break;
    case XR_XIR_ARRAY_SET: case XR_XIR_MAP_SET: part = 2; /* fallthrough */
    case XR_XIR_ARRAY_CUT:
        if (op->args[0] >= body->operand_count || part >= body->operand_count - op->args[0]) return XR_XIR_NEVER;
        value = body->operands[op->args[0] + part];
        break;
    default: return XR_XIR_NEVER;
    }
    return xr_xir_place_type(types, body, value);
}

/* The ref formal through which OP changes what the caller lent, or UINT32_MAX. */
static uint32_t effect_release_formal(const XrXirTypes *types, const XrXirFunction *body, uint32_t captures,
    const XrXirInstruction *op) {
    uint32_t place = op->args[0];
    switch (op->op) {
    case XR_XIR_PLACE_WRITE: case XR_XIR_HASH_DELETE: case XR_XIR_HASH_CLEAR: break;
    case XR_XIR_ARRAY_SET: case XR_XIR_MAP_SET: case XR_XIR_ARRAY_CUT:
        if (place >= body->operand_count) return UINT32_MAX;
        place = body->operands[place];
        break;
    default: return UINT32_MAX;
    }
    const uint32_t formal = xir_storage_root(types, body, place);
    return formal >= captures && formal < body->parameter_count && xr_xir_type_is_cell(types, body->parameters[formal]) ?
        formal : UINT32_MAX;
}

static bool effect_release_names(const XrXirModule *module, const XrXirFunction *body, uint32_t from, uint32_t to, uint32_t formal) {
    for (uint32_t i = from; i < to; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        const bool table = xr_xir_op_uses_operand_table(op->op);
        const uint32_t count = xir_instruction_operand_count(body, op, module), step = op->op == XR_XIR_PHI ? 2u : 1u;
        for (uint32_t a = step - 1u; a < count; a += step)
            if (xir_storage_root(module->types, body, table ? body->operands[op->args[0] + a] : op->args[a]) == formal) return true;
    }
    return false;
}

/* Whether nothing uses FORMAL on any way behind instruction I. */
static bool effect_release_last(const XrXirCompileContext *context, const XrXirModule *module, const XrXirFunction *body,
    uint32_t i, uint32_t formal, XrXirStatus *status) {
    uint32_t b = 0, count = 0;
    while (b < body->block_count && i - body->blocks[b].first >= body->blocks[b].count) ++b;
    if (b == body->block_count || effect_release_names(module, body, i + 1u, body->blocks[b].first + body->blocks[b].count, formal))
        return false;
    uint32_t *order = xir_compile_calloc(context, (size_t) body->block_count + 1u, sizeof(*order), status);
    uint8_t *reached = xir_compile_calloc(context, body->block_count, 1, status);
    bool last = order && reached;
    if (last) order[count++] = b;
    for (uint32_t at = 0; last && at < count; ++at) {
        uint32_t targets[3], edges = xr_xir_block_successors(body, order[at], targets);
        for (uint32_t e = 0; last && e < edges; ++e) {
            if (reached[targets[e]]) continue;
            reached[targets[e]] = 1;
            order[count++] = targets[e];
            const XrXirBlock *next = &body->blocks[targets[e]];
            last = !effect_release_names(module, body, next->first, next->first + next->count, formal);
        }
    }
    xr_compile_resources_free(reached);
    xr_compile_resources_free(order);
    return last;
}

/* What the contents of the ref formal FORMAL of a function are, as its ROW knows them. */
static uint32_t effect_release_contents(const EffectCheckedRoots *roots, const EffectCheckFunction *row, uint32_t formal) {
    const EffectCheckNode *node = &roots->node[row->first + formal];
    return (uint32_t) (node->cell ? node->payload : node->type);
}

/* Adds to OUTPUT, the root of the function that makes CALL, that the callee ends
 * what was behind its formal FORMAL. */
static bool effect_release_passed(EffectCheckBuild *build, uint32_t output, uint8_t property, EffectCheckCall call,
    uint32_t formal, EffectModuleMember member) {
    const EffectCheckedRoots *roots = build->roots;
    const EffectCheckFunction *caller = &roots->function[roots->node[output].function];
    const XrXirFunction *body = &build->module->functions[caller->declaration];
    const XrXirInstruction *op = call.instruction < body->instruction_count ? &body->instructions[call.instruction] : NULL;
    if (call.protocol == 2 && op && (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) && formal < op->args[1]) {
        const uint32_t place = xir_storage_root(build->module->types, body, body->operands[op->args[0] + formal]);
        if (place >= caller->capture_count && place < body->parameter_count &&
            xr_xir_type_is_cell(build->module->types, body->parameters[place]) &&
            effect_release_last(build->memory, build->module, body, call.instruction, place, &build->status))
            return effect_module_add(build, output, property, EFFECT_MODULE_REPLACED, place, member.function, member.instruction);
    }
    return effect_module_add(build, output, property, EFFECT_MODULE_ENDED,
        effect_release_contents(roots, &roots->function[roots->node[call.target].function], formal), member.function, member.instruction);
}

/* Whether OP neither runs code of the program nor ends or replaces anything that can hold an Iterator. */
static bool effect_release_passes(const EffectCheckedRoots *roots, XirTypeReach *reach, const XrXirTypes *types,
    const XrXirFunction *body, const XrXirInstruction *op) {
    uint32_t holder;
    if (xr_xir_place_op_kind(op->op) != XR_XIR_PLACE_NONE) return true;
    switch (op->op) {
    case XR_XIR_RELEASE: case XR_XIR_PLACE_WRITE: case XR_XIR_CLASS_SET: case XR_XIR_STRUCT_SET: case XR_XIR_ARRAY_SET: {
        const XrXirType type = effect_release_type(types, body, op, &holder);
        return type != XR_XIR_NEVER && (xir_type_plain(type) ||
            !xir_type_reaches(reach, effect_release_target(roots, XR_XIR_NEVER), type));
    }
    case XR_XIR_PLACE_READ: case XR_XIR_PLACE_BORROW: case XR_XIR_CLASS_GET: case XR_XIR_STRUCT_GET: case XR_XIR_TUPLE_FIELD:
    case XR_XIR_ARRAY_GET: case XR_XIR_ARRAY_LEN: case XR_XIR_MAP_GET: case XR_XIR_HASH_LEN: case XR_XIR_HASH_CONTAINS:
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME: case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_NULLABLE_UNWRAP:
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_FLOAT: case XR_XIR_CONST_RUNE: case XR_XIR_CONST_STRING:
    case XR_XIR_COPY: case XR_XIR_SCALAR_COPY: case XR_XIR_PLACE_LOAN: case XR_XIR_RANGE_BORROW: case XR_XIR_BORROW_END:
    case XR_XIR_RANGE_CHECK: case XR_XIR_INDEX_CHECK: case XR_XIR_PRINT: return true;
    default: return (op->op >= XR_XIR_ADD_INT && op->op <= XR_XIR_LT_INT) || (op->op >= XR_XIR_SUB_INT && op->op <= XR_XIR_SHR_INT) ||
        (op->op >= XR_XIR_CONVERT_NUMBER && op->op <= XR_XIR_GE_FLOAT);
    }
}

/* Whether instruction OP gives VALUE, or what it was read from, another owner. */
static bool effect_release_shares(const XrXirFunction *body, const XrXirInstruction *op, uint32_t value) {
    switch (op->op) {
    case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_LOCAL_NEW: case XR_XIR_NULLABLE_SOME: return op->args[0] == value;
    case XR_XIR_ARRAY_PUSH: return op->args[1] == value;
    case XR_XIR_ARRAY_NEW: case XR_XIR_STRUCT_NEW: case XR_XIR_ENUM_NEW: case XR_XIR_TUPLE_NEW:
    case XR_XIR_MAP_NEW: case XR_XIR_SET_NEW: case XR_XIR_CLASS_NEW: break;
    default: return false;
    }
    for (uint32_t a = 0; a < op->args[1] && op->args[0] + a < body->operand_count; ++a)
        if (body->operands[op->args[0] + a] == value) return true;
    return false;
}

/* Whether VALUE was made here and has nothing in it that could hold an Iterator. */
static bool effect_release_empty(const XrXirFunction *body, uint32_t value, uint32_t depth) {
    const uint32_t i = value - body->parameter_count;
    if (value < body->parameter_count || i >= body->instruction_count || !depth) return false;
    const XrXirInstruction *made = &body->instructions[i];
    switch (made->op) {
    case XR_XIR_NULLABLE_NONE: return true;
    case XR_XIR_ARRAY_NEW: case XR_XIR_STRUCT_NEW: case XR_XIR_ENUM_NEW: case XR_XIR_TUPLE_NEW: case XR_XIR_MAP_NEW:
    case XR_XIR_SET_NEW: break;
    default: return false;
    }
    for (uint32_t a = 0; a < made->args[1]; ++a) {
        const uint32_t operand = body->operands[made->args[0] + a];
        if (!xir_type_plain(xr_xir_operand_type(body, operand)) && !effect_release_empty(body, operand, depth - 1u)) return false;
    }
    return true;
}

/* Whether the release at instruction I ends nothing: the value is empty, or it
 * was read from a place or put into something that has it still. */
static bool effect_release_idle(const EffectCheckedRoots *roots, XirTypeReach *reach, const XrXirTypes *types,
    const XrXirFunction *body, uint32_t i) {
    const uint32_t value = body->instructions[i].args[0], first = value - body->parameter_count;
    if (body->instructions[i].op != XR_XIR_RELEASE || value < body->parameter_count || first >= i) return false;
    if (effect_release_empty(body, value, 3)) return true;
    const XrXirOp made = body->instructions[first].op;
    const bool read = made == XR_XIR_PLACE_READ || made == XR_XIR_CLASS_GET || made == XR_XIR_ARRAY_GET || made == XR_XIR_MAP_GET;
    for (uint32_t at = i; at-- > first + 1u;) {
        if (effect_release_shares(body, &body->instructions[at], value)) return true;
        if (!effect_release_passes(roots, reach, types, body, &body->instructions[at])) return false;
    }
    return read;
}

/* OUTPUT is the root of a function that ends the Iterator which SOURCE stands for. */
static bool effect_release_ends(EffectCheckBuild *build, uint32_t output, uint32_t source, uint32_t instruction) {
    const EffectCheckedRoots *roots = build->roots;
    const EffectCheckNode *node = &roots->node[source];
    bool known = !node->erased && !node->callable_opaque;
    for (uint32_t m = node->module_sets[EFFECT_MODULE_ACCESS]; known && m != UINT32_MAX; m = roots->module_member[m].next)
        known = roots->module_member[m].kind != EFFECT_MODULE_UNKNOWN && roots->module_member[m].kind != EFFECT_MODULE_CALLBACK;
    if (known) return false;
    const EffectCheckFunction *row = &roots->function[node->function];
    const EffectCheckNode *holder = node->contents_value ? &roots->node[row->first + source - row->contents] : node;
    const uint32_t type = (uint32_t) (holder->cell ? holder->payload : holder->type);
    const bool changed = effect_module_add(build, output, EFFECT_MODULE_ACCESS, EFFECT_MODULE_ENDED, type, row->declaration, instruction);
    return effect_module_add(build, output, EFFECT_MODULE_WRITE, EFFECT_MODULE_ENDED, type, row->declaration, instruction) || changed;
}

static bool effect_release_instruction(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    EffectCheckedRoots *roots = build->roots;
    if (!roots->closers) return true;
    const XrXirTypes *types = build->module->types;
    const XrXirFunction *body = &build->module->functions[f];
    uint32_t holder;
    const XrXirType type = effect_release_type(types, body, &body->instructions[i], &holder);
    if (type == XR_XIR_NEVER || xir_type_plain(type)) return true;
    XirTypeReach *reach = xir_type_reach(build->memory, types, roots->reach, &build->status);
    if (!reach) return false;
    if (!effect_release_holds(build, reach, type) || effect_release_idle(roots, reach, types, body, i)) return true;
    const uint32_t root = roots->function[f].root;
    const uint32_t formal = effect_release_formal(types, body, roots->function[f].capture_count, &body->instructions[i]);
    if (formal != UINT32_MAX && effect_release_last(build->memory, build->module, body, i, formal, &build->status))
        return effect_module_seed(build, root, EFFECT_MODULE_ACCESS, EFFECT_MODULE_REPLACED, formal, i) &&
            effect_module_seed(build, root, EFFECT_MODULE_WRITE, EFFECT_MODULE_REPLACED, formal, i);
    if (build->status != XR_XIR_OK) return false;
    if (holder == UINT32_MAX || !effect_iterator_type(types, type))
        return effect_module_seed(build, root, EFFECT_MODULE_ACCESS, EFFECT_MODULE_ENDED, (uint32_t) type, i) &&
            effect_module_seed(build, root, EFFECT_MODULE_WRITE, EFFECT_MODULE_ENDED, (uint32_t) type, i);
    const uint32_t place = xr_xir_borrowed_binding(body, holder);
    const bool stored = xr_xir_place_kind(body, place) != XR_XIR_PLACE_NONE || xr_xir_type_is_cell(types, xr_xir_operand_type(body, place));
    const uint32_t source = stored ? effect_check_contents(build, f, holder) : effect_check_value(build, f, holder);
    if (source == UINT32_MAX || !effect_check_alias(build, root, source)) return false;
    EffectCheckAlias *alias = &roots->alias[roots->node[root].aliases];
    alias->module_transfer = EFFECT_MODULE_TRANSFER_END;
    alias->suspension = alias->callable_origin = false;
    alias->instruction = i;
    return true;
}
