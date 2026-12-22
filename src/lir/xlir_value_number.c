/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_value_number.c - Block-local value numbering of pure integer work
 *
 * KEY CONCEPT:
 *   Inside one block an SSA value dominates every later instruction, so an
 *   operation that repeats an earlier pure one on the same representative
 *   operands can name that earlier result; constants stay where they are. Integer arithmetic wraps, so
 *   x*c1 + x*c2 and x*c1 - x*c2 equal x*(c1+c2) and x*(c1-c2). A held Array
 *   read repeats only while nothing else ran in between: any other operation
 *   may write the held elements, and the earlier read already proved the
 *   index in bounds. Pure results without readers then disappear; reads keep
 *   their bounds trap and are never removed.
 *   Lowering passes every live binding along each edge, so a binding a loop
 *   never assigns arrives as a parameter that only ever holds one value.
 *   That value dominates the block, and naming it directly spares the copy,
 *   which for a fixed array is the whole array on every round.
 */
#include "xlir_value_number.h"
#include "xlir_internal.h"
#include "xlir_rebuild_internal.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include <string.h>

enum { NUMBER_KEEP, NUMBER_ALIAS, NUMBER_COMBINE, NUMBER_DEAD, NUMBER_NORMAL };
enum { PARAMETER_OTHER, PARAMETER_OPEN, PARAMETER_SHARED, PARAMETER_STATUS };

typedef struct NumberKey {
    uint32_t op, type, predicate, left, right, generation;
} NumberKey;
typedef struct NumberEntry {
    NumberKey key;
    uint32_t value;
} NumberEntry;

typedef struct {
    const XrLirModule *input;
    XrLirFunction function;
    XrLirFunctionView view;
    bool skip;
    size_t *first;          // flat offset of each one-based block's instructions
    uint8_t *entries;       // incoming edges, capped at two; zero after pruning
    uint8_t *action;        // flat instruction -> NUMBER_*
    uint32_t *rep;          // value -> the value it now shares
    uint32_t *uses;         // value -> readers left after the rewrite
    uint32_t *def_block;    // value -> defining block, zero for parameters
    uint32_t *def_ordinal;  // value -> ordinal of its defining instruction
    uint32_t *factor;       // combined value -> the shared factor
    uint64_t *product;      // combined value -> the combined constant
    uint32_t *work;         // removal worklist
    uint32_t *meet;         // block parameter -> the one value its edges pass so far
    uint8_t *shares;        // value -> PARAMETER_*
    NumberEntry *table;
    size_t table_capacity;
    uint32_t operand;       // projection scratch for an omitted instruction
} Number;

static void *number_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static void number_end(void *context) {
    Number *c = context;
    xr_free(c->entries); xr_free(c->first); xr_free(c->action); xr_free(c->rep); xr_free(c->uses);
    xr_free(c->def_block); xr_free(c->def_ordinal); xr_free(c->factor); xr_free(c->product);
    xr_free(c->work); xr_free(c->table); xr_free(c->meet); xr_free(c->shares);
    *c = (Number){0};
}
static XrLirInstructionView number_view(const Number *c, uint32_t block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(c->input, (XrLirBlock){c->input, c->function.id, block}, ordinal, &view);
    return view;
}
static uint32_t number_count(const Number *c, uint32_t block) {
    XrLirBlockView view;
    xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, block}, &view);
    return view.instruction_count;
}

static bool number_integer(XrLirType type) {
    return type == XR_LIR_I1 || type == XR_LIR_I8 || type == XR_LIR_I16 || type == XR_LIR_I32 ||
        type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_U16 || type == XR_LIR_U32 || type == XR_LIR_U64;
}
/* Operations whose result depends only on their operands and that cannot
 * fail. Held Array reads are handled separately. */
