/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_array_flow.inc.c - Managed binding liveness in the existing SSA state graph
 *
 * KEY CONCEPT:
 *   Address-observed Cells retain physical storage. Value-only managed bindings
 *   and snapshots follow the same live-in equations as scalar local state.
 */
static bool lower_grouped_operands(XrXirOp op) {
    return xr_xir_op_uses_operand_table(op);
}
static uint32_t lower_operand_count(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    static const uint8_t arity[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) operands,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    if (op->op == XR_XIR_BORROW_END || xr_xir_op_borrows_binding(f, op)) return 0;
    /* An optional without a payload names no value; its operand is a filler. */
    if (op->op == XR_XIR_NULLABLE_SOME && xr_xir_nullable_is_unit(c->source->types, op->type)) return 0;
    return lower_grouped_operands(op->op) ? op->args[1] :
        xr_xir_op_answers(op->op) ? xr_xir_answer_operands(c->source, f, op->op) : arity[op->op];
}
/* A reference to a whole binding names the binding. */
static uint32_t lower_operand_at(const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    return xr_xir_borrowed_binding(f, lower_grouped_operands(op->op) ? f->operands[op->args[0] + a] : op->args[a]);
}
/* An indirect call reads its function value as well as its operands. */
static uint32_t lower_read_count(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    return lower_operand_count(c, f, op) + (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT);
}
static uint32_t lower_read_at(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    return a < lower_operand_count(c, f, op) ? lower_operand_at(f, op, a) : (uint32_t)op->immediate;
}
/* A readonly view keeps the owner that its binding names at that moment. */
static bool lower_borrows_owner(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    return op->op == XR_XIR_RANGE_BORROW && !lower_exclusive_view(c, op->type) &&
        !xr_xir_range_of_view(c->source->types, f, op);
}
static bool lower_array_place_consumer(const Lower *c, const XrXirFunction *f, const XrXirInstruction *operation,
    uint32_t a) {
    XrXirOp op = operation->op;
    /* Map edits require their original writable binding. Promoting it would
     * rebuild and retire a temporary Cell at each edit. */
    return a == 0 && (op == XR_XIR_ARRAY_GET || op == XR_XIR_ARRAY_LEN ||
        op == XR_XIR_ARRAY_SET || xr_xir_op_resizes(op) || op == XR_XIR_INDEX_PLACE ||
        op == XR_XIR_PLACE_READ || op == XR_XIR_PLACE_WRITE || op == XR_XIR_MAP_GET ||
        op == XR_XIR_HASH_LEN || op == XR_XIR_HASH_CONTAINS ||
        op == XR_XIR_HASH_KEYS || op == XR_XIR_HASH_VALUES || lower_borrows_owner(c, f, operation));
}

/* The state that holds what VALUE names, when no physical Cell does. */
static uint32_t lower_receiver_state(const LowerFunction *f, uint32_t value) {
    if (!f->array_places) return UINT32_MAX;
    uint32_t cell = f->promoted_arrays[value] ? f->cell_for[value] : f->array_places[value];
    return cell != UINT32_MAX && f->loans && f->loans[cell].id ? UINT32_MAX : cell;
}

