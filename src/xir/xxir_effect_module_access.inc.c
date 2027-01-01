/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_module_access.inc.c - Qualified module access on effect equations
 *
 * KEY CONCEPT:
 *   Sparse binding and callback terms close on the existing dependency graph.
 *   A reference parameter's own loan is distinct from a captured binding.
 *   ACCESS holds what running a value or function may read or write by name,
 *   WRITE the part it may modify, and ORIGIN the bindings a value denotes.
 *   WRITE follows ACCESS through calls, callbacks and executed values, and
 *   every unknown access is an unknown write as well.
 */
enum {
    EFFECT_MODULE_ACCESS, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_WRITE,
    EFFECT_MODULE_TRANSFER_ACCESS = 1, EFFECT_MODULE_TRANSFER_ORIGIN = 2, EFFECT_MODULE_TRANSFER_EXECUTE = 4,
    EFFECT_MODULE_TRANSFER_END = 8
};
static bool effect_release_ends(EffectCheckBuild *build, uint32_t output, uint32_t source, uint32_t instruction);
static bool effect_release_passed(EffectCheckBuild *build, uint32_t output, uint8_t property, EffectCheckCall call,
    uint32_t formal, EffectModuleMember member);

static bool effect_module_view_type(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE);
}

static uint32_t effect_module_hash(uint32_t node, uint32_t identity, uint8_t kind, uint8_t property) {
    uint64_t pair = ((uint64_t)node << 32) | identity;
    return xr_hash_bytes(&pair, sizeof(pair)) ^ xr_hash_int((uint32_t)kind * 2u + property);
}

static bool effect_module_grow_index(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    uint64_t capacity = roots->module_index_capacity ? (uint64_t)roots->module_index_capacity * 2 : 32;
    if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(uint32_t)) {
        build->status = XR_XIR_OVERFLOW;
        return false;
    }
    uint32_t *index = xir_compile_calloc(build->memory, (size_t)capacity, sizeof(*index), &build->status);
    if (!index) return false;
    for (uint32_t m = 0; m < roots->module_members; ++m) {
        EffectModuleMember member = roots->module_member[m];
        uint32_t at = effect_module_hash(member.node, member.identity, member.kind, member.property) &
            ((uint32_t)capacity - 1);
        while (index[at]) at = (at + 1) & ((uint32_t)capacity - 1);
        index[at] = m + 1;
    }
    xr_compile_resources_free(roots->module_index);
    roots->module_index = index;
    roots->module_index_capacity = (uint32_t)capacity;
    return true;
}

static bool effect_module_add(EffectCheckBuild *build, uint32_t node, uint8_t property,
    uint8_t kind, uint32_t identity, uint32_t function, uint32_t instruction) {
    EffectCheckedRoots *roots = build->roots;
    if (build->status != XR_XIR_OK) return false;
    /* What a closure holds came from the function that runs it, so only the closure itself says it. */
    if (kind == EFFECT_MODULE_OBJECT && node == roots->function[roots->node[node].function].root) return false;
    uint32_t hash = effect_module_hash(node, identity, kind, property);
    uint32_t mask = roots->module_index_capacity ? roots->module_index_capacity - 1 : 0;
    uint32_t at = hash & mask;
    while (roots->module_index && roots->module_index[at]) {
        EffectModuleMember member = roots->module_member[roots->module_index[at] - 1];
        if (member.node == node && member.property == property && member.kind == kind && member.identity == identity)
            return false;
        at = (at + 1) & mask;
    }
    /* A repeated term keeps its first witness and needs no new storage. */
    if (roots->module_members >= roots->module_index_capacity / 2) {
        if (!effect_module_grow_index(build)) return false;
        mask = roots->module_index_capacity - 1;
        at = hash & mask;
        while (roots->module_index[at]) at = (at + 1) & mask;
    }
    if (roots->module_members == roots->module_member_capacity) {
        EffectModuleMember *members = xir_compile_array_grow(build->memory, roots->module_member,
            roots->module_members, sizeof(*members), &roots->module_member_capacity, &build->status);
        if (!members) return false;
        roots->module_member = members;
    }
    uint32_t member = roots->module_members++;
    roots->module_member[member] = (EffectModuleMember){node, identity,
        roots->node[node].module_sets[property], function, instruction, kind, property};
    roots->node[node].module_sets[property] = member;
    roots->module_index[at] = member + 1;
    return true;
}

static bool effect_module_seed(EffectCheckBuild *build, uint32_t node, uint8_t property,
    uint8_t kind, uint32_t identity, uint32_t instruction) {
    EffectCheckedRoots *roots = build->roots;
    if (roots->module_seeds == roots->module_seed_capacity) {
        EffectModuleSeed *seeds = xir_compile_array_grow(build->memory, roots->module_seed,
            roots->module_seeds, sizeof(*seeds), &roots->module_seed_capacity, &build->status);
        if (!seeds) return false;
        roots->module_seed = seeds;
    }
    uint32_t seed = roots->module_seeds++;
    roots->module_seed[seed] = (EffectModuleSeed){identity, roots->node[node].module_seeds,
        instruction, kind, property};
    roots->node[node].module_seeds = seed;
    return true;
}

