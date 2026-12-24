/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_captures.c - What the functions of a script use of its bindings
 *
 * KEY CONCEPT:
 *   Each function has a row, and so has each type. A use in a row names a
 *   binding or another row. A row holds the bindings of every row that it
 *   names, so rows that name each other end up with the same ones.
 */
#include "xhir_captures.h"
#include "../base/xchecks.h"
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

static bool is_row(const XrHirNode *node) {
    return (node->kind == XR_HIR_NODE_FUNCTION || node->kind == XR_HIR_NODE_TYPE) && !(node->flags & XR_HIR_FLAG_GONE);
}

static void find_rows(XrHirCaptures *c) {
    uint32_t count = 0;
    for (XrHirId node = c->first; node < c->end; ++node)
        count += is_row(node_of(c, node));
    c->rows = captures_table(c, count, sizeof(*c->rows));
    uint32_t around = 0;
    for (XrHirId node = c->first; node < c->end && captures_poll(c, node); ++node) {
        while (around && c->rows[around - 1].end <= node)
            around = c->rows[around - 1].parent;
        if (!is_row(node_of(c, node)))
            continue;
        c->rows[c->row_count++] = (CaptureRow){.node = node, .end = c->ends[node - c->first], .parent = around};
        around = c->row_count;
    }
}