static bool lower_array_flow_inventory(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    bool needed = c->arrays || c->string_appends || c->maps;
    for (uint32_t p = 0; !needed && p < source->parameter_count; ++p)
        needed = lower_boxed(c, source, p) ||
            (source->block_count > 1 && lower_managed_type(c, lower_type(c, source->parameters[p])));
    for (uint32_t i = 0; !needed && i < source->instruction_count; ++i) {
        XrXirType type = lower_error_operand(c, source, source->parameter_count + i);
        XrXirType element = lower_binding_contents(c, source, source->parameter_count + i);
        needed = xr_xir_op_is_projection(source->instructions[i].op) ||
            (source->instructions[i].op == XR_XIR_PLACE_BORROW && lower_unfinished_field(source, source->instructions[i].args[0])) ||
            element == XR_XIR_STRING || lower_owned_cell(c, c->function, source->parameter_count + i) ||
            (source->block_count > 1 && (lower_managed_type(c, lower_type(c, type)) ||
            (element != XR_XIR_NEVER && lower_managed_type(c, lower_cell_type(c, element))))) ||
            xr_xir_type_is_callable(c->source->types, element);
    }
    if (!needed) return true;
    f->promoted_arrays = lower_alloc(c, f->value_count, 1);
    f->array_values = lower_alloc(c, f->value_count, sizeof(*f->array_values));
    f->array_places = lower_alloc(c, f->value_count, sizeof(*f->array_places));
    f->value_blocks = lower_alloc(c, f->value_count, sizeof(*f->value_blocks));
    if (f->value_count && (!f->promoted_arrays || !f->array_values || !f->array_places || !f->value_blocks))
        return false;
    for (uint32_t v = 0; v < f->value_count; ++v)
        f->array_values[v] = f->array_places[v] = f->value_blocks[v] = UINT32_MAX;
    for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
        const XrXirBlock *block = &source->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            uint32_t value = source->parameter_count + i;
            const XrXirInstruction *op = &source->instructions[i];
            f->value_blocks[value] = b;
            if (op->op != XR_XIR_LOCAL_NEW) continue;
            XrXirType payload = op->type;
            XrLirType cell = lower_cell_type(c, payload);
            bool promotable = cell == XR_LIR_ARRAY_CELL || cell == XR_LIR_MAP_STRING_I64_CELL ||
                lower_hash_type(c, payload) ||
                xr_xir_type_is_callable(c->source->types, payload) || payload == XR_XIR_STRING;
            f->promoted_arrays[value] = promotable && !lower_boxed(c, source, value);
        }
    }
    if (!lower_view_loan_inventory(f)) return false;
    /* Only identity-free uses may remove a Cell. A call or an exclusive view
     * that borrows the binding gets a Cell for that time alone. */
    for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
        const XrXirBlock *block = &source->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &source->instructions[i];
            uint32_t count = lower_operand_count(f->owner, source, op);
            for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < count;
                 a += op->op == XR_XIR_PHI ? 2u : 1u) {
                uint32_t value = lower_operand_at(source, op, a);
                if (f->promoted_arrays[value]) {
                    bool callable = xr_xir_type_is_callable(c->source->types, lower_binding_contents(c, source, value));
                    if (lower_lent_binding(c, source, op, a) == value || lower_view_loan(f, op)) continue;
                    if (a || (!lower_state_read(source, op) && op->op != XR_XIR_RELEASE &&
                        (callable || (op->op != XR_XIR_STRING_APPEND && !lower_array_place_consumer(c, source, op, a)))))
                        f->promoted_arrays[value] = 0;
                }
            }
        }
    }
    if (!lower_loans_worth(f)) return false;
    lower_view_loans_settle(f);
    return true;
}
static void lower_array_flow_cell(LowerFunction *f, uint32_t value, XrXirType type) {
    XR_DCHECK(f->cell_count < f->value_count, "each managed state has a distinct source value");
    uint32_t cell = f->cell_count++;
    f->array_values[value] = cell;
    f->cell_types[cell] = lower_stored_type(f, value, type);
    f->cell_elements[cell] = lower_array_element(f->owner, type);
}

static bool lower_names_part(XrXirOp op) {
    return op == XR_XIR_OBJECT_PLACE || xr_xir_op_is_projection(op) || op == XR_XIR_PLACE_BORROW;
}
/* An operation on a part of an object reads that object, not the place. */
static uint32_t lower_object_use(const Lower *c, const XrXirFunction *source, const XrXirInstruction *op, uint32_t value) {
    if (lower_names_part(op->op)) return value;
    uint32_t place = value;
    const XrXirInstruction *step;
    while ((step = lower_place_definition(source, place)) && lower_names_part(step->op)) {
        place = step->args[0];
        if (step->op == XR_XIR_OBJECT_PLACE) return place;
    }
    return lower_boxed(c, source, place) ? place : value;
}

/* A borrow does not own bytes. The source's actual Buffer Cell or SSA owner
 * must instead flow across blocks that use one of its derived pointers. */
static uint32_t lower_buffer_receiver_root(const XrXirFunction *body, uint32_t receiver) {
    const XrXirInstruction *definition;
    while ((definition = lower_place_definition(body, receiver)) &&
        (definition->op == XR_XIR_COPY || definition->op == XR_XIR_OWNED_RETAIN))
        receiver = definition->args[0];
    return receiver;
}

static void lower_buffer_pointer_inventory(LowerFunction *f, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t receiver;
    if (!c->buffer_pointer ||
        !lower_buffer_receiver_call(c, f->source, op,
            (XrNativeValue)(XR_NATIVE_VALUE_CLASS + (int)XR_NATIVE_DECLARATION_BUFFER_MUT_PTR), &receiver)) return;
    uint32_t root = lower_buffer_receiver_root(f->source, receiver);
    const XrXirInstruction *definition = lower_place_definition(f->source, root);
    if (definition && xr_xir_op_reads_binding(f->source, definition) && f->cell_for[definition->args[0]] != UINT32_MAX)
        return;
    if (f->array_values[root] == UINT32_MAX)
        lower_array_flow_cell(f, root, xr_xir_operand_type(f->source, root));
    if (root < f->source->parameter_count) f->value_blocks[root] = 0;
}