static bool number_pure(XrLirOp op) {
    switch (op) {
    case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL: case XR_LIR_NEG:
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR: case XR_LIR_SHL: case XR_LIR_SHR:
    case XR_LIR_ICMP:
        return true;
    default:
        return false;
    }
}
static bool number_held_read(XrLirOp op) {
    return op == XR_LIR_ARRAY_HELD_GET || op == XR_LIR_ARRAY_HELD_LEN;
}
static bool number_commutes(const XrLirInstructionView *v) {
    return v->op == XR_LIR_ADD || v->op == XR_LIR_MUL || v->op == XR_LIR_BIT_AND || v->op == XR_LIR_BIT_OR ||
        v->op == XR_LIR_BIT_XOR || (v->op == XR_LIR_ICMP && (v->predicate == XR_LIR_EQ || v->predicate == XR_LIR_NE));
}
static uint32_t number_rep(const Number *c, uint32_t value) {
    return value && value <= c->view.value_count ? c->rep[value] : value;
}

static uint64_t number_hash(const NumberKey *key) {
    uint64_t hash = UINT64_C(0xcbf29ce484222325);
    const uint32_t words[] = {key->op, key->type, key->predicate, key->left, key->right, key->generation};
    for (size_t n = 0; n < sizeof(words) / sizeof(*words); ++n)
        hash = (hash ^ words[n]) * UINT64_C(0x100000001b3);
    return hash;
}
static uint32_t number_find(Number *c, const NumberKey *key, uint32_t value) {
    size_t mask = c->table_capacity - 1;
    for (size_t slot = (size_t)number_hash(key) & mask;; slot = (slot + 1) & mask) {
        NumberEntry *entry = &c->table[slot];
        if (!entry->value) {
            entry->key = *key;
            entry->value = value;
            return 0;
        }
        if (!memcmp(&entry->key, key, sizeof(*key))) return entry->value;
    }
}

/* A product of a non-constant factor and a constant, through representatives. */
static bool number_product(const Number *c, uint32_t value, uint32_t *factor, uint64_t *constant) {
    if (!value || value > c->view.value_count || !c->def_block[value]) return false;
    XrLirInstructionView v = number_view(c, c->def_block[value], c->def_ordinal[value]);
    if (v.op != XR_LIR_MUL || v.operand_count != 2) return false;
    for (uint32_t n = 0; n < 2; ++n) {
        uint32_t operand = number_rep(c, v.operands[n]), other = number_rep(c, v.operands[1 - n]);
        if (!c->def_block[operand]) continue;
        XrLirInstructionView k = number_view(c, c->def_block[operand], c->def_ordinal[operand]);
        if (k.op != XR_LIR_CONST) continue;
        if (c->def_block[other] &&
            number_view(c, c->def_block[other], c->def_ordinal[other]).op == XR_LIR_CONST) return false;
        *factor = other;
        *constant = k.bits;
        return true;
    }
    return false;
}

static XrLirStatus number_allocate(Number *c) {
    uint64_t values = (uint64_t)c->view.value_count + 1;
    c->first = number_storage((uint64_t)c->view.block_count + 2, sizeof(*c->first));
    if (!c->first) return XR_LIR_OUT_OF_MEMORY;
    if (c->view.may_suspend) {
        c->entries = number_storage((uint64_t)c->view.block_count + 1, sizeof(*c->entries));
        if (!c->entries) return XR_LIR_OUT_OF_MEMORY;
        c->entries[c->view.entry] = 1;
    }
    size_t total = 0, widest = 0;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        c->first[b] = total;
        size_t count = number_count(c, b);
        total += count;
        if (count > widest) widest = count;
    }
    c->table_capacity = 16;
    while (c->table_capacity < 2 * widest) c->table_capacity *= 2;
    c->action = number_storage(total + 1, sizeof(*c->action));
    c->rep = number_storage(values, sizeof(*c->rep));
    c->uses = number_storage(values, sizeof(*c->uses));
    c->def_block = number_storage(values, sizeof(*c->def_block));
    c->def_ordinal = number_storage(values, sizeof(*c->def_ordinal));
    c->factor = number_storage(values, sizeof(*c->factor));
    c->product = number_storage(values, sizeof(*c->product));
    c->work = number_storage(values, sizeof(*c->work));
    c->table = number_storage(c->table_capacity, sizeof(*c->table));
    c->meet = number_storage(values, sizeof(*c->meet));
    c->shares = number_storage(values, sizeof(*c->shares));
    return c->action && c->rep && c->uses && c->def_block && c->def_ordinal && c->factor && c->product &&
        c->work && c->table && c->meet && c->shares ? XR_LIR_OK : XR_LIR_OUT_OF_MEMORY;
}

