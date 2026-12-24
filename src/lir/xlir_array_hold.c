/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_array_hold.c - Local Arrays and Strings held between their aliases
 *
 * KEY CONCEPT:
 *   Verified LIR keeps every owner inside its defining block, passing it on
 *   only through edges. An Array chain is therefore the union of the owners a
 *   local Array takes: block parameters joined to their edge arguments, and
 *   the read-back of a private Cell round trip joined to the owner it copied.
 *   A String chain joins the same edges and each owned append's result to the
 *   owner it consumed. Holding a chain needs no region analysis: a held owner
 *   is unique and has no alias, so whatever runs between its uses cannot
 *   reach it. Each use is either a held operation or an alias that sees the
 *   unheld owner.
 */
#include "xlir_array_hold.h"
#include "xlir_array.h"
#include "xlir_cfg.h"
#include "xlir_internal.h"
#include "xlir_string.h"
#include "xlir_rebuild_internal.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"

enum {
    HOLD_ROLE_NONE,
    HOLD_ROLE_GET,      /* an element read of a chain owner */
    HOLD_ROLE_LEN,      /* the length of a chain owner */
    HOLD_ROLE_COPY,     /* the Cell a round trip copies a chain owner into */
    HOLD_ROLE_RELEASE,  /* the release of the copied owner */
    HOLD_ROLE_FIELD,    /* the field owner whose hold waits for the record drop */
    HOLD_ROLE_RECORD,   /* the record drop replacing an omitted Array drop */
    HOLD_ROLE_SIBLING,  /* a pure sibling projection already emitted before that drop */
    HOLD_ROLE_MUTATE,   /* a set or push through the round trip's Cell */
    HOLD_ROLE_READ,     /* the read-back that continues the chain */
    HOLD_ROLE_RETIRE,   /* an eliminated Cell drop or the original record drop */
    HOLD_ROLE_JOIN,     /* the start or end of an already held local mutation */
    HOLD_ROLE_VIEW,     /* an operation on its already held owner */
    HOLD_ROLE_DROP,     /* failure-only retirement of a forwarded view */
    HOLD_ROLE_APPEND,   /* an owned String append whose result continues the chain */
    HOLD_ROLE_TEXT_LEN  /* the length of a String chain owner */
};

/* What the uses of a chain say about holding it. */
enum {
    HOLD_USED = 1,     /* held operations or round trips exist */
    HOLD_LOOPED = 2,   /* such a use runs in a loop */
    HOLD_STEADY = 4,   /* it writes there, or no invoke is in the innermost loop */
    HOLD_CUT = 8,      /* an invoke sees the unheld owner */
    HOLD_RETURNED = 16 /* another operation in a loop does */
};

typedef struct {
    const XrLirModule *input;
    XrLirFunction function;
    XrLirFunctionView view;
    size_t *first;        /* flat offset of each one-based block's instructions */
    uint8_t *role;        /* flat instruction roles */
    uint32_t *source;     /* flat: the chain owner a round-trip instruction stands for */
    uint32_t *parent;     /* union-find over values; zero marks a non-chain value */
    uint8_t *borrowed;    /* chains that must keep their ordinary representation */
    uint8_t *uses;        /* per root: the facts HOLD_USED to HOLD_RETURNED */
    uint8_t *looped;      /* blocks in a loop: HOLD_LOOPED, and HOLD_STEADY when the innermost one has no invoke */
    uint8_t *mutated;     /* per root: a round trip mutates the chain */
    uint8_t *implicit;    /* block parameters an edge fills itself, like an invoke result */
    uint8_t *explicit;    /* block parameters some edge passes an argument to */
    uint8_t *failure;     /* incoming edges: bit 0 failure, bit 1 ordinary */
    uint8_t *text;        /* String values, whose chains use the String hold operations */
    uint32_t *unheld;     /* values the current instruction sees unheld */
    uint32_t unheld_count;
    uint32_t *adopted;    /* adopted chain owners whose holds wait for the last adopt */
    uint32_t adopted_count;
    uint32_t operands[3]; /* rewritten operands of the instruction being copied */
} Hold;

static void *hold_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static void hold_end(void *context) {
    Hold *c = context;
    xr_free(c->first); xr_free(c->role); xr_free(c->source); xr_free(c->parent);
    xr_free(c->borrowed); xr_free(c->uses); xr_free(c->mutated); xr_free(c->unheld);
    xr_free(c->adopted); xr_free(c->implicit); xr_free(c->explicit); xr_free(c->text);
    xr_free(c->failure); xr_free(c->looped);
    *c = (Hold){0};
}
static XrLirInstructionView hold_view(const Hold *c, uint32_t block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(c->input, (XrLirBlock){c->input, c->function.id, block}, ordinal, &view);
    return view;
}
static uint32_t hold_find(Hold *c, uint32_t value) {
    while (c->parent[value] != value) value = c->parent[value] = c->parent[c->parent[value]];
    return value;
}
static void hold_union(Hold *c, uint32_t a, uint32_t b) {
    if (!c->parent[a] || !c->parent[b]) return;
    a = hold_find(c, a); b = hold_find(c, b);
    if (a == b) return;
    c->parent[b] = a;
    c->uses[a] |= c->uses[b]; c->mutated[a] |= c->mutated[b]; c->borrowed[a] |= c->borrowed[b];
}
/* Whether a root's chain is held. Whoever sees the unheld owner makes the
 * chain be held anew behind it. That pays for the writes of a loop, each of
 * which would hold the owner for itself, but not for reads that run once
 * between two invokes or once beside a loop that keeps taking the owner. */