static void effect_module_reset(EffectCheckedRoots *roots) {
    /* New nodes have empty sets. Only previous members can have installed heads. */
    for (uint32_t m = 0; m < roots->module_members; ++m) {
        const EffectModuleMember *member = &roots->module_member[m];
        if (member->next == UINT32_MAX) roots->node[member->node].module_sets[member->property] = UINT32_MAX;
    }
    roots->module_members = 0;
    if (roots->module_index_capacity)
        memset(roots->module_index, 0, (size_t)roots->module_index_capacity * sizeof(*roots->module_index));
}

static bool effect_module_merge(EffectCheckBuild *build, uint32_t target, uint8_t property,
    uint32_t source, uint8_t source_property) {
    bool changed = false;
    for (uint32_t m = build->roots->node[source].module_sets[source_property]; m != UINT32_MAX;) {
        EffectModuleMember member = build->roots->module_member[m];
        changed |= effect_module_add(build, target, property, member.kind, member.identity,
            member.function, member.instruction);
        m = member.next;
    }
    return changed;
}

static bool effect_module_nominal(const XrXirNominalTable *table, uint32_t declaration,
    uint32_t *parent, uint32_t *fields) {
    if (!table || declaration >= table->count) return false;
    if (table->declarations) {
        *parent = table->declarations[declaration].parent;
        *fields = table->declarations[declaration].field_count;
    } else if (table->identities) {
        *parent = table->identities[declaration].parent;
        *fields = table->identities[declaration].field_count;
    } else {
        return false;
    }
    return true;
}

/* A subclass repeats its ancestors' fields as a prefix, so one field keeps one
 * identity whichever class reaches it: the oldest ancestor whose fields still
 * cover the ordinal declares it. An identity that does not pack is ANY. */
static uint32_t effect_module_field(const XrXirNominalTable *table, uint32_t declaration, uint32_t ordinal) {
    uint32_t parent = 0, fields = 0;
    if (!effect_module_nominal(table, declaration, &parent, &fields) || ordinal >= fields) return XIR_CLASS_FIELD_ANY;
    for (uint32_t depth = 0; parent && depth < table->count; ++depth) {
        uint32_t above = 0, above_fields = 0;
        if (!effect_module_nominal(table, parent - 1, &above, &above_fields)) return XIR_CLASS_FIELD_ANY;
        if (above_fields <= ordinal) break;
        declaration = parent - 1;
        parent = above;
    }
    if (declaration >= (1u << (32u - XIR_CLASS_FIELD_BITS)) - 1u || ordinal >= (1u << XIR_CLASS_FIELD_BITS)) return XIR_CLASS_FIELD_ANY;
    return declaration << XIR_CLASS_FIELD_BITS | ordinal;
}

XR_FUNC uint32_t xir_class_field_identity(const XrXirTypes *types, XrXirType container, uint32_t ordinal) {
    const XrXirTypeNode *node = xr_xir_type_node(types, container);
    return node && node->kind == XR_XIR_TYPE_NOMINAL ? effect_module_field(types->nominals, node->nominal.declaration, ordinal) :
        XIR_CLASS_FIELD_ANY;
}

XR_FUNC bool xir_class_field_access(const XrXirTypes *types, const XrXirFunction *body,
    const XrXirInstruction *op, uint32_t *field) {
    if (op->op != XR_XIR_CLASS_GET && op->op != XR_XIR_CLASS_SET && op->op != XR_XIR_FIELD_PLACE) return false;
    if (op->args[0] >= (uint64_t)body->parameter_count + body->instruction_count || op->immediate < 0)
        return false;
    XrXirType container = xr_xir_place_type(types, body, op->args[0]);
    if (!xr_xir_type_is_class(types, container)) return false;
    *field = op->immediate > UINT32_MAX ? XIR_CLASS_FIELD_ANY :
        xir_class_field_identity(types, container, (uint32_t)op->immediate);
    return true;
}

static bool effect_module_first_operand(const XrXirFunction *body, const XrXirInstruction *op,
    uint32_t *value) {
    if (!xr_xir_op_uses_operand_table(op->op)) {
        *value = op->args[0];
        return true;
    }
    if (!op->args[1] || op->args[0] >= body->operand_count) return false;
    *value = body->operands[op->args[0]];
    return true;
}

/* No call changes a field that keeps its value, and the class keeps every two
 * uses of a guarded field apart, so a loan of one of these conflicts with none. */
static bool effect_module_field_settled(const XrXirTypes *types, const XrXirFunction *body, const XrXirInstruction *op) {
    const XrXirTypeNode *node = xr_xir_type_node(types, xr_xir_place_type(types, body, op->args[0]));
    const XrXirNominalTable *table = types->nominals;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !table || node->nominal.declaration >= table->count) return false;
    const XrXirNominalDeclaration *d = table->declarations ? &table->declarations[node->nominal.declaration] : NULL;
    const XrXirNominalIdentity *identity = d || !table->identities ? NULL : &table->identities[node->nominal.declaration];
    if (op->immediate < 0 || op->immediate >= (d ? d->field_count : identity ? identity->field_count : 0)) return false;
    const uint32_t flags = d ? d->fields[op->immediate].flags : identity->fields[op->immediate].flags;
    return !(flags & XR_XIR_FIELD_MUTABLE) || xr_xir_field_guarded(d ? d->flags : identity->flags, flags);
}

