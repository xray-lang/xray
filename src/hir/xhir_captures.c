/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_captures.c - What the functions of a script use of its bindings
 *
 * KEY CONCEPT:
 *   Each function body, parameter default and type has a row. A use names a
 *   binding or another row. A row holds the bindings of every row that it
 *   names, so rows that name each other end up with the same ones.
 */
#include "xhir_captures.h"
#include "../base/xchecks.h"
#include "../base/xplatform.h"
#include <string.h>

enum { CAPTURE_WORD_BITS = 32, CAPTURE_POLL_NODES = 4096 };

typedef struct CaptureRow {
    XrHirId node, end;       /* the nodes from `node` up to `end` stand in it */
    uint32_t parent;         /* one-based row around it */
    uint32_t first_use, use_count;
    uint32_t first_user, user_count;
    bool queued;
} CaptureRow;

/* A use names a binding by its ordinal or a row. */
typedef struct CaptureUse {
    XrHirId node;
    uint32_t row, target;    /* one-based */
    bool binding;
} CaptureUse;

typedef struct CaptureBinding {
    XrHirDefId definition;
    uint32_t statement;      /* which statement of the script gives it its value */
    bool computed;           /* an expression that the compiler runs uses it */
    bool captured;           /* a row names it directly */
    bool excluded;           /* a constant replaced by its value */
} CaptureBinding;

struct XrHirCaptures {
    const XrHirTreeView *view;
    XrCompileResources *resources;
    XrCompileRequestControl *control;
    XrCompileResourceStatus status;
    uint32_t module;
    XrHirId first, end;      /* the nodes of the module */
    XrHirId *ends;           /* behind each node and what stands under it */
    CaptureRow *rows; uint32_t row_count;
    CaptureUse *uses; uint32_t use_count;
    uint32_t *users;         /* rows that name a row */
    CaptureBinding *bindings; uint32_t binding_count;
    uint32_t words;
    uint32_t *sets;          /* `words` for each row */
    XrHirCaptureFault *faults; uint32_t fault_capacity;
    XrHirCaptureFaults found;
};

static const XrHirNode *node_of(const XrHirCaptures *c, XrHirId node) {
    return &c->view->nodes[node - 1];
}

static const XrHirDefinition *def_of(const XrHirCaptures *c, XrHirDefId definition) {
    return &c->view->definitions[definition - 1];
}

static bool captures_healthy(const XrHirCaptures *c) {
    return c->status == XR_COMPILE_RESOURCE_OK;
}

static void *captures_table(XrHirCaptures *c, size_t count, size_t size) {
    void *rows = NULL;
    if (captures_healthy(c))
        c->status = xr_compile_resources_calloc(c->resources, count ? count : 1, size, &rows);
    return rows;
}

static bool captures_poll(XrHirCaptures *c, uint32_t step) {
    if (captures_healthy(c) && c->control && step % CAPTURE_POLL_NODES == 0)
        c->status = xr_compile_request_control_poll(c->control);
    return captures_healthy(c);
}

/* A conversion stands behind every module, and what it converts does not. */
static XrHirId written_child(const XrHirCaptures *c, XrHirId node) {
    while (node && node_of(c, node)->kind == XR_HIR_NODE_CONVERT)
        node = c->view->links[node_of(c, node)->first];
    return node;
}

/* The nodes under a node follow it without a gap, so where the last child ends
 * the node ends too. */
static void find_ends(XrHirCaptures *c) {
    c->ends = captures_table(c, c->end - c->first, sizeof(*c->ends));
    for (XrHirId node = c->end; node > c->first && captures_poll(c, node);) {
        --node;
        const XrHirNode *row = node_of(c, node);
        XrHirId end = node + 1;
        for (uint32_t i = 0; i < row->count; ++i) {
            XrHirId child = written_child(c, c->view->links[row->first + i]);
            if (child > node && child < c->end && c->ends[child - c->first] > end)
                end = c->ends[child - c->first];
        }
        c->ends[node - c->first] = end;
    }
}

