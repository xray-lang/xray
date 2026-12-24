/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_generic_growth.inc.c - Why a program needs types without end
 *
 * f<T> that calls f<Array<T>> asks for a larger type on every turn, and so
 * does a class N<T> with a field of type N<Array<T>>. No list of types is long
 * enough for either, so the check runs out of room somewhere else entirely.
 *
 * Each type parameter is a row here. An edge leads to a parameter of the called
 * function, or of the type of a field, whose type argument mentions the row. It
 * wraps when that argument is more than the bare parameter. The types have no
 * end exactly when a cycle passes through an edge that wraps.
 */
typedef struct SourceGrowthEdge {
    uint32_t from, to, next, owner, instruction;
    bool wraps;
} SourceGrowthEdge;
/* The owners are the functions, followed by the declared types. */
typedef struct SourceGrowth {
    SourceContext *ctx;
    uint32_t *rows;    /* the first row of each owner, and the end of the last one */
    uint32_t *leaving; /* one plus the latest edge that leaves each row */
    SourceGrowthEdge *edges;
    uint32_t owners, count, capacity;
} SourceGrowth;

static bool source_growth_edge(SourceGrowth *growth, SourceGrowthEdge edge) {
    if (growth->count == growth->capacity) {
        const uint32_t capacity = growth->capacity ? growth->capacity * 2 : 64;
        SourceGrowthEdge *edges = source_alloc(growth->ctx, capacity, sizeof(*edges));
        if (!edges) return false;
        if (growth->count) memcpy(edges, growth->edges, growth->count * sizeof(*edges));
        growth->edges = edges;
        growth->capacity = capacity;
    }
    edge.next = growth->leaving[edge.from];
    growth->edges[growth->count++] = edge;
    growth->leaving[edge.from] = growth->count;
    return true;
}
/* Adds an edge for every type parameter of the owner that TYPE mentions. */
static bool source_growth_mentions(SourceGrowth *growth, SourceGrowthEdge edge, XrXirType type, uint32_t depth) {
    if (xr_xir_type_is_parameter(type)) {
        edge.from = growth->rows[edge.owner] + (uint32_t)type - XR_XIR_TYPE_PARAMETER_BASE;
        return edge.from >= growth->rows[edge.owner + 1] || source_growth_edge(growth, edge);
    }
    const XrXirTypeNode *node = xr_xir_type_node(&growth->ctx->types, type);
    if (!node || !node->parameter_span || depth == 128) return true;
    edge.wraps = true;
    if (!source_growth_mentions(growth, edge, node->element, depth + 1) ||
        !source_growth_mentions(growth, edge, node->result, depth + 1)) return false;
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p)
        if (!source_growth_mentions(growth, edge, node->parameters[p].type, depth + 1)) return false;
    for (uint32_t a = 0; a < node->nominal.argument_count; ++a)
        if (!source_growth_mentions(growth, edge, node->nominal.arguments[a], depth + 1)) return false;
    return true;
}
static bool source_growth_arguments(SourceGrowth *growth, SourceGrowthEdge edge, uint32_t target,
    const XrXirType *arguments, uint32_t count) {
    for (uint32_t a = 0; a < count && growth->rows[target] + a < growth->rows[target + 1]; ++a) {
        edge.to = growth->rows[target] + a;
        if (!source_growth_mentions(growth, edge, arguments[a], 0)) return false;
    }
    return true;
}
/* The declared types that the type of a field is made of. */
static bool source_growth_field(SourceGrowth *growth, SourceGrowthEdge edge, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = xr_xir_type_node(&growth->ctx->types, type);
    if (!node || !node->parameter_span || depth == 128) return true;
    if (node->kind == XR_XIR_TYPE_NOMINAL && !source_growth_arguments(growth, edge,
            growth->ctx->function_count + node->nominal.declaration, node->nominal.arguments, node->nominal.argument_count)) return false;
    if (!source_growth_field(growth, edge, node->element, depth + 1) ||
        !source_growth_field(growth, edge, node->result, depth + 1)) return false;
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p)
        if (!source_growth_field(growth, edge, node->parameters[p].type, depth + 1)) return false;
    for (uint32_t a = 0; a < node->nominal.argument_count; ++a)
        if (!source_growth_field(growth, edge, node->nominal.arguments[a], depth + 1)) return false;
    return true;
}
static bool source_growth_collect(SourceGrowth *growth) {
    SourceContext *ctx = growth->ctx;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (growth->rows[f] == growth->rows[f + 1]) continue;
        const XrXirFunction *body = &ctx->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (!op->type_arguments[1] || !xr_xir_op_references_function(op->op) ||
                (uint64_t)op->immediate >= ctx->function_count) continue;
            if (!source_growth_arguments(growth, (SourceGrowthEdge){.owner = f, .instruction = i}, (uint32_t)op->immediate,
                    ctx->generics[f].arguments + op->type_arguments[0], op->type_arguments[1])) return false;
        }
    }
    for (uint32_t n = 0; n < ctx->nominals.count; ++n) {
        const XrXirNominalDeclaration *type = &ctx->nominals.declarations[n];
        const SourceGrowthEdge edge = {.owner = ctx->function_count + n};
        for (uint32_t f = 0; type->parameter_count && type->fields && f < type->field_count; ++f)
            if (!source_growth_field(growth, edge, type->fields[f].type, 0)) return false;
    }
    return true;
}
static uint32_t source_growth_owner(const SourceGrowth *growth, uint32_t row) {
    uint32_t low = 0, high = growth->owners;
    while (high - low > 1) {
        const uint32_t middle = low + (high - low) / 2;
        if (growth->rows[middle] <= row) low = middle;
        else high = middle;
    }
    return low;
}
static void source_growth_report(SourceGrowth *growth, const SourceGrowthEdge *wrap, const uint32_t *path, uint32_t steps) {
    SourceContext *ctx = growth->ctx;
    const bool call = wrap->owner < ctx->function_count;
    char message[320];
    size_t used = (size_t)snprintf(message, sizeof(message), call ?
        "E0389: this call never ends, because every turn needs a larger type: " :
        "E0389: this type never ends, because every level needs a larger type: ");
    for (uint32_t s = 0; s <= steps; ++s) {
        const uint32_t owner = s ? source_growth_owner(growth, path[s - 1]) : wrap->owner;
        SourceFunctionLabel label;
        if (owner < ctx->function_count) label = source_function_label(ctx, owner);
        else {
            const XrXirLiteral name = ctx->nominals.declarations[owner - ctx->function_count].name;
            snprintf(label.text, sizeof(label.text), "`%.*s`", (int)name.length, name.bytes);
        }
        const size_t length = strlen(label.text) + 4;
        if (length + 8 > sizeof(message) - used) {
            memcpy(message + used, " -> ...", sizeof(" -> ..."));
            break;
        }
        used += (size_t)snprintf(message + used, sizeof(message) - used, "%s%s", s ? " -> " : "", label.text);
    }
    SourceName *declared = call ? NULL : ctx->nominal_sources[wrap->owner - ctx->function_count];
    const SourceFunction *body = call ? &ctx->bodies[wrap->owner] : NULL;
    ctx->module = call ? body->module : declared->module;
    source_fail(ctx, call ? body->node : declared->node, XR_XIR_BAD_TYPE, message);
    if (!call || !body->debug_points || body->debug_points[wrap->instruction].range.line <= 0) return;
    const XrXirSourceRange range = body->debug_points[wrap->instruction].range;
    ctx->diagnostic.module = range.module;
    ctx->diagnostic.line = range.line;
    ctx->diagnostic.column = range.column;
}
/* Called when a table is full. Reports the cycle that filled it, if there is one. */
static bool source_growth_explain(SourceContext *ctx) {
    if (ctx->diagnostic.status != XR_XIR_OK) return true;
    SourceGrowth growth = {.ctx = ctx, .owners = ctx->function_count + ctx->nominals.count};
    growth.rows = source_alloc(ctx, (size_t)growth.owners + 1, sizeof(*growth.rows));
    if (!growth.rows) return false;
    for (uint32_t o = 0; o < growth.owners; ++o)
        growth.rows[o + 1] = growth.rows[o] + (o < ctx->function_count ? ctx->generics[o].parameter_count :
            ctx->nominals.declarations[o - ctx->function_count].parameter_count);
    const uint32_t rows = growth.rows[growth.owners];
    if (!rows) return false;
    growth.leaving = source_alloc(ctx, rows, sizeof(*growth.leaving));
    /* For each row, one plus the edge that reached it first in the current walk. */
    uint32_t *reached = source_alloc(ctx, rows, sizeof(*reached));
    uint32_t *queue = source_alloc(ctx, rows, sizeof(*queue));
    if (!growth.leaving || !reached || !queue || !source_growth_collect(&growth)) return false;
    for (uint32_t e = 0; e < growth.count; ++e) {
        const SourceGrowthEdge wrap = growth.edges[e];
        if (!wrap.wraps) continue;
        if (!source_request_poll(ctx, NULL)) return true;
        memset(reached, 0, rows * sizeof(*reached));
        uint32_t head = 0, tail = 0;
        queue[tail++] = wrap.to;
        reached[wrap.to] = e + 1;
        while (head < tail && !reached[wrap.from])
            for (uint32_t next = growth.leaving[queue[head++]]; next; next = growth.edges[next - 1].next) {
                const uint32_t to = growth.edges[next - 1].to;
                if (reached[to]) continue;
                reached[to] = next;
                queue[tail++] = to;
            }
        if (!reached[wrap.from]) continue;
        /* The way back from the row, turned around: the queue is free again. */
        uint32_t steps = 0;
        for (uint32_t row = wrap.from; ; row = growth.edges[reached[row] - 1].from) {
            queue[steps++] = row;
            if (row == wrap.to) break;
        }
        for (uint32_t s = 0; s < steps / 2; ++s) {
            const uint32_t row = queue[s];
            queue[s] = queue[steps - 1 - s];
            queue[steps - 1 - s] = row;
        }
        source_growth_report(&growth, &wrap, queue, steps);
        return true;
    }
    return false;
}