typedef struct LowerBufferUse {
    LowerFunction *function;
    uint32_t block;
} LowerBufferUse;

static XrXirStatus lower_buffer_use(void *user, const XrXirCompileContext *context,
    const XrXirViewRootEvent *event) {
    (void)context;
    LowerBufferUse *use = user;
    LowerFunction *f = use->function;
    Lower *c = f->owner;
    if (event->kind == XR_XIR_VIEW_ROOT_ABSENT || event->kind == XR_XIR_VIEW_ROOT_BORROWED_PARAMETER ||
        event->kind == XR_XIR_VIEW_ROOT_MODULE) return XR_XIR_OK;
    if (event->root_function != c->function || event->root_value >= f->value_count)
        return XR_XIR_BAD_VALUE;
    uint32_t root = lower_buffer_receiver_root(f->source, event->root_value);
    XrXirType type = xr_xir_operand_type(f->source, root);
    if (type == XR_XIR_BUFFER_STORAGE) return XR_XIR_OK;
    if (!xir_mem_buffer_type(c->source->types, type)) return XR_XIR_BAD_VALUE;
    const XrXirInstruction *definition = lower_place_definition(f->source, root);
    uint32_t cell = definition && xr_xir_op_reads_binding(f->source, definition) ?
        f->cell_for[definition->args[0]] : UINT32_MAX;
    if (cell == UINT32_MAX) cell = f->array_values[root];
    if (cell == UINT32_MAX) return XR_XIR_BAD_VALUE;
    size_t at = (size_t)use->block * f->cell_count + cell;
    if (!f->define[at]) f->use[at] = 1;
    return XR_XIR_OK;
}

static bool lower_buffer_pointer_liveness(LowerFunction *f, uint32_t block, uint32_t instruction) {
    Lower *c = f->owner;
    if (!c->buffer_pointer || f->source->block_count <= 1) return true;
    const XrXirInstruction *op = &f->source->instructions[instruction];
    if (op->op == XR_XIR_PHI) return true;
    for (uint32_t a = 0, count = lower_operand_count(f->owner, f->source, op); a < count; ++a) {
        uint32_t value = lower_operand_at(f->source, op, a);
        XrXirType type = xr_xir_operand_type(f->source, value);
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
        if (!node || node->element != XR_XIR_U8 ||
            (node->kind != XR_XIR_TYPE_MUT_PTR && node->kind != XR_XIR_TYPE_PTR)) continue;
        XrXirStatus status = XR_XIR_OK;
        if (!c->pointer_roots) {
            const XrXirArtifact *artifact = c->request->closed;
            status = xir_compile_view_root_resolver_new(xr_xir_compile_artifact_context(artifact),
                (XirEffectInput){c->source, xr_xir_compile_artifact_construction(artifact), NULL},
                &c->pointer_roots, NULL);
        }
        LowerBufferUse use = {f, block};
        if (status == XR_XIR_OK)
            status = xir_compile_view_root_resolver_query(c->pointer_roots,
                &(XirViewRootRequest){.function=c->function,.value=value,.instruction=instruction},
                lower_buffer_use, &use, NULL, NULL);
        if (status != XR_XIR_OK) {
            c->block = block;
            c->instruction = instruction;
            if (status == XR_XIR_OUT_OF_MEMORY || status == XR_XIR_MEMORY_LIMIT || status == XR_XIR_BUDGET) {
                lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot prepare Buffer pointer owner liveness");
                return false;
            }
            return lower_unsupported(c, "Buffer pointer use has no owning receiver in this activation");
        }
    }
    return true;
}

