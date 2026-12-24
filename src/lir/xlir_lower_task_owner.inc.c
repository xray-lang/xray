/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_task_owner.inc.c - A Task handle ends with its last name
 *
 * KEY CONCEPT:
 *   A Task handle keeps the value of its constructor: no edge carries one. The
 *   bindings and values of Checked XIR that own it are its names. A forward
 *   pass finds the names held where each block starts, and the lowering of a
 *   block follows them to every point, so a landing knows what to release.
 *   Checked XIR alone says where a name ends.
 */

/* One held name on top of the names that were there before it. Equal lists
 * share one node, so comparing two points compares two numbers. */
typedef struct LowerTaskName {
    uint32_t below, first_above, next_above; /* one plus a node */
    uint32_t name, made;                     /* a value, and the instruction that made the handle */
    uint32_t depth;
    bool again; /* a name below names the same handle */
} LowerTaskName;

/* The name of a handle that a call took. The callee only borrowed it, so the
 * blocks behind the call release it. */
#define LOWER_TASK_PASSED UINT32_MAX

static bool lower_array_task_owner(const LowerFunction *f, const XrXirInstruction *op) {
    return (op->op == XR_XIR_ARRAY_GET || lower_task_aggregate(f->owner, op)) && lower_task_type(f->owner, op->type);
}

static bool lower_makes_task(const LowerFunction *f, const XrXirInstruction *op) {
    return xr_xir_op_is_spawn(op->op) || lower_array_task_owner(f, op);
}

static bool lower_task_named(const LowerFunction *f, uint32_t held, uint32_t made) {
    while (held && f->tasks.names[held - 1].made != made) held = f->tasks.names[held - 1].below;
    return held != 0;
}

static bool lower_task_name(LowerFunction *f, uint32_t *held, uint32_t name, uint32_t made) {
    LowerTasks *tasks = &f->tasks;
    uint32_t *first = *held ? &tasks->names[*held - 1].first_above : &tasks->first;
    for (uint32_t n = *first; n; n = tasks->names[n - 1].next_above)
        if (tasks->names[n - 1].name == name && tasks->names[n - 1].made == made) {
            *held = n;
            return true;
        }
    if (tasks->count == tasks->capacity) {
        uint32_t capacity = tasks->capacity ? tasks->capacity * 2 : 16;
        LowerTaskName *grown = capacity > tasks->capacity ? lower_alloc(f->owner, capacity, sizeof(*grown)) : NULL;
        if (!grown) return lower_error(f->owner, XR_LIR_OUT_OF_MEMORY, "task owner allocation failed"), false;
        if (tasks->count) memcpy(grown, tasks->names, (size_t) tasks->count * sizeof(*grown));
        xr_free(tasks->names);
        tasks->names = grown;
        tasks->capacity = capacity;
        first = *held ? &tasks->names[*held - 1].first_above : &tasks->first;
    }
    tasks->names[tasks->count] = (LowerTaskName) {.below = *held, .next_above = *first, .name = name, .made = made,
        .depth = *held ? tasks->names[*held - 1].depth + 1 : 1, .again = lower_task_named(f, *held, made)};
    *first = *held = ++tasks->count;
    return true;
}

/* Takes NAME out of HELD. MADE receives one plus the instruction that made
 * its handle, or zero for a name that is not held. */
static bool lower_task_unname(LowerFunction *f, uint32_t *held, uint32_t name, uint32_t *made) {
    uint32_t above = 0, at = *held;
    for (; at && f->tasks.names[at - 1].name != name; at = f->tasks.names[at - 1].below) ++above;
    *made = at ? f->tasks.names[at - 1].made + 1 : 0;
    if (!at) return true;
    uint32_t top = *held;
    *held = f->tasks.names[at - 1].below;
    /* The names above it keep their order. */
    for (; above; --above) {
        uint32_t node = top;
        for (uint32_t n = 1; n < above; ++n) node = f->tasks.names[node - 1].below;
        if (!lower_task_name(f, held, f->tasks.names[node - 1].name, f->tasks.names[node - 1].made)) return false;
    }
    return true;
}

/* Whether every way to block B passed the only use of the handle that MADE
 * constructed, an await that ended. */