/* A path crosses at most the class object at its root, so the first class
 * field met walking back from a place or a view is the one with the storage. */
XR_FUNC bool xir_class_field_root(const XrXirTypes *types, const XrXirFunction *body,
    uint32_t value, uint32_t *field) {
    for (uint32_t steps = 0; steps <= body->instruction_count; ++steps) {
        if (value < body->parameter_count || value - body->parameter_count >= body->instruction_count)
            return false;
        const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
        if (xir_class_field_access(types, body, op, field))
            return op->op == XR_XIR_FIELD_PLACE && !effect_module_field_settled(types, body, op);
        switch (op->op) {
        case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE: case XR_XIR_PLACE_BORROW:
        case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_RANGE_BORROW:
        case XR_XIR_PLACE_LOAN: case XR_XIR_LOAN_PLACE:
            if (!effect_module_first_operand(body, op, &value)) return false;
            break;
        default:
            return false;
        }
    }
    return false;
}

/* A ref argument reaches the callee as a Cell projection or as a place. */
static bool effect_module_loan_operand(const XrXirTypes *types, const XrXirFunction *body, uint32_t operand) {
    return xr_xir_type_is_cell(types, xr_xir_operand_type(body, operand)) ||
        xr_xir_place_kind(body, operand) != XR_XIR_PLACE_NONE;
}

static bool effect_module_borrow_op(XrXirOp op) {
    return op == XR_XIR_CALL || op == XR_XIR_INVOKE || op == XR_XIR_CALL_INDIRECT ||
        op == XR_XIR_INVOKE_INDIRECT || xr_xir_op_is_requirement(op);
}

XR_FUNC uint32_t xir_storage_root(const XrXirTypes *types, const XrXirFunction *body, uint32_t value) {
    for (uint32_t steps = 0; steps <= body->instruction_count; ++steps) {
        if (value < body->parameter_count || value - body->parameter_count >= body->instruction_count) return value;
        const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
        switch (op->op) {
        case XR_XIR_FIELD_PLACE:
            if (op->args[0] >= (uint64_t)body->parameter_count + body->instruction_count ||
                xr_xir_type_is_class(types, xr_xir_place_type(types, body, op->args[0]))) return UINT32_MAX;
            value = op->args[0];
            break;
        case XR_XIR_PLACE_BORROW: case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE:
        case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_RANGE_BORROW:
        case XR_XIR_PLACE_LOAN: case XR_XIR_LOAN_PLACE:
            if (!effect_module_first_operand(body, op, &value)) return UINT32_MAX;
            break;
        default:
            return xr_xir_place_is_binding(xr_xir_place_op_kind(op->op)) ? value : UINT32_MAX;
        }
    }
    return UINT32_MAX;
}

XR_FUNC bool xir_module_slot_root(const XrXirModule *module, const XrXirFunction *body, uint32_t value,
    uint32_t *slot) {
    const XrXirDeclarations *declarations = module ? module->declarations : NULL;
    if (!body || !slot || !declarations || !declarations->slots) return false;
    const uint32_t root = xir_storage_root(module->types, body, value);
    if (xr_xir_place_kind(body, root) != XR_XIR_PLACE_SLOT) return false;
    const int64_t index = body->instructions[root - body->parameter_count].immediate;
    if (index < 0 || (uint64_t)index >= declarations->slot_count || !declarations->slots[index].mutable) return false;
    *slot = (uint32_t)index;
    return true;
}

/* How many of the leading operands of OP are captures of the function that it names. */
static uint32_t effect_module_captures(const EffectCheckedRoots *roots, const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_REF && op->op != XR_XIR_GENERATOR_NEW && op->op != XR_XIR_CALL && op->op != XR_XIR_INVOKE)
        return 0;
    return op->immediate >= 0 && (uint64_t)op->immediate < roots->functions ?
        roots->function[op->immediate].capture_count : 0;
}

/* A variable of this function that a closure captures has a term of its own,
 * and so has a variable of the caller that this function has with `ref`. */
static bool effect_module_variables(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    const XrXirFunction *body = &build->module->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    const EffectCheckFunction row = build->roots->function[f];
    const uint32_t captures = effect_module_captures(build->roots, op);
    for (uint32_t a = 0; a < captures && a < op->args[1] && op->args[0] + a < body->operand_count; ++a) {
        const uint32_t binding = xr_xir_borrowed_binding(body, body->operands[op->args[0] + a]);
        const bool lent = binding >= row.capture_count && binding < body->parameter_count &&
            xr_xir_type_is_cell(build->module->types, body->parameters[binding]);
        if ((lent || xr_xir_place_kind(body, binding) == XR_XIR_PLACE_LOCAL) &&
            !effect_module_seed(build, row.first + binding, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_VARIABLE, binding, i))
            return false;
    }
    return true;
}