/* The final representative of a value; the path to it is shortened. */
static uint32_t number_root(Number *c, uint32_t value) {
    uint32_t root = value;
    while (c->rep[root] != root) root = c->rep[root];
    while (c->rep[value] != root) {
        uint32_t next = c->rep[value];
        c->rep[value] = root;
        value = next;
    }
    return root;
}
/* Only values without an owner may lose a name: an owned parameter also
 * says which block releases it. Pointers keep their explicit flow. */
static bool number_shareable(const Number *c, XrLirType type) {
    if (number_integer(type) || type == XR_LIR_F32 || type == XR_LIR_F64 || type == XR_LIR_RUNE) return true;
    XrLirTypeView view;
    XrLirTypeLayout layout;
    return xr_lir_type_view(c->input, type, &view) == XR_LIR_OK &&
        (view.kind == XR_LIR_TYPE_FIXED_ARRAY || xr_lir_inline_aggregate_type(c->input, type)) &&
        xr_lir_type_layout(c->input, type, &layout) == XR_LIR_OK && layout.size && !layout.managed;
}
/* A failure landing receives its status as a formal, and so does every pad
 * the status passes through on its way out. These flows stay explicit. */
static void number_statuses(Number *c) {
    const XrLirFunctionData *data = &c->input->functions[c->function.id - 1];
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t b = 1; b <= c->view.block_count; ++b) {
            XrLirInstructionView term = number_view(c, b, number_count(c, b) - 1);
            for (uint32_t e = 0; e < term.edge_count; ++e) {
                const uint32_t *parameters = data->blocks[term.edges[e].target - 1].parameters;
                uint32_t first = xr_lir_edge_parameter_offset(&term, e);
                if (first && (e || xr_lir_failure_landed(&term))) c->shares[parameters[0]] = PARAMETER_STATUS;
                for (uint32_t a = 0; a < term.edges[e].argument_count; ++a) {
                    if (c->shares[term.edges[e].arguments[a]] != PARAMETER_STATUS ||
                        c->shares[parameters[first + a]] == PARAMETER_STATUS) continue;
                    c->shares[parameters[first + a]] = PARAMETER_STATUS;
                    changed = true;
                }
            }
        }
    }
}
/* One round reads every edge once. A parameter that sees a second value
 * stays open, because a later round may prove both are the same one; nested
 * loops need one round per level. */
static bool number_share_round(Number *c) {
    const XrLirFunctionData *data = &c->input->functions[c->function.id - 1];
    memset(c->meet, 0, ((size_t)c->view.value_count + 1) * sizeof(*c->meet));
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        XrLirInstructionView term = number_view(c, b, number_count(c, b) - 1);
        for (uint32_t e = 0; e < term.edge_count; ++e) {
            XrLirEdgeView edge = term.edges[e];
            const uint32_t *parameters = data->blocks[edge.target - 1].parameters;
            uint32_t first = xr_lir_edge_parameter_offset(&term, e);
            /* The terminator itself defines the leading parameters. */
            for (uint32_t p = 0; p < first; ++p)
                if (c->shares[parameters[p]] == PARAMETER_OPEN) c->shares[parameters[p]] = PARAMETER_OTHER;
            for (uint32_t a = 0; a < edge.argument_count; ++a) {
                uint32_t parameter = parameters[first + a];
                if (c->shares[parameter] != PARAMETER_OPEN) continue;
                uint32_t value = number_root(c, edge.arguments[a]);
                if (value == parameter) continue;
                if (!c->meet[parameter]) c->meet[parameter] = value;
                else if (c->meet[parameter] != value) c->meet[parameter] = UINT32_MAX;
            }
        }
    }
    bool changed = false;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        const XrLirBlockData *block = &data->blocks[b - 1];
        for (uint32_t p = 0; p < block->parameter_count; ++p) {
            uint32_t parameter = block->parameters[p], value = c->meet[parameter];
            if (c->shares[parameter] != PARAMETER_OPEN || !value || value == UINT32_MAX) continue;
            value = number_root(c, value);
            if (value == parameter) continue;
            c->rep[parameter] = value;
            c->shares[parameter] = PARAMETER_SHARED;
            changed = true;
        }
    }
    return changed;
}
static void number_share(Number *c) {
    const XrLirFunctionData *data = &c->input->functions[c->function.id - 1];
    bool any = false;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        const XrLirBlockData *block = &data->blocks[b - 1];
        for (uint32_t p = 0; p < block->parameter_count; ++p) {
            uint32_t parameter = block->parameters[p];
            if (!number_shareable(c, data->values[parameter - 1].type)) continue;
            c->shares[parameter] = PARAMETER_OPEN;
            any = true;
        }
    }
    if (!any) return;
    number_statuses(c);
    while (number_share_round(c)) {}
}

