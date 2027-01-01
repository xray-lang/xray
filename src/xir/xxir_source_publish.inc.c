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
    const char *failure = "source snapshot publication failed";
    XrXirStatus status = xr_xir_compile_source_snapshot_copy(&ctx->compile, &ctx->query, &ctx->observed, &output->snapshot);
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
    if (status != XR_XIR_OK) {
        xr_xir_compile_source_result_free(output); memset(&ctx->diagnostic, 0, sizeof(ctx->diagnostic));
        source_fail(ctx, NULL, status, failure);
    }
}
