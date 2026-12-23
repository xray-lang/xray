/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_path_prelude.inc.c - Find the real Path owner without importing values
 *
 * KEY CONCEPT:
 *   Type spelling observes one ordinary declaration in the complete checking graph.
 */
#include "xxir_path_prelude.h"
static bool source_path_owner(SourceContext *ctx,uint32_t module,const char *logical) {
    const XrModuleSpec *spec=ctx->graph->specs+module;
    if(spec->authority.kind!=XR_MODULE_IDENTITY_STDLIB||!spec->authority.namespace_id||
        !source_text_same(ctx,NULL,spec->authority.namespace_id,xir_path_prelude_module())||
        !source_text_same(ctx,NULL,spec->logical_path,logical))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Path declaration has a foreign module owner");
    if(source_owned_checked(spec))return true;
    if(!spec->source_text)
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path declaration has no complete source owner");
    XrFingerprint fingerprint;xr_module_source_fingerprint(spec->source_text,&fingerprint);
    return source_span_same(ctx,NULL,&fingerprint,&spec->source_content_fingerprint,sizeof(fingerprint))||
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path declaration source changed during discovery");
}
static bool source_path_load(SourceContext *ctx,int *found) {
    char logical[64],canonical[160];if(!xir_path_prelude_coordinates(logical,canonical))
        return source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path builtin declaration route is missing");
    int index=-1;XrModuleStatus status=xr_compile_module_graph_find(ctx->graph,canonical,&index);
    if(status!=XR_MODULE_OK)return source_module_fail(ctx,NULL,status,"Path declaration graph lookup failed");
    if(index<0) {
        XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_STDLIB,xir_path_prelude_module(),NULL};
        status=xr_compile_module_graph_include_catalog_logical(ctx->graph,&authority,logical,&index);
        if(status!=XR_MODULE_OK)return source_module_fail(ctx,NULL,status,"Path Catalog selection failed");
    }
    if(index<0) {
        XrModuleId id={0};char *error=NULL;const XrModuleSpec *entry=ctx->graph->specs+ctx->graph->entry_index;
        status=xr_compile_module_resolver_resolve(ctx->graph->resolver,xir_path_prelude_module(),
            entry->source_path,&entry->authority,&id,&error);
        if(status==XR_MODULE_OK)status=id.source_path?
            xr_compile_module_graph_include(ctx->graph,id.source_path,&id.authority,&error):XR_MODULE_NOT_FOUND;
        if(status!=XR_MODULE_OK)source_module_fail(ctx,NULL,status,error?error:"Path declaration source discovery failed");
        xr_compile_resources_free(error);xr_compile_module_id_cleanup(&id);if(status!=XR_MODULE_OK)return false;
        status=xr_compile_module_graph_find(ctx->graph,canonical,&index);
    }
    *found=index;
    return status==XR_MODULE_OK&&index>=0?source_path_owner(ctx,(uint32_t)index,logical):
        source_fail(ctx,NULL,XR_XIR_BAD_STRUCTURE,"Path declaration module is missing");
}
static bool source_path_prelude_type(SourceContext *ctx,XrXirType *type) {
    char logical[64],canonical[160];if(!xir_path_prelude_coordinates(logical,canonical))return false;
    int module=-1;XrModuleStatus status=xr_compile_module_graph_find(ctx->graph,canonical,&module);
    if(status!=XR_MODULE_OK||module<0||!source_path_owner(ctx,(uint32_t)module,logical))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Path type has no complete declaring module");
    SourceName *symbol=find_name(ctx,ctx->names[module],"Path");
    XrXirNominalTable table={ctx->nominals.declarations,ctx->nominals.count,NULL};
    XrXirDeclarations declarations={.modules=ctx->modules,.module_count=ctx->module_count};
    if(!symbol||symbol->kind!=SOURCE_NOMINAL||!xir_path_prelude_type(&declarations,&table,symbol->index))
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Path type has no unique exported ordinary class");
    *type=symbol->type;return true;
}
