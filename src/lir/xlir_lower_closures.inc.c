/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_closures.inc.c - Where a closure keeps what it captures
 *
 * KEY CONCEPT:
 *   An environment in the frame of its function borrows all that it names and
 *   ends with the frame. An environment on the heap owns its captures, and the
 *   function value owns the environment. A closure stays in the frame when no
 *   one else keeps it and all that it captures belongs to a caller or is plain
 *   bytes. The receiver is all that a method value captures. A function value
 *   that gets a type with more errors is captured by the one that stands for it.
 *   A variable that a heap environment captures moves to a Cell with an owner
 *   count of its own, in every function that names it.
 *   A variable that is in use while its function waits moves there as well,
 *   unless one of its closures has no heap form: the C stack that a frame
 *   environment names does not outlast a wait.
 */
enum {
    LOWER_CLOSURE_HEAP = 1,  /* Closure or method value: its environment is on the heap. */
    LOWER_CELL_OWNED = 2,    /* Cell: heap environments share it. */
    LOWER_FORMAL_BOUNDED = 4 /* Captured function value: a caller may end it with the call. */
};

/* A constructor with captures that the lowering has to place. */
typedef struct LowerClosure {
    uint32_t function, instruction;
} LowerClosure;

static bool lower_closure_fact(const Lower *c, uint32_t function, uint32_t value, uint8_t fact) {
    return c->closures && c->closures[function] && (c->closures[function][value] & fact);
}
/* Each closure names a binding by a reference of its own. */
static bool lower_owned_cell(const Lower *c, uint32_t function, uint32_t value) {
    return lower_closure_fact(c, function, xr_xir_borrowed_binding(&c->source->functions[function], value),
        LOWER_CELL_OWNED);
}
/* A direct String read has no environment. */
static bool lower_text_reference(const Lower *c, uint32_t function, uint32_t instruction) {
    return c->text_calls && c->text_calls[function] && c->text_calls[function][instruction];
}
/* The number of values that the function value made at INSTRUCTION captures. A
 * method that is called at once makes none. */
static uint32_t lower_closure_size(const Lower *c, uint32_t function, uint32_t instruction) {
    const XrXirInstruction *op = &c->source->functions[function].instructions[instruction];
    if (op->op == XR_XIR_CLASS_METHOD_REF) return lower_class_call(c, function, instruction) ? 1 : 0;
    if (op->op == XR_XIR_FUNCTION_REF) return lower_text_reference(c, function, instruction) ? 0 : op->args[1];
    return lower_adapts_error(c, &c->source->functions[function], op) ? 1 : 0;
}
static uint32_t lower_closure_capture(const XrXirFunction *f, const XrXirInstruction *reference, uint32_t p) {
    return reference->op == XR_XIR_FUNCTION_REF ? f->operands[reference->args[0] + p] : reference->args[0];
}
static bool lower_heap_closure(const Lower *c, uint32_t function, uint32_t instruction) {
    return lower_closure_fact(c, function, c->source->functions[function].parameter_count + instruction,
        LOWER_CLOSURE_HEAP);
}
static XrLirType lower_owned_cell_type(const Lower *c, XrXirType type) {
    XrXirType payload = xr_xir_contents(c->source->types, type);
    return lower_map_type(c, payload) ? c->owned_map_cell : c->owned_i64_cell;
}
/* The physical type of a value. That of a binding depends on who captures it. */
static XrLirType lower_stored_type(const LowerFunction *f, uint32_t value, XrXirType type) {
    if (lower_owned_cell(f->owner, f->owner->function, value)) return lower_owned_cell_type(f->owner, type);
    const XrXirInstruction *made = lower_place_definition(f->source, value);
    if (made && lower_adapts_error(f->owner, f->source, made))
        return lower_type(f->owner, lower_made_callable(f->owner, f->source, made));
    XrXirType contents = lower_binding_contents(f->owner, f->source, value);
    return contents == XR_XIR_NEVER ? lower_type(f->owner, type) : lower_cell_type(f->owner, contents);
}

