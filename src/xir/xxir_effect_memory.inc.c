/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_memory.inc.c - What must never take memory
 *
 * KEY CONCEPT:
 *   `@strict(alloc)` says that no call of a function takes memory from the
 *   allocator. A formula has the shape of the one for waits: whether a call
 *   takes memory whatever its caller passes, and a bit for each callback that
 *   it runs. Only what a promise reaches gets a formula, so a program without
 *   one pays nothing. A wait takes memory as well, so a function that keeps
 *   the promise never waits, and the check for waits asks that of it.
 *   An override keeps the promise of the method that it overrides. A call of a
 *   function with the promise adds nothing, because the function answers for
 *   itself. Ending a value gives memory back. A panic and the growth of a
 *   stack are not part of the promise.
 */

/* What the uses of a function value or an error that an instruction makes ask of it. */
enum {
    EFFECT_MEMORY_PASSED = 1u, /* A function value goes somewhere else than into a call of itself. */
    EFFECT_MEMORY_KEPT = 2u,   /* Something else than a call that borrows it gets a function value. An error is needed as an `Error`. */
    EFFECT_MEMORY_THROWN = 4u  /* An error ends the function. */
};

/* A function that an operation runs without a call in the code. */
typedef struct EffectMemoryCallee {
    uint32_t root, instruction, next;
} EffectMemoryCallee;

typedef struct EffectMemory {
    EffectCheckBuild *build;
    /* For each function that a promise reaches, one row for each node. */
    uint64_t **rows;
    /* One such row: the callbacks that must never take memory. */
    uint64_t **requires;
    uint8_t **uses;   /* For each declaration, what is known of the values that its instructions make. */
    uint8_t *promised; /* For each declaration: 1 without the promise, 2 with it, 0 not known yet. */
    uint32_t *callee; /* For each function, the first of its CALLEES. */
    uint8_t *cause;   /* For each node, the XirMemoryCause of what it does itself. */
    uint32_t *site;   /* The instruction of the cause. */
    uint8_t *state;   /* For each node, EFFECT_MEMORY_REACHED or EFFECT_MEMORY_DISPATCH. */
    uint8_t *linked;  /* For each alias, whether the targets of its call have rows of their own. */
    uint32_t *queue;
    EffectMemoryCallee *callees;
    uint32_t callee_count, callee_capacity;
} EffectMemory;

enum {
    EFFECT_MEMORY_REACHED = 1u,
    EFFECT_MEMORY_DISPATCH = 2u /* A method with the promise, whichever override of it runs. */
};

static bool effect_memory_ok(const EffectMemory *memory) { return memory->build->status == XR_XIR_OK; }

static const XrXirFunction *effect_memory_body(const EffectMemory *memory, uint32_t f) {
    return &memory->build->module->functions[memory->build->roots->function[f].declaration];
}

/* A type of the body, as the instance F of it has it. */
static XrXirType effect_memory_type(EffectMemory *memory, uint32_t f, XrXirType type) {
    return effect_check_substitute(memory->build, f, type, &type) ? type : XR_XIR_UNIT;
}

/* Whether DECLARATION, or a method that it overrides, is declared never to take memory. */
static bool effect_memory_promised(EffectMemory *memory, uint32_t declaration) {
    EffectCheckBuild *build = memory->build;
    const XrXirModule *module = build->module;
    uint32_t method = declaration;
    while (!memory->promised[declaration]) {
        const uint32_t promises = module->declarations->functions[method].promises;
        uint32_t base = UINT32_MAX;
        if ((promises & XR_XIR_FUNCTION_OVERRIDE) && !(promises & XR_XIR_FUNCTION_NO_ALLOC)) {
            build->status = xir_compile_class_method_index_prepare(build->memory, module, &build->class_methods, build->control);
            if (build->status == XR_XIR_OK)
                build->status = xir_compile_class_method_overridden(module, &build->class_methods, method, &base, build->control);
            if (build->status != XR_XIR_OK) return false;
        }
        if (base == UINT32_MAX)
            memory->promised[declaration] = promises & XR_XIR_FUNCTION_NO_ALLOC ? 2 : 1;
        method = base;
    }
    return memory->promised[declaration] == 2;
}

static uint64_t *effect_memory_bits(const EffectMemory *memory, uint32_t node) {
    const EffectCheckFunction *function = &memory->build->roots->function[memory->build->roots->node[node].function];
    return memory->rows[memory->build->roots->node[node].function] + (size_t)(node - function->first) * function->stride;
}

/* NODE takes memory by itself. The first place in the body explains it. */
static void effect_memory_seed(EffectMemory *memory, uint32_t node, XirMemoryCause cause, uint32_t instruction) {
    effect_memory_bits(memory, node)[0] |= EFFECT_SUSPENDS;
    if (memory->cause[node] && memory->site[node] <= instruction) return;
    memory->cause[node] = (uint8_t)cause;
    memory->site[node] = instruction;
}

/* The function value that the operand VALUE is, or UINT32_MAX if no instruction of the body makes it. */
static uint32_t effect_memory_maker(const XrXirTypes *types, const XrXirFunction *body, uint32_t value) {
    while (value >= body->parameter_count) {
        const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
        if (op->op == XR_XIR_FUNCTION_REF || op->op == XR_XIR_CLASS_METHOD_REF) return value - body->parameter_count;
        if (op->op != XR_XIR_COPY && op->op != XR_XIR_VALUE_TAKE && op->op != XR_XIR_FUNCTION_WEAKEN &&
            !xr_xir_op_same_function(types, op)) break;
        value = op->args[0];
    }
    return UINT32_MAX;
}

static uint32_t effect_memory_operand(const XrXirFunction *body, const XrXirInstruction *op, uint32_t a) {
    return xr_xir_op_uses_operand_table(op->op) ? body->operands[op->args[0] + a] : op->args[a];
}

/* The type that the callee gives the argument A of CALL, and whether the callee takes it over. */
static XrXirType effect_memory_formal(const EffectMemory *memory, const XrXirFunction *body, const XrXirInstruction *call,
    uint32_t a, bool *taken) {
    const XrXirModule *module = memory->build->module;
    *taken = true;
    if (call->op == XR_XIR_CALL || call->op == XR_XIR_INVOKE) {
        const XrXirFunction *callee = &module->functions[call->immediate];
        *taken = a >= callee->parameter_count || xr_xir_declared_parameter_mode(module->types, callee->parameters[a],
            callee->consume_parameters, callee->consume_parameter_count, a) == XR_PARAM_MOVE;
        return a < callee->parameter_count ? callee->parameters[a] : XR_XIR_UNIT;
    }
    if (call->op != XR_XIR_CALL_INDIRECT && call->op != XR_XIR_INVOKE_INDIRECT) return XR_XIR_UNIT;
    const XrXirTypeNode *signature = xr_xir_callable_signature(module->types,
        xr_xir_operand_type(body, (uint32_t)call->immediate));
    if (!signature || a >= signature->parameter_count) return XR_XIR_UNIT;
    *taken = signature->parameters[a].mode == XR_PARAM_MOVE;
    return signature->parameters[a].type;
}