static bool is_row(const XrHirCaptures *c, const XrHirNode *node) {
    return !(node->flags & XR_HIR_FLAG_GONE) && (node->kind == XR_HIR_NODE_FUNCTION || node->kind == XR_HIR_NODE_TYPE ||
        (node->kind == XR_HIR_NODE_PARAMETER && node->count && c->view->links[node->first]));
}

static void find_rows(XrHirCaptures *c) {
    uint32_t count = 0;
    for (XrHirId node = c->first; node < c->end; ++node)
        count += is_row(c, node_of(c, node));
    c->rows = captures_table(c, count, sizeof(*c->rows));
    uint32_t around = 0;
    for (XrHirId node = c->first; node < c->end && captures_poll(c, node); ++node) {
        while (around && c->rows[around - 1].end <= node)
            around = c->rows[around - 1].parent;
        const XrHirNode *row = node_of(c, node);
        if (!is_row(c, row))
            continue;
        /* Destructuring the parameter belongs to the body, even when the
         * caller supplies the value. */
        XrHirId last = row->kind == XR_HIR_NODE_PARAMETER ? written_child(c, c->view->links[row->first]) : node;
        c->rows[c->row_count++] = (CaptureRow){.node = node, .end = c->ends[last - c->first], .parent = around};
        around = c->row_count;
    }
}

/* One-based row of a body, type or default, or zero. */
static uint32_t row_of(const XrHirCaptures *c, XrHirId node) {
    uint32_t low = 0, high = c->row_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (c->rows[middle].node < node)
            low = middle + 1;
        else
            high = middle;
    }
    return low < c->row_count && c->rows[low].node == node ? low + 1 : 0;
}

static uint32_t ordinal_of(const XrHirCaptures *c, XrHirDefId definition) {
    uint32_t low = 0, high = c->binding_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (c->bindings[middle].definition < definition)
            low = middle + 1;
        else
            high = middle;
    }
    return low < c->binding_count && c->bindings[low].definition == definition ? low + 1 : 0;
}

/* The statement of the script that a node stands in. */
static uint32_t statement_of(const XrHirCaptures *c, XrHirId node) {
    const XrHirNode *root = node_of(c, c->first);
    uint32_t low = 0, high = root->count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        XrHirId child = c->view->links[root->first + middle];
        if (child <= node)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

static void find_bindings(XrHirCaptures *c) {
    const XrHirTreeView *view = c->view;
    uint32_t count = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (uint32_t d = 0; d < view->definition_count && captures_poll(c, d); ++d) {
            const XrHirDefinition *row = &view->definitions[d];
            if (row->module != c->module || row->kind != XR_HIR_DEF_BINDING || !(row->flags & XR_HIR_DEF_MODULE_LEVEL) ||
                row->node < c->first || row->node >= c->end)
                continue;
            if (pass)
                c->bindings[c->binding_count++] = (CaptureBinding){.definition = d + 1,
                    .statement = statement_of(c, row->node)};
            else
                ++count;
        }
        if (!pass)
            c->bindings = captures_table(c, count, sizeof(*c->bindings));
        if (!captures_healthy(c))
            return;
    }
}

/* What a reference names, when that is a binding of the script or a row. */
static bool reference_at(const XrHirCaptures *c, XrHirId node, CaptureUse *use) {
    const XrHirNode *row = node_of(c, node);
    if (row->kind != XR_HIR_NODE_REFERENCE || !row->data || (row->flags & XR_HIR_FLAG_GONE))
        return false;
    const XrHirDefinition *definition = def_of(c, row->data);
    if (definition->module != c->module)
        return false;
    uint32_t binding = definition->kind == XR_HIR_DEF_BINDING ? ordinal_of(c, row->data) : 0;
    uint32_t target = definition->kind == XR_HIR_DEF_FUNCTION ? row_of(c, definition->node) : 0;
    *use = (CaptureUse){.node = node, .target = binding ? binding : target, .binding = binding != 0};
    return use->target != 0;
}

/* A reference takes the body. A direct call additionally takes each omitted
 * default. Without a proven argument binding none can be ruled out. */