static bool lower_closure_mark(Lower *c, uint32_t function, uint32_t value, uint8_t fact, bool *changed) {
    const XrXirFunction *body = &c->source->functions[function];
    size_t count = (size_t)body->parameter_count + body->instruction_count;
    if (!c->closures) {
        c->closures = lower_alloc(c, c->source->function_count, sizeof(*c->closures));
        if (!c->closures) return false;
    }
    if (!c->closures[function]) {
        c->closures[function] = lower_alloc(c, count, 1);
        if (!c->closures[function]) return false;
    }
    XR_DCHECK(value < count, "a closure fact names a value of its function");
    if (c->closures[function][value] & fact) return true;
    if (c->closure_trial) {
        if (c->closure_mark_count == c->closure_mark_capacity) {
            uint32_t capacity = c->closure_mark_capacity ? c->closure_mark_capacity * 2 : 32;
            LowerClosureMark *grown = capacity > c->closure_mark_capacity ?
                lower_alloc(c, capacity, sizeof(*grown)) : NULL;
            if (!grown) return false;
            if (c->closure_mark_count) memcpy(grown, c->closure_marks, c->closure_mark_count * sizeof(*grown));
            xr_free(c->closure_marks);
            c->closure_marks = grown;
            c->closure_mark_capacity = capacity;
        }
        c->closure_marks[c->closure_mark_count++] = (LowerClosureMark){function, value, fact};
    }
    c->closures[function][value] |= fact;
    *changed = true;
    return true;
}

/* The one Cell or binding behind VALUE, a formal or a constructor in BODY. */
static uint32_t lower_captured_cell(const XrXirFunction *body, uint32_t value) {
    const XrXirInstruction *name;
    while ((name = lower_place_definition(body, value)) &&
        (name->op == XR_XIR_COPY || xr_xir_op_borrows_binding(body, name))) value = name->args[0];
    return value;
}

/* VALUE is the storage of a variable that a heap environment captures. */
static bool lower_owned_cell_mark(Lower *c, uint32_t function, uint32_t value, bool *changed) {
    const XrXirFunction *body = &c->source->functions[function];
    uint32_t cell = lower_captured_cell(body, value);
    const XrXirInstruction *made = lower_place_definition(body, cell);
    if (made ? made->op != XR_XIR_LOCAL_NEW :
            cell >= c->source->declarations->functions[function].capture_count)
        return lower_unsupported(c, "owned captured binding requires its actual local Cell constructor");
    for (;; value = lower_place_definition(body, value)->args[0]) {
        if (!lower_closure_mark(c, function, value, LOWER_CELL_OWNED, changed)) return false;
        if (value == cell) return true;
    }
}

/* The operation gives its result the environment of its operand. */
static bool lower_closure_alias(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    return (op->op == XR_XIR_COPY || op->op == XR_XIR_VALUE_TAKE || op->op == XR_XIR_FUNCTION_WEAKEN) &&
        !lower_adapts_error(c, f, op);
}
/* The operation captures its operands in an environment. */
static bool lower_closure_captures_operands(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    return op->op == XR_XIR_FUNCTION_REF || lower_adapts_error(c, f, op);
}
static bool lower_moves_argument(const Lower *c, const XrXirFunction *f, const XrXirInstruction *call, uint32_t a) {
    if (call->op == XR_XIR_CALL || call->op == XR_XIR_INVOKE) {
        const XrXirFunction *callee = &c->source->functions[call->immediate];
        return a < callee->parameter_count && xr_xir_declared_parameter_mode(c->source->types, callee->parameters[a],
            callee->consume_parameters, callee->consume_parameter_count, a) == XR_PARAM_MOVE;
    }
    const XrXirTypeNode *signature = xr_xir_type_node(c->source->types,
        xr_xir_operand_type(f, (uint32_t)call->immediate));
    return !signature || a >= signature->parameter_count || signature->parameters[a].mode == XR_PARAM_MOVE;
}
/* Whether operand A of OP needs a function value with an owner. A heap
 * environment is one too, once the closures around it have their place. */