/* An error stays the value that was thrown while it only travels to a handler, a test or the end of the function. */
static uint8_t effect_memory_error_use(XrXirOp use) {
    switch (use) {
    case XR_XIR_THROW: return EFFECT_MEMORY_THROWN;
    case XR_XIR_PHI: case XR_XIR_RELEASE: case XR_XIR_ERROR_IS: case XR_XIR_ERROR_NARROW:
    case XR_XIR_CLEANUP_ENTER_ERROR: case XR_XIR_PANIC_ERROR: return 0;
    default: return EFFECT_MEMORY_KEPT;
    }
}

/* Whether the operation can hand on an error of a type of its own, and not only an `Error`. */
static bool effect_memory_error_origin(const XrXirTypes *types, const XrXirModule *module, const XrXirFunction *body, uint32_t i) {
    const XrXirInstruction *op = &body->instructions[i];
    if (op->op == XR_XIR_ERROR_ERASE) return true;
    if (op->op != XR_XIR_INVOKE_ERROR) return false;
    const XrXirInstruction *call = &body->instructions[op->immediate];
    if (call->op == XR_XIR_INVOKE) return module->functions[call->immediate].error_type != XR_XIR_ERROR;
    return call->op != XR_XIR_INVOKE_INDIRECT ||
        xr_xir_callable_error(types, xr_xir_operand_type(body, (uint32_t)call->immediate)) != XR_XIR_ERROR;
}

/* Errors that meet are one value. It is an `Error` if one of them is, or if a use needs it so, and then all of them are. */
static void effect_memory_error_joins(EffectMemory *memory, const XrXirFunction *body, uint8_t *uses) {
    const XrXirModule *module = memory->build->module;
    for (bool changed = true; changed && effect_memory_ok(memory);) {
        changed = false;
        for (uint32_t i = body->instruction_count; i-- > 0 && effect_check_poll(memory->build);) {
            const XrXirInstruction *phi = &body->instructions[i];
            if (phi->op != XR_XIR_PHI || phi->type != XR_XIR_ERROR) continue;
            uint8_t all = uses[i];
            for (uint32_t a = 1; a < phi->args[1]; a += 2) {
                const uint32_t value = body->operands[phi->args[0] + a], made = value - body->parameter_count;
                if (value < body->parameter_count) all |= EFFECT_MEMORY_KEPT;
                else if (body->instructions[made].op == XR_XIR_PHI) all |= uses[made] & EFFECT_MEMORY_KEPT;
                else if (!effect_memory_error_origin(module->types, module, body, made)) all |= EFFECT_MEMORY_KEPT;
            }
            changed |= all != uses[i];
            uses[i] = all;
            for (uint32_t a = 1; a < phi->args[1]; a += 2) {
                const uint32_t value = body->operands[phi->args[0] + a], made = value - body->parameter_count;
                if (value < body->parameter_count || (uses[made] | all) == uses[made]) continue;
                uses[made] |= all;
                changed = true;
            }
        }
    }
}

/* What the uses in the body of DECLARATION ask of each function value and each error that it makes. */
static const uint8_t *effect_memory_uses(EffectMemory *memory, uint32_t declaration) {
    EffectCheckBuild *build = memory->build;
    const XrXirFunction *body = &build->module->functions[declaration];
    if (memory->uses[declaration] || !body->instruction_count) return memory->uses[declaration];
    uint8_t *uses = xir_compile_calloc(build->memory, body->instruction_count, 1, &build->status);
    memory->uses[declaration] = uses;
    bool joins = false;
    for (uint32_t i = 0; uses && i < body->instruction_count && effect_check_poll(build); ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        const bool alias = op->op == XR_XIR_COPY || op->op == XR_XIR_VALUE_TAKE || op->op == XR_XIR_FUNCTION_WEAKEN ||
            xr_xir_op_same_function(build->module->types, op);
        if (alias || op->op == XR_XIR_RELEASE || xr_xir_op_uses_owner_slots(op->op)) continue;
        const uint32_t phi = op->op == XR_XIR_PHI, count = xir_instruction_operand_count(body, op, build->module);
        joins |= phi && op->type == XR_XIR_ERROR;
        for (uint32_t a = phi; a < count; a += 1 + phi) {
            const uint32_t value = effect_memory_operand(body, op, a);
            const XrXirType type = xr_xir_operand_type(body, value);
            if (type == XR_XIR_ERROR && value >= body->parameter_count)
                uses[value - body->parameter_count] |= effect_memory_error_use(op->op);
            if (!xr_xir_held_signature(build->module->types, type)) continue;
            const uint32_t maker = effect_memory_maker(build->module->types, body, value);
            if (maker == UINT32_MAX) continue;
            bool taken = false;
            if (op->op != XR_XIR_FUNCTION_REF) effect_memory_formal(memory, body, op, a, &taken);
            uses[maker] |= EFFECT_MEMORY_PASSED | (taken ? EFFECT_MEMORY_KEPT : 0u);
        }
    }
    if (joins) effect_memory_error_joins(memory, body, uses);
    return uses;
}

/* Whether every environment of the closure that VALUE is ends with the call of the function that makes it. */
static bool effect_memory_closure_ends(const EffectMemory *memory, uint32_t declaration, uint32_t value) {
    const XirRestrictionView *view = &memory->build->roots->restrictions.view;
    uint32_t first = 0, end = view->placement_count;
    while (first < end) {
        const uint32_t middle = first + (end - first) / 2;
        const XirClosurePlacement *row = &view->placements[middle];
        if (row->function < declaration || (row->function == declaration && row->value < value)) first = middle + 1;
        else end = middle;
    }
    bool ends = false;
    for (; first < view->placement_count && view->placements[first].function == declaration &&
        view->placements[first].value == value; ++first) {
        if (view->placements[first].lifetime == XR_XIR_LIFETIME_LONG ||
            view->placements[first].lifetime == XR_XIR_LIFETIME_UNRESOLVED) return false;
        ends = true;
    }
    return ends;
}

enum { EFFECT_MEMORY_NESTED = 16 };
static bool effect_memory_closure_kept(EffectMemory *memory, uint32_t f, uint32_t instruction, uint32_t depth);