static bool next_use(const XrHirCaptures *c, XrHirId node, XrHirCallCursor *cursor, CaptureUse *use) {
    const XrHirNode *row = node_of(c, node);
    if (row->kind != XR_HIR_NODE_CALL)
        return cursor->parameter++ == 0 && reference_at(c, node, use);
    if (!row->data || !row->count || (row->flags & XR_HIR_FLAG_GONE))
        return false;
    const XrHirCall *call = &c->view->calls[row->data - 1];
    if (call->form != XR_HIR_CALL_DIRECT || !call->target)
        return false;
    const XrHirDefinition *target = def_of(c, call->target);
    if (target->module != c->module || target->kind != XR_HIR_DEF_FUNCTION || !target->node)
        return false;
    const XrHirNode *function = node_of(c, target->node);
    uint32_t p;
    while (function->count > 2 &&
            (p = xr_hir_call_next_missing(call, c->view->arguments, function->count - 2, cursor)) != 0) {
        XrHirId parameter = c->view->links[function->first + 1 + p];
        if (!parameter || !is_row(c, node_of(c, parameter)))
            continue;
        uint32_t named = row_of(c, parameter);
        if (named) {
            *use = (CaptureUse){.node = written_child(c, c->view->links[row->first]), .target = named};
            return true;
        }
    }
    return false;
}

/* What the compiler runs reaches the constants of the script by their names. */
static void find_computed(XrHirCaptures *c) {
    XrHirId end = 0;
    for (XrHirId node = c->first; node < c->end && captures_poll(c, node); ++node) {
        CaptureUse use;
        if (node_of(c, node)->kind == XR_HIR_NODE_COMPTIME && c->ends[node - c->first] > end)
            end = c->ends[node - c->first];
        if (node < end && reference_at(c, node, &use) && use.binding)
            c->bindings[use.target - 1].computed = true;
    }
}

static void find_uses(XrHirCaptures *c) {
    for (int pass = 0; pass < 2 && captures_healthy(c); ++pass) {
        uint32_t around = 0, next = 0;
        uint64_t count = 0; /* a single call may have many defaults */
        for (XrHirId node = c->first; node < c->end && captures_poll(c, node); ++node) {
            while (around && c->rows[around - 1].end <= node)
                around = c->rows[around - 1].parent;
            if (next < c->row_count && c->rows[next].node == node) {
                uint32_t parent = around;
                around = ++next;
                if (parent && node_of(c, node)->kind != XR_HIR_NODE_PARAMETER) {
                    if (pass)
                        c->uses[count] = (CaptureUse){.node = node, .row = parent, .target = around};
                    ++count;
                }
                continue;
            }
            CaptureUse use;
            XrHirCallCursor cursor = {0};
            while (around && next_use(c, node, &cursor, &use)) {
                use.row = around;
                if (pass)
                    c->uses[count] = use;
                ++count;
            }
        }
        if (count > UINT32_MAX && captures_healthy(c))
            c->status = XR_COMPILE_RESOURCE_OVERFLOW;
        if (!pass)
            c->uses = captures_table(c, (uint32_t)count, sizeof(*c->uses));
        c->use_count = (uint32_t)count;
    }
}

/* The uses of a row side by side, and for each row those that name it. */
static void sort_uses(XrHirCaptures *c) {
    CaptureUse *sorted = captures_table(c, c->use_count, sizeof(*sorted));
    c->users = captures_table(c, c->use_count, sizeof(*c->users));
    if (!captures_healthy(c)) {
        xr_compile_resources_free(sorted);
        return;
    }
    for (uint32_t u = 0; u < c->use_count; ++u) {
        ++c->rows[c->uses[u].row - 1].use_count;
        /* Propagation can add a binding to other rows only after some
         * row has named it. Record that first use for script storage. */
        if (c->uses[u].binding)
            c->bindings[c->uses[u].target - 1].captured = true;
        else
            ++c->rows[c->uses[u].target - 1].user_count;
    }
    uint32_t use = 0, user = 0;
    for (uint32_t r = 0; r < c->row_count; ++r) {
        c->rows[r].first_use = use;
        c->rows[r].first_user = user;
        use += c->rows[r].use_count;
        user += c->rows[r].user_count;
        c->rows[r].use_count = c->rows[r].user_count = 0;
    }
    for (uint32_t u = 0; u < c->use_count; ++u) {
        CaptureRow *row = &c->rows[c->uses[u].row - 1];
        sorted[row->first_use + row->use_count++] = c->uses[u];
        if (c->uses[u].binding)
            continue;
        CaptureRow *named = &c->rows[c->uses[u].target - 1];
        c->users[named->first_user + named->user_count++] = c->uses[u].row;
    }
    xr_compile_resources_free(c->uses);
    c->uses = sorted;
}