static bool hold_chain(Hold *c, uint32_t value) {
    if (!value || value > c->view.value_count || !c->parent[value]) return false;
    uint32_t root = hold_find(c, value);
    uint8_t uses = c->uses[root];
    return (uses & HOLD_USED) && (!(uses & HOLD_CUT) || (uses & HOLD_STEADY)) &&
        (!(uses & HOLD_RETURNED) || (uses & HOLD_LOOPED)) && !c->borrowed[root];
}
static void hold_use(Hold *c, uint32_t block, uint32_t value, bool write) {
    uint32_t root = hold_find(c, value);
    c->uses[root] |= HOLD_USED | c->looped[block] | (write && c->looped[block] ? HOLD_STEADY : 0);
    c->mutated[root] |= write;
}
static void hold_mark(Hold *c, uint32_t value, uint8_t fact) {
    if (c->parent[value]) c->uses[hold_find(c, value)] |= fact;
}
/* Finds the blocks in loops. Headers come in reverse postorder, so an inner
 * loop renames what its outer one named. */
static XrLirStatus hold_loops(Hold *c) {
    uint32_t blocks = c->view.block_count;
    XrLirCfg g = {0};
    XrLirStatus status = xr_lir_cfg_build(c->input, c->function, &g);
    uint32_t *loop = hold_storage((uint64_t)blocks + 1, sizeof(*loop)), *outer = hold_storage((uint64_t)blocks + 1, sizeof(*outer));
    uint32_t *work = hold_storage((uint64_t)blocks + 1, sizeof(*work));
    uint8_t *cut = hold_storage((uint64_t)blocks + 1, sizeof(*cut));
    if (status == XR_LIR_OK && !(loop && outer && work && cut)) status = XR_LIR_OUT_OF_MEMORY;
    for (uint32_t i = 0; status == XR_LIR_OK && i < g.reachable; ++i) {
        uint32_t header = g.rpo[i], pending = 0;
        outer[header] = loop[header];
        for (uint32_t block = header; block;) {
            for (uint32_t p = g.pred_first[block]; p < g.pred_first[block + 1]; ++p) {
                uint32_t from = g.pred[p];
                if (loop[from] == header || !g.idom[from]) continue;
                if (block == header && !xr_lir_cfg_dominates(&g, header, from)) continue;
                loop[from] = loop[header] = header;
                if (from != header) work[pending++] = from;
            }
            block = pending ? work[--pending] : 0;
        }
    }
    for (uint32_t b = 1; status == XR_LIR_OK && b <= blocks; ++b) {
        XrLirBlockView view;
        xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, b}, &view);
        if (!xr_lir_typed_invoke(hold_view(c, b, view.instruction_count - 1).op)) continue;
        for (uint32_t h = loop[b]; h && !cut[h]; h = outer[h]) cut[h] = 1;
    }
    for (uint32_t b = 1; status == XR_LIR_OK && b <= blocks; ++b)
        if (loop[b]) c->looped[b] = cut[loop[b]] ? HOLD_LOOPED : HOLD_LOOPED | HOLD_STEADY;
    xr_free(cut); xr_free(work); xr_free(outer); xr_free(loop);
    xr_lir_cfg_free(&g);
    return status;
}
static int hold_array_operation(const Hold *c, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_CALL_INTRINSIC) return 0;
    XrLirArrayIntrinsic shape = {0};
    return xr_lir_array_intrinsic_view(c->input, v->intrinsic, &shape) == XR_LIR_OK && shape.id ?
        (int)shape.operation : 0;
}