/* Whether a value of TYPE is nothing but its own bytes. */
static bool effect_memory_bytes(const XrXirTypes *types, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return !xr_xir_type_is_parameter(type) && !xr_xir_type_is_owned(types, type);
    if (depth == EFFECT_MEMORY_NESTED || xr_xir_type_is_class(types, type) ||
        (!xr_xir_inline_value_node(node) && node->kind != XR_XIR_TYPE_FIXED_ARRAY)) return false;
    for (uint32_t c = 0; c < xr_xir_inline_component_count(node); ++c)
        if (!effect_memory_bytes(types, xr_xir_inline_component(node, c), depth + 1)) return false;
    return true;
}

/* Whether the frame of the function can lend its closure the captured VALUE: bytes, a variable that is one number, or
 * what a caller keeps. */
static bool effect_memory_capture_lent(EffectMemory *memory, uint32_t f, uint32_t value, uint32_t depth) {
    const XrXirFunction *body = effect_memory_body(memory, f);
    const XrXirTypes *source = memory->build->module->types;
    const XrXirType type = effect_memory_type(memory, f, xr_xir_operand_type(body, value));
    const XrXirTypes *types = effect_check_types_read(memory->build);
    if (xr_xir_type_is_parameter(type) || xr_xir_type_is_atomic(types, type)) return false;
    const bool binding = xr_xir_place_is_binding(xr_xir_place_kind(body, xr_xir_borrowed_binding(body, value)));
    if (binding || xr_xir_type_is_cell(types, type)) return xr_xir_contents(types, type) == XR_XIR_I64;
    if (effect_memory_bytes(types, type, 0)) return true;
    if (xr_xir_held_signature(types, type)) {
        const uint32_t maker = effect_memory_maker(source, body, value);
        if (maker != UINT32_MAX) return body->instructions[maker].op == XR_XIR_FUNCTION_REF &&
            !effect_memory_closure_kept(memory, f, maker, depth + 1);
    }
    return value < body->parameter_count && xr_xir_declared_parameter_mode(source, body->parameters[value],
        body->consume_parameters, body->consume_parameter_count, value) != XR_PARAM_MOVE;
}

/* Whether the closure that INSTRUCTION makes needs an environment of its own.
 * The lowering keeps one in the frame of the function for no longer than a
 * call, and shares a variable in it with no environment that lasts longer. A
 * function that may wait leaves its frame. */
static bool effect_memory_closure_kept(EffectMemory *memory, uint32_t f, uint32_t instruction, uint32_t depth) {
    const EffectCheckedRoots *roots = memory->build->roots;
    const EffectCheckFunction *row = &roots->function[f];
    const XrXirFunction *body = effect_memory_body(memory, f);
    const XrXirInstruction *made = &body->instructions[instruction];
    if (!made->args[1]) return false;
    const uint8_t *uses = effect_memory_uses(memory, row->declaration);
    if (!uses || depth == EFFECT_MEMORY_NESTED || (uses[instruction] & EFFECT_MEMORY_KEPT) ||
        !effect_memory_closure_ends(memory, row->declaration, body->parameter_count + instruction)) return true;
    const uint64_t *waits = effect_check_suspend_bits(roots, row->root);
    for (uint32_t w = 0; w < row->stride; ++w) if (waits[w]) return true;
    for (uint32_t p = 0; p < made->args[1]; ++p)
        if (!effect_memory_capture_lent(memory, f, body->operands[made->args[0] + p], depth)) return true;
    const XrXirFunction *target = &memory->build->module->functions[made->immediate];
    for (uint32_t i = 0; i < target->instruction_count && effect_memory_ok(memory); ++i)
        if (target->instructions[i].op == XR_XIR_FUNCTION_REF && target->instructions[i].args[1] &&
            effect_memory_closure_kept(memory, (uint32_t)made->immediate, i, depth + 1)) return true;
    return false;
}

/* Whether a write to the place VALUE goes through an element of a container.
 * Another value can share the storage of the elements, so the container then
 * gets a copy of its own first. An object and a view are the storage itself. */
static bool effect_memory_place_shared(const EffectMemory *memory, const XrXirFunction *body, uint32_t value) {
    const XrXirTypes *types = memory->build->module->types;
    for (uint32_t steps = 0; steps < body->instruction_count; ++steps) {
        const XrXirPlaceKind kind = xr_xir_place_kind(body, value);
        if (!xr_xir_place_is_projection(kind)) return false;
        value = body->instructions[value - body->parameter_count].args[0];
        if (kind != XR_XIR_PLACE_INDEX) continue;
        const XrXirType base = xr_xir_place_type(types, body, value);
        if (xr_xir_type_is_view(types, base)) return false;
        if (!xr_xir_type_is_fixed_array(types, base)) return true;
    }
    return true;
}

static XirMemoryCause effect_memory_write(const EffectMemory *memory, const XrXirFunction *body, const XrXirInstruction *op) {
    const XrXirTypes *types = memory->build->module->types;
    const uint32_t place = effect_memory_operand(body, op, 0);
    bool shared = effect_memory_place_shared(memory, body, place);
    if (op->op == XR_XIR_ARRAY_SET || op->op == XR_XIR_RANGE_BORROW) {
        const XrXirType holder = xr_xir_place_type(types, body, place);
        const XrXirTypeNode *view = xr_xir_type_node(types, op->type);
        /* A range of a fixed array has a record of where the elements are. */
        if (op->op == XR_XIR_RANGE_BORROW && xr_xir_type_is_fixed_array(types, holder)) return XIR_MEMORY_SLICE;
        /* A range that is only read, or one of a view, leaves the storage as it is. */
        if (xr_xir_type_is_view(types, holder) ||
            (op->op == XR_XIR_RANGE_BORROW && (!view || view->kind != XR_XIR_TYPE_MUT_SLICE))) return XIR_MEMORY_FREE;
        shared |= !xr_xir_type_is_fixed_array(types, holder);
    }
    return shared ? XIR_MEMORY_WRITE : XIR_MEMORY_FREE;
}

static bool effect_memory_callee(EffectMemory *memory, uint32_t f, uint32_t declaration, uint32_t instruction) {
    EffectCheckBuild *build = memory->build;
    if (declaration >= build->roots->templates) return false;
    if (memory->callee_count == memory->callee_capacity) {
        EffectMemoryCallee *grown = xir_compile_array_grow(build->memory, memory->callees, memory->callee_count,
            sizeof(*grown), &memory->callee_capacity, &build->status);
        if (!grown) return false;
        memory->callees = grown;
    }
    memory->callees[memory->callee_count] = (EffectMemoryCallee){build->roots->function[declaration].root, instruction,
        memory->callee[f]};
    memory->callee[f] = memory->callee_count++;
    return true;
}

/* Whether finding a key of TYPE is known to run nothing but its own functions,
 * which F then calls. */