/* Whether a value of TYPE can lead to an object. A function and an Iterator say
 * by their own terms what they hold. */
static bool effect_module_object_type(const XrXirTypes *types, XrXirType type) {
    return !xir_type_plain(type) && type != XR_XIR_JSON_VALUE && type != XR_XIR_BUFFER_STORAGE && type != XR_XIR_NEVER &&
        !xr_xir_held_signature(types, type) && !effect_iterator_type(types, type);
}

/* A function value or an Iterator goes on with what it was given when it was made. */
static bool effect_module_held_objects(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    const XrXirFunction *body = &build->module->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    const bool method = op->op == XR_XIR_CLASS_METHOD_REF;
    if (!method && op->op != XR_XIR_FUNCTION_REF && op->op != XR_XIR_GENERATOR_NEW) return true;
    const EffectCheckFunction row = build->roots->function[f];
    for (uint32_t a = 0; a < (method ? 1u : op->args[1]) && (method || op->args[0] + a < body->operand_count); ++a) {
        const XrXirType type = xr_xir_place_type(build->module->types, body, method ? op->args[0] : body->operands[op->args[0] + a]);
        if (effect_module_object_type(build->module->types, type) &&
            !effect_module_seed(build, row.first + row.parameters + i, EFFECT_MODULE_ACCESS, EFFECT_MODULE_OBJECT, (uint32_t) type, i))
            return false;
    }
    return true;
}

/* Instructions that only read the storage their operands denote, and the
 * projections whose result stands for that storage further on. Every other
 * instruction given module storage is taken to write it. */
static bool effect_module_storage_read_only(XrXirOp op) {
    switch (op) {
    case XR_XIR_PLACE_READ: case XR_XIR_ARRAY_GET: case XR_XIR_ARRAY_LEN:
    case XR_XIR_ARRAY_CAPACITY: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN:
    case XR_XIR_FIXED_ARRAY_UPDATE:
    case XR_XIR_MAP_GET: case XR_XIR_MAP_INDEX: case XR_XIR_HASH_KEYS:
    case XR_XIR_HASH_VALUES: case XR_XIR_HASH_CONTAINS: case XR_XIR_HASH_LEN: case XR_XIR_HASH_KEY_AT:
    case XR_XIR_MAP_VALUE_AT:
    case XR_XIR_RANGE_COPY: case XR_XIR_BORROW_END: case XR_XIR_RELEASE:
    case XR_XIR_PLACE_BORROW: case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE:
    case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_RANGE_BORROW:
    case XR_XIR_PLACE_LOAN: case XR_XIR_LOAN_PLACE: case XR_XIR_LOAN_OWNER:
        return true;
    case XR_XIR_JSON_NULL: case XR_XIR_JSON_VALUE_INJECT:
    case XR_XIR_DATA_UNION_IS: case XR_XIR_DATA_UNION_GET:
    case XR_XIR_I64_TRY_PARSE: case XR_XIR_BOOL_TRY_PARSE: return true;
    default: return false;
    }
}

/* Seeds the module bindings that a function may write in its own body. A Cell,
 * place or MutSlice handed to a call may be written by the callee, so the
 * caller records that write itself; this covers native callees and forwarded
 * ref parameters without per-parameter summaries. A Slice argument is a read,
 * and so is an object: the callee names what it writes. */
static bool effect_module_write_seeds(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    const XrXirModule *module = build->module;
    const XrXirFunction *body = &module->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    const XrXirTypeNode *made = xr_xir_type_node(module->types, op->type);
    /* A writable view makes the storage its own before the first write. */
    bool detaches = op->op == XR_XIR_RANGE_BORROW && made && made->kind == XR_XIR_TYPE_MUT_SLICE;
    if (op->op >= XR_XIR_OP_COUNT || (effect_module_storage_read_only(op->op) && !detaches)) return true;
    if (op->op == XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(module->types, op->type)) return true;
    bool table = xr_xir_op_uses_operand_table(op->op), call = effect_module_borrow_op(op->op);
    uint32_t count = table ? op->args[1] : xr_xir_op_shapes[op->op].operands;
    if (table && (op->args[0] > body->operand_count || count > body->operand_count - op->args[0])) return true;
    if (!table && count > sizeof(op->args) / sizeof(op->args[0])) count = sizeof(op->args) / sizeof(op->args[0]);
    const uint32_t root = build->roots->function[f].root, shared = build->roots->function[f].capture_count;
    const uint32_t captures = effect_module_captures(build->roots, op);
    for (uint32_t a = 0; a < count; ++a) {
        if (op->op == XR_XIR_PHI && !(a % 2)) continue; /* The block that the next value comes from. */
        uint32_t operand = table ? body->operands[op->args[0] + a] : op->args[a], slot = UINT32_MAX;
        if (call) {
            const XrXirTypeNode *type = xr_xir_type_node(module->types, xr_xir_operand_type(body, operand));
            if (type && type->kind == XR_XIR_TYPE_SLICE) continue;
        }
        if (xir_module_slot_root(module, body, operand, &slot) &&
            !effect_module_seed(build, root, EFFECT_MODULE_WRITE, EFFECT_MODULE_SLOT, slot, i)) return false;
        /* A closure of this closure says itself what it does with the variable. */
        const uint32_t variable = shared && a >= captures ? xir_storage_root(module->types, body, operand) : UINT32_MAX;
        if (variable < shared && xr_xir_type_is_cell(module->types, body->parameters[variable]) &&
            !effect_module_seed(build, root, EFFECT_MODULE_WRITE, EFFECT_MODULE_CAPTURE, variable, i)) return false;
    }
    return true;
}