static bool lower_closure_kept(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    if (lower_closure_alias(c, f, op) || op->op == XR_XIR_RELEASE ||
        lower_closure_captures_operands(c, f, op)) return false;
    return (op->op != XR_XIR_CALL && op->op != XR_XIR_INVOKE && op->op != XR_XIR_CALL_INDIRECT &&
        op->op != XR_XIR_INVOKE_INDIRECT) || lower_moves_argument(c, f, op, a);
}
/* Whether another function may keep the function value that is operand A of OP.
 * The placement of a closure counts this. No other function value has one. */
static bool lower_closure_escapes(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    if (lower_closure_captures_operands(c, f, op)) return true;
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE)
        return xr_xir_function_parameter_escaping(&c->source->functions[op->immediate], a);
    if (op->op != XR_XIR_CALL_INDIRECT && op->op != XR_XIR_INVOKE_INDIRECT) return false;
    const XrXirTypeNode *signature = xr_xir_type_node(c->source->types,
        xr_xir_operand_type(f, (uint32_t)op->immediate));
    return !signature || a >= signature->parameter_count || signature->parameters[a].escaping;
}
/* The constructor that VALUE names, or UINT32_MAX for any other value. */
static uint32_t lower_closure_constructor(const Lower *c, const XrXirFunction *f, uint32_t value) {
    const XrXirInstruction *op;
    while ((op = lower_place_definition(f, value)) && lower_closure_alias(c, f, op)) value = op->args[0];
    return op && (lower_closure_captures_operands(c, f, op) || op->op == XR_XIR_CLASS_METHOD_REF) ?
        value - f->parameter_count : UINT32_MAX;
}

/* Whether the function owns what it captures here, so that an environment in
 * its frame could outlive it. */
static bool lower_capture_owned(const Lower *c, uint32_t function, uint32_t value) {
    const XrXirFunction *f = &c->source->functions[function];
    XrXirType type = xr_xir_operand_type(f, value);
    if (xr_xir_type_is_cell(c->source->types, type))
        return value >= f->parameter_count && lower_owned_cell(c, function, value);
    if (!lower_managed_type(c, lower_type(c, type))) return false;
    if (xr_xir_type_is_callable(c->source->types, type)) {
        uint32_t constructor = lower_closure_constructor(c, f, value);
        if (constructor != UINT32_MAX) return lower_heap_closure(c, function, constructor);
        const XrXirInstruction *op;
        while ((op = lower_place_definition(f, value)) && (op->op == XR_XIR_COPY || op->op == XR_XIR_FUNCTION_WEAKEN))
            value = op->args[0];
    }
    return value >= f->parameter_count || xr_xir_declared_parameter_mode(c->source->types, type,
        f->consume_parameters, f->consume_parameter_count, value) == XR_PARAM_MOVE;
}

/* A creator that can wait parks its frame. A callback may then run on another
 * worker, so its environment is an owner of its own. A variable stays where it
 * is. */
static bool lower_parked_closure(Lower *c, uint32_t function, uint32_t instruction) {
    XrXirFunctionEffects effect;
    if (xr_xir_compile_specialization_control(c->request->closed, function, &effect) != XR_XIR_OK ||
        effect.suspend == XR_XIR_EFFECT_NONE) return false;
    const XrXirFunction *body = &c->source->functions[function];
    for (uint32_t p = 0; p < lower_closure_size(c, function, instruction); ++p)
        if (xr_xir_type_is_cell(c->source->types,
                xr_xir_operand_type(body, lower_closure_capture(body, &body->instructions[instruction], p)))) return false;
    return true;
}