static bool effect_memory_key(EffectMemory *memory, uint32_t f, uint32_t instruction, XrXirType type, uint32_t depth) {
    const XrXirTypes *types = effect_check_types_read(memory->build);
    const XrXirDeclarations *declarations = memory->build->module->declarations;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return !xr_xir_type_is_parameter(type) && type != XR_XIR_ERROR && type != XR_XIR_JSON_VALUE;
    if (depth == EFFECT_MEMORY_NESTED) return false;
    if (node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_FIXED_ARRAY)
        return effect_memory_key(memory, f, instruction, node->element, depth + 1);
    if (node->kind == XR_XIR_TYPE_TUPLE) {
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (!effect_memory_key(memory, f, instruction, node->parameters[p].type, depth + 1)) return false;
        return true;
    }
    if (node->kind != XR_XIR_TYPE_NOMINAL) return false;
    for (uint32_t w = 0; w < declarations->hashable_witness_count; ++w)
        if (declarations->hashable_witnesses[w].nominal_type == type)
            return effect_memory_callee(memory, f, declarations->hashable_witnesses[w].equals_function, instruction) &&
                effect_memory_callee(memory, f, declarations->hashable_witnesses[w].hash_function, instruction);
    /* An enum without payloads is found by its number. */
    return xr_xir_type_is_enum(types, type) && !node->nominal.field_count;
}

/* What a function value of the type FROM takes to become one of the type TO. It may need an entry of its own, which
 * then keeps a value that has captures. One that turns errors into an `Error` takes memory when it runs. */
static XirMemoryCause effect_memory_converts(const EffectMemory *memory, XrXirType from, XrXirType to, bool captures) {
    const XrXirTypes *types = memory->build->module->types;
    const XrXirType own = xr_xir_callable_error(types, from), named = xr_xir_callable_error(types, to);
    const bool none = own == XR_XIR_UNIT || own == XR_XIR_NEVER, empty = named == XR_XIR_UNIT || named == XR_XIR_NEVER;
    if (!none && own != XR_XIR_ERROR && named == XR_XIR_ERROR) return XIR_MEMORY_ERROR;
    return captures && ((none ? !empty : own != named) ||
        (xr_xir_callable_callback_open(types, from) && !xr_xir_callable_callback_open(types, to))) ? XIR_MEMORY_CLOSURE : XIR_MEMORY_FREE;
}

/* What a call takes to convert the function values that it passes on. */
static XirMemoryCause effect_memory_arguments_converted(const EffectMemory *memory, const XrXirFunction *body, const XrXirInstruction *call) {
    const XrXirTypes *types = memory->build->module->types;
    XirMemoryCause cause = XIR_MEMORY_FREE;
    for (uint32_t a = 0; !cause && xr_xir_op_uses_operand_table(call->op) && a < call->args[1]; ++a) {
        const uint32_t value = body->operands[call->args[0] + a];
        const XrXirType actual = xr_xir_operand_type(body, value);
        bool taken = false;
        const XrXirType formal = effect_memory_formal(memory, body, call, a, &taken);
        if (xr_xir_callable_signature(types, actual) && xr_xir_callable_signature(types, formal))
            cause = effect_memory_converts(memory, actual, formal, xr_xir_plain_function(body, value) == UINT32_MAX);
    }
    return cause;
}

static XirMemoryCause effect_memory_closure(EffectMemory *memory, uint32_t f, uint32_t i) {
    const EffectCheckFunction *row = &memory->build->roots->function[f];
    const XrXirFunction *body = effect_memory_body(memory, f);
    const XrXirInstruction *op = &body->instructions[i];
    bool made = false;
    if (op->op == XR_XIR_FUNCTION_REF) made = effect_memory_closure_kept(memory, f, i, 0);
    else if (op->op == XR_XIR_CLASS_METHOD_REF) {
        const uint8_t *uses = effect_memory_uses(memory, row->declaration);
        made = uses && uses[i];
    } else return effect_memory_converts(memory, xr_xir_operand_type(body, op->args[0]), op->type,
        xr_xir_plain_function(body, op->args[0]) == UINT32_MAX);
    return made ? XIR_MEMORY_CLOSURE : XIR_MEMORY_FREE;
}

/* Whether F turns the error at I into an `Error`, which has storage of its own. */
static bool effect_memory_error_kept(EffectMemory *memory, uint32_t f, uint32_t i) {
    const EffectCheckedRoots *roots = memory->build->roots;
    const XrXirModule *module = memory->build->module;
    const XrXirFunction *body = effect_memory_body(memory, f);
    const XrXirInstruction *op = &body->instructions[i];
    const bool erased = effect_memory_type(memory, f, body->error_type) == XR_XIR_ERROR;
    if (op->op == XR_XIR_THROW) return erased && xr_xir_operand_type(body, op->args[0]) != XR_XIR_ERROR;
    if (!effect_memory_error_origin(module->types, module, body, i)) return false;
    const uint8_t *uses = effect_memory_uses(memory, roots->function[f].declaration);
    return !uses || (uses[i] & EFFECT_MEMORY_KEPT) || (erased && (uses[i] & EFFECT_MEMORY_THROWN));
}