/* A sendable function neither holds a variable nor runs code that uses one.
 * Any other function type leaves open which variables a value of it uses. */
static bool effect_module_open_type(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *signature = xr_xir_held_signature(types, type);
    return signature && !(signature->flags & XR_XIR_CALLABLE_SENDABLE);
}

/* Whether the function that NODE stands for, or that a contents node holds,
 * may use variables that this body cannot name. */
static bool effect_module_unknown(const EffectCheckedRoots *roots, const XrXirTypes *types, uint32_t node) {
    const EffectCheckFunction *row = &roots->function[roots->node[node].function];
    if (!roots->node[node].contents_value) return effect_module_open_type(types, roots->node[node].type);
    const EffectCheckNode *holder = &roots->node[node == row->result_contents ? row->result : row->first + node - row->contents];
    return effect_module_open_type(types, holder->cell ? holder->payload : xr_xir_array_element(types, holder->type));
}

static bool effect_module_requirement_unknown(const XrXirTypes *types, EffectCheckPending pending) {
    const XrXirInterfaceTable *table = types ? types->interfaces : NULL;
    return !table || pending.selector >= table->count ||
        pending.member >= table->declarations[pending.selector].method_count ||
        effect_module_open_type(types, table->declarations[pending.selector].methods[pending.member].signature);
}

/* A function value read from the storage of a module or an object may be whatever was last stored
 * there, so only its type says what it can use. */
static bool effect_module_stored_callable(EffectCheckBuild *build, const EffectCheckNode *node) {
    if (node->module_sets[EFFECT_MODULE_ORIGIN] == UINT32_MAX) return false;
    if (!effect_module_open_type(effect_check_types_read(build), node->type)) return false;
    for (uint32_t m = node->module_sets[EFFECT_MODULE_ORIGIN]; m != UINT32_MAX; m = build->roots->module_member[m].next)
        if (build->roots->module_member[m].kind == EFFECT_MODULE_SLOT ||
            build->roots->module_member[m].kind == EFFECT_MODULE_FIELD) return true;
    return false;
}

/* Unknown code may read and write any binding. */
static bool effect_module_add_unknown(EffectCheckBuild *build, uint32_t node, uint32_t function,
    uint32_t instruction) {
    bool changed = effect_module_add(build, node, EFFECT_MODULE_ACCESS, EFFECT_MODULE_UNKNOWN, 0,
        function, instruction);
    return effect_module_add(build, node, EFFECT_MODULE_WRITE, EFFECT_MODULE_UNKNOWN, 0,
        function, instruction) || changed;
}

/* Running `source` touches what running it was found to touch. */
static bool effect_module_merge_run(EffectCheckBuild *build, uint32_t target, uint32_t source) {
    bool changed = effect_module_merge(build, target, EFFECT_MODULE_ACCESS, source, EFFECT_MODULE_ACCESS);
    return effect_module_merge(build, target, EFFECT_MODULE_WRITE, source, EFFECT_MODULE_WRITE) || changed;
}

static bool effect_module_execute(EffectCheckBuild *build, uint32_t output, uint32_t source,
    uint32_t instruction) {
    const EffectCheckNode *node = &build->roots->node[source];
    if (node->erased || node->callable_opaque)
        return effect_module_unknown(build->roots, effect_check_types_read(build), source) &&
            effect_module_add_unknown(build, output, node->function, instruction);
    return effect_module_merge_run(build, output, source);
}

static bool effect_module_apply(EffectCheckBuild *build, uint32_t output, EffectCheckCall call) {
    EffectCheckedRoots *roots = build->roots;
    EffectCheckFunction callee = roots->function[roots->node[call.target].function];
    bool origin = call.target == callee.result &&
        effect_module_view_type(effect_check_types_read(build), roots->node[call.target].type);
    if (call.fixed_effects && !origin) return false;
    bool changed = false;
    for (uint8_t property = origin ? EFFECT_MODULE_ORIGIN : EFFECT_MODULE_ACCESS;
        property <= (origin ? EFFECT_MODULE_ORIGIN : EFFECT_MODULE_WRITE); property += 2) {
        for (uint32_t m = roots->node[call.target].module_sets[property]; m != UINT32_MAX;) {
            EffectModuleMember member = roots->module_member[m];
            m = member.next;
            if (member.kind == EFFECT_MODULE_VARIABLE) continue;
            if (member.kind == EFFECT_MODULE_REPLACED) {
                changed |= effect_release_passed(build, output, property, call, member.identity, member);
            } else if (member.kind == EFFECT_MODULE_CALLBACK || member.kind == EFFECT_MODULE_CAPTURE ||
                member.kind == EFFECT_MODULE_PARAMETER) {
                uint32_t parameter = member.identity;
                if (parameter < call.count) {
                    uint32_t actual = roots->argument[call.first + parameter];
                    changed |= effect_module_merge(build, output, property, actual,
                        member.kind == EFFECT_MODULE_CALLBACK ? property : EFFECT_MODULE_ORIGIN);
                } else if (origin) {
                    changed |= effect_module_add(build, output, EFFECT_MODULE_ORIGIN,
                        EFFECT_MODULE_UNKNOWN, 0, callee.declaration, call.instruction);
                } else if (call.protocol == 1 && parameter < callee.parameters &&
                    effect_module_unknown(roots, effect_check_types_read(build), callee.first + parameter)) {
                    changed |= effect_module_add(build, output, property,
                        EFFECT_MODULE_UNKNOWN, 0, callee.declaration, call.instruction);
                }
            } else {
                changed |= effect_module_add(build, output, property, member.kind,
                    member.identity, member.function, member.instruction);
            }
        }
    }
    return changed;
}