static uint32_t *set_of(const XrHirCaptures *c, uint32_t row) {
    return c->sets + (size_t)(row - 1) * c->words;
}

static bool set_has(const XrHirCaptures *c, uint32_t row, uint32_t binding) {
    const uint32_t word = set_of(c, row)[(binding - 1) / CAPTURE_WORD_BITS];
    return ((word >> ((binding - 1) % CAPTURE_WORD_BITS)) & 1u) && !c->bindings[binding - 1].excluded;
}

/* A row is read again whenever a row that it names has gained a binding. */
static void close_sets(XrHirCaptures *c) {
    c->words = (c->binding_count + CAPTURE_WORD_BITS - 1) / CAPTURE_WORD_BITS;
    c->sets = captures_table(c, (size_t)c->row_count * c->words, sizeof(*c->sets));
    uint32_t *queue = captures_table(c, c->row_count, sizeof(*queue));
    uint32_t head = 0, waiting = 0;
    for (uint32_t r = 0; captures_healthy(c) && r < c->row_count; ++r) {
        queue[waiting++] = r + 1;
        c->rows[r].queued = true;
    }
    for (uint32_t step = 0; captures_poll(c, step) && waiting; ++step) {
        uint32_t row = queue[head];
        head = (head + 1) % c->row_count;
        --waiting;
        c->rows[row - 1].queued = false;
        uint32_t *set = set_of(c, row);
        bool grown = false;
        for (uint32_t u = 0; u < c->rows[row - 1].use_count; ++u) {
            const CaptureUse *use = &c->uses[c->rows[row - 1].first_use + u];
            if (use->binding) {
                uint32_t bit = UINT32_C(1) << ((use->target - 1) % CAPTURE_WORD_BITS);
                uint32_t *word = &set[(use->target - 1) / CAPTURE_WORD_BITS];
                grown |= !(*word & bit);
                *word |= bit;
                continue;
            }
            const uint32_t *named = set_of(c, use->target);
            for (uint32_t w = 0; w < c->words; ++w) {
                grown |= (named[w] & ~set[w]) != 0;
                set[w] |= named[w];
            }
        }
        for (uint32_t u = 0; grown && u < c->rows[row - 1].user_count; ++u) {
            uint32_t user = c->users[c->rows[row - 1].first_user + u];
            if (c->rows[user - 1].queued)
                continue;
            c->rows[user - 1].queued = true;
            queue[(head + waiting++) % c->row_count] = user;
        }
    }
    xr_compile_resources_free(queue);
}

static void add_fault(XrHirCaptures *c, XrHirCaptureRule rule, const CaptureUse *use, uint32_t binding) {
    if (!captures_healthy(c))
        return;
    if (c->found.count == c->fault_capacity) {
        uint32_t capacity = c->fault_capacity ? c->fault_capacity * 2 : 8;
        void *grown = c->faults;
        c->status = xr_compile_resources_resize(c->resources, &grown, (size_t)capacity * sizeof(*c->faults));
        if (!captures_healthy(c))
            return;
        c->found.rows = c->faults = grown;
        c->fault_capacity = capacity;
    }
    XrHirId origin = use->binding ? 0 : c->rows[use->target - 1].node;
    c->faults[c->found.count++] = (XrHirCaptureFault){rule, use->node, c->bindings[binding - 1].definition, origin};
}