static void number_block(Number *c, uint32_t block) {
    memset(c->table, 0, c->table_capacity * sizeof(*c->table));
    uint32_t generation = 1, last = number_count(c, block);
    for (uint32_t n = 0; n + 1 < last; ++n) {
        XrLirInstructionView v = number_view(c, block, n);
        /* Constants stay with their readers; repeating one costs nothing. */
        if (v.op == XR_LIR_CONST) continue;
        bool held = number_held_read(v.op);
        if (!v.result || !number_integer(v.type) || (!held && !number_pure(v.op)) || v.operand_count > 2) {
            ++generation;
            continue;
        }
        NumberKey key = {.op=v.op, .type=v.type, .predicate=v.op == XR_LIR_ICMP ? v.predicate : 0,
            .left=v.operand_count > 0 ? number_rep(c, v.operands[0]) : 0,
            .right=v.operand_count > 1 ? number_rep(c, v.operands[1]) : 0,
            .generation=held ? generation : 0};
        if (number_commutes(&v) && key.left > key.right) {
            uint32_t swap = key.left; key.left = key.right; key.right = swap;
        }
        uint32_t earlier = number_find(c, &key, v.result);
        if (earlier) {
            c->action[c->first[block] + n] = NUMBER_ALIAS;
            c->rep[v.result] = earlier;
        }
    }
}

/* The successful edge of a checked read proves both the index and
 * the value for an immediate repeat. Only pure arithmetic may precede
 * the repeat, and the exact held owner must arrive on that edge alone. */
static void number_repeat(Number *c, uint32_t block) {
    uint32_t count = number_count(c, block);
    if (count < 3) return;
    XrLirInstructionView term = number_view(c, block, count - 1);
    if (term.op != XR_LIR_FAIL_BR || number_view(c, block, count - 2).op != XR_LIR_FAIL_STATUS) return;
    XrLirInstructionView read = number_view(c, block, count - 3);
    if (read.op != XR_LIR_ARRAY_HELD_GET || !number_integer(read.type)) return;
    XrLirEdgeView normal = term.edges[0];
    uint32_t next = normal.target;
    if (c->entries[next] != 1) return;
    XrLirBlockView body;
    xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, next}, &body);
    if (body.instruction_count < 3 || body.parameter_count != normal.argument_count) return;
    uint32_t index = body.instruction_count - 3;
    XrLirInstructionView repeat = number_view(c, next, index);
    XrLirInstructionView exit = number_view(c, next, index + 2);
    if (exit.op != XR_LIR_FAIL_BR || number_view(c, next, index + 1).op != XR_LIR_FAIL_STATUS ||
        repeat.op != read.op || repeat.type != read.type ||
        number_rep(c, read.operands[1]) != number_rep(c, repeat.operands[1])) return;
    uint32_t p = 0;
    while (p < body.parameter_count && body.parameters[p] != repeat.operands[0]) ++p;
    if (p == body.parameter_count || normal.arguments[p] != read.operands[0]) return;
    for (uint32_t i = 0; i < index; ++i)
        if (!number_pure(number_view(c, next, i).op)) return;
    /* Remove only a private, terminal failure landing. The original
     * read retains its own check even if its result becomes unused. */
    uint32_t landing = exit.edges[1].target;
    if (c->entries[landing] != 1 ||
        number_view(c, landing, number_count(c, landing) - 1).op != XR_LIR_FAIL_RETURN) return;
    size_t at = c->first[next] + index;
    c->rep[repeat.result] = number_rep(c, read.result);
    c->action[at] = NUMBER_ALIAS;
    c->action[at + 1] = NUMBER_DEAD;
    c->action[at + 2] = NUMBER_NORMAL;
    c->entries[landing] = 0;
}