static bool effect_module_evaluate(EffectCheckBuild *build, uint32_t id, bool initial) {
    EffectCheckedRoots *roots = build->roots;
    if (!roots->module_access) return false;
    EffectCheckNode node = roots->node[id];
    EffectCheckFunction function = roots->function[node.function];
    bool erased = node.erased;
    bool changed = false;
    for (uint32_t s = initial ? node.module_seeds : UINT32_MAX; s != UINT32_MAX; s = roots->module_seed[s].next) {
        EffectModuleSeed seed = roots->module_seed[s];
        changed |= effect_module_add(build, id, seed.property, seed.kind, seed.identity,
            function.declaration, seed.instruction);
    }
    /* Formal terms and unknown bounds are fixed within a closure. Call edges
     * can still gain origins on a later visit. */
    bool parameter = id >= function.first && id - function.first < function.parameters;
    bool capture = !erased && parameter && id - function.first < function.capture_count && node.cell;
    if (initial && erased) {
        if (effect_module_unknown(roots, effect_check_types_read(build), id))
            changed |= effect_module_add_unknown(build, id, function.declaration, UINT32_MAX);
    } else if (initial && parameter) {
        uint32_t p = id - function.first;
        if (node.callable_input || effect_iterator_type(effect_check_types_read(build), node.type)) {
            changed |= effect_module_add(build, id, EFFECT_MODULE_ACCESS, EFFECT_MODULE_CALLBACK,
                p, function.declaration, UINT32_MAX);
            changed |= effect_module_add(build, id, EFFECT_MODULE_WRITE, EFFECT_MODULE_CALLBACK,
                p, function.declaration, UINT32_MAX);
        }
        /* What is borrowed from a ref parameter comes from what the caller lent. */
        const bool lent = !erased && node.cell && p >= function.capture_count;
        if (capture || lent || effect_module_view_type(effect_check_types_read(build), node.type))
            changed |= effect_module_add(build, id, EFFECT_MODULE_ORIGIN,
                p < function.capture_count ? EFFECT_MODULE_CAPTURE : EFFECT_MODULE_PARAMETER,
                p, function.declaration, UINT32_MAX);
    } else if (initial && !node.nothing &&
        (node.callable_opaque || (node.aliases == UINT32_MAX && node.calls == UINT32_MAX)) &&
        effect_module_unknown(roots, effect_check_types_read(build), id)) {
        changed |= effect_module_add_unknown(build, id, function.declaration, UINT32_MAX);
    }
    if (initial && id >= function.first + function.parameters && node.aliases == UINT32_MAX &&
        node.calls == UINT32_MAX && (id < function.first + function.values || id == function.result) &&
        effect_module_view_type(effect_check_types_read(build), node.type))
        changed |= effect_module_add(build, id, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_UNKNOWN,
            0, function.declaration, UINT32_MAX);
    for (uint32_t a = node.aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        EffectCheckAlias alias = roots->alias[a];
        if (!erased && (alias.module_transfer & EFFECT_MODULE_TRANSFER_ACCESS))
            changed |= effect_module_merge_run(build, id, alias.source);
        if (alias.module_transfer & EFFECT_MODULE_TRANSFER_ORIGIN)
            changed |= effect_module_merge(build, id, EFFECT_MODULE_ORIGIN, alias.source, EFFECT_MODULE_ORIGIN);
        if (alias.module_transfer & EFFECT_MODULE_TRANSFER_EXECUTE)
            changed |= effect_module_execute(build, id, alias.source, alias.instruction);
        if (!erased && (alias.module_transfer & EFFECT_MODULE_TRANSFER_END))
            changed |= effect_release_ends(build, id, alias.source, alias.instruction);
    }
    for (uint32_t c = node.calls; !erased && c != UINT32_MAX; c = roots->call[c].next)
        changed |= effect_module_apply(build, id, roots->call[c]);
    if (!erased && effect_module_stored_callable(build, &roots->node[id]))
        changed |= effect_module_add_unknown(build, id, function.declaration, UINT32_MAX);
    if (initial && id == function.root) {
        for (uint32_t p = 0; p < function.capture_count; ++p)
            if (roots->node[function.first + p].cell)
                changed |= effect_module_add(build, id, EFFECT_MODULE_ACCESS, EFFECT_MODULE_CAPTURE, p,
                    function.declaration, UINT32_MAX);
        for (uint32_t p = 0; p < function.pending_count; ++p) {
            EffectCheckPending pending = roots->pending[function.pending_first + p];
            if (effect_check_pending_bound(&pending)) continue;
            if (pending.kind != EFFECT_CHECK_HIGHER_ORDER && pending.kind != EFFECT_CHECK_REQUIREMENT) continue;
            if (pending.kind == EFFECT_CHECK_REQUIREMENT &&
                !effect_module_requirement_unknown(effect_check_types_read(build), pending)) continue;
            changed |= effect_module_add_unknown(build, id, function.declaration, pending.instruction);
            break;
        }
    }
    return changed;
}