/* The first binding of a set from an ordinal on, or zero. */
static uint32_t next_in_set(const XrHirCaptures *c, uint32_t row, uint32_t binding) {
    if (!binding || binding > c->binding_count)
        return 0;
    const uint32_t *set = set_of(c, row);
    uint32_t mask = UINT32_MAX << ((binding - 1) % CAPTURE_WORD_BITS);
    for (uint32_t w = (binding - 1) / CAPTURE_WORD_BITS; w < c->words; ++w) {
        for (uint32_t bits = set[w] & mask; bits; bits &= bits - 1) {
            uint32_t index = w * CAPTURE_WORD_BITS + (uint32_t)__builtin_ctz(bits);
            if (!c->bindings[index].excluded)
                return index + 1;
        }
        mask = UINT32_MAX;
    }
    return 0;
}

/* A closure that a const names can call itself: its value is complete by then. */
static bool names_itself(const XrHirCaptures *c, XrHirId statement, uint32_t binding, bool in_row) {
    const XrHirDefinition *row = def_of(c, c->bindings[binding - 1].definition);
    const XrHirNode *bind = node_of(c, statement);
    if (!in_row || row->node != statement || bind->kind != XR_HIR_NODE_BIND || !bind->count)
        return false;
    XrHirId value = written_child(c, c->view->links[bind->first]);
    return value && node_of(c, value)->kind == XR_HIR_NODE_CLOSURE;
}

/* A function that is declared runs later, if at all, and the members of a type
 * have a rule of their own. A closure takes its bindings where it stands. */
static bool runs_later(const XrHirCaptures *c, XrHirId node) {
    return node_of(c, node)->kind == XR_HIR_NODE_TYPE ||
        (node_of(c, node)->kind == XR_HIR_NODE_FUNCTION && node_of(c, node - 1)->kind != XR_HIR_NODE_CLOSURE);
}

static void check_statement(XrHirCaptures *c, XrHirId statement, uint32_t ordinal) {
    const XrHirId end = c->ends[statement - c->first];
    XrHirId closure_end = 0;
    for (XrHirId node = statement; node < end && captures_poll(c, node); ++node) {
        const uint32_t row = row_of(c, node);
        if (row && runs_later(c, node)) {
            node = c->rows[row - 1].end - 1;
            continue;
        }
        if (row && node >= closure_end)
            closure_end = c->rows[row - 1].end;
        CaptureUse use;
        XrHirCallCursor cursor = {0};
        while (next_use(c, node, &cursor, &use)) {
            uint32_t binding = use.binding ? use.target : next_in_set(c, use.target, 1);
            while (binding && (c->bindings[binding - 1].statement < ordinal ||
                    names_itself(c, statement, binding, node < closure_end)))
                binding = use.binding ? 0 : next_in_set(c, use.target, binding + 1);
            if (binding) {
                add_fault(c, XR_HIR_CAPTURE_EARLY, &use, binding);
                /* A call and its callee name the same use. */
                if (use.node > node && node_of(c, use.node)->kind == XR_HIR_NODE_REFERENCE)
                    node = use.node;
                break;
            }
        }
    }
}

XR_FUNC XrCompileResourceStatus xr_hir_captures_order(XrHirCaptures *c, XrHirCaptureFaults *output) {
    const XrHirNode *root = c->binding_count ? node_of(c, c->first) : NULL;
    c->found.count = 0;
    for (uint32_t s = 0; captures_poll(c, s) && root && s < root->count; ++s) {
        XrHirId statement = c->view->links[root->first + s];
        if (statement && !(node_of(c, statement)->flags & XR_HIR_FLAG_GONE))
            check_statement(c, statement, s + 1);
    }
    *output = captures_healthy(c) ? c->found : (XrHirCaptureFaults){0};
    return c->status;
}

/* The first binding that a use reaches and that its row has not been told of. */
static uint32_t untold(const XrHirCaptures *c, uint32_t row, const CaptureUse *use, const uint32_t *told) {
    if (use->binding)
        return !c->bindings[use->target - 1].excluded && told[use->target - 1] != row ? use->target : 0;
    uint32_t binding = next_in_set(c, use->target, 1);
    while (binding && told[binding - 1] == row)
        binding = next_in_set(c, use->target, binding + 1);
    return binding;
}