/* Why the instruction I of F takes memory by itself. */
static XirMemoryCause effect_memory_operation(EffectMemory *memory, uint32_t f, uint32_t i) {
    static const uint8_t fixed[] = {
        [XR_XIR_MEMORY_NONE] = XIR_MEMORY_FREE, [XR_XIR_MEMORY_STRING] = XIR_MEMORY_STRING,
        [XR_XIR_MEMORY_CONTAINER] = XIR_MEMORY_CONTAINER, [XR_XIR_MEMORY_OBJECT] = XIR_MEMORY_OBJECT,
        [XR_XIR_MEMORY_ITERATOR] = XIR_MEMORY_ITERATOR,
        [XR_XIR_MEMORY_TASK] = XIR_MEMORY_TASK};
    const XrXirFunction *body = effect_memory_body(memory, f);
    const XrXirInstruction *op = &body->instructions[i];
    const XrXirOpMemory memory_class = (XrXirOpMemory)xr_xir_op_shapes[op->op].memory;
    switch (memory_class) {
    case XR_XIR_MEMORY_ERROR:
        /* The report of a panic in the `defer` names the error that the panic replaces. */
        if (op->op == XR_XIR_CLEANUP_ENTER_ERROR) return XIR_MEMORY_REPLACED;
        return effect_memory_error_kept(memory, f, i) ? XIR_MEMORY_ERROR : XIR_MEMORY_FREE;
    case XR_XIR_MEMORY_TEXT:
        for (uint32_t a = 0, count = xir_instruction_operand_count(body, op, memory->build->module); a < count; ++a) {
            const XrXirType type = effect_memory_type(memory, f, xr_xir_operand_type(body, effect_memory_operand(body, op, a)));
            if (op->op == XR_XIR_TO_STRING ? type != XR_XIR_STRING : !xr_xir_type_prints_directly(type)) return XIR_MEMORY_STRING;
        }
        return XIR_MEMORY_FREE;
    case XR_XIR_MEMORY_COPY: {
        const XrXirType type = effect_memory_type(memory, f, op->type);
        const XrXirContainerQuery query = {.types = effect_check_types_read(memory->build)};
        return op->immediate == XR_XIR_COPY_SEPARATE && xr_xir_type_has_container(&query, type) ? XIR_MEMORY_COPY : XIR_MEMORY_FREE;
    }
    case XR_XIR_MEMORY_SEND: {
        const XrXirType type = effect_memory_type(memory, f, xr_xir_operand_type(body, effect_memory_operand(body, op, 1)));
        const bool word = type == XR_XIR_STRING || type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type);
        return word ? XIR_MEMORY_FREE : XIR_MEMORY_TASK;
    }
    case XR_XIR_MEMORY_WRITE:
        return effect_memory_write(memory, body, op);
    case XR_XIR_MEMORY_KEY: {
        const XrXirTypes *types = memory->build->module->types;
        const XrXirType holder = xr_xir_place_type(types, body, op->args[0]);
        const XrXirType key = xr_xir_type_is_set(types, holder) ? xr_xir_set_element(types, holder) : xr_xir_map_key(types, holder);
        return effect_memory_key(memory, f, i, effect_memory_type(memory, f, key), 0) ? XIR_MEMORY_FREE : XIR_MEMORY_KEY;
    }
    case XR_XIR_MEMORY_CLOSURE:
        return effect_memory_closure(memory, f, i);
    case XR_XIR_MEMORY_CALL:
        return effect_memory_arguments_converted(memory, body, op);
    case XR_XIR_MEMORY_INTRINSIC:
        return op->immediate == XR_NATIVE_OPERATION_STRING_SLICE ? XIR_MEMORY_STRING : XIR_MEMORY_FREE;
    default:
        return (XirMemoryCause)fixed[memory_class];
    }
}

/* The code of F itself. */
static void effect_memory_enter_code(EffectMemory *memory, uint32_t f) {
    const EffectCheckedRoots *roots = memory->build->roots;
    const EffectCheckFunction *row = &roots->function[f];
    const XrXirFunction *body = effect_memory_body(memory, f);
    if (!body->block_count) {
        const XrNativeEntry *entry = xr_native_entry(row->native_callable);
        if (!entry || !(entry->flags & (XR_NATIVE_ENTRY_NEVER_ALLOCATES | XR_NATIVE_ENTRY_TARGET)))
            effect_memory_seed(memory, row->root, entry ? XIR_MEMORY_NATIVE : XIR_MEMORY_FOREIGN, UINT32_MAX);
        return;
    }
    for (uint32_t i = 0; i < body->instruction_count && effect_check_poll(memory->build); ++i) {
        const XirMemoryCause cause = effect_memory_operation(memory, f, i);
        if (cause == XIR_MEMORY_FREE) continue;
        effect_memory_seed(memory, row->root, cause, i);
        break;
    }
    for (uint32_t p = 0; p < row->pending_count; ++p) {
        const EffectCheckPending *pending = &roots->pending[row->pending_first + p];
        if (pending->kind == EFFECT_CHECK_REQUIREMENT && !pending->linked)
            effect_memory_seed(memory, row->root, XIR_MEMORY_INTERFACE, pending->instruction);
        else if (pending->kind == EFFECT_CHECK_HIGHER_ORDER && pending->linked && !pending->opaque_effects)
            memory->linked[pending->receiver_alias] = true;
        else if (pending->kind == EFFECT_CHECK_CLASS_DISPATCH && effect_memory_promised(memory, pending->selector))
            memory->state[pending->node] |= EFFECT_MEMORY_DISPATCH;
    }
}

/* A function value of which nothing is known here takes memory when it runs. A
 * type argument can be a function although the body does not say so. */
static void effect_memory_enter_values(EffectMemory *memory, uint32_t f) {
    const EffectCheckedRoots *roots = memory->build->roots;
    const EffectCheckFunction *row = &roots->function[f], *source = &roots->function[row->declaration];
    const XrXirTypes *types = effect_check_types_read(memory->build);
    const XrXirFunction *body = effect_memory_body(memory, f);
    for (uint32_t v = 0; v < row->values && effect_check_poll(memory->build); ++v) {
        const EffectCheckNode *value = &roots->node[row->first + v], *contents = &roots->node[row->contents + v];
        const EffectCheckNode *written = &roots->node[source->first + v];
        const bool formal = v < row->parameters, captured = v < row->capture_count;
        const uint32_t site = formal ? UINT32_MAX : v - row->parameters;
        const bool called = xr_xir_held_signature(types, value->type) != NULL, held = value->cell && xr_xir_held_signature(types, value->payload) != NULL;
        bool unknown = value->callable_opaque && !(memory->state[row->first + v] & EFFECT_MEMORY_DISPATCH);
        if (called && !xr_xir_held_signature(types, written->type)) unknown = true;
        if (called && !formal && value->storable_value) {
            const XrXirOp op = body->instructions[site].op;
            unknown |= op == XR_XIR_PLACE_READ || op == XR_XIR_PLACE_TAKE;
        }
        if (called && formal) {
            unknown |= !captured && (value->escaping || xr_xir_type_is_c_callable(types, value->type));
            const uint32_t bit = effect_suspend_bit(v);
            if (!unknown) effect_memory_bits(memory, row->first + v)[bit / 64] |= UINT64_C(1) << (bit % 64);
        }
        if (unknown) effect_memory_seed(memory, row->first + v, XIR_MEMORY_FUNCTION, site);
        unknown = contents->callable_opaque || (held && !xr_xir_held_signature(types, written->payload));
        if (held && formal) {
            const uint32_t bit = effect_suspend_bit(row->parameters + v);
            unknown |= !captured;
            if (!unknown) effect_memory_bits(memory, row->contents + v)[bit / 64] |= UINT64_C(1) << (bit % 64);
        }
        if (unknown) effect_memory_seed(memory, row->contents + v, XIR_MEMORY_FUNCTION, site);
    }
}