static bool effect_module_origin_link(EffectCheckBuild *build, uint32_t target, uint32_t source) {
    if (source == UINT32_MAX || !effect_check_alias(build, target, source)) return false;
    EffectCheckAlias *alias = &build->roots->alias[build->roots->node[target].aliases];
    alias->module_transfer = EFFECT_MODULE_TRANSFER_ORIGIN;
    alias->suspension = alias->callable_origin = false;
    return true;
}

/* The view that INSTRUCTION gives may borrow from any object that a value of
 * TYPE leads to. The fields that can have such storage are its origins. What a
 * type parameter stands for is not known here, so there it can be any field. */
static bool effect_module_lent_objects(EffectCheckBuild *build, uint32_t value, XrXirType type, XrXirType view,
    uint32_t instruction) {
    const XrXirTypes *types = build->module->types;
    if (xr_xir_type_span(types, type))
        return effect_module_seed(build, value, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_FIELD, XIR_CLASS_FIELD_ANY, instruction);
    const XrXirNominalTable *table = types->nominals;
    const XrXirTypeNode *shape = xr_xir_type_node(types, view);
    if (!table || !shape) return true;
    XirTypeReach *reach = xir_type_reach(build->memory, types, build->roots->reach, &build->status);
    for (uint32_t d = 0; reach && d < table->count; ++d) {
        const XrXirNominalDeclaration *declaration = table->declarations ? &table->declarations[d] : NULL;
        const XrXirNominalIdentity *identity = declaration || !table->identities ? NULL : &table->identities[d];
        if (!declaration && !identity) return true;
        if ((declaration ? declaration->kind : identity->kind) != XR_XIR_NOMINAL_CLASS ||
            !xir_type_reaches(reach, (XirReachTarget) {.declaration = d}, type)) continue;
        const uint32_t count = declaration ? declaration->field_count : identity->field_count;
        for (uint32_t n = 0; n < count; ++n) {
            if (declaration && !xir_type_reaches(reach, (XirReachTarget) {.declaration = UINT32_MAX,
                .element = shape->element}, declaration->fields[n].type)) continue;
            if (!effect_module_seed(build, value, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_FIELD,
                effect_module_field(table, d, n), instruction)) return false;
        }
    }
    return reach != NULL;
}

static const uint8_t *effect_module_view_flags(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    const XrXirTypes *types = build->module->types;
    if (roots->view_flags && roots->view_types == types->count) return roots->view_flags;
    xr_compile_resources_free(roots->view_flags);
    roots->view_flags = NULL;
    build->status = xir_compile_view_static_flags_new(build->memory, types, &roots->view_flags);
    roots->view_types = types->count;
    return build->status == XR_XIR_OK ? roots->view_flags : NULL;
}

/* The value that the view which CALL gives borrows from, or UINT32_MAX. */
static bool effect_module_call_lender(EffectCheckBuild *build, const XrXirFunction *body, const XrXirInstruction *call,
    uint32_t *value) {
    *value = UINT32_MAX;
    const uint8_t *flags = effect_module_view_flags(build);
    if (!flags) return false;
    if (call->op == XR_XIR_CALL || call->op == XR_XIR_INVOKE) {
        const uint32_t source = xir_function_view_lender(build->module, flags, (uint32_t) call->immediate);
        if (source < call->args[1]) *value = body->operands[call->args[0] + source];
        return true;
    }
    build->status = xir_view_lending_value(build->module, flags, body, call, value);
    if (*value == XR_XIR_VIEW_UNBOUND) *value = UINT32_MAX;
    return build->status == XR_XIR_OK;
}

/* A view that a call gives borrows from the place that the call was given. A
 * call that does not name one function says no more, so any object behind that
 * place counts too. */