static void number_combine(Number *c, uint32_t block) {
    uint32_t last = number_count(c, block);
    for (uint32_t n = 0; n + 1 < last; ++n) {
        XrLirInstructionView v = number_view(c, block, n);
        if ((v.op != XR_LIR_ADD && v.op != XR_LIR_SUB) || (v.type != XR_LIR_I64 && v.type != XR_LIR_U64) ||
            c->action[c->first[block] + n] != NUMBER_KEEP) continue;
        uint32_t left_factor = 0, right_factor = 0;
        uint64_t left = 0, right = 0;
        if (!number_product(c, number_rep(c, v.operands[0]), &left_factor, &left) ||
            !number_product(c, number_rep(c, v.operands[1]), &right_factor, &right) || left_factor != right_factor)
            continue;
        c->action[c->first[block] + n] = NUMBER_COMBINE;
        c->factor[v.result] = left_factor;
        c->product[v.result] = v.op == XR_LIR_ADD ? left + right : left - right;
    }
}

static void number_count_uses(Number *c) {
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        uint32_t last = number_count(c, b);
        for (uint32_t n = 0; n < last; ++n) {
            XrLirInstructionView v = number_view(c, b, n);
            uint8_t action = c->action[c->first[b] + n];
            if (action == NUMBER_COMBINE) { ++c->uses[c->factor[v.result]]; continue; }
            if (action == NUMBER_NORMAL) { v.operand_count = 0; v.edge_count = 1; }
            else if (action != NUMBER_KEEP) continue;
            for (uint32_t a = 0; a < v.operand_count; ++a) ++c->uses[number_rep(c, v.operands[a])];
            for (uint32_t e = 0; e < v.edge_count; ++e) {
                const uint32_t *parameters = c->input->functions[c->function.id - 1].blocks[v.edges[e].target - 1].parameters;
                uint32_t first = xr_lir_edge_parameter_offset(&v, e);
                for (uint32_t a = 0; a < v.edges[e].argument_count; ++a)
                    if (c->shares[parameters[first + a]] != PARAMETER_SHARED)
                        ++c->uses[number_rep(c, v.edges[e].arguments[a])];
            }
        }
    }
}

/* A pure result nothing reads disappears, and so may the operands it read. */
static void number_remove_unused(Number *c) {
    size_t pending = 0;
    for (uint32_t value = 1; value <= c->view.value_count; ++value)
        if (c->def_block[value] && c->rep[value] == value && !c->uses[value]) c->work[pending++] = value;
    while (pending) {
        uint32_t value = c->work[--pending];
        uint32_t block = c->def_block[value], ordinal = c->def_ordinal[value];
        uint8_t *action = &c->action[c->first[block] + ordinal];
        XrLirInstructionView v = number_view(c, block, ordinal);
        if ((*action != NUMBER_KEEP && *action != NUMBER_COMBINE) || !number_integer(v.type) ||
            (!number_pure(v.op) && v.op != XR_LIR_ARRAY_HELD_LEN)) continue;
        uint32_t operands[2] = {0}, count = 0;
        if (*action == NUMBER_COMBINE) operands[count++] = c->factor[value];
        else for (uint32_t a = 0; a < v.operand_count && a < 2; ++a) operands[count++] = number_rep(c, v.operands[a]);
        *action = NUMBER_DEAD;
        for (uint32_t a = 0; a < count; ++a)
            if (operands[a] && !--c->uses[operands[a]] && c->def_block[operands[a]]) c->work[pending++] = operands[a];
    }
}