static bool effect_memory_enter(EffectMemory *memory, uint32_t f) {
    EffectCheckBuild *build = memory->build;
    if (memory->rows[f]) return true;
    const EffectCheckFunction row = build->roots->function[f];
    memory->rows[f] = xir_compile_calloc(build->memory, (size_t)(row.last - row.first + 1) * row.stride,
        sizeof(**memory->rows), &build->status);
    if (!memory->rows[f]) return false;
    memory->callee[f] = UINT32_MAX;
    effect_memory_enter_code(memory, f);
    if (effect_memory_ok(memory)) effect_memory_enter_values(memory, f);
    return effect_memory_ok(memory);
}

/* One value that says something of another. */
typedef struct EffectMemoryEdge {
    uint32_t source;
    uint32_t call;        /* The call that the source comes from, or UINT32_MAX for the same body. */
    uint32_t parameter;   /* The source stands for this parameter of the callee. */
    uint32_t instruction;
    bool formula;         /* The source belongs to the same function, so its bits mean the same. */
} EffectMemoryEdge;
typedef void (*EffectMemoryVisit)(EffectMemory *memory, uint32_t node, const EffectMemoryEdge *edge, void *context);

/* What VALUE of the callee does with the arguments of the call INDEX. A closure
 * whose own callback comes with a later call is known no better than that. */
static void effect_memory_substitute(EffectMemory *memory, uint32_t node, uint32_t index, uint32_t value,
    EffectMemoryVisit visit, void *context) {
    const EffectCheckedRoots *roots = memory->build->roots;
    const EffectCheckCall *call = &roots->call[index];
    const EffectSuspendContract contract = {effect_memory_bits(memory, value),
        roots->function[roots->node[value].function].parameters};
    EffectMemoryEdge edge = {.source = value, .call = index, .parameter = UINT32_MAX, .instruction = call->instruction};
    visit(memory, node, &edge, context);
    edge.formula = true;
    for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
        uint64_t terms = effect_suspend_word(contract, w);
        while (terms) {
            const EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
            if (input.parameter < call->count) {
                edge.source = effect_suspend_actual(roots, call, input);
                edge.parameter = input.parameter;
                visit(memory, node, &edge, context);
            } else if (call->protocol == 1) effect_memory_seed(memory, node, XIR_MEMORY_FUNCTION, call->instruction);
        }
    }
}

