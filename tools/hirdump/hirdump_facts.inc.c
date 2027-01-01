/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_facts.inc.c - What a check tells later stages and debuggers
 *
 * KEY CONCEPT:
 *   The checked code of a program says nothing about positions. A digest of
 *   the declarations, names, calls and statement positions beside it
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

static void fact_declarations(FactSink *sink, const XrXirSourceView *source) {
    for (uint32_t d = 0; d < source->declaration_count; ++d) {
        const XrXirSourceDeclaration *row = &source->declarations[d];
        fact(sink, "declaration %u in %u kind %d %s type %u/%d mutable %d exported %d native %u", d + 1, row->parent,
            (int)row->kind, row->name ? row->name : "-", (unsigned)row->type, row->typed, row->mutable, row->exported,
            row->native_identity);
        fact_range(sink, &row->range);
        fact(sink, "\n");
    }
}

static void fact_observed(FactSink *sink, const XrXirSourceObserved *observed) {
    for (uint32_t n = 0; observed && n < observed->name_count; ++n) {
        fact(sink, "name of %u", observed->names[n].target);
        fact_range(sink, &observed->names[n].at);
        fact(sink, "\n");
    }
    for (uint32_t c = 0; observed && c < observed->call_count; ++c) {
        const XrXirObservedCall *row = &observed->calls[c];
        fact(sink, "call of %u receiver %u", row->target, row->receiver_count);
        fact_range(sink, &row->at);
        for (uint32_t a = 0; a < row->argument_count; ++a)
            fact(sink, " %u", row->formals[a]);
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
    fact_declarations(&sink, source);
    fact_observed(&sink, xr_xir_compile_source_snapshot_observed(snapshot));
    fact_debug(&sink, xr_xir_compile_source_snapshot_debug(snapshot));
    if (sink.print)
        return;
    xr_sha256_final(&sink.hash, digest);
    for (size_t i = 0; i < sizeof(digest); ++i)
        snprintf(text + 2 * i, 3, "%02x", digest[i]);
    printf("facts %s %s\n", text, program->path);
}