XR_FUNC XrCompileResourceStatus xr_hir_captures_boundaries(XrHirCaptures *c, XrHirCaptureFaults *output) {
    uint32_t *told = captures_poll(c, 0) ? captures_table(c, c->binding_count, sizeof(*told)) : NULL;
    c->found.count = 0;
    for (uint32_t r = 0; c->binding_count && r < c->row_count && captures_poll(c, r + 1); ++r) {
        const XrHirNode *node = node_of(c, c->rows[r].node);
        const bool type = node->kind == XR_HIR_NODE_TYPE;
        if (!type && !(node->data && !c->rows[r].parent && (def_of(c, node->data)->flags & XR_HIR_DEF_EXPORTED)))
            continue;
        if (!type && !xr_hir_captures_next(c, c->rows[r].node, 0, XR_HIR_CAPTURE_DECLARATION))
            continue;
        for (XrHirId at = c->rows[r].node; at < c->rows[r].end && captures_poll(c, at); ++at) {
            CaptureUse use;
            /* What lost a statement to a mistake has been told already. */
            if (node_of(c, at)->kind == XR_HIR_NODE_FUNCTION && node_of(c, at)->flags & XR_HIR_FLAG_PARTIAL) {
                at = c->ends[at - c->first] - 1;
                continue;
            }
            XrHirCallCursor cursor = {0};
            while (captures_healthy(c) && next_use(c, at, &cursor, &use)) {
                uint32_t binding = untold(c, r + 1, &use, told);
                if (!binding)
                    continue;
                told[binding - 1] = r + 1;
                add_fault(c, type ? XR_HIR_CAPTURE_TYPE : XR_HIR_CAPTURE_EXPORTED, &use, binding);
            }
        }
    }
    xr_compile_resources_free(told);
    *output = captures_healthy(c) ? c->found : (XrHirCaptureFaults){0};
    return c->status;
}

XR_FUNC bool xr_hir_captures_held(const XrHirCaptures *c, XrHirDefId definition) {
    const uint32_t binding = c->binding_count ? ordinal_of(c, definition) : 0;
    if (!binding)
        return false;
    const CaptureBinding *item = &c->bindings[binding - 1];
    return item->computed || (item->captured && !item->excluded);
}

XR_FUNC bool xr_hir_captures_from_type(const XrHirCaptures *c, XrHirId node, XrHirDefId definition) {
    if (!c->binding_count || !ordinal_of(c, definition))
        return false;
    for (uint32_t r = 0; r < c->row_count && c->rows[r].node < node; ++r)
        if (c->rows[r].end > node && node_of(c, c->rows[r].node)->kind == XR_HIR_NODE_TYPE)
            return true;
    return false;
}

XR_FUNC void xr_hir_captures_exclude(XrHirCaptures *c, XrHirDefId definition) {
    const uint32_t binding = c->binding_count ? ordinal_of(c, definition) : 0;
    /* All rows share the same constant. Leave the closed sets intact and
     * filter the binding at lookup, including on diagnostic paths. */
    if (binding)
        c->bindings[binding - 1].excluded = true;
}

XR_FUNC void xr_hir_captures_free(XrHirCaptures *c) {
    if (!c)
        return;
    xr_compile_resources_free(c->ends);
    xr_compile_resources_free(c->rows);
    xr_compile_resources_free(c->uses);
    xr_compile_resources_free(c->users);
    xr_compile_resources_free(c->bindings);
    xr_compile_resources_free(c->sets);
    xr_compile_resources_free(c->faults);
    xr_compile_resources_free(c);
}