/* Every value that says what NODE does. */
static void effect_memory_edges(EffectMemory *memory, uint32_t node, EffectMemoryVisit visit, void *context) {
    const EffectCheckedRoots *roots = memory->build->roots;
    const EffectCheckNode *row = &roots->node[node];
    if (memory->state[node] & EFFECT_MEMORY_DISPATCH) return;
    for (uint32_t a = row->aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        if (!roots->alias[a].suspension || memory->linked[a]) continue;
        visit(memory, node, &(EffectMemoryEdge){.source = roots->alias[a].source, .call = UINT32_MAX,
            .parameter = UINT32_MAX, .instruction = roots->alias[a].instruction, .formula = true}, context);
    }
    for (uint32_t c = row->calls; c != UINT32_MAX && effect_memory_ok(memory); c = roots->call[c].next) {
        const EffectCheckCall *call = &roots->call[c];
        const EffectCheckFunction *callee = &roots->function[roots->node[call->target].function];
        if (call->fixed_effects || call->protocol == EFFECT_CALL_WORKER_SPAWN || call->protocol == EFFECT_CALL_MAIN_SPAWN ||
            (call->target == callee->result && !call->default_result) ||
            (call->target == callee->root && effect_memory_promised(memory, callee->declaration))) continue;
        effect_memory_substitute(memory, node, c, call->target, visit, context);
    }
    for (uint32_t w = row->captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        effect_memory_substitute(memory, node, roots->captured_write[w].call, roots->captured_write[w].source, visit, context);
    if (node != roots->function[row->function].root) return;
    for (uint32_t c = memory->callee[row->function]; c != UINT32_MAX; c = memory->callees[c].next)
        if (!effect_memory_promised(memory, roots->function[roots->node[memory->callees[c].root].function].declaration))
            visit(memory, node, &(EffectMemoryEdge){.source = memory->callees[c].root, .call = UINT32_MAX,
                .parameter = UINT32_MAX, .instruction = memory->callees[c].instruction}, context);
}

static void effect_memory_join(EffectMemory *memory, uint32_t node, const EffectMemoryEdge *edge, void *context) {
    uint64_t *to = effect_memory_bits(memory, node);
    const uint64_t *from = effect_memory_bits(memory, edge->source);
    const uint32_t words = edge->formula ? memory->build->roots->function[memory->build->roots->node[node].function].stride : 1;
    for (uint32_t w = 0; w < words; ++w) {
        const uint64_t added = (edge->formula ? from[w] : from[w] & EFFECT_SUSPENDS) & ~to[w];
        *(bool *)context |= added != 0;
        to[w] |= added;
    }
}

static bool effect_memory_reach(EffectMemory *memory, uint32_t node, uint32_t *count) {
    if (memory->state[node] & EFFECT_MEMORY_REACHED) return true;
    if (!effect_memory_enter(memory, memory->build->roots->node[node].function)) return false;
    memory->state[node] |= EFFECT_MEMORY_REACHED;
    memory->queue[(*count)++] = node;
    return true;
}

/* The formula of NODE. What it depends on is closed when it is, so a later
 * question only adds to that. */
static const uint64_t *effect_memory_row(EffectMemory *memory, uint32_t node) {
    const EffectCheckedRoots *roots = memory->build->roots;
    uint32_t count = 0;
    if (!effect_memory_reach(memory, node, &count)) return NULL;
    for (uint32_t at = 0; at < count && effect_check_poll(memory->build); ++at) {
        const uint32_t reached = memory->queue[at], f = roots->node[reached].function;
        for (uint32_t d = roots->node[reached].dependencies; d != UINT32_MAX; d = roots->dependency[d].next_target)
            if (!effect_memory_reach(memory, roots->dependency[d].source, &count)) return NULL;
        for (uint32_t c = reached == roots->function[f].root ? memory->callee[f] : UINT32_MAX; c != UINT32_MAX;
            c = memory->callees[c].next)
            if (!effect_memory_reach(memory, memory->callees[c].root, &count)) return NULL;
    }
    for (bool changed = count != 0; changed && effect_check_poll(memory->build);) {
        changed = false;
        for (uint32_t at = count; at-- > 0 && effect_memory_ok(memory);) {
            const uint64_t before = effect_memory_bits(memory, memory->queue[at])[0];
            effect_memory_edges(memory, memory->queue[at], effect_memory_join, &changed);
            changed |= before != effect_memory_bits(memory, memory->queue[at])[0];
        }
    }
    return effect_memory_ok(memory) ? effect_memory_bits(memory, node) : NULL;
}

static uint64_t *effect_memory_required(EffectMemory *memory, uint32_t f) {
    EffectCheckBuild *build = memory->build;
    if (!memory->requires[f])
        memory->requires[f] = xir_compile_calloc(build->memory, build->roots->function[f].stride, sizeof(**memory->requires), &build->status);
    return memory->requires[f];
}

/* The arguments of CALL whose parameters must never take memory. A function
 * with such a parameter is only of use to a call that names it. */
static void effect_memory_arguments(EffectSyncScan *scan, const EffectCheckCall *call) {
    EffectMemory *memory = scan->memory;
    const EffectCheckedRoots *roots = scan->build->roots;
    const EffectCheckFunction *callee = &roots->function[roots->node[call->target].function];
    const uint64_t *requires = memory->requires[roots->node[call->target].function];
    if (!requires || call->target != callee->root || call->fixed_effects) return;
    for (uint32_t term = 0; term < 2 * callee->parameters && effect_memory_ok(memory); ++term) {
        if (!effect_suspend_has(requires, effect_suspend_bit(term))) continue;
        const EffectSuspendInput input = {term, term % callee->parameters, term >= callee->parameters};
        XirSyncFailure failure = {.kind = XIR_SYNC_ARGUMENT, .callee = callee->declaration, .memory = true,
            .parameter = input.parameter, .contents = input.contents, .instruction = call->instruction};
        effect_sync_begin(scan);
        if (input.parameter < call->count) effect_sync_value(scan, effect_suspend_actual(roots, call, input));
        else {
            const uint8_t *uses = effect_memory_uses(memory, roots->function[scan->function].declaration);
            if (!uses || !(uses[call->instruction] & EFFECT_MEMORY_PASSED)) continue;
            failure.kind = XIR_SYNC_VALUE;
            effect_sync_wait(scan, UINT32_MAX);
        }
        effect_sync_require(scan, failure);
    }
}

static void effect_memory_scan(EffectSyncScan *scan) {
    const EffectCheckedRoots *roots = scan->build->roots;
    const EffectCheckFunction *row = &roots->function[scan->function];
    if (effect_memory_promised(scan->memory, row->declaration)) {
        effect_sync_begin(scan);
        effect_sync_value(scan, row->root);
        effect_sync_require(scan, (XirSyncFailure){.kind = XIR_SYNC_PROMISE, .callee = UINT32_MAX, .memory = true,
            .parameter = UINT32_MAX, .instruction = UINT32_MAX});
    }
    for (uint32_t n = row->first; n <= row->last && effect_check_poll(scan->build); ++n)
        for (uint32_t c = roots->node[n].calls; c != UINT32_MAX; c = roots->call[c].next)
            effect_memory_arguments(scan, &roots->call[c]);
}

/* A call of METHOD that only knows the base or the interface can pass any
 * callback that those take. */
static bool effect_memory_methods(EffectMemory *memory, XirSyncFailure *failure) {
    EffectCheckBuild *build = memory->build;
    const XrXirModule *module = build->module;
    const XrXirDeclarations *declarations = module->declarations;
    for (uint32_t f = 0; f < build->roots->templates && effect_check_poll(build); ++f) {
        if (!memory->requires[f] || !(declarations->functions[f].promises & XR_XIR_FUNCTION_OVERRIDE)) continue;
        uint32_t base = UINT32_MAX;
        build->status = xir_compile_class_method_index_prepare(build->memory, module, &build->class_methods, build->control);
        if (build->status == XR_XIR_OK)
            build->status = xir_compile_class_method_overridden(module, &build->class_methods, f, &base, build->control);
        if (build->status != XR_XIR_OK) return false;
        for (uint32_t p = 0; base != UINT32_MAX && p < build->roots->function[f].parameters; ++p) {
            const uint32_t bit = effect_suspend_bit(p);
            if (!effect_suspend_has(memory->requires[f], bit) ||
                (memory->requires[base] && effect_suspend_has(memory->requires[base], bit))) continue;
            *failure = (XirSyncFailure){.kind = XIR_SYNC_OVERRIDE_PARAMETER, .function = f, .callee = base, .memory = true,
                .parameter = p, .instruction = UINT32_MAX, .cause = UINT32_MAX};
            return true;
        }
    }
    const XrXirImplementationTable *table = declarations->implementations;
    for (uint32_t r = 0; table && r < table->count && effect_check_poll(build); ++r)
        for (uint32_t b = 0; b < table->records[r].binding_count; ++b) {
            const XrXirImplementationBinding *binding = &table->records[r].bindings[b];
            const uint32_t f = binding->function;
            if (f >= build->roots->templates) { build->status = XR_XIR_BAD_STRUCTURE; return false; }
            for (uint32_t p = 0; memory->requires[f] && p < build->roots->function[f].parameters; ++p) {
                if (!effect_suspend_has(memory->requires[f], effect_suspend_bit(p))) continue;
                *failure = (XirSyncFailure){.kind = XIR_SYNC_IMPLEMENTATION_PARAMETER, .function = f, .callee = UINT32_MAX,
                    .memory = true, .parameter = p, .instruction = UINT32_MAX, .cause = UINT32_MAX,
                    .interface = binding->requirement.declaration, .member = binding->member};
                return true;
            }
        }
    return effect_memory_ok(memory);
}

/* The search for the nearest place that takes memory. */
typedef struct EffectMemorySearch {
    EffectMemoryEdge *edges; /* For each node, how it was reached. */
    uint32_t *from;          /* For each node, one more than the one it was reached from. */
    uint32_t *queue, count;
} EffectMemorySearch;

static void effect_memory_search_edge(EffectMemory *memory, uint32_t node, const EffectMemoryEdge *edge, void *context) {
    EffectMemorySearch *search = context;
    if (!(effect_memory_bits(memory, edge->source)[0] & EFFECT_SUSPENDS) || search->from[edge->source]) return;
    search->from[edge->source] = node + 1;
    search->edges[edge->source] = *edge;
    search->queue[search->count++] = edge->source;
}

/* Keeps the calls between START and that place for the report, because the
 * formulas end with the check. */
static XrXirStatus effect_memory_explain(EffectMemory *memory, uint32_t start) {
    EffectCheckBuild *build = memory->build;
    EffectCheckedRoots *roots = build->roots;
    EffectMemorySearch search = {.queue = memory->queue};
    search.edges = xir_compile_alloc(build->memory, (size_t)roots->nodes * sizeof(*search.edges), &build->status);
    if (search.edges) search.from = xir_compile_calloc(build->memory, roots->nodes, sizeof(*search.from), &build->status);
    if (search.from) {
        search.from[start] = start + 1;
        search.queue[search.count++] = start;
    }
    uint32_t end = UINT32_MAX;
    for (uint32_t at = 0; at < search.count && end == UINT32_MAX && effect_check_poll(build); ++at) {
        if (memory->cause[search.queue[at]]) end = search.queue[at];
        else effect_memory_edges(memory, search.queue[at], effect_memory_search_edge, &search);
    }
    uint32_t steps = 1;
    for (uint32_t n = end; n != UINT32_MAX && n != start; n = search.from[n] - 1)
        steps += roots->node[n].function != roots->node[search.from[n] - 1].function || search.edges[n].call != UINT32_MAX;
    if (build->status == XR_XIR_OK && end == UINT32_MAX) build->status = XR_XIR_BAD_STRUCTURE;
    if (build->status == XR_XIR_OK)
        roots->memory_steps = xir_compile_calloc(build->memory, steps, sizeof(*roots->memory_steps), &build->status);
    if (roots->memory_steps) {
        roots->memory_step_count = steps;
        XirSuspendCauseStep *last = &roots->memory_steps[--steps];
        *last = (XirSuspendCauseStep){.function = roots->function[roots->node[end].function].declaration,
            .instruction = memory->site[end], .callee = UINT32_MAX, .parameter = UINT32_MAX, .terminal = true,
            .memory = (XirMemoryCause)memory->cause[end]};
        /* The call of an unknown function value matters, not the place that the value is from. */
        for (uint32_t n = end; n != start && search.edges[n].call == UINT32_MAX &&
            roots->node[n].function == roots->node[search.from[n] - 1].function; n = search.from[n] - 1)
            if (search.edges[n].instruction != UINT32_MAX) last->instruction = search.edges[n].instruction;
        for (uint32_t n = end; n != start; n = search.from[n] - 1) {
            const EffectMemoryEdge *edge = &search.edges[n];
            const uint32_t caller = roots->node[search.from[n] - 1].function;
            if (edge->call == UINT32_MAX && roots->node[n].function == caller) continue;
            const uint32_t callee = edge->call == UINT32_MAX ? roots->node[n].function : roots->node[roots->call[edge->call].target].function;
            roots->memory_steps[--steps] = (XirSuspendCauseStep){.function = roots->function[caller].declaration,
                .instruction = edge->instruction, .callee = roots->function[callee].declaration, .parameter = edge->parameter,
                .parameter_dependency = edge->parameter != UINT32_MAX};
        }
        XR_DCHECK(!steps, "each call between the two places has one step");
        if (roots->sync_failure.kind == XIR_SYNC_PROMISE) roots->sync_failure.instruction = roots->memory_steps[0].instruction;
    }
    xr_compile_resources_free(search.from);
    xr_compile_resources_free(search.edges);
    return build->status;
}

static void *effect_memory_table(EffectCheckBuild *build, uint32_t count, size_t size) {
    return build->status == XR_XIR_OK ? xir_compile_calloc(build->memory, count, size, &build->status) : NULL;
}

static bool effect_memory_allocate(EffectMemory *memory) {
    EffectCheckBuild *build = memory->build;
    const EffectCheckedRoots *roots = build->roots;
    memory->rows = effect_memory_table(build, roots->functions, sizeof(*memory->rows));
    memory->requires = effect_memory_table(build, roots->functions, sizeof(*memory->requires));
    memory->callee = effect_memory_table(build, roots->functions, sizeof(*memory->callee));
    memory->uses = effect_memory_table(build, roots->templates, sizeof(*memory->uses));
    memory->promised = effect_memory_table(build, roots->templates, sizeof(*memory->promised));
    memory->cause = effect_memory_table(build, roots->nodes, sizeof(*memory->cause));
    memory->site = effect_memory_table(build, roots->nodes, sizeof(*memory->site));
    memory->state = effect_memory_table(build, roots->nodes, sizeof(*memory->state));
    memory->queue = effect_memory_table(build, roots->nodes, sizeof(*memory->queue));
    memory->linked = effect_memory_table(build, roots->aliases ? roots->aliases : 1, sizeof(*memory->linked));
    /* An instance of a generic function reads its types through the terms. */
    if (roots->terms) roots->terms->remaining = build->memory;
    return build->status == XR_XIR_OK;
}

static void effect_memory_free(EffectMemory *memory) {
    const EffectCheckedRoots *roots = memory->build->roots;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        if (memory->rows) xr_compile_resources_free(memory->rows[f]);
        if (memory->requires) xr_compile_resources_free(memory->requires[f]);
        if (memory->uses && f < roots->templates) xr_compile_resources_free(memory->uses[f]);
    }
    xr_compile_resources_free(memory->rows);
    xr_compile_resources_free(memory->requires);
    xr_compile_resources_free(memory->uses);
    xr_compile_resources_free(memory->promised);
    xr_compile_resources_free(memory->callee);
    xr_compile_resources_free(memory->cause);
    xr_compile_resources_free(memory->site);
    xr_compile_resources_free(memory->state);
    xr_compile_resources_free(memory->linked);
    xr_compile_resources_free(memory->queue);
    xr_compile_resources_free(memory->callees);
}

