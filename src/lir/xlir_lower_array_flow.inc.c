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
static uint32_t lower_operand_count(const XrXirFunction *f, const XrXirInstruction *op) {
    static const uint8_t arity[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) operands,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    if (op->op == XR_XIR_VIEW_CLEANUP) return 0;
    return lower_grouped_operands(op->op) ? op->args[1] :
        op->op == XR_XIR_RETURN ? f->result != XR_XIR_UNIT : arity[op->op];
}
static uint32_t lower_operand_at(const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    return lower_grouped_operands(op->op) ? f->operands[op->args[0] + a] : op->args[a];
}
/* An indirect call reads its function value as well as its operands. */
static uint32_t lower_read_count(const XrXirFunction *f, const XrXirInstruction *op) {
    return lower_operand_count(f, op) + (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT);
}
static uint32_t lower_read_at(const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    return a < lower_operand_count(f, op) ? lower_operand_at(f, op, a) : (uint32_t)op->immediate;
}
static bool lower_array_place_consumer(XrXirOp op, uint32_t a) {
    /* Map edits require their original writable binding. Promoting it would
     * rebuild and retire a temporary Cell at each edit. */
    return a == 0 && (op == XR_XIR_ARRAY_GET || op == XR_XIR_ARRAY_LEN ||
        op == XR_XIR_ARRAY_SET || xr_xir_op_appends(op) ||
        op == XR_XIR_PLACE_READ || op == XR_XIR_PLACE_WRITE || op == XR_XIR_MAP_GET ||
        op == XR_XIR_HASH_LEN || op == XR_XIR_HASH_CONTAINS ||
        op == XR_XIR_HASH_KEYS || op == XR_XIR_HASH_VALUES);
}

static bool lower_array_flow_inventory(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    bool needed = c->arrays || c->string_appends || c->maps;
    for (uint32_t p = 0; !needed && source->block_count > 1 && p < source->parameter_count; ++p)
        needed = lower_managed_type(c, lower_type(c, source->parameters[p]));
    for (uint32_t i = 0; !needed && i < source->instruction_count; ++i) {
        XrXirType type = lower_error_operand(c, source, source->parameter_count + i);
        XrXirType element = xr_xir_cell_element(c->source->types, type);
        needed = element == XR_XIR_STRING || lower_owned_cell(c, c->function, source->parameter_count + i) ||
            (source->block_count > 1 && (lower_managed_type(c, lower_type(c, type)) ||
            lower_managed_type(c, lower_type(c, element)))) ||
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
            if (!xr_xir_op_makes_cell(op->op)) continue;
            XrXirType payload = xr_xir_cell_element(c->source->types, op->type);
            bool promotable = lower_type(c, op->type) == XR_LIR_ARRAY_CELL ||
                lower_type(c, op->type) == XR_LIR_MAP_STRING_I64_CELL || lower_string_map_type(c, payload) ||
                xr_xir_type_is_callable(c->source->types, payload) || payload == XR_XIR_STRING;
            f->promoted_arrays[value] = promotable && lower_module_cell(c, c->function, value) == UINT32_MAX;
        }
    }
    lower_moved_ref_promotions(f);
    /* Only identity-free uses may remove a Cell. An ordinary call or a Cell
     * alias keeps the original binding for its synchronous borrower. */
    for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
        const XrXirBlock *block = &source->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &source->instructions[i];
            uint32_t count = lower_operand_count(source, op);
            for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < count;
                 a += op->op == XR_XIR_PHI ? 2u : 1u) {
                uint32_t value = lower_operand_at(source, op, a);
                if (f->promoted_arrays[value] && !lower_moved_ref_argument(c, source, op, value)) {
                    XrXirType payload = xr_xir_cell_element(c->source->types, xr_xir_operand_type(source, value));
                    bool callable = xr_xir_type_is_callable(c->source->types, payload);
                    if (a || (!lower_cell_read(op->op) && op->op != XR_XIR_RELEASE &&
                        (callable || (!lower_cell_write(op->op) &&
                            op->op != XR_XIR_CELL_STRING_APPEND && op->op != XR_XIR_CELL_PLACE))))
                        f->promoted_arrays[value] = 0;
                }
                if (value < source->parameter_count) continue;
                const XrXirInstruction *definition = &source->instructions[value - source->parameter_count];
                if (definition->op == XR_XIR_CELL_PLACE && !lower_array_place_consumer(op->op, a))
                    f->promoted_arrays[definition->args[0]] = 0;
            }
        }
    }
    return true;
}
/* ERROR_NARROW of an exact enum and ERROR_ERASE lower to their operand's own
 * LIR value, so an alias shares its root's state instead of carrying the owner
 * a second time. Narrowing an error union projects a member: a value of its own. */