XR_FUNC XrCompileResourceStatus xr_hir_captures_build(const XrHirTreeView *view, XrCompileResources *resources,
    XrCompileRequestControl *control, uint32_t module, XrHirCaptures **output) {
    if (!view || !resources || !output || *output || module >= view->module_count)
        return XR_COMPILE_RESOURCE_BAD_ARGUMENT;
    XrHirCaptures *c = NULL;
    XrCompileResourceStatus status = xr_compile_resources_calloc(resources, 1, sizeof(*c), (void **)&c);
    if (status != XR_COMPILE_RESOURCE_OK)
        return status;
    const XrHirModule *row = &view->modules[module];
    *c = (XrHirCaptures){.view = view, .resources = resources, .control = control, .module = module,
        .first = row->first_node, .end = row->first_node + row->node_count};
    if (row->root) {
        XR_CHECK(row->root == row->first_node, "the nodes of a module start with the module");
        find_ends(c);
        if (captures_healthy(c)) find_rows(c);
        if (captures_healthy(c)) find_bindings(c);
        if (captures_healthy(c)) find_computed(c);
        if (captures_healthy(c)) find_uses(c);
        if (captures_healthy(c)) sort_uses(c);
        if (captures_healthy(c) && c->binding_count) close_sets(c);
    }
    status = c->status;
    if (status == XR_COMPILE_RESOURCE_OK)
        *output = c;
    else
        xr_hir_captures_free(c);
    return status;
}

XR_FUNC XrHirDefId xr_hir_captures_next(const XrHirCaptures *c, XrHirId function, XrHirDefId after, XrHirCaptureScope scope) {
    uint32_t row = c->binding_count ? row_of(c, function) : 0;
    if (!row)
        return 0;
    const uint32_t from = after ? ordinal_of(c, after) + 1 : 1;
    uint32_t binding = next_in_set(c, row, from);
    if (scope == XR_HIR_CAPTURE_DECLARATION) {
        const XrHirNode *owner = node_of(c, function);
        for (uint32_t i = 2; i < owner->count && binding != from; ++i) {
            uint32_t parameter = row_of(c, c->view->links[owner->first + i]);
            uint32_t other = parameter ? next_in_set(c, parameter, from) : 0;
            if (other && (!binding || other < binding))
                binding = other;
        }
    }
    return binding ? c->bindings[binding - 1].definition : 0;
}

/* The distance of a row to a binding is not kept, because only a diagnostic
 * asks for it. Rows are met in the order of their distance. */
XR_FUNC XrCompileResourceStatus xr_hir_captures_step(const XrHirCaptures *c, XrHirId function,
    XrHirDefId definition, XrHirId *out) {
    *out = 0;
    uint32_t start = row_of(c, function), binding = c->binding_count ? ordinal_of(c, definition) : 0;
    if (!start || !binding || !set_has(c, start, binding))
        return XR_COMPILE_RESOURCE_OK;
    /* The queue is indexed by visit order, the first use by row number.
     * Each row enters the queue at most once. */
    typedef struct CaptureVisit { uint32_t queued, first_use; } CaptureVisit;
    CaptureVisit *visits = NULL;
    XrCompileResourceStatus status = xr_compile_resources_calloc(c->resources, c->row_count,
        sizeof(*visits), (void **)&visits);
    if (status != XR_COMPILE_RESOURCE_OK)
        return status;
    uint32_t head = 0, tail = 0, examined = 0;
    visits[tail++].queued = start;
    while (!*out && head < tail && status == XR_COMPILE_RESOURCE_OK) {
        uint32_t index = visits[head++].queued - 1;
        const CaptureRow *row = &c->rows[index];
        uint32_t step = visits[index].first_use;
        for (uint32_t u = 0; !*out && u < row->use_count; ++u) {
            if (c->control && examined++ % CAPTURE_POLL_NODES == 0) {
                status = xr_compile_request_control_poll(c->control);
                if (status != XR_COMPILE_RESOURCE_OK)
                    break;
            }
            const CaptureUse *use = &c->uses[row->first_use + u];
            uint32_t led = step ? step : row->first_use + u + 1;
            if (use->binding) {
                if (use->target == binding) {
                    const CaptureUse *first = &c->uses[led - 1];
                    XrHirId reached = first->binding ? 0 : c->rows[first->target - 1].node;
                    *out = reached && node_of(c, reached)->kind == XR_HIR_NODE_PARAMETER ? reached : first->node;
                }
            } else if (use->target != start && !visits[use->target - 1].first_use && set_has(c, use->target, binding)) {
                visits[use->target - 1].first_use = led;
                visits[tail++].queued = use->target;
            }
        }
    }
    xr_compile_resources_free(visits);
    return status;
}