static XrLirStatus hold_allocate(Hold *c) {
    uint64_t values = (uint64_t)c->view.value_count + 1;
    c->first = hold_storage((uint64_t)c->view.block_count + 1, sizeof(*c->first));
    c->parent = hold_storage(values, sizeof(*c->parent));
    c->borrowed = hold_storage(values, sizeof(*c->borrowed));
    c->uses = hold_storage(values, sizeof(*c->uses));
    c->mutated = hold_storage(values, sizeof(*c->mutated));
    c->unheld = hold_storage(values, sizeof(*c->unheld));
    c->adopted = hold_storage(values, sizeof(*c->adopted));
    c->implicit = hold_storage(values, sizeof(*c->implicit));
    c->explicit = hold_storage(values, sizeof(*c->explicit));
    c->failure = hold_storage(values, sizeof(*c->failure));
    c->text = hold_storage(values, sizeof(*c->text));
    c->looped = hold_storage((uint64_t)c->view.block_count + 1, sizeof(*c->looped));
    if (!c->first || !c->parent || !c->borrowed || !c->uses || !c->mutated || !c->unheld || !c->adopted ||
        !c->implicit || !c->explicit || !c->failure || !c->text || !c->looped) return XR_LIR_OUT_OF_MEMORY;
    uint64_t total = 0;
    bool chains = false;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        XrLirBlockView view;
        xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, b}, &view);
        c->first[b] = (size_t)total;
        total += view.instruction_count;
    }
    c->role = hold_storage(total, sizeof(*c->role));
    c->source = hold_storage(total, sizeof(*c->source));
    if (!c->role || !c->source) return XR_LIR_OUT_OF_MEMORY;
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        XrLirValue value = {c->input, c->function.id, v};
        XrLirType type = XR_LIR_TYPE_INVALID;
        XrLirArrayShape shape = {0};
        if (xr_lir_value_type(c->input, value, &type) != XR_LIR_OK) continue;
        if (type == XR_LIR_STRING) c->parent[v] = v, c->text[v] = 1;
        else if (type == XR_LIR_ARRAY && xr_lir_array_shape_view(c->input, value, &shape) == XR_LIR_OK &&
            xr_lir_array_holdable(shape.element)) {
            c->parent[v] = v;
            const XrLirFunctionData *function = &c->input->functions[c->function.id - 1];
            c->borrowed[v] = xr_lir_internal_module_array_slot(c->input, c->function.id,
                xr_lir_internal_value_definition(function, v)) != 0;
        }
        chains |= c->parent[v] != 0;
    }
    for (uint32_t p = 0; p < c->view.parameter_count; ++p) c->borrowed[c->view.parameters[p]] = 1;
    return chains && c->view.block_count > 1 ? hold_loops(c) : XR_LIR_OK;
}

/* A private round trip: a Cell copied from a chain owner, mutated only by
 * element sets and pushes, read back once and released, all in this block
 * and in that order. The copied owner has no other use: it is released once
 * in the same block, before the first mutation or anywhere later. Releasing
 * it later only keeps a value nothing reads, so the chain may treat the
 * round trip as a mutation of that owner. */
static void hold_round_trip(Hold *c, uint32_t block, uint32_t count, uint32_t at, const XrLirInstructionView *copy) {
    uint32_t owner = copy->operands[0], cell = copy->result;
    if (!c->parent[owner]) return;
    uint32_t release = 0, read = 0, retire = 0, mutations = 0;
    for (uint32_t n = at + 1; n < count && !(release && retire); ++n) {
        XrLirInstructionView v = hold_view(c, block, n);
        for (uint32_t e = 0; e < v.edge_count; ++e)
            for (uint32_t a = 0; a < v.edges[e].argument_count; ++a)
                if (v.edges[e].arguments[a] == cell || v.edges[e].arguments[a] == owner) return;
        bool uses_cell = false, uses_owner = false;
        for (uint32_t a = 0; a < v.operand_count; ++a) {
            uses_cell |= v.operands[a] == cell;
            uses_owner |= v.operands[a] == owner;
        }
        if (uses_owner) {
            if (release || uses_cell || v.op != XR_LIR_ARRAY_DROP) return;
            release = n + 1;
            continue;
        }
        if (!uses_cell) continue;
        if (retire) return;
        int operation = hold_array_operation(c, &v);
        if (!read && (operation == XR_LIR_ARRAY_OP_SET || operation == XR_LIR_ARRAY_OP_PUSH) &&
            v.operands[0] == cell) {
            for (uint32_t a = 1; a < v.operand_count; ++a) if (v.operands[a] == cell) return;
            ++mutations;
            continue;
        }
        if (!read && mutations && xr_lir_cell_load(v.op) && v.type == XR_LIR_ARRAY) {
            read = n + 1;
            /* A take ends the binding with the read. */
            if (v.op == XR_LIR_CELL_TAKE) retire = read;
            continue;
        }
        if (read && v.op == XR_LIR_ARRAY_CELL_DROP) { retire = n + 1; continue; }
        return;
    }
    if (!release || !read || !retire || !mutations) return;
    uint32_t chain_read = hold_view(c, block, read - 1).result;
    if (!c->parent[chain_read]) return;
    size_t base = c->first[block];
    c->role[base + at] = HOLD_ROLE_COPY;
    c->role[base + release - 1] = HOLD_ROLE_RELEASE;
    c->role[base + retire - 1] = HOLD_ROLE_RETIRE;
    c->role[base + read - 1] = HOLD_ROLE_READ;
    c->source[base + at] = c->source[base + release - 1] = c->source[base + read - 1] =
        c->source[base + retire - 1] = owner;
    for (uint32_t n = at + 1; n < read - 1; ++n) {
        XrLirInstructionView v = hold_view(c, block, n);
        if (v.operand_count && v.operands[0] == cell) { c->role[base + n] = HOLD_ROLE_MUTATE; c->source[base + n] = owner; }
    }
    hold_union(c, owner, chain_read);
    hold_use(c, block, owner, true);
}