static bool effect_module_called_view(EffectCheckBuild *build, uint32_t f, uint32_t i, uint32_t value) {
    const XrXirTypes *types = build->module->types;
    const XrXirFunction *body = &build->module->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    const XrXirInstruction *call = op->op == XR_XIR_INVOKE_RESULT ? &body->instructions[op->immediate] : op;
    const bool open = call->op == XR_XIR_CALL_INDIRECT || call->op == XR_XIR_INVOKE_INDIRECT || xr_xir_op_is_requirement(call->op);
    if ((call->op != XR_XIR_CALL && call->op != XR_XIR_INVOKE && !open) || !effect_module_view_type(types, op->type))
        return true;
    uint32_t lent = UINT32_MAX;
    if (!effect_module_call_lender(build, body, call, &lent)) return false;
    if (lent == UINT32_MAX) return true;
    const XrXirType type = xr_xir_operand_type(body, lent);
    return effect_module_origin_link(build, value, effect_check_value(build, f, lent)) &&
        (!open || effect_module_view_type(types, type) ||
            effect_module_lent_objects(build, value, xr_xir_type_is_cell(types, type) ? xr_xir_cell_element(types, type) : type,
                op->type, i));
}

/* A value without identity that a method reads may lend a part of itself. The part is
 * there as long as the place that the value was read from. */
static bool effect_module_read_part(EffectCheckBuild *build, uint32_t f, uint32_t i, uint32_t value) {
    const XrXirTypes *types = build->module->types;
    const XrXirFunction *body = &build->module->functions[f];
    const XrXirInstruction *op = &body->instructions[i];
    if (!xir_view_part_of_place(types, op->type)) return true;
    uint32_t field = XIR_CLASS_FIELD_NONE;
    switch (op->op) {
    case XR_XIR_CLASS_GET:
        return !xir_class_field_access(types, body, op, &field) || effect_module_field_settled(types, body, op) ||
            effect_module_seed(build, value, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_FIELD, field, i);
    case XR_XIR_STRUCT_GET: case XR_XIR_ARRAY_GET: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_MAP_GET:
        return effect_module_origin_link(build, value, effect_check_value(build, f, op->args[0]));
    default: return true;
    }
}

static bool effect_module_instruction(EffectCheckBuild *build, uint32_t f, uint32_t i) {
    EffectCheckedRoots *roots = build->roots;
    if (!roots->module_access) return true;
    const XrXirInstruction *op = &build->module->functions[f].instructions[i];
    EffectCheckFunction function = roots->function[f];
    uint32_t value = function.first + function.parameters + i;
    if (op->op == XR_XIR_SLOT_PLACE) {
        const XrXirDeclarations *declarations = build->module->declarations;
        if (op->immediate < 0 || (uint64_t)op->immediate >= declarations->slot_count) {
            build->status = XR_XIR_BAD_STRUCTURE;
            return false;
        }
        uint32_t slot = (uint32_t)op->immediate;
        if (!declarations->slots[slot].mutable)
            return !effect_module_object_type(build->module->types, declarations->slots[slot].type) ||
                effect_module_seed(build, function.root, EFFECT_MODULE_ACCESS, EFFECT_MODULE_CONSTANT, slot, i);
        if (!effect_module_seed(build, function.root, EFFECT_MODULE_ACCESS, EFFECT_MODULE_SLOT, slot, i) ||
            !effect_module_seed(build, value, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_SLOT, slot, i)) return false;
    }
    if (!effect_module_variables(build, f, i) || !effect_module_held_objects(build, f, i) ||
        !effect_module_write_seeds(build, f, i) || !effect_module_called_view(build, f, i, value) ||
        !effect_module_read_part(build, f, i, value)) return false;
    if (op->op == XR_XIR_RANGE_BORROW || op->op == XR_XIR_PLACE_LOAN) {
        uint32_t lent = 0;
        if (!effect_module_first_operand(&build->module->functions[f], op, &lent)) {
            build->status = XR_XIR_BAD_STRUCTURE;
            return false;
        }
        uint32_t source = effect_check_value(build, f, lent);
        if (!effect_module_origin_link(build, value, source)) return false;
    }
    if (op->op == XR_XIR_RETURN &&
        effect_module_view_type(effect_check_types_read(build), build->module->functions[f].result)) {
        uint32_t source = effect_check_value(build, f, op->args[0]);
        if (!effect_module_origin_link(build, function.result, source)) return false;
    }
    /* The object has the storage of its field, wherever the object came from. */
    uint32_t field = XIR_CLASS_FIELD_NONE;
    const bool stored = op->op == XR_XIR_FIELD_PLACE &&
        xir_class_field_access(build->module->types, &build->module->functions[f], op, &field);
    if (stored && !effect_module_field_settled(build->module->types, &build->module->functions[f], op) &&
        !effect_module_seed(build, value, EFFECT_MODULE_ORIGIN, EFFECT_MODULE_FIELD, field, i)) return false;
    if (xr_xir_op_is_projection(op->op) || op->op == XR_XIR_OBJECT_PLACE ||
        op->op == XR_XIR_PLACE_TAKE || op->op == XR_XIR_PLACE_READ) {
        uint32_t source = effect_check_value(build, f, op->args[0]);
        if (source == UINT32_MAX || !effect_check_alias(build, value, source)) return false;
        roots->alias[roots->node[value].aliases].module_transfer = stored ? 0 : EFFECT_MODULE_TRANSFER_ORIGIN;
        roots->alias[roots->node[value].aliases].suspension = false;
        roots->alias[roots->node[value].aliases].callable_origin = false;
    }
    return true;
}
