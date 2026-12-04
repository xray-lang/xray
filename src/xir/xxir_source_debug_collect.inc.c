/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_debug_collect.inc.c - Publish the checked recipe correspondence
 */
#include "xxir_source_generated_debug.inc.c"
#include "xxir_source_checked_ranges.inc.c"
static XrXirStatus source_debug_publish(SourceContext *ctx,XrXirSourceResult *output) {
    const XrXirModule *module=xr_xir_compile_artifact_module(output->checked);
    if (!module || module->function_count!=(uint64_t)ctx->function_count+ctx->generated_debug_count)
        return XR_XIR_BAD_STRUCTURE;
    XrXirSourceDebugFunction *functions=source_alloc(ctx,module->function_count,sizeof(*functions));
    if (module->function_count && !functions) return ctx->diagnostic.status;
    for (uint32_t f=0;f<ctx->function_count;++f) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return ctx->diagnostic.status;
        if (module->functions[f].parameter_count!=ctx->functions[f].parameter_count ||
            module->functions[f].instruction_count!=ctx->functions[f].instruction_count)
            return XR_XIR_BAD_STRUCTURE;
        functions[f]=(XrXirSourceDebugFunction){f,ctx->bodies[f].declaration,
            module->functions[f].parameter_count,module->functions[f].instruction_count,ctx->bodies[f].debug_points,
            ctx->bodies[f].debug_bindings,ctx->bodies[f].debug_binding_count,
            ctx->bodies[f].debug_throws,ctx->bodies[f].throw_count,
            ctx->bodies[f].debug_handlers,ctx->bodies[f].handler_count,
            ctx->bodies[f].debug_routes,ctx->bodies[f].route_count};
    }
    uint32_t expected=module->function_count;
    for (const SourceGeneratedDebug *row=ctx->generated_debug;row;row=row->next) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return ctx->diagnostic.status;
        if (expected<=ctx->function_count || row->function.function!=--expected ||
            row->function.parameter_count!=module->functions[expected].parameter_count ||
            row->function.instruction_count!=module->functions[expected].instruction_count)
            return XR_XIR_BAD_STRUCTURE;
        functions[expected]=row->function;
    }
    if (expected!=ctx->function_count) return XR_XIR_BAD_STRUCTURE;
    XrXirSourceDebugGlobal *globals=ctx->slot_count ? source_alloc(ctx,ctx->slot_count,sizeof(*globals)) : NULL;
    if (ctx->slot_count && !globals) return ctx->diagnostic.status;
    for (uint32_t m=0;m<(uint32_t)ctx->graph->spec_count;++m) {
        for (const SourceName *name=ctx->names[m];name;name=name->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return ctx->diagnostic.status;
            if ((name->kind!=SOURCE_SLOT && name->kind!=SOURCE_UNIT_SLOT) || !name->declaration) continue;
            if (name->index>=ctx->slot_count || globals[name->index].declaration) return XR_XIR_BAD_STRUCTURE;
            globals[name->index]=(XrXirSourceDebugGlobal){name->declaration,name->index};
        }
    }
    uint32_t count=0;
    for (uint32_t s=0;s<ctx->slot_count;++s) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return ctx->diagnostic.status;
        if (globals[s].declaration) globals[count++]=globals[s];
    }
    XrXirSourceDebugView debug={functions,module->function_count,count ? globals : NULL,count};
    XrXirStatus status = xr_xir_compile_source_snapshot_debug_copy(output->snapshot,&debug,module);
    return status == XR_XIR_OK ? source_checked_ranges_collect(ctx, output->checked, functions) : status;
}