static bool lower_array_flow_values(LowerFunction *f) {
    Lower *c = f->owner;
    if (!f->array_values) return true;
    const XrXirFunction *source = f->source;
    for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
        const XrXirBlock *block = &source->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &source->instructions[i];
            uint32_t result = source->parameter_count + i;
            lower_buffer_pointer_inventory(f, op);
            if (op->op == XR_XIR_LOCAL_UNINIT && lower_array_element(c, op->type))
                f->array_places[result] = f->cell_for[result];
            uint32_t count = lower_read_count(f->owner, source, op);
            for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < count;
                 a += op->op == XR_XIR_PHI ? 2u : 1u) {
                uint32_t value = lower_object_use(c, source, op, lower_read_at(c, source, op, a));
                uint32_t use_block = op->op == XR_XIR_PHI ? source->operands[op->args[0] + a - 1] : b;
                bool parameter = value < source->parameter_count;
                if (f->value_blocks[value] == use_block || (parameter && !use_block)) continue;
                if (f->array_values[value] != UINT32_MAX || lower_literal(f, value)) continue;
                /* A borrowed formal outlives every block of the call, so blocks
                 * read it in place. */
                if (parameter && !lower_formal_adopted(c, c->function, f->consuming, value)) continue;
                const XrXirInstruction *definition = parameter ? NULL :
                    &source->instructions[value - source->parameter_count];
                /* A caught error is a boxed owner when its exact enum owns a field. */
                XrXirType type = parameter ? source->parameters[value] : lower_error_operand(c, source, value);
                if (!lower_managed_type(f->owner, lower_stored_type(f, value, type)) || lower_borrowed_callable(f, value) ||
                    lower_direct_binding(c, source, value) || (definition &&
                    (definition->op == XR_XIR_SLOT_PLACE ||
                     definition->op == XR_XIR_OBJECT_PLACE || xr_xir_op_is_projection(definition->op) ||
                     definition->op == XR_XIR_LOCAL_UNINIT ||
                     /* Every block of a scope names its group, and none hands it on. */
                     definition->op == XR_XIR_SCOPE_BEGIN ||
                     /* A method that is called at once makes no function value. */
                     (definition->op == XR_XIR_CLASS_METHOD_REF &&
                        !lower_class_call(c, c->function, value - source->parameter_count))))) continue;
                bool cell = lower_owned_cell(c, c->function, value);
                uint32_t root = cell ? lower_captured_cell(source, value) : value;
                if (cell && root < source->parameter_count) continue;
                if (root != value && root >= source->parameter_count) {
                    if (f->array_values[root] == UINT32_MAX)
                        lower_array_flow_cell(f, root, lower_error_operand(c, source, root));
                    f->array_values[value] = f->array_values[root];
                    continue;
                }
                lower_array_flow_cell(f, value, type);
                if (parameter) f->value_blocks[value] = 0;
            }
        }
    }
    return true;
}

/* OP goes through a part of a binding to the binding itself. Another operation
 * on that part has a state for it, which means nothing to this one. */
static bool lower_through_part(const LowerFunction *f, const XrXirInstruction *op) {
    const XrXirInstruction *step = lower_place_definition(f->source, lower_operand_at(f->source, op, 0));
    return step && xr_xir_op_is_projection(step->op) && lower_part(f->owner, f->source, op, 0) == UINT32_MAX;
}

static bool lower_replaces(const LowerFunction *, const XrXirInstruction *);
static void lower_array_flow_liveness(LowerFunction *f, uint32_t b, uint32_t i) {
    if (!f->array_values) return;
    const XrXirFunction *source = f->source;
    const XrXirInstruction *op = &source->instructions[i];
    uint32_t result = source->parameter_count + i;
    if (f->array_values[result] != UINT32_MAX)
        f->define[(size_t)b * f->cell_count + f->array_values[result]] = 1;
    uint32_t count = lower_read_count(f->owner, source, op);
    for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < count;
         a += op->op == XR_XIR_PHI ? 2u : 1u) {
        uint32_t value = lower_object_use(f->owner, source, op, lower_read_at(f->owner, source, op, a));
        uint32_t block = op->op == XR_XIR_PHI ? source->operands[op->args[0] + a - 1] : b;
        uint32_t cell = f->array_values[value];
        if (cell != UINT32_MAX && f->value_blocks[value] != block)
            f->use[(size_t)block * f->cell_count + cell] = 1;
    }
    /* A read or write of a whole binding follows its state directly. What an
     * object holds has a state within one operation only. */
    if (lower_array_place_consumer(f->owner, source, op, 0) && !xr_xir_op_reads_binding(source, op) &&
        !xr_xir_op_writes_binding(source, op) && !lower_through_part(f, op) &&
        !lower_boxed(f->owner, source, lower_operand_at(source, op, 0))) {
        uint32_t cell = lower_receiver_state(f, lower_operand_at(source, op, 0));
        if (cell == UINT32_MAX) return;
        size_t at = (size_t)b * f->cell_count + cell;
        bool replaces = op->op == XR_XIR_PLACE_WRITE && (!f->holds || !f->holds[at] || !lower_replaces(f, op));
        if (!replaces && !f->define[at]) f->use[at] = 1;
        if (op->op == XR_XIR_ARRAY_SET || xr_xir_op_resizes(op->op) || op->op == XR_XIR_PLACE_WRITE)
            f->define[at] = 1;
    }
}
