/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_facts.inc.c - What a check tells editors and debuggers
 *
 * KEY CONCEPT:
 *   The checked code of a program says nothing about positions. A digest of
 *   the declarations, references, calls and statement positions beside it
 *   shows a compiler that moved one of them.
 */

typedef struct FactSink {
    bool print;
    XrSHA256Context hash;
} FactSink;

static void fact(FactSink *sink, const char *format, ...) {
    char row[512];
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(row, sizeof(row), format, arguments);
    va_end(arguments);
    if (length < 0)
        return;
    size_t kept = (size_t)length < sizeof(row) ? (size_t)length : sizeof(row) - 1;
    if (sink->print)
        fputs(row, stdout);
    else
        xr_sha256_update(&sink->hash, (const uint8_t *)row, kept);
}

static void fact_range(FactSink *sink, const XrXirSourceRange *range) {
    fact(sink, " %u:%d:%d-%d:%d", range->module, range->line, range->column, range->end_line, range->end_column);
}

static void fact_declarations(FactSink *sink, const XrXirSourceView *source, const XrXirSourceSyntaxView *syntax) {
    for (uint32_t d = 0; d < source->declaration_count; ++d) {
        const XrXirSourceDeclaration *row = &source->declarations[d];
        fact(sink, "declaration %u in %u to %u kind %d %s type %u/%u/%d mutable %d exported %d flags %u generic %u/%u/%u",
            row->id, row->parent, row->target, (int)row->kind, row->name ? row->name : "-", (unsigned)row->type.type,
            row->type.generic_owner, row->type.known, row->mutable, row->exported, row->flags, row->generic_parent,
            row->generic_parent_count, row->generic_parameter_count);
        fact_range(sink, &row->range);
        for (uint32_t p = 0; p < row->parameter_count; ++p)
            fact(sink, " (%u %s %u)", (unsigned)row->parameters[p].type,
                row->parameter_names && row->parameter_names[p] ? row->parameter_names[p] : "-",
                row->parameter_modes ? row->parameter_modes[p] : 0u);
        fact(sink, "\n");
    }
    for (uint32_t r = 0; r < source->reference_count; ++r) {
        const XrXirSourceReference *row = &source->references[r];
        fact(sink, "reference %u to %u access %d", row->declaration, row->target, (int)row->access);
        fact_range(sink, &row->range);
        fact(sink, "\n");
    }
    for (uint32_t d = 0; syntax && d < syntax->declaration_count; ++d) {
        const XrXirSourceDeclarationSyntax *row = &syntax->declarations[d];
        fact(sink, "syntax %u role %d flags %u", d + 1, (int)row->role, row->flags);
        fact_range(sink, &row->name);
        fact(sink, "\n");
    }
    for (uint32_t m = 0; syntax && m < syntax->marker_count; ++m) {
        fact(sink, "marker %u role %d", syntax->markers[m].declaration, (int)syntax->markers[m].role);
        fact_range(sink, &syntax->markers[m].range);
        fact(sink, "\n");
    }
}

static void fact_calls(FactSink *sink, const XrXirSourceCalls *calls) {
    for (uint32_t c = 0; calls && c < calls->count; ++c) {
        const XrXirSourceCall *row = &calls->items[c];
        fact(sink, "call %u from %u body %u selected %d", row->reference, row->caller, row->body, row->selection_known);
        fact_range(sink, &row->range);
        for (uint32_t a = 0; row->argument_formals && a < row->argument_count; ++a)
            fact(sink, " %u", row->argument_formals[a]);
        fact(sink, "\n");
    }
    for (uint32_t d = 0; calls && d < calls->declaration_count; ++d)
        if (calls->functions[d].known) {
            fact(sink, "extent %u", d + 1);
            fact_range(sink, &calls->functions[d].range);
            fact(sink, "\n");
        }
}

static void fact_debug(FactSink *sink, const XrXirSourceDebugView *debug) {
    for (uint32_t f = 0; debug && f < debug->function_count; ++f) {
        const XrXirSourceDebugFunction *function = &debug->functions[f];
        fact(sink, "function %u declared %u parameters %u\n", function->function, function->declaration,
            function->parameter_count);
        for (uint32_t i = 0; function->points && i < function->instruction_count; ++i) {
            const XrXirSourceDebugPoint *row = &function->points[i];
            fact(sink, "  point %u.%u statement %u flags %u environment %u call %d:%d", function->function, i,
                row->statement, row->flags, row->environment, row->call_line, row->call_column);
            fact_range(sink, &row->range);
            fact(sink, "\n");
        }
        for (uint32_t b = 0; b < function->binding_count; ++b)
            fact(sink, "  binding %u value %u parent %u flags %u\n", function->bindings[b].declaration,
                function->bindings[b].value, function->bindings[b].parent, function->bindings[b].flags);
        for (uint32_t h = 0; h < function->handler_count; ++h)
            fact(sink, "  handler %u error %u parent %u selectors %u\n", h, function->handlers[h].error,
                function->handlers[h].parent, function->handlers[h].selector_count);
    }
}

static void print_facts(const DumpProgram *program, const XrXirSourceSnapshot *snapshot) {
    const XrXirSourceView *source = xr_xir_compile_source_snapshot_view(snapshot);
    if (!source)
        return;
    FactSink sink = {.print = program->options->facts};
    uint8_t digest[32];
    char text[2 * sizeof(digest) + 1];
    xr_sha256_init(&sink.hash);
    fact_declarations(&sink, source, xr_xir_compile_source_snapshot_syntax(snapshot));
    fact_calls(&sink, xr_xir_compile_source_snapshot_calls(snapshot));
    fact_debug(&sink, xr_xir_compile_source_snapshot_debug(snapshot));
    if (sink.print)
        return;
    xr_sha256_final(&sink.hash, digest);
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(text + 2 * i, 3, "%02x", digest[i]);
    printf("facts %s %s\n", text, program->path);
}