static bool lower_task_delivered(const LowerFunction *f, uint32_t b, uint32_t made) {
    const XrXirTypes *types = f->owner->source->types;
    const XrXirInstruction *spawn = &f->source->instructions[made];
    if (!xr_xir_op_is_spawn(spawn->op) || !xr_xir_type_is_owned(types, xr_xir_task_element(types, spawn->type)) ||
        (f->unwind.sources && f->unwind.sources[b])) return false;
    uint32_t await = f->tasks.awaits[made];
    for (uint32_t n = 0; await && n < f->ordered; ++n) {
        const XrXirInstruction *wait = &f->source->instructions[await - 1];
        for (uint32_t e = 0; e < lower_edge_count(f->owner, f->source, wait); ++e)
            if (wait->targets[e] == b) return true;
        const LowerTaskPredecessor *prior = &f->task_predecessors[b];
        if (!prior->first_forward || prior->multiple) return false;
        b = prior->first_forward - 1;
    }
    return false;
}

static bool lower_task_drop(LowerFunction *f, XrLirBlock into, XrLirOp op, XrLirSource source, uint32_t made,
    bool delivered) {
    XrLirInstruction release = {.op=op, .type=XR_LIR_UNIT, .source=source,
        .operands=&f->values[f->source->parameter_count + made], .operand_count=1,
        .bits=delivered ? XR_LIR_RELEASE_DELIVERED : 0};
    return lower_build(f->owner, xr_lir_emit_effect(f->owner->module, into, &release));
}

/* Ends NAME in block B. The last name of a handle releases it. The forward
 * pass has no block to release INTO. */
static bool lower_task_end(LowerFunction *f, uint32_t b, uint32_t *held, uint32_t name, const XrLirBlock *into) {
    uint32_t made = 0;
    if (!lower_task_unname(f, held, name, &made)) return false;
    if (!made || !into || lower_task_named(f, *held, made - 1)) return true;
    return lower_task_drop(f, *into, XR_LIR_TASK_RELEASE, lower_source(f->owner), made - 1,
        lower_task_delivered(f, b, made - 1));
}

/* The callee of a move parameter borrows the handle that the caller gave up. */
static bool lower_task_passes(const LowerFunction *f, const XrXirInstruction *op, uint32_t argument) {
    const XrXirModule *m = f->owner->source;
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        const XrXirTypeNode *signature = xr_xir_callable_signature(m->types,
            xr_xir_operand_type(f->source, (uint32_t) op->immediate));
        return signature && argument < signature->parameter_count &&
            signature->parameters[argument].mode == XR_PARAM_MOVE;
    }
    if ((op->op != XR_XIR_CALL && op->op != XR_XIR_INVOKE && !xr_xir_op_is_spawn(op->op)) ||
        op->immediate < 0 || (uint64_t) op->immediate >= m->function_count) return false;
    uint32_t prefix = xr_xir_op_is_scoped_spawn(op->op) ? 1u : 0u;
    const XrXirFunction *callee = &m->functions[op->immediate];
    return argument >= prefix && argument - prefix < callee->parameter_count &&
        xr_xir_declared_parameter_mode(m->types, callee->parameters[argument - prefix], callee->consume_parameters,
            callee->consume_parameter_count, argument - prefix) == XR_PARAM_MOVE;
}

/* A module binding of the root script keeps its handle until the script ends.
 * Its load names the published handle, or the Cell of a mutable one. */
static uint32_t lower_task_published(const LowerFunction *f, const XrXirInstruction *load) {
    const uint32_t *locals = f->owner->script_locals;
    if (load->op != XR_XIR_SLOT_LOAD || !locals || !locals[load->immediate]) return 0;
    uint32_t published = locals[load->immediate] - 1;
    if (f->owner->source->declarations->slots[load->immediate].mutable)
        published = f->source->instructions[published - f->source->parameter_count].args[0];
    return f->tasks.made[published];
}