static XrLirStatus number_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    Number *c = context;
    XR_DCHECK(!c->first && !c->action, "the preceding function released its scratch");
    c->input = input;
    c->function = function;
    xr_lir_function_view(input, function, &c->view);
    const XrLirFunctionData *data = &input->functions[function.id - 1];
    c->skip = data->has_cleanups || c->view.cleanup_owner || !c->view.block_count;
    if (c->skip) return XR_LIR_OK;
    XrLirStatus status = number_allocate(c);
    if (status != XR_LIR_OK) return status;
    for (uint32_t value = 0; value <= c->view.value_count; ++value) c->rep[value] = value;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        uint32_t last = number_count(c, b);
        for (uint32_t n = 0; n < last; ++n) {
            XrLirInstructionView v = number_view(c, b, n);
            if (c->entries && n + 1 == last) {
                for (uint32_t e = 0; e < v.edge_count; ++e) {
                    uint8_t *entries = &c->entries[v.edges[e].target];
                    if (*entries < 2) ++*entries;
                }
            }
            if (v.result && v.result <= c->view.value_count) {
                c->def_block[v.result] = b;
                c->def_ordinal[v.result] = n;
                if (v.op == XR_LIR_FAIL_DOUBLE) c->shares[v.result] = PARAMETER_STATUS;
            }
        }
    }
    number_share(c);
    for (uint32_t b = 1; b <= c->view.block_count; ++b) number_block(c, b);
    if (c->entries)
        for (uint32_t b = 1; b <= c->view.block_count; ++b) number_repeat(c, b);
    /* Blocks need not be numbered in dominance order. Resolve chains of
     * shared parameters and repeated reads before counting the uses. */
    for (uint32_t v = 1; v <= c->view.value_count; ++v) number_root(c, v);
    for (uint32_t b = 1; b <= c->view.block_count; ++b) number_combine(c, b);
    number_count_uses(c);
    number_remove_unused(c);
    return XR_LIR_OK;
}
static bool number_keep(void *context, uint32_t block) {
    const Number *c = context;
    return !c->entries || c->entries[block] != 0;
}
static void number_project(void *context, uint32_t block, uint32_t ordinal, XrLirInstructionView *v) {
    Number *c = context;
    if (c->skip) return;
    switch (c->action[c->first[block] + ordinal]) {
    case NUMBER_ALIAS:
        c->operand = c->rep[v->result];
        v->op = XR_LIR_OP_INVALID; v->operands = &c->operand; v->operand_count = 1;
        break;
    case NUMBER_COMBINE:
        /* The product emitted before this instruction already stands for it. */
        c->operand = v->result;
        v->op = XR_LIR_OP_INVALID; v->operands = &c->operand; v->operand_count = 1;
        break;
    case NUMBER_NORMAL:
        v->op = XR_LIR_BR; v->operand_count = 0; v->edge_count = 1;
        break;
    case NUMBER_DEAD:
        v->op = XR_LIR_OP_INVALID; v->operand_count = 0;
        break;
    default:
        break;
    }
}
static XrLirStatus number_around(void *context, XrLirCopyEmitter *emitter, uint32_t block, uint32_t ordinal,
    bool after) {
    Number *c = context;
    if (c->skip || after || c->action[c->first[block] + ordinal] != NUMBER_COMBINE) return XR_LIR_OK;
    XrLirInstructionView v = number_view(c, block, ordinal);
    XrLirStatus status = xr_lir_copy_emit(emitter, XR_LIR_CONST, v.type, c->product[v.result], NULL, 0, v.result);
    const uint32_t operands[] = {c->factor[v.result], v.result};
    return status == XR_LIR_OK ? xr_lir_copy_emit(emitter, XR_LIR_MUL, v.type, 0, operands, 2, v.result) : status;
}

/* Held Array block parameters stay held in the copy. */
static bool number_held(void *context, uint32_t block, uint32_t parameter) {
    const Number *c = context;
    (void)block;
    const XrLirFunctionData *data = &c->input->functions[c->function.id - 1];
    return parameter && parameter <= data->value_count && data->values[parameter - 1].held;
}

static uint32_t number_shared(void *context, uint32_t parameter) {
    const Number *c = context;
    return !c->skip && c->shares[parameter] == PARAMETER_SHARED ? c->rep[parameter] : 0;
}

XR_FUNC XrLirStatus xr_lir_value_number(const XrLirModule *input, XrLirModule **output) {
    Number c = {0};
    const XrLirCopyPlan plan = {&c, number_begin, number_keep, number_project, number_end, number_around,
        number_held, NULL, NULL, number_shared};
    return xr_lir_internal_copy(input, output, &plan);
}
