/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_mem.inc.c - The class of the memory module that owns a byte storage
 *
 * KEY CONCEPT:
 *   Its methods return views of the storage it owns. Checking validates every
 *   such body again from the module that holds it.
 */
static bool source_mem_module(SourceContext *ctx,uint32_t module) {
    if (module>=(uint32_t)ctx->graph->spec_count) return false;
    const XrModuleSpec *spec=&ctx->graph->specs[module];
    return spec->authority.kind==XR_MODULE_IDENTITY_STDLIB && spec->authority.namespace_id &&
        source_text_same(ctx,NULL,spec->authority.namespace_id,"mem") && spec->logical_path &&
        source_text_same(ctx,NULL,spec->logical_path,"mem/mem.xr");
}
static bool source_mem_buffer(SourceContext *ctx,uint32_t ordinal) {
    if (ordinal>=ctx->nominals.count || !ctx->nominal_sources[ordinal]) return false;
    SourceName *owner=ctx->nominal_sources[ordinal];
    const XrXirNominalDeclaration *decl=&ctx->nominals.declarations[ordinal];
    return source_mem_module(ctx,owner->module) && decl->kind==XR_XIR_NOMINAL_CLASS &&
        decl->flags==XR_XIR_NOMINAL_FINAL && decl->exported && !decl->native.native_id &&
        !decl->parameter_count && decl->field_count==1 && decl->fields &&
        decl->fields[0].type==XR_XIR_BUFFER_STORAGE && (decl->fields[0].flags&XR_XIR_FIELD_PRIVATE) &&
        source_text_same(ctx,NULL,owner->name,"Buffer");
}
static bool source_mem_method_contract(SourceContext *ctx,SourceName *owner,const SourceMethodDeclForm *method) {
    if (!source_mem_buffer(ctx,owner->index) || method->is_static || method->param_count ||
        method->receiver_mode!=XR_PARAM_READ) return false;
    if (method->is_operator)
        return !method->borrow_origin_syntax && !method->borrow_origin_count &&
            method->op_type==OPTYPE_LEN && source_text_same(ctx,NULL,method->name,"__operator_len");
    return method->borrow_origin_syntax==XR_BORROW_ORIGIN_EXPLICIT_SET && method->borrow_origin_count==1 &&
        method->borrow_origins && method->borrow_origins[0].kind==AST_BORROW_ORIGIN_RECEIVER &&
        source_text_same(ctx,NULL,method->name,"asBytes");
}