static bool lower_closure_inventory(Lower *c, LowerClosure **output, uint32_t *count) {
    uint32_t capacity = 0;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        *count = 0;
        for (uint32_t f = 0; f < c->source->function_count; ++f) {
            const XrXirFunction *body = &c->source->functions[f];
            for (uint32_t i = 0; c->active[f] && i < body->instruction_count; ++i) {
                if (!lower_closure_size(c, f, i)) continue;
                if (pass) (*output)[*count] = (LowerClosure){f, i};
                if (*count == UINT32_MAX) return lower_unsupported(c, "closure count");
                ++*count;
            }
        }
        if (pass || !*count) return true;
        capacity = *count;
        *output = lower_alloc(c, capacity, sizeof(**output));
        if (!*output) return false;
    }
    return true;
}

/* What decides the place of one closure alone, and what its uses decide. */
static bool lower_closure_uses(Lower *c, const LowerClosure *closures, uint32_t count, bool *changed) {
    for (uint32_t n = 0; n < count; ++n) {
        const LowerClosure *row = &closures[n];
        const XrXirFunction *body = &c->source->functions[row->function];
        const XrXirInstruction *reference = &body->instructions[row->instruction];
        XrXirLifetime lifetime;
        uint32_t value = body->parameter_count + row->instruction;
        /* The uses below decide alone about any other function value. */
        if (reference->op != XR_XIR_FUNCTION_REF) lifetime = XR_XIR_LIFETIME_ACTIVATION;
        else if (xr_xir_compile_closure_placement(c->request->closed, row->function, value, &lifetime) != XR_XIR_OK)
            lifetime = XR_XIR_LIFETIME_UNRESOLVED;
        bool atomic = false;
        for (uint32_t p = 0; p < lower_closure_size(c, row->function, row->instruction); ++p)
            atomic |= xr_lir_atomic_handle(lower_type(c,
                xr_xir_operand_type(body, lower_closure_capture(body, reference, p))));
        if ((lifetime != XR_XIR_LIFETIME_ACTIVATION || atomic || lower_parked_closure(c, row->function, row->instruction)) &&
            !lower_closure_mark(c, row->function, value, LOWER_CLOSURE_HEAP, changed)) return false;
        if (n && closures[n - 1].function == row->function) continue;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (xr_xir_op_uses_owner_slots(op->op)) continue;
            uint32_t operands = xir_instruction_operand_count(body, op, c->source);
            for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < operands; a += op->op == XR_XIR_PHI ? 2u : 1u) {
                uint32_t used = xr_xir_op_uses_operand_table(op->op) ? body->operands[op->args[0] + a] : op->args[a];
                if (!xr_xir_type_is_callable(c->source->types, xr_xir_operand_type(body, used))) continue;
                uint32_t constructor = lower_closure_constructor(c, body, used);
                if (constructor == UINT32_MAX || !lower_closure_size(c, row->function, constructor)) continue;
                bool placed = body->instructions[constructor].op == XR_XIR_FUNCTION_REF;
                if ((lower_closure_kept(c, body, op, a) || (!placed && lower_closure_escapes(c, body, op, a))) &&
                    !lower_closure_mark(c, row->function, body->parameter_count + constructor, LOWER_CLOSURE_HEAP, changed))
                    return false;
            }
        }
    }
    return true;
}

/* One closure and what it captures decide about each other. */
static bool lower_closure_captures(Lower *c, const LowerClosure *row, bool *changed) {
    const XrXirFunction *body = &c->source->functions[row->function];
    const XrXirInstruction *reference = &body->instructions[row->instruction];
    uint32_t target = (uint32_t)reference->immediate;
    bool heap = lower_heap_closure(c, row->function, row->instruction);
    for (uint32_t p = 0; p < lower_closure_size(c, row->function, row->instruction); ++p) {
        uint32_t capture = lower_closure_capture(body, reference, p);
        XrXirType type = xr_xir_operand_type(body, capture);
        if (xr_xir_type_is_cell(c->source->types, type)) {
            if (!heap && !lower_owned_cell(c, row->function, capture) && !lower_owned_cell(c, target, p)) continue;
            XrLirType cell = lower_type(c, type);
            if (cell != XR_LIR_I64_CELL && cell != XR_LIR_MAP_STRING_I64_CELL)
                return lower_unsupported(c, "FUNCTION_REF captured physical binding transport");
            if (!lower_owned_cell_mark(c, row->function, capture, changed) ||
                !lower_closure_mark(c, target, p, LOWER_CELL_OWNED, changed)) return false;
        }
        if (!heap && lower_capture_owned(c, row->function, capture)) {
            if (!lower_closure_mark(c, row->function, body->parameter_count + row->instruction,
                    LOWER_CLOSURE_HEAP, changed)) return false;
            heap = true;
        }
        uint32_t inner = heap && xr_xir_type_is_callable(c->source->types, type) ?
            lower_closure_constructor(c, body, capture) : UINT32_MAX;
        if (inner != UINT32_MAX && lower_closure_size(c, row->function, inner) &&
            !lower_closure_mark(c, row->function, body->parameter_count + inner, LOWER_CLOSURE_HEAP, changed))
            return false;
    }
    return true;
}

