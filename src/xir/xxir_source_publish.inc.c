/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_publish.inc.c - Publish independently owned query observations
 */
static void source_query_publish(SourceContext *ctx, XrXirSourceResult *output) {
    if (!output || !ctx->query_ready || ctx->diagnostic.status != XR_XIR_OK) {
        if (output) xr_xir_compile_source_result_free(output);
        return;
    }
    source_release_retired_arrays(ctx);
    ctx->query.complete = ctx->diagnostic.status == XR_XIR_OK;
    ctx->query.implementations = ctx->implementations_ready && ctx->implementations.count ? &ctx->implementations : NULL;
    ctx->query.diagnostic = (XrXirSourceDiagnosticFact){ctx->diagnostic.status,ctx->diagnostic.module};
    ctx->query.types = ctx->types.count || ctx->types.nominals || ctx->types.interfaces ? &ctx->types : NULL;
    if(!source_native_query_types(ctx) || !source_hash_query_types(ctx)){xr_xir_compile_source_result_free(output);return;}
    if(!source_display_names_publish(ctx)){
        xr_xir_compile_source_result_free(output);return;
    }
    const char *failure = "source query snapshot publication failed";
    XrXirStatus status = xr_xir_compile_source_snapshot_copy_v2(&ctx->compile, &ctx->query, xr_xir_compile_artifact_construction(output->checked), &output->snapshot);
    if (status == XR_XIR_OK) {
        failure = "source syntax snapshot publication failed";
        status = xr_xir_compile_source_snapshot_syntax_copy(output->snapshot, &ctx->syntax);
    }
    if (status == XR_XIR_OK) {
        failure = "source call snapshot publication failed";
        status = source_calls_publish(ctx, output->snapshot);
    }
    if (status == XR_XIR_OK) {
        failure = "source debug snapshot publication failed";
        status = source_debug_publish(ctx, output);
    }
    if (status == XR_XIR_OK && ctx->assertion) {
        failure = "source builtin binding publication failed";
        status = xr_xir_compile_source_builtin_bind(output->snapshot,
            (XrXirSourceBuiltinBinding){XR_CORE_BUILTIN_ASSERT, ctx->assertion->index,
                ctx->assertion->declaration}, xr_xir_compile_artifact_module(output->checked));
    }
    if (status == XR_XIR_OK && ctx->expect) {
        failure = "source condition expectation binding publication failed";
        status = xr_xir_compile_source_builtin_bind(output->snapshot,
            (XrXirSourceBuiltinBinding){XR_CORE_BUILTIN_EXPECT, ctx->expect->index,
                ctx->expect->declaration}, xr_xir_compile_artifact_module(output->checked));
    }
    if (status == XR_XIR_OK && ctx->expect_equal) {
        failure = "source equality assertion binding publication failed";
        status = xr_xir_compile_source_builtin_bind(output->snapshot,
            (XrXirSourceBuiltinBinding){XR_CORE_BUILTIN_EXPECT_EQUAL, ctx->expect_equal->index,
                ctx->expect_equal->declaration}, xr_xir_compile_artifact_module(output->checked));
    }
    if (status == XR_XIR_OK && ctx->expect_throws) {
        failure = "source typed-error assertion binding publication failed";
        status = xr_xir_compile_source_builtin_bind(output->snapshot,
            (XrXirSourceBuiltinBinding){XR_CORE_BUILTIN_EXPECT_THROWS, ctx->expect_throws->index,
                ctx->expect_throws->declaration}, xr_xir_compile_artifact_module(output->checked));
    }
    if (status == XR_XIR_OK) {
        failure = "source dependency snapshot publication failed";
        status = source_dependencies_publish(ctx, output->snapshot);
    }
    if (status == XR_XIR_OK) {
        failure = "source type snapshot publication failed";
        status = source_type_facts_publish(ctx, output->snapshot);
    }
    if (status != XR_XIR_OK) {
        xr_xir_compile_source_result_free(output); memset(&ctx->diagnostic, 0, sizeof(ctx->diagnostic));
        source_fail(ctx, NULL, status, failure);
    }
}
