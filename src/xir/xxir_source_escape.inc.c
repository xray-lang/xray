/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Source submits complete declaration spellings and consumes HIR diagnostics. */
static bool source_escape_prepare(SourceContext *ctx) {
    XrXirEscapeDeclaration *declarations = source_alloc(ctx, ctx->function_count, sizeof(*declarations));
    if (ctx->function_count && !declarations) return false;
    const uint32_t current = ctx->function;
    for (uint32_t f = 0; f < ctx->function_count; ++f) {
        if (!source_request_poll(ctx, NULL)) return false;
        const SourceFunction *body = &ctx->bodies[f];
        const uint32_t physical = ctx->functions[f].parameter_count;
        const char **names = physical ? source_alloc(ctx, physical, sizeof(*names)) : NULL;
        uint8_t *captures = body->root_capture_lent && physical ? source_alloc(ctx, physical, sizeof(*captures)) : NULL;
        if (ctx->diagnostic.status != XR_XIR_OK) return false;
        for (uint32_t p = 0; p < physical; ++p) names[p] = source_physical_name(ctx, f, p);
        for (uint32_t c = 0; captures && c < body->root_capture_count && c < physical; ++c) {
            const XrXirType type = ctx->functions[f].parameters[c];
            const XrXirType held = xr_xir_type_is_cell(&ctx->types, type) ? xr_xir_cell_element(&ctx->types, type) : type;
            const SourceLent part = body->root_capture_lent[c];
            ctx->function = f;
            captures[c] = source_type_once(ctx, held) ? XR_XIR_ESCAPE_CAPTURE_ONCE :
                source_lent_type(&ctx->types, held, part) || (part == SOURCE_LENT_WHOLE &&
                xr_xir_type_inline_bytes(&ctx->types, held) > XR_XIR_COPY_BYTES) ? XR_XIR_ESCAPE_CAPTURE_LENT :
                XR_XIR_ESCAPE_CAPTURE_FREE;
        }
        declarations[f] = (XrXirEscapeDeclaration){names, captures};
    }
    ctx->function = current;
    XrXirDeclarations identities;
    XrXirModule module = source_module_view(ctx, &identities);
    XrXirStatus status = xr_xir_escape_builder_new(&ctx->compile, &module, declarations, ctx->request, &ctx->escape_builder);
    if (status == XR_XIR_OK) return true;
    source_fail(ctx, NULL, status, "callable lifetime construction failed");
    return false;
}

static void source_escape_failure(SourceContext *ctx, XrXirStatus status, XrXirEscapeDiagnostic diagnostic) {
    SourceNode *site = NULL;
    if (diagnostic.function < ctx->function_count) {
        SourceFunction *body = &ctx->bodies[diagnostic.function];
        site = body->node;
        ctx->module = body->module;
    }
    source_fail(ctx, site, status, diagnostic.message[0] ? diagnostic.message : "callable lifetime checking failed");
    if (diagnostic.function < ctx->function_count &&
        diagnostic.instruction < ctx->functions[diagnostic.function].instruction_count &&
        ctx->bodies[diagnostic.function].debug_points) {
        XrXirSourceRange range = ctx->bodies[diagnostic.function].debug_points[diagnostic.instruction].range;
        /* Generated factory instructions retain their declaration fallback
         * when they have no distinct source range. */
        if (range.line > 0) {
            ctx->diagnostic.module = range.module;
            ctx->diagnostic.line = range.line;
            ctx->diagnostic.column = range.column;
        }
    }
    if (diagnostic.code && ctx->graph && ctx->diagnostic.module < (uint32_t)ctx->graph->spec_count) {
        const XrModuleSpec *source = &ctx->graph->specs[ctx->diagnostic.module];
        uint32_t text = 0;
        XrCompileResourceStatus recorded = xr_frontend_report_new(ctx->compile.resources, &ctx->report);
        if (recorded == XR_COMPILE_RESOURCE_OK)
            recorded = xr_frontend_report_source(ctx->report, source->source_path,
                source->source_text, source->source_length, NULL, &text);
        if (recorded == XR_COMPILE_RESOURCE_OK) {
            XrFrontendLocation location = xr_frontend_report_location(ctx->report, text,
                ctx->diagnostic.line, ctx->diagnostic.column, NULL);
            recorded = xr_frontend_report_add(ctx->report, diagnostic.code, diagnostic.message, location, NULL, 0);
        }
        if (recorded != XR_COMPILE_RESOURCE_OK) ctx->diagnostic.status = xir_compile_resource_status(recorded);
        else xr_frontend_report_seal(ctx->report, false);
    }
}

static XrXirStatus source_escape_observe(void *context, const XrXirModule *module,
    uint32_t function, uint32_t instruction, const XrXirInstruction *op) {
    (void)module;
    SourceContext *ctx = context;
    return xr_xir_escape_builder_observe(ctx->escape_builder, function, instruction, op);
}

static XrXirStatus source_escape_points(void *context, const XirExecutionOwner *execution,
    XirStorageFlow *storage, bool final, bool *ready) {
    SourceContext *ctx = context;
    return xr_xir_escape_builder_prepare_points(ctx->escape_builder, storage, execution, final, ready);
}

static XrXirStatus source_escape_finish(void *context, const XirExecutionOwner *execution,
    XirStorageFlow *storage, const XirRestrictionReceiver *receiver) {
    SourceContext *ctx = context;
    XrXirEscapeFacts *facts = NULL;
    XrXirEscapeDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_escape_builder_finish(ctx->escape_builder, storage, execution, &diagnostic, &facts);
    if (status == XR_XIR_OK) {
        XirRestrictionView view;
        status = xr_xir_escape_facts_view(facts, &view);
        if (status == XR_XIR_OK) status = receiver && receiver->accept ?
            receiver->accept(receiver->context, &view) : XR_XIR_BAD_STRUCTURE;
    }
    xr_xir_escape_facts_free(facts);
    xr_xir_escape_builder_free(ctx->escape_builder);
    ctx->escape_builder = NULL;
    if (status != XR_XIR_OK) source_escape_failure(ctx, status, diagnostic);
    return status;
}