/* Whether the captured function value can name an environment that ends with a
 * call: that of a caller, or one in this frame. */
static bool lower_capture_bounded(const Lower *c, uint32_t function, uint32_t value) {
    const XrXirFunction *f = &c->source->functions[function];
    const XrXirInstruction *op;
    while ((op = lower_place_definition(f, value)) && lower_closure_alias(c, f, op)) value = op->args[0];
    if (!op) return value < c->source->declarations->functions[function].capture_count ?
        lower_closure_fact(c, function, value, LOWER_FORMAL_BOUNDED) : !xr_xir_function_parameter_escaping(f, value);
    uint32_t size = lower_closure_size(c, function, value - f->parameter_count);
    if (!size) return false;
    if (!lower_heap_closure(c, function, value - f->parameter_count)) return true;
    for (uint32_t p = 0; p < size; ++p) {
        uint32_t capture = lower_closure_capture(f, op, p);
        if (xr_xir_type_is_callable(c->source->types, xr_xir_operand_type(f, capture)) &&
            lower_capture_bounded(c, function, capture)) return true;
    }
    return false;
}

/* A frame environment holds bytes and what a caller keeps. A heap one owns
 * whatever has a value plan. */
static bool lower_closure_admit(Lower *c, const LowerClosure *row) {
    const XrXirFunction *body = &c->source->functions[row->function];
    const XrXirInstruction *reference = &body->instructions[row->instruction];
    bool heap = lower_heap_closure(c, row->function, row->instruction);
    for (uint32_t p = 0; p < lower_closure_size(c, row->function, row->instruction); ++p) {
        uint32_t capture = lower_closure_capture(body, reference, p);
        XrXirType type = xr_xir_operand_type(body, capture);
        XrLirType physical = lower_type(c, type);
        bool cell = physical == XR_LIR_I64_CELL || physical == XR_LIR_MAP_STRING_I64_CELL;
        if (cell || (!xr_xir_type_is_cell(c->source->types, type) && !xr_lir_task_handle(physical) &&
                !xr_lir_iterator_handle(c->module, physical) && (xr_lir_environment_type(c->module, physical) ||
                    (!heap && (lir_pod_scalar(physical) < XR_POD_SCALAR_COUNT || lower_managed_type(c, physical)))))) continue;
        return lower_unsupported(c, "FUNCTION_REF captured physical binding transport");
    }
    return true;
}

/* What each closure captures decides about it, until nothing moves. */
static bool lower_closure_settle(Lower *c, const LowerClosure *closures, uint32_t count) {
    for (bool changed = count != 0; changed;) {
        changed = false;
        for (uint32_t n = 0; n < count; ++n) {
            c->function = closures[n].function;
            c->instruction = closures[n].instruction;
            if (!lower_closure_captures(c, &closures[n], &changed)) return false;
        }
    }
    for (uint32_t n = 0; n < count; ++n) {
        c->function = closures[n].function;
        c->instruction = closures[n].instruction;
        if (!lower_closure_admit(c, &closures[n])) return false;
    }
    return true;
}