/* One-based row of a FUNCTION or TYPE node, or zero. */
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
                c->bindings[c->binding_count++] = (CaptureBinding){d + 1, statement_of(c, row->node), false};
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
static bool use_at(const XrHirCaptures *c, XrHirId node, CaptureUse *use) {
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

/* What the compiler runs reaches the constants of the script by their names. */
static void find_computed(XrHirCaptures *c) {
    XrHirId end = 0;
    for (XrHirId node = c->first; node < c->end && captures_poll(c, node); ++node) {
        CaptureUse use;
        if (node_of(c, node)->kind == XR_HIR_NODE_COMPTIME && c->ends[node - c->first] > end)
            end = c->ends[node - c->first];
        if (node < end && use_at(c, node, &use) && use.binding)
            c->bindings[use.target - 1].computed = true;
    }
}

static void find_uses(XrHirCaptures *c) {
    for (int pass = 0; pass < 2 && captures_healthy(c); ++pass) {
        uint32_t around = 0, next = 0, count = 0;
        for (XrHirId node = c->first; node < c->end && captures_poll(c, node); ++node) {
            while (around && c->rows[around - 1].end <= node)
                around = c->rows[around - 1].parent;
            CaptureUse use = {0};
            if (next < c->row_count && c->rows[next].node == node) {
                /* What stands in a row is used by the row around it. */
                use = (CaptureUse){.node = node, .target = ++next};
                use.row = around;
                around = next;
                if (!use.row)
                    continue;
            } else if (around && use_at(c, node, &use)) {
                use.row = around;
            } else {
                continue;
            }
            if (pass)
                c->uses[count] = use;
            ++count;
        }
        if (!pass)
            c->uses = captures_table(c, count, sizeof(*c->uses));
        c->use_count = count;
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
        if (!c->uses[u].binding)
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
    return set_of(c, row)[(binding - 1) / CAPTURE_WORD_BITS] >> ((binding - 1) % CAPTURE_WORD_BITS) & 1u;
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

static void add_fault(XrHirCaptures *c, XrHirCaptureRule rule, XrHirId node, uint32_t binding) {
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
    c->faults[c->found.count++] = (XrHirCaptureFault){rule, node, c->bindings[binding - 1].definition};
}

/* The first binding of a set from an ordinal on, or zero. */
static uint32_t next_in_set(const XrHirCaptures *c, uint32_t row, uint32_t binding) {
    for (; binding <= c->binding_count; ++binding) {
        if (!set_of(c, row)[(binding - 1) / CAPTURE_WORD_BITS]) {
            binding = ((binding - 1) / CAPTURE_WORD_BITS + 1) * CAPTURE_WORD_BITS;
            continue;
        }
        if (set_has(c, row, binding))
            return binding;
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
        if (!use_at(c, node, &use))
            continue;
        uint32_t binding = use.binding ? use.target : next_in_set(c, use.target, 1);
        while (binding && (c->bindings[binding - 1].statement < ordinal ||
                names_itself(c, statement, binding, node < closure_end)))
            binding = use.binding ? 0 : next_in_set(c, use.target, binding + 1);
        if (binding)
            add_fault(c, XR_HIR_CAPTURE_EARLY, node, binding);
    }
}

XR_FUNC XrCompileResourceStatus xr_hir_captures_order(XrHirCaptures *c, XrHirCaptureFaults *output) {
    const XrHirNode *root = c->binding_count ? node_of(c, c->first) : NULL;
    c->found.count = 0;
    for (uint32_t s = 0; root && s < root->count && captures_healthy(c); ++s) {
        XrHirId statement = c->view->links[root->first + s];
        if (statement && !(node_of(c, statement)->flags & XR_HIR_FLAG_GONE))
            check_statement(c, statement, s + 1);
    }
    *output = c->found;
    return c->status;
}

/* The first binding that a use reaches and that its row has not been told of. */
static uint32_t untold(const XrHirCaptures *c, uint32_t row, const CaptureUse *use, const uint32_t *told) {
    if (use->binding)
        return set_has(c, row, use->target) && told[use->target - 1] != row ? use->target : 0;
    uint32_t binding = next_in_set(c, use->target, 1);
    while (binding && told[binding - 1] == row)
        binding = next_in_set(c, use->target, binding + 1);
    return binding;
}

XR_FUNC XrCompileResourceStatus xr_hir_captures_boundaries(XrHirCaptures *c, XrHirCaptureFaults *output) {
    uint32_t *told = captures_table(c, c->binding_count, sizeof(*told));
    c->found.count = 0;
    for (uint32_t r = 0; c->binding_count && r < c->row_count && captures_healthy(c); ++r) {
        const XrHirNode *node = node_of(c, c->rows[r].node);
        const bool type = node->kind == XR_HIR_NODE_TYPE;
        if (!type && !(node->data && !c->rows[r].parent && (def_of(c, node->data)->flags & XR_HIR_DEF_EXPORTED)))
            continue;
        for (XrHirId at = c->rows[r].node; at < c->rows[r].end; ++at) {
            CaptureUse use;
            /* What lost a statement to a mistake has been told already. */
            if (node_of(c, at)->kind == XR_HIR_NODE_FUNCTION && node_of(c, at)->flags & XR_HIR_FLAG_PARTIAL) {
                at = c->ends[at - c->first] - 1;
                continue;
            }
            uint32_t binding = use_at(c, at, &use) ? untold(c, r + 1, &use, told) : 0;
            if (!binding)
                continue;
            told[binding - 1] = r + 1;
            add_fault(c, type ? XR_HIR_CAPTURE_TYPE : XR_HIR_CAPTURE_EXPORTED, at, binding);
        }
    }
    xr_compile_resources_free(told);
    *output = c->found;
    return c->status;
}

XR_FUNC bool xr_hir_captures_held(const XrHirCaptures *c, XrHirDefId definition) {
    const uint32_t binding = c->binding_count ? ordinal_of(c, definition) : 0;
    bool held = binding && c->bindings[binding - 1].computed;
    for (uint32_t row = 1; binding && !held && row <= c->row_count; ++row)
        held = set_has(c, row, binding);
    return held;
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
    for (uint32_t row = 1; binding && row <= c->row_count; ++row)
        set_of(c, row)[(binding - 1) / CAPTURE_WORD_BITS] &= ~(UINT32_C(1) << ((binding - 1) % CAPTURE_WORD_BITS));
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

XR_FUNC XrHirDefId xr_hir_captures_next(const XrHirCaptures *c, XrHirId function, XrHirDefId after) {
    uint32_t row = c->binding_count ? row_of(c, function) : 0;
    if (!row)
        return 0;
    uint32_t binding = after ? ordinal_of(c, after) : 0;
    binding = next_in_set(c, row, binding + 1);
    return binding ? c->bindings[binding - 1].definition : 0;
}

/* The distance of a row to a binding is not kept, because only a diagnostic
 * asks for it. Rows are met in the order of their distance. */
XR_FUNC XrHirId xr_hir_captures_step(const XrHirCaptures *c, XrHirId function, XrHirDefId definition) {
    uint32_t start = row_of(c, function), binding = c->binding_count ? ordinal_of(c, definition) : 0;
    if (!start || !binding || !set_has(c, start, binding))
        return 0;
    uint32_t *queue = NULL, *steps = NULL, head = 0, tail = 0;
    XrHirId found = 0;
    if (xr_compile_resources_calloc(c->resources, c->row_count, sizeof(*queue), (void **)&queue) == XR_COMPILE_RESOURCE_OK &&
        xr_compile_resources_calloc(c->resources, c->row_count, sizeof(*steps), (void **)&steps) == XR_COMPILE_RESOURCE_OK)
        queue[tail++] = start;
    /* `steps` holds for a row the use in the first row that led to it. */
    while (!found && head < tail) {
        const CaptureRow *row = &c->rows[queue[head] - 1];
        uint32_t step = steps[queue[head++] - 1];
        for (uint32_t u = 0; !found && u < row->use_count; ++u) {
            const CaptureUse *use = &c->uses[row->first_use + u];
            uint32_t led = step ? step : row->first_use + u + 1;
            if (use->binding) {
                if (use->target == binding)
                    found = c->uses[led - 1].node;
            } else if (use->target != start && !steps[use->target - 1] && set_has(c, use->target, binding)) {
                steps[use->target - 1] = led;
                queue[tail++] = use->target;
            }
        }
    }
    xr_compile_resources_free(queue);
    xr_compile_resources_free(steps);
    return found;
}