/* What operation I of block B does to the names HELD before it. */
static bool lower_task_step(LowerFunction *f, uint32_t b, uint32_t i, uint32_t *held, const XrLirBlock *into) {
    LowerTasks *tasks = &f->tasks;
    if (!tasks->made) return true;
    const XrXirInstruction *op = &f->source->instructions[i];
    uint32_t result = f->source->parameter_count + i, made = 0;
    if (op->op == XR_XIR_RELEASE) return lower_task_end(f, b, held, op->args[0], into);
    if (op->op == XR_XIR_VALUE_TAKE) {
        if (tasks->stays[op->args[0]]) {
            tasks->made[result] = tasks->made[op->args[0]];
            return true;
        }
        if (!lower_task_unname(f, held, op->args[0], &made)) return false;
    } else if (lower_state_read(f->source, op)) {
        if (!tasks->made[op->args[0]]) return true;
        if (op->op == XR_XIR_PLACE_TAKE && tasks->stays[op->args[0]]) {
            for (uint32_t n = *held; n && !made; n = tasks->names[n - 1].below)
                if (tasks->names[n - 1].name == op->args[0]) made = tasks->names[n - 1].made + 1;
            tasks->made[result] = made;
            return true;
        }
        if (op->op == XR_XIR_PLACE_TAKE) {
            if (!lower_task_unname(f, held, op->args[0], &made)) return false;
        } else {
            const XrXirInstruction *binding = lower_place_definition(f->source, op->args[0]);
            made = binding ? lower_task_published(f, binding) : 0;
            for (uint32_t n = *held; n && !made; n = tasks->names[n - 1].below)
                if (tasks->names[n - 1].name == op->args[0]) made = tasks->names[n - 1].made + 1;
        }
    } else if (op->op == XR_XIR_SLOT_INIT) {
        if (!f->owner->source->declarations->slots[op->immediate].mutable) made = tasks->made[op->args[0]];
    } else if (op->op == XR_XIR_SLOT_LOAD) {
        made = lower_task_published(f, op);
        tasks->made[result] = made;
        if (f->owner->source->declarations->slots[op->immediate].mutable) return true;
    } else if (op->op == XR_XIR_LOCAL_UNINIT) {
        return true;
    } else if (lower_state_new(op->op) || lower_state_write(f->source, op)) {
        bool write = lower_state_write(f->source, op);
        uint32_t stored = op->args[write ? 1 : 0], cell = write ? op->args[0] : result, before = 0;
        if ((made = tasks->made[stored]) == 0) return true;
        if (lower_store_takes(op->op) && !lower_task_unname(f, held, stored, &before)) return false;
        /* The next handle is held before the previous one ends. */
        if ((write && !lower_task_unname(f, held, cell, &before)) || !lower_task_name(f, held, cell, made - 1))
            return false;
        tasks->made[cell] = made;
        return !write || !before || !into || lower_task_named(f, *held, before - 1) ||
            lower_task_drop(f, *into, XR_LIR_TASK_RELEASE, lower_source(f->owner), before - 1, false);
    } else {
        bool terminal = op->op == XR_XIR_INVOKE || op->op == XR_XIR_INVOKE_INDIRECT;
        uint32_t count = terminal || xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_CALL ||
            op->op == XR_XIR_CALL_INDIRECT ? op->args[1] : 0;
        for (uint32_t a = 0; a < count; ++a) {
            uint32_t value = f->source->operands[op->args[0] + a];
            if (!tasks->made[value] || !lower_task_passes(f, op, a)) continue;
            if (!terminal) {
                if (!lower_task_end(f, b, held, value, into)) return false;
            } else if (!lower_task_unname(f, held, value, &made) ||
                (made && !lower_task_name(f, held, LOWER_TASK_PASSED, made - 1))) return false;
        }
        made = lower_makes_task(f, op) ? i + 1 : 0;
    }
    if (!made) return true;
    tasks->made[result] = made;
    return lower_task_name(f, held, result, made - 1);
}

/* Starts block B with the names that every way to it holds. */
static bool lower_task_enter(LowerFunction *f, uint32_t b, uint32_t *held, const XrLirBlock *into) {
    if (!f->tasks.made) return true;
    *held = f->task_predecessors[b].incoming;
    while (*held && f->tasks.names[*held - 1].name == LOWER_TASK_PASSED)
        if (!lower_task_end(f, b, held, LOWER_TASK_PASSED, into)) return false;
    return true;
}

/* Releases into INTO the handles held at the current point, the last name
 * first. The names from KEEP down stay. */
static bool lower_task_releases(LowerFunction *f, XrLirBlock into, XrLirOp op, uint32_t keep) {
    if (!f->tasks.made) return true;
    uint32_t at = f->tasks.held;
    for (; at && at != keep; at = f->tasks.names[at - 1].below)
        if (!f->tasks.names[at - 1].again &&
            !lower_task_drop(f, into, op, lower_source(f->owner), f->tasks.names[at - 1].made, false)) return false;
    return at == keep || (lower_error(f->owner, XR_LIR_VERIFY_ERROR, "a kept task owner is not held here"), false);
}

/* The names that a cleanup in block TARGET still finds. */
static uint32_t lower_task_kept(const LowerFunction *f, uint32_t target) {
    return f->tasks.made ? f->task_predecessors[target].incoming : 0;
}

/* The names that two ways share, from the first one on. */
static uint32_t lower_task_common(const LowerFunction *f, uint32_t a, uint32_t b) {
    while (a != b) {
        uint32_t left = a ? f->tasks.names[a - 1].depth : 0, right = b ? f->tasks.names[b - 1].depth : 0;
        if (left >= right) a = f->tasks.names[a - 1].below;
        if (right >= left) b = f->tasks.names[b - 1].below;
    }
    return a;
}