/* Runs after the check for waits, whose failure comes first. A module that was
 * lowered from a checked one has kept its promises already. */
static XrXirStatus effect_memory_close(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    const XrXirDeclarations *declarations = build->module->declarations;
    bool promises = false;
    if (!declarations || !declarations->functions || build->module->stage == XR_XIR_LOWERED ||
        roots->sync_failure.kind != XIR_SYNC_KEPT) return build->status;
    for (uint32_t f = 0; f < roots->templates; ++f) promises |= (declarations->functions[f].promises & XR_XIR_FUNCTION_NO_ALLOC) != 0;
    if (!promises) return build->status;
    EffectMemory memory = {.build = build};
    EffectSyncScan scan = {.build = build, .memory = &memory};
    EffectSyncQueue queue = {0};
    if (effect_memory_allocate(&memory) && effect_sync_queue_new(&scan, &queue))
        for (uint32_t f = 0; f < roots->functions && effect_memory_ok(&memory); ++f)
            if (effect_memory_promised(&memory, roots->function[f].declaration)) effect_sync_queue_add(&scan, &queue, f);
    if (effect_memory_ok(&memory)) effect_sync_settle(&scan, &queue);
    if (effect_memory_ok(&memory)) effect_sync_failed(&scan, &queue);
    if (effect_memory_ok(&memory) && roots->sync_failure.kind == XIR_SYNC_KEPT) effect_memory_methods(&memory, &roots->sync_failure);
    if (effect_memory_ok(&memory) && roots->sync_failure.kind != XIR_SYNC_KEPT && roots->sync_failure.cause != UINT32_MAX)
        effect_memory_explain(&memory, roots->sync_failure.cause);
    effect_sync_queue_free(&scan, &queue);
    effect_memory_free(&memory);
    return build->status;
}