/* An ordinary failure point sees its operands unheld. Their next hold
 * belongs to the selected successor, as does the first hold of a result
 * that is defined only on success. Held reads and edits keep their view. */
static bool hold_split(const Hold *c, uint32_t block, uint32_t ordinal) {
    XrLirBlockView view;
    xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, block}, &view);
    return ordinal + 1 < view.instruction_count && hold_view(c, block, ordinal + 1).op == XR_LIR_FAIL_STATUS;
}
static bool hold_starts(const Hold *c, uint32_t block, uint32_t ordinal, uint32_t argument) {
    if (ordinal < 2 || c->role[c->first[block] + ordinal - 2]) return false;
    XrLirInstructionView point = hold_view(c, block, ordinal - 2);
    if (point.result == argument) return true;
    for (uint32_t a = 0; a < point.operand_count; ++a)
        if (point.operands[a] == argument) return true;
    return false;
}

static void hold_block(Hold *c, uint32_t block) {
    XrLirBlockView view;
    xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, block}, &view);
    for (uint32_t n = 0; n < view.instruction_count; ++n) {
        XrLirInstructionView v = hold_view(c, block, n);
        if (c->role[c->first[block] + n]) continue;
        if (v.op == XR_LIR_CELL_NEW && v.type == XR_LIR_ARRAY_CELL && v.operand_count == 1) {
            hold_round_trip(c, block, view.instruction_count, n, &v);
            continue;
        }
        int operation = hold_array_operation(c, &v);
        if (xr_lir_held_chain_op(v.op)) {
            uint32_t owner = v.operands[0];
            size_t at = c->first[block] + n;
            c->source[at] = owner;
            if (v.op == XR_LIR_ARRAY_HOLD || v.op == XR_LIR_ARRAY_UNHOLD ||
                v.op == XR_LIR_STRING_HOLD || v.op == XR_LIR_STRING_UNHOLD) {
                c->role[at] = HOLD_ROLE_JOIN;
                hold_union(c, owner, v.result);
                /* The projected edit deliberately tests uniqueness after
                 * dropping the record. Do not hoist its hold over that drop. */
                if (v.op == XR_LIR_ARRAY_HOLD && n && hold_view(c, block, n - 1).op == XR_LIR_VALUE_DROP) {
                    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
                    const XrLirInstructionView *field = xr_lir_internal_value_definition(f, owner);
                    if (field && field->op == XR_LIR_RECORD_FIELD &&
                        field->operands[0] == hold_view(c, block, n - 1).operands[0])
                        c->borrowed[hold_find(c, owner)] = 1;
                }
            } else {
                c->role[at] = HOLD_ROLE_VIEW;
                hold_use(c, block, owner, v.op == XR_LIR_ARRAY_HELD_SET || v.op == XR_LIR_ARRAY_HELD_PUSH ||
                    v.op == XR_LIR_STRING_HELD_APPEND);
                if (v.op == XR_LIR_STRING_HELD_APPEND) c->borrowed[hold_find(c, v.operands[1])] = 1;
            }
            continue;
        }
        if (hold_split(c, block, n)) {
            for (uint32_t a = 0; a < v.operand_count; ++a)
                if (c->text[v.operands[a]]) c->borrowed[hold_find(c, v.operands[a])] = 1;
            if (v.result && c->text[v.result]) c->borrowed[hold_find(c, v.result)] = 1;
            if (operation != XR_LIR_ARRAY_OP_GET) continue;
        }
        if ((operation == XR_LIR_ARRAY_OP_GET || operation == XR_LIR_ARRAY_OP_LEN) && v.operand_count &&
            c->parent[v.operands[0]]) {
            c->role[c->first[block] + n] = operation == XR_LIR_ARRAY_OP_GET ? HOLD_ROLE_GET : HOLD_ROLE_LEN;
            hold_use(c, block, v.operands[0], false);
        }
        if (xr_lir_string_role(c->input, &v) == XR_LIR_STRING_OP_APPEND_OWNED && v.operand_count == 2 &&
            v.result && c->parent[v.operands[0]] && c->parent[v.result]) {
            c->role[c->first[block] + n] = HOLD_ROLE_APPEND;
            c->source[c->first[block] + n] = v.operands[0];
            hold_union(c, v.operands[0], v.result);
            hold_use(c, block, v.operands[0], true);
        }
        if (v.op == XR_LIR_STRING_LEN && v.operand_count == 1 && c->parent[v.operands[0]])
            c->role[c->first[block] + n] = HOLD_ROLE_TEXT_LEN;
        uint8_t seen = xr_lir_typed_invoke(v.op) ? HOLD_CUT : c->looped[block] ? HOLD_RETURNED : 0;
        for (uint32_t a = 0; a < v.operand_count && !c->role[c->first[block] + n]; ++a)
            if (!c->text[v.operands[a]] || !xr_lir_string_read_operand(c->input, &v, a)) hold_mark(c, v.operands[a], seen);
        for (uint32_t e = 0; e < v.edge_count; ++e) {
            XrLirBlockView target;
            xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, v.edges[e].target}, &target);
            uint32_t offset = xr_lir_edge_parameter_offset(&v, e);
            for (uint32_t p = 0; p < offset; ++p) c->implicit[target.parameters[p]] = 1;
            for (uint32_t a = 0; a < v.edges[e].argument_count; ++a) {
                uint32_t argument = v.edges[e].arguments[a];
                uint32_t parameter = target.parameters[offset + a];
                /* An invoke and its landings see unheld owners, because the
                 * callee may take or share them. Each landing starts a chain
                 * of its own, so one that only drops its owner holds nothing. */
                if (xr_lir_typed_invoke(v.op)) {
                    hold_mark(c, argument, HOLD_CUT);
                    hold_mark(c, parameter, HOLD_CUT);
                    c->implicit[parameter] = 1;
                    c->failure[parameter] |= 2;
                    continue;
                }
                c->failure[parameter] |= v.op == XR_LIR_FAIL_BR && e ? 1u : 2u;
                if (v.op == XR_LIR_FAIL_BR && c->parent[argument] && !c->text[argument]) {
                    if (hold_starts(c, block, n, argument)) {
                        c->implicit[parameter] = 1;
                        continue;
                    }
                }
                c->explicit[parameter] = 1;
                hold_union(c, argument, parameter);
            }
        }
    }
}