/* A binding can also hold the handle of a formal, which the caller owns. */
static bool lower_binds_task(const LowerFunction *f, const XrXirInstruction *op) {
    return lower_state_new(op->op) && lower_task_type(f->owner, xr_xir_op_makes_cell(op->op) ?
        xr_xir_cell_element(f->owner->source->types, op->type) : op->type);
}

/* Notes the handles whose one use is an await, and the bindings that only some
 * ways hand over. Such a binding keeps its name on all of them, up to the
 * release that asks whether it is still held: who takes a handle only borrows
 * it, so the binding can end last. */
static bool lower_task_awaits(LowerFunction *f) {
    const XrXirFunction *body = f->source;
    uint8_t *used = lower_alloc(f->owner, body->instruction_count, sizeof(*used));
    if (!used) return false;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_RELEASE) {
            f->tasks.stays[op->args[0]] |= op->immediate != 0;
            continue;
        }
        uint32_t count = xir_instruction_operand_count(body, op, f->owner->source);
        uint32_t stride = op->op == XR_XIR_PHI ? 2u : 1u;
        for (uint32_t a = stride - 1; a < count; a += stride) {
            uint32_t value = lower_operand_at(body, op, a);
            if (value < body->parameter_count) continue;
            uint32_t made = value - body->parameter_count;
            f->tasks.awaits[made] = op->op == XR_XIR_TASK_AWAIT && !used[made] ? i + 1 : 0;
            used[made] = 1;
        }
    }
    xr_free(used);
    return true;
}

/* Every way into a block must hold the same names. A cleanup keeps what all
 * its entries share, and each entry releases the rest first. */
static bool lower_local_task_owners(LowerFunction *f) {
    const XrXirFunction *body = f->source;
    LowerTasks *tasks = &f->tasks;
    bool relevant = false;
    for (uint32_t i = 0; i < body->instruction_count && !relevant; ++i)
        relevant = lower_makes_task(f, &body->instructions[i]) || lower_binds_task(f, &body->instructions[i]);
    if (!relevant) return true;
    f->task_predecessors = lower_alloc(f->owner, body->block_count, sizeof(*f->task_predecessors));
    tasks->made = lower_alloc(f->owner, (size_t) body->parameter_count + body->instruction_count, sizeof(*tasks->made));
    tasks->awaits = lower_alloc(f->owner, body->instruction_count, sizeof(*tasks->awaits));
    tasks->stays = lower_alloc(f->owner, (size_t) body->parameter_count + body->instruction_count, sizeof(*tasks->stays));
    if (!f->task_predecessors || !tasks->made || !tasks->awaits || !tasks->stays || !lower_task_awaits(f)) return false;
    bool good = true;
    for (uint32_t n = 0; n < f->ordered && good; ++n) {
        uint32_t b = f->order[n], held = 0;
        const XrXirBlock *block = &body->blocks[b];
        const XrXirInstruction *term = lower_term(f->owner, body, b);
        if (!term || !lower_task_enter(f, b, &held, NULL)) return false;
        uint32_t unwind = lower_unwind_target(f, b);
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            if (unwind && lower_unwinds(f->owner, body, &body->instructions[i])) {
                LowerTaskPredecessor *entry = &f->task_predecessors[unwind - 1];
                entry->incoming = entry->reached ? lower_task_common(f, entry->incoming, held) : held;
                entry->reached = true;
            }
            if (!lower_task_step(f, b, i, &held, NULL)) return false;
        }
        for (uint32_t e = 0; e < lower_edge_count(f->owner, body, term) && good; ++e) {
            uint32_t target = term->targets[e], rank = f->next[target];
            LowerTaskPredecessor *prior = &f->task_predecessors[target];
            uint32_t common = prior->reached ? lower_task_common(f, prior->incoming, held) : held;
            /* Only a cleanup that is still ahead can settle for a shared part. */
            if (prior->reached && (common != prior->incoming || common != held) &&
                (rank <= n || !lower_unwind_receives(f, target))) {
                f->owner->block = b;
                f->owner->instruction = (uint32_t) (term - body->instructions);
                good = false;
                break;
            }
            prior->incoming = common;
            prior->reached = true;
            if (!prior->first_forward && n < rank) prior->first_forward = b + 1;
            else prior->multiple = true;
        }
    }
    return good || lower_unsupported(f->owner, "conditional or repeated task owner construction");
}