/* The last instruction of the block that names CELL, or UINT32_MAX. */
static uint32_t lower_cell_last_use(const Lower *c, const XrXirFunction *f, const XrXirBlock *block, uint32_t cell) {
    for (uint32_t i = block->first + block->count; i-- > block->first;) {
        const XrXirInstruction *op = &f->instructions[i];
        if (xr_xir_op_uses_owner_slots(op->op) || op->op == XR_XIR_PHI) continue;
        uint32_t operands = xir_instruction_operand_count(f, op, c->source);
        for (uint32_t a = 0; a < operands; ++a) {
            uint32_t used = xr_xir_op_uses_operand_table(op->op) ? f->operands[op->args[0] + a] : op->args[a];
            if (xr_xir_is_root(c->source->types, f, used) && lower_captured_cell(f, used) == cell) return i;
        }
    }
    return UINT32_MAX;
}

/* Whether the function can wait between the constructor of CELL and a use of
 * it. FACTS has room for each block. */
static bool lower_cell_waits(const Lower *c, const XrXirFunction *f, uint32_t cell, uint8_t *facts) {
    enum { NAMED = 1, STARTS = 2, KEPT = 4 /* A block that can follow still reads it. */ };
    uint32_t made = cell - f->parameter_count;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        facts[b] = (uint8_t)((lower_cell_last_use(c, f, block, cell) != UINT32_MAX ? NAMED : 0) |
            (made >= block->first && made - block->first < block->count ? STARTS : 0));
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = f->block_count; b-- > 0;) {
            uint32_t next[3], edges = facts[b] & KEPT ? 0 : xr_xir_block_successors(f, b, next);
            for (uint32_t e = 0; e < edges; ++e)
                if (!(facts[next[e]] & STARTS) && (facts[next[e]] & (NAMED | KEPT))) {
                    facts[b] |= KEPT;
                    changed = true;
                    break;
                }
        }
    }
    for (uint32_t b = 0; b < f->block_count; ++b) {
        if (!(facts[b] & (NAMED | KEPT))) continue;
        const XrXirBlock *block = &f->blocks[b];
        uint32_t end = facts[b] & KEPT ? block->first + block->count : lower_cell_last_use(c, f, block, cell);
        for (uint32_t i = facts[b] & STARTS ? made + 1 : block->first; i < end; ++i)
            if (lower_unwinds(c, f, &f->instructions[i])) return true;
    }
    return false;
}

/* Moves the captured variables to the heap that a wait of this function would
 * leave behind. The rows of one function start at FIRST. */
static bool lower_waiting_cells(Lower *c, const LowerClosure *closures, uint32_t count, uint32_t first) {
    uint32_t function = closures[first].function;
    const XrXirFunction *f = &c->source->functions[function];
    XrXirFunctionEffects effect;
    if (xr_xir_compile_specialization_control(c->request->closed, function, &effect) != XR_XIR_OK ||
        effect.suspend == XR_XIR_EFFECT_NONE) return true;
    uint8_t *facts = lower_alloc(c, f->block_count, 1);
    if (!facts) return false;
    bool good = true, changed = false;
    c->closure_trial = true;
    c->closure_mark_count = 0;
    for (uint32_t n = first; good && n < count && closures[n].function == function; ++n) {
        const XrXirInstruction *reference = &f->instructions[closures[n].instruction];
        for (uint32_t p = 0; good && p < lower_closure_size(c, function, closures[n].instruction); ++p) {
            uint32_t capture = lower_closure_capture(f, reference, p);
            if (!xr_xir_type_is_cell(c->source->types, xr_xir_operand_type(f, capture)) ||
                lower_owned_cell(c, function, capture)) continue;
            uint32_t cell = lower_captured_cell(f, capture);
            if (cell >= f->parameter_count && lower_cell_waits(c, f, cell, facts))
                good = lower_owned_cell_mark(c, function, capture, &changed);
        }
    }
    if (good && changed) good = lower_closure_settle(c, closures, count);
    c->closure_trial = false;
    if (!good && c->closure_refused) {
        while (c->closure_mark_count) {
            LowerClosureMark mark = c->closure_marks[--c->closure_mark_count];
            c->closures[mark.function][mark.value] &= (uint8_t)~mark.fact;
        }
        c->closure_refused = false;
        good = true;
    }
    xr_free(facts);
    return good;
}