/* The owning field read and the reconstruction must concern the same
 * record. A sibling may move next to that read only when it is a plain
 * scalar load: no owner, validation, call or fault. The exact ordered
 * projections supply every other operand of the reconstruction. */
static bool hold_record_rebuild(const Hold *c, uint32_t block, uint32_t count,
    const XrLirInstructionView *get, XrLirType type, const XrLirRecordField *fields) {
    /* Six prefix instructions, count - 1 siblings, then the record. */
    XrLirInstructionView make = hold_view(c, block, 5 + count);
    if (make.op != XR_LIR_RECORD_NEW || make.type != type || make.operand_count != count ||
        make.operands[get->bits] != hold_view(c, block, 4).result) return false;
    for (uint32_t field = 0, n = 6; field < count; ++field) {
        if (field == get->bits) continue;
        XrLirType scalar = fields[field].type;
        if (scalar != XR_LIR_I64 && scalar != XR_LIR_I1 && scalar != XR_LIR_F64) return false;
        XrLirInstructionView sibling = hold_view(c, block, n++);
        if (sibling.op != XR_LIR_RECORD_FIELD || sibling.type != scalar || sibling.bits != field ||
            sibling.operands[0] != get->operands[0] || sibling.result != make.operands[field]) return false;
    }
    return true;
}

/* A block parameter is a local owner. Retire the pure record after the
 * Array read succeeds and its siblings are saved, before testing for
 * sharing. Independent snapshots still count. Only the private Cell
 * round trip and scalar arithmetic may intervene before the plain drop.
 * Check at most one prefix per block, after all edges have been joined. */
static void hold_record_field(Hold *c, uint32_t block, const XrLirBlockView *view) {
    size_t at = c->first[block];
    if (view->instruction_count < 9 || !view->parameter_count || block == c->view.entry ||
        c->role[at + 1] != HOLD_ROLE_COPY || c->role[at + 2] != HOLD_ROLE_RELEASE ||
        c->role[at + 3] != HOLD_ROLE_MUTATE || c->role[at + 4] != HOLD_ROLE_READ ||
        c->role[at + 5] != HOLD_ROLE_RETIRE) return;
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    if (f->error || f->closure.callable || f->generator ||
        f->initializer_module || f->callable_parameter_count) return;
    XrLirInstructionView get = hold_view(c, block, 0);
    if (get.op != XR_LIR_RECORD_FIELD || get.type != XR_LIR_ARRAY || !hold_chain(c, get.result)) return;
    for (uint32_t n = 1; n <= 5; ++n)
        if (c->source[at + n] != get.result) return;
    uint32_t record = get.operands[0];
    if (!c->explicit[record] || c->implicit[record]) return;
    uint32_t p = 0;
    while (p < view->parameter_count && view->parameters[p] != record) ++p;
    if (p == view->parameter_count) return;
    XrLirType type = f->values[record - 1].type;
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    if (xr_lir_aggregate_fields(c->input, type, &fields, &count) != XR_LIR_OK ||
        get.bits >= count || count > view->instruction_count - 8 ||
        !(fields[get.bits].flags & XR_LIR_RECORD_MUTABLE) || fields[get.bits].type != XR_LIR_ARRAY ||
        fields[get.bits].array_element != XR_LIR_I64) return;
    XrLirInstructionView push = hold_view(c, block, 3);
    if (hold_array_operation(c, &push) != XR_LIR_ARRAY_OP_PUSH ||
        !hold_record_rebuild(c, block, count, &get, type, fields)) return;
    for (uint32_t n = 6 + count; n + 1 < view->instruction_count; ++n) {
        XrLirInstructionView v = hold_view(c, block, n);
        if (v.type == XR_LIR_I64 && (v.op == XR_LIR_CONST || v.op == XR_LIR_ADD || v.op == XR_LIR_SUB)) continue;
        if (v.op != XR_LIR_VALUE_DROP || v.operands[0] != record) return;
        c->role[at] = HOLD_ROLE_FIELD;
        c->role[at + 2] = HOLD_ROLE_RECORD;
        c->role[at + n] = HOLD_ROLE_RETIRE;
        c->source[at] = c->source[at + n] = get.result;
        for (uint32_t s = 6; s < 5 + count; ++s) {
            c->role[at + s] = HOLD_ROLE_SIBLING;
            c->source[at + s] = get.result;
        }
        return;
    }
}