static uint32_t lower_catch_alias_root(const Lower *c, const XrXirFunction *source, uint32_t value) {
    while (value >= source->parameter_count) {
        const XrXirInstruction *op = &source->instructions[value - source->parameter_count];
        if (op->op != XR_XIR_ERROR_NARROW && op->op != XR_XIR_ERROR_ERASE) break;
        if (op->op == XR_XIR_ERROR_NARROW) {
            XrXirType caught = lower_catch_type(c, source, op->args[0]);
            /* Both a union projection and an erased payload copy introduce
             * an independent owner, not an alias of the incoming error. */
            if (caught == XR_XIR_ERROR || lower_is_error_union(c, caught)) break;
        }
        value = op->args[0];
    }
    return value;
}

static void lower_array_flow_cell(LowerFunction *f, uint32_t value, XrXirType type) {
    XR_DCHECK(f->cell_count < f->value_count, "each managed state has a distinct source value");
    uint32_t cell = f->cell_count++;
    f->array_values[value] = cell;
    f->cell_types[cell] = lower_stored_type(f, value, type);
    f->cell_elements[cell] = lower_array_element(f->owner, type);
}

static uint32_t lower_class_place_use(const XrXirFunction *source, const XrXirInstruction *op,
    uint32_t operand, uint32_t value) {
    if (operand || (op->op != XR_XIR_PLACE_READ && op->op != XR_XIR_PLACE_WRITE && !xr_xir_op_appends(op->op)))
        return value;
    const XrXirInstruction *root = lower_class_place_root(source, value, NULL);
    return root ? root->args[0] : value;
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
        !lower_buffer_receiver_call(c, f->source, op, XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR, &receiver)) return;
    uint32_t root = lower_buffer_receiver_root(f->source, receiver);
    const XrXirInstruction *definition = lower_place_definition(f->source, root);
    if (definition && definition->op == XR_XIR_CELL_READ && f->cell_for[definition->args[0]] != UINT32_MAX)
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
    uint32_t cell = definition && definition->op == XR_XIR_CELL_READ ?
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
    for (uint32_t a = 0, count = lower_operand_count(f->source, op); a < count; ++a) {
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
            if (op->op == XR_XIR_CELL_PLACE && f->promoted_arrays[op->args[0]])
                f->array_places[result] = f->cell_for[op->args[0]];
            else if (op->op == XR_XIR_LOCAL_UNINIT && lower_array_element(c, op->type))
                f->array_places[result] = f->cell_for[result];
            uint32_t count = lower_read_count(source, op);
            for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < count;
                 a += op->op == XR_XIR_PHI ? 2u : 1u) {
                uint32_t value = lower_class_place_use(source, op, a, lower_read_at(source, op, a));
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
                    lower_text_binding(c, source, value) || (definition &&
                    (definition->op == XR_XIR_CELL_PLACE || definition->op == XR_XIR_SLOT_PLACE ||
                     definition->op == XR_XIR_OBJECT_PLACE || definition->op == XR_XIR_FIELD_PLACE ||
                     definition->op == XR_XIR_LOCAL_NEW || definition->op == XR_XIR_LOCAL_UNINIT ||
                     /* A method that is called at once makes no function value. */
                     definition->op == XR_XIR_CLASS_METHOD_REF))) continue;
                bool cell = lower_owned_cell(c, c->function, value);
                uint32_t root = cell ? lower_captured_cell(source, value) : lower_catch_alias_root(c, source, value);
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

static void lower_array_flow_liveness(LowerFunction *f, uint32_t b, uint32_t i) {
    if (!f->array_values) return;
    const XrXirFunction *source = f->source;
    const XrXirInstruction *op = &source->instructions[i];
    uint32_t result = source->parameter_count + i;
    if (f->array_values[result] != UINT32_MAX)
        f->define[(size_t)b * f->cell_count + f->array_values[result]] = 1;
    uint32_t count = lower_read_count(source, op);
    for (uint32_t a = op->op == XR_XIR_PHI ? 1u : 0u; a < count;
         a += op->op == XR_XIR_PHI ? 2u : 1u) {
        uint32_t value = lower_class_place_use(source, op, a, lower_read_at(source, op, a));
        uint32_t block = op->op == XR_XIR_PHI ? source->operands[op->args[0] + a - 1] : b;
        uint32_t cell = f->array_values[value];
        if (cell != UINT32_MAX && f->value_blocks[value] != block)
            f->use[(size_t)block * f->cell_count + cell] = 1;
    }
    if (lower_array_place_consumer(op->op, 0)) {
        uint32_t receiver = lower_operand_at(source, op, 0);
        uint32_t cell = f->array_places[receiver];
        if (cell == UINT32_MAX) return;
        size_t at = (size_t)b * f->cell_count + cell;
        if (op->op != XR_XIR_PLACE_WRITE && !f->define[at]) f->use[at] = 1;
        if (op->op == XR_XIR_ARRAY_SET || xr_xir_op_appends(op->op) || op->op == XR_XIR_PLACE_WRITE)
            f->define[at] = 1;
    }
}