static bool lower_closures(Lower *c) {
    LowerClosure *closures = NULL;
    uint32_t count = 0;
    bool changed = false;
    bool good = lower_closure_inventory(c, &closures, &count) && lower_closure_uses(c, closures, count, &changed) &&
        lower_closure_settle(c, closures, count);
    for (uint32_t n = 0; good && n < count; ++n)
        if (!n || closures[n - 1].function != closures[n].function)
            good = lower_waiting_cells(c, closures, count, n);
    for (changed = good && count; good && changed;) {
        changed = false;
        for (uint32_t n = 0; good && n < count; ++n) {
            const XrXirFunction *body = &c->source->functions[closures[n].function];
            const XrXirInstruction *reference = &body->instructions[closures[n].instruction];
            if (reference->op != XR_XIR_FUNCTION_REF) continue;
            for (uint32_t p = 0; good && p < lower_closure_size(c, closures[n].function, closures[n].instruction); ++p) {
                uint32_t capture = lower_closure_capture(body, reference, p);
                if (xr_xir_type_is_callable(c->source->types, xr_xir_operand_type(body, capture)) &&
                    lower_capture_bounded(c, closures[n].function, capture))
                    good = lower_closure_mark(c, (uint32_t)reference->immediate, p, LOWER_FORMAL_BOUNDED, &changed);
            }
        }
    }
    xr_free(closures);
    xr_free(c->closure_marks);
    c->closure_marks = NULL;
    if (!good || !c->scalar_bindings) return good;
    return lower_build(c, xr_lir_cell_type(c->module, (XrLirCellType){XR_LIR_I64, 0}, &c->owned_i64_cell)) &&
        lower_build(c, xr_lir_cell_type(c->module, (XrLirCellType){XR_LIR_MAP_STRING_I64, 0}, &c->owned_map_cell));
}

/* Whether VALUE is a function value without an owner here: a formal that the
 * caller keeps, a function without captures, or a closure in this frame. Such
 * a value is read in place by every block that its definition reaches. */
static bool lower_borrowed_callable(const LowerFunction *f, uint32_t value) {
    const Lower *c = f->owner;
    if (!lower_managed_type(c, lower_type(c, xr_xir_operand_type(f->source, value))) ||
        !xr_xir_type_is_callable(c->source->types, xr_xir_operand_type(f->source, value))) return false;
    bool taken = false;
    const XrXirInstruction *op;
    while ((op = lower_place_definition(f->source, value)) && lower_closure_alias(c, f->source, op)) {
        taken |= op->op == XR_XIR_VALUE_TAKE;
        value = op->args[0];
    }
    if (!op) return !taken && !lower_formal_adopted(c, c->function, f->consuming, value);
    uint32_t made = value - f->source->parameter_count, size = lower_closure_size(c, c->function, made);
    return (size || (op->op == XR_XIR_FUNCTION_REF && !taken)) && !lower_heap_closure(c, c->function, made);
}
static bool lower_unowned_value(const LowerFunction *f, XrLirValue value) {
    return xr_lir_internal_unowned_value(&f->owner->module->functions[f->function.id - 1], value.id);
}
/* A closure in this frame names an environment that nothing can keep. */
static bool lower_frame_closure(const LowerFunction *f, XrLirValue value) {
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    if (!lower_unowned_value(f, value) || function->values[value.id - 1].parameter) return false;
    const XrLirInstructionView *made = xr_lir_internal_value_definition(function, value.id);
    while (made->op == XR_LIR_FUNCTION_WEAKEN) {
        if (function->values[made->operands[0] - 1].parameter) return false;
        made = xr_lir_internal_value_definition(function, made->operands[0]);
    }
    return f->owner->module->functions[made->callee - 1].closure.capture_count != 0;
}