/* Whether an operation in front of instruction N saw the unheld VALUE, as a
 * cleanup that reads it does. The view that came over the edge ended there. */
static bool hold_seen(const Hold *c, uint32_t block, uint32_t n, uint32_t value) {
    for (uint32_t i = 0; i < n; ++i) {
        XrLirInstructionView v = hold_view(c, block, i);
        for (uint32_t a = 0; a < v.operand_count; ++a)
            if (v.operands[a] == value && !c->role[c->first[block] + i]) return true;
    }
    return false;
}

static XrLirStatus hold_begin(void *context, const XrLirModule *input, XrLirFunction function) {
    Hold *c = context;
    XR_DCHECK(!c->first && !c->role, "the preceding function released its scratch");
    c->input = input;
    c->function = function;
    xr_lir_function_view(input, function, &c->view);
    XrLirStatus status = hold_allocate(c);
    if (status != XR_LIR_OK) return status;
    for (uint32_t b = 1; b <= c->view.block_count; ++b) hold_block(c, b);
    /* A parameter an edge fills itself starts a fresh owner and is held at
     * block entry. One that other edges also pass to would need both forms. */
    for (uint32_t v = 1; v <= c->view.value_count; ++v)
        if (c->implicit[v] && c->explicit[v] && c->parent[v]) c->borrowed[hold_find(c, v)] = 1;
    /* A suffix on a held chain is an alias of that chain, so its append runs
     * on unheld owners instead. */
    for (uint32_t b = 1; b <= c->view.block_count; ++b) {
        XrLirBlockView view;
        xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, b}, &view);
        hold_record_field(c, b, &view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            size_t at = c->first[b] + n;
            XrLirInstructionView v = hold_view(c, b, n);
            if (c->role[at] == HOLD_ROLE_APPEND && hold_chain(c, v.operands[1]))
                c->role[at] = HOLD_ROLE_NONE;
            if (v.op == XR_LIR_ARRAY_DROP && c->failure[v.operands[0]] == 1 && !c->implicit[v.operands[0]] &&
                !hold_seen(c, b, n, v.operands[0])) {
                c->role[at] = HOLD_ROLE_DROP;
                c->source[at] = v.operands[0];
            }
        }
    }
    return XR_LIR_OK;
}
static bool hold_keep(void *context, uint32_t block) {
    (void)context; (void)block;
    return true;
}
static bool hold_held_parameter(void *context, uint32_t block, uint32_t parameter) {
    Hold *c = context;
    (void)block;
    return !c->implicit[parameter] && hold_chain(c, parameter);
}

static void hold_project(void *context, uint32_t block, uint32_t ordinal, XrLirInstructionView *v) {
    Hold *c = context;
    size_t at = c->first[block] + ordinal;
    uint8_t role = c->role[at];
    uint32_t owner = role == HOLD_ROLE_GET || role == HOLD_ROLE_LEN || role == HOLD_ROLE_TEXT_LEN ?
        v->operands[0] : c->source[at];
    if (!role || !hold_chain(c, owner)) return;
    switch (role) {
    case HOLD_ROLE_JOIN: v->op = XR_LIR_OP_INVALID; break;
    case HOLD_ROLE_VIEW: break;
    case HOLD_ROLE_DROP: v->op = XR_LIR_HELD_DROP; break;
    case HOLD_ROLE_GET: v->op = XR_LIR_ARRAY_HELD_GET; v->intrinsic = 0; break;
    case HOLD_ROLE_LEN: v->op = XR_LIR_ARRAY_HELD_LEN; v->intrinsic = 0; break;
    case HOLD_ROLE_TEXT_LEN: v->op = XR_LIR_STRING_HELD_LEN; break;
    case HOLD_ROLE_APPEND:
        /* The held append runs just before; its result stands for the same owner. */
        c->operands[0] = owner; v->operands = c->operands; v->operand_count = 1;
        v->op = XR_LIR_OP_INVALID; v->intrinsic = 0; break;
    case HOLD_ROLE_COPY: v->op = XR_LIR_OP_INVALID; v->operand_count = 0; break;
    case HOLD_ROLE_RELEASE: v->op = XR_LIR_OP_INVALID; break;
    case HOLD_ROLE_SIBLING:
        /* The earlier projection already supplies this exact SSA result. */
        c->operands[0] = v->result;
        v->op = XR_LIR_OP_INVALID;
        v->operands = c->operands;
        break;
    case HOLD_ROLE_RECORD:
        v->op = XR_LIR_VALUE_DROP;
        v->operands = hold_view(c, block, 0).operands;
        break;
    case HOLD_ROLE_MUTATE: {
        int operation = hold_array_operation(c, v);
        for (uint32_t a = 0; a < v->operand_count; ++a) c->operands[a] = a ? v->operands[a] : owner;
        v->op = operation == XR_LIR_ARRAY_OP_SET ? XR_LIR_ARRAY_HELD_SET : XR_LIR_ARRAY_HELD_PUSH;
        v->intrinsic = 0;
        v->operands = c->operands;
        break;
    }
    case HOLD_ROLE_READ: c->operands[0] = owner; v->operands = c->operands; v->op = XR_LIR_OP_INVALID; break;
    case HOLD_ROLE_RETIRE: v->op = XR_LIR_OP_INVALID; break;
    default: break;
    }
}

/* A drop retires its operand; a call retires each operand that its callee
 * owns from then on; SUM_NEW and SUM_WIDEN move each owner
 * operand into their payload. */
static bool hold_retired_by(const Hold *c, const XrLirInstructionView *v, uint32_t value) {
    if (v->op == XR_LIR_ARRAY_DROP || v->op == XR_LIR_STRING_DROP) return true;
    if (v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_WIDEN) {
        for (uint32_t a = 0; a < v->operand_count; ++a) if (v->operands[a] == value) return true;
        return false;
    }
    if (xr_lir_string_role(c->input, v) == XR_LIR_STRING_OP_APPEND_OWNED && v->operands[0] == value) return true;
    const XrLirFunctionData *function = &c->input->functions[c->function.id - 1];
    for (uint32_t a = 0; a < v->operand_count; ++a)
        if (v->operands[a] == value && xr_lir_internal_call_consumes(c->input, function, v, a)) return true;
    return false;
}

/* Before an alias use the instruction sees the unheld owner; after it, an
 * owner it did not retire is held again, and a newly produced chain owner is
 * held at once. Round trips and held operations need neither. */
static XrLirStatus hold_emit(Hold *c, XrLirCopyEmitter *emitter, bool hold, uint32_t value) {
    bool text = c->text[value];
    XrLirOp op = hold ? (text ? XR_LIR_STRING_HOLD : XR_LIR_ARRAY_HOLD) : (text ? XR_LIR_STRING_UNHOLD : XR_LIR_ARRAY_UNHOLD);
    return xr_lir_copy_emit(emitter, op, text ? XR_LIR_STRING : XR_LIR_ARRAY,
        hold ? c->mutated[hold_find(c, value)] : 0, &value, 1, value);
}
/* The current instruction sees the unheld owner VALUE. */
static XrLirStatus hold_give_back(Hold *c, XrLirCopyEmitter *emitter, uint32_t value) {
    if (!hold_chain(c, value)) return XR_LIR_OK;
    for (uint32_t u = 0; u < c->unheld_count; ++u) if (c->unheld[u] == value) return XR_LIR_OK;
    XrLirStatus status = hold_emit(c, emitter, false, value);
    if (status == XR_LIR_OK) c->unheld[c->unheld_count++] = value;
    return status;
}
/* Whether an instruction with a role uses a held chain. */
static bool hold_active(Hold *c, uint32_t block, uint32_t ordinal, const XrLirInstructionView *v) {
    size_t at = c->first[block] + ordinal;
    uint8_t role = c->role[at];
    return role && hold_chain(c, role == HOLD_ROLE_GET || role == HOLD_ROLE_LEN || role == HOLD_ROLE_TEXT_LEN ?
        v->operands[0] : c->source[at]);
}
/* Whether the instruction behind ORDINAL sees the unheld VALUE as well. */
static bool hold_stays(Hold *c, uint32_t block, uint32_t ordinal, uint32_t value) {
    XrLirInstructionView v = hold_view(c, block, ordinal + 1);
    if (hold_active(c, block, ordinal + 1, &v)) return false;
    for (uint32_t a = 0; a < v.operand_count; ++a)
        if (v.operands[a] == value && !(c->text[value] && xr_lir_string_read_operand(c->input, &v, a))) return true;
    return false;
}
/* A received owner is held behind the releases that open its block: until
 * then the finished task still shares what it delivered. */
static bool hold_receives(const Hold *c, uint32_t block, uint32_t ordinal) {
    for (uint32_t n = 0; n < ordinal; ++n) if (hold_view(c, block, n).op != XR_LIR_TASK_RELEASE) return false;
    return hold_view(c, block, ordinal).op != XR_LIR_TASK_RELEASE;
}
static XrLirStatus hold_around(void *context, XrLirCopyEmitter *emitter, uint32_t block, uint32_t ordinal, bool after) {
    Hold *c = context;
    size_t at = c->first[block] + ordinal;
    XrLirInstructionView v = hold_view(c, block, ordinal);
    uint8_t role = c->role[at];
    bool active = hold_active(c, block, ordinal, &v);
    if (!after) {
        /* What a terminator saw unheld left with it. */
        if (!ordinal) c->unheld_count = 0;
        if (hold_receives(c, block, ordinal)) {
            XrLirBlockView entry;
            xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, block}, &entry);
            for (uint32_t p = 0; p < entry.parameter_count; ++p) {
                uint32_t value = entry.parameters[p];
                if (!c->implicit[value] || !hold_chain(c, value)) continue;
                XrLirStatus status = hold_emit(c, emitter, true, value);
                if (status != XR_LIR_OK) return status;
            }
        }
        if (active && role == HOLD_ROLE_APPEND)
            return xr_lir_copy_emit(emitter, XR_LIR_STRING_HELD_APPEND, XR_LIR_UNIT, 0, v.operands, 2, 0);
        if (active) return XR_LIR_OK;
        for (uint32_t a = 0; a < v.operand_count; ++a) {
            if (c->text[v.operands[a]] && xr_lir_string_read_operand(c->input, &v, a)) continue;
            XrLirStatus status = hold_give_back(c, emitter, v.operands[a]);
            if (status != XR_LIR_OK) return status;
        }
        for (uint32_t e = 0; xr_lir_typed_invoke(v.op) && e < v.edge_count; ++e)
            for (uint32_t a = 0; a < v.edges[e].argument_count; ++a) {
                XrLirStatus status = hold_give_back(c, emitter, v.edges[e].arguments[a]);
                if (status != XR_LIR_OK) return status;
            }
        return XR_LIR_OK;
    }
    if (hold_split(c, block, ordinal)) {
        c->unheld_count = 0;
        return XR_LIR_OK;
    }
    uint32_t kept = 0;
    for (uint32_t u = 0; u < c->unheld_count; ++u) {
        uint32_t value = c->unheld[u];
        if (hold_retired_by(c, &v, value)) continue;
        if (hold_stays(c, block, ordinal, value)) { c->unheld[kept++] = value; continue; }
        XrLirStatus status = hold_emit(c, emitter, true, value);
        if (status != XR_LIR_OK) return status;
    }
    c->unheld_count = kept;
    if (active && role == HOLD_ROLE_RECORD) return hold_emit(c, emitter, true, c->source[at]);
    if (active && role == HOLD_ROLE_FIELD) {
        XR_DCHECK(!ordinal, "the owning field read starts its block");
        const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
        uint32_t count = f->blocks[block - 1].instruction_count;
        for (uint32_t n = 6; n < count && c->role[at + n] == HOLD_ROLE_SIBLING; ++n) {
            XrLirInstructionView sibling = hold_view(c, block, n);
            XrLirStatus status = xr_lir_copy_emit(emitter, sibling.op, sibling.type, sibling.bits,
                sibling.operands, 1, sibling.result);
            if (status != XR_LIR_OK) return status;
        }
        return XR_LIR_OK;
    }
    bool produced = v.result && !(active && (role == HOLD_ROLE_READ || role == HOLD_ROLE_APPEND || role == HOLD_ROLE_JOIN)) &&
        hold_chain(c, v.result);
    /* Adopts stay the entry block's leading run, so a caller's consumed
     * reference is never held by a bare formal across another operation:
     * the hold of an adopted owner waits for the last adopt. */
    if (v.op == XR_LIR_PARAMETER_ADOPT) {
        XrLirBlockView view;
        xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, block}, &view);
        if (ordinal + 1 < view.instruction_count && hold_view(c, block, ordinal + 1).op == XR_LIR_PARAMETER_ADOPT) {
            if (produced) c->adopted[c->adopted_count++] = v.result;
            return XR_LIR_OK;
        }
    }
    for (uint32_t a = 0; a < c->adopted_count; ++a) {
        XrLirStatus status = hold_emit(c, emitter, true, c->adopted[a]);
        if (status != XR_LIR_OK) return status;
    }
    c->adopted_count = 0;
    return produced ? hold_emit(c, emitter, true, v.result) : XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_array_hold(const XrLirModule *input, XrLirModule **output) {
    Hold c = {0};
    const XrLirCopyPlan plan = {&c, hold_begin, hold_keep, hold_project, hold_end, hold_around, hold_held_parameter, NULL, NULL, NULL};
    return xr_lir_internal_copy(input, output, &plan);
}
