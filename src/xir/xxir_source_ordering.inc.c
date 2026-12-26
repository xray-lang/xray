/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_ordering.inc.c - Governed enum source in the ordinary checking graph
 *
 * KEY CONCEPT:
 *   Bringing a module in only adds source; ordinary lookup and declaration proof grant authority.
 */
#include "xxir_prelude_source.h"
#include "xxir_library_json_types.inc.c"
static const XrXirModule *source_library_module(SourceContext *ctx,uint32_t module);
static const XrXirModule *source_owned_module_view(SourceContext *ctx,uint32_t module);
/* The types that the prelude writes out in source. */
static bool source_prelude_written_name(SourceContext *ctx,SourceNode *node,const char *name) {
    return source_text_same(ctx,node,name,"Range") || source_text_same(ctx,node,name,"ContextKey") ||
        source_text_same(ctx,node,name,"Context") || source_text_same(ctx,node,name,XIR_TASK_FAILURE_NAME) ||
        source_text_same(ctx,node,name,XIR_TASK_FAILURES_NAME);
}
static bool source_json_enum_syntax(SourceContext *ctx, const SourceNode *declaration,
    const XirPreludeEnum *expected) {
    if (!declaration || source_item(ctx, declaration) != XR_HIR_DEF_ENUM || !source_is_exported(ctx, declaration)) return false;
    SourceEnumDeclForm enumeration = source_enum_decl_form(ctx, declaration);
    if (!source_text_same(ctx, NULL, enumeration.name, expected->name) ||
        enumeration.type_param_count || enumeration.interface_count || enumeration.method_count ||
        enumeration.attr_count || !enumeration.members ||
        enumeration.member_count != (int)expected->variant_count)
        return false;
    for (int i = 0; i < enumeration.member_count; ++i) {
        const SourceNode *variant = enumeration.members[i];
        if (!variant || source_item(ctx, variant) != XR_HIR_DEF_VARIANT || source_enum_member_form(ctx, variant).payload_count ||
            !source_text_same(ctx, NULL, source_enum_member_form(ctx, variant).name, expected->variants[i])) return false;
    }
    return true;
}

static bool source_json_with_rest_field(SourceContext *ctx, const SourceNode *node,
    const char *name, bool parameter, const char *type) {
    if (!node || source_item(ctx, node) != XR_HIR_DEF_FIELD) return false;
    SourceFieldDeclForm field = source_field_decl_form(ctx, node);
    const SourceTypeRef *annotation = field.field_type;
    return !field.is_private && !field.is_protected && !field.is_static && !field.is_final &&
        !field.is_const && !field.is_flexible && !field.is_weak && !field.initializer &&
        source_text_same(ctx, NULL, field.name, name) && annotation && annotation->row.kind == XR_HIR_SYNTAX_NAMED &&
        source_names_parameter(ctx, annotation) == parameter && !annotation->row.count && source_text_same(ctx, NULL, source_type_ref_form(ctx, annotation).name, type);
}

static bool source_json_with_rest_syntax(SourceContext *ctx, const SourceNode *declaration) {
    if (!declaration || source_item(ctx, declaration) != XR_HIR_DEF_STRUCT || !source_is_exported(ctx, declaration)) return false;
    SourceClassDeclForm record = source_class_decl_form(ctx, declaration);
    if (!source_text_same(ctx, NULL, record.name, "WithRest") || record.type_param_count != 1 ||
        !record.type_params || !record.type_params[0] || source_generic_parameter_form(ctx, record.type_params[0]).constraint_count ||
        !source_text_same(ctx, NULL, source_generic_parameter_form(ctx, record.type_params[0]).name, "T") ||
        record.field_count != 2 || !record.fields || record.method_count || record.interface_count ||
        record.super_name || record.super_module || record.is_packed ||
        record.explicit_align || record.attr_count)
        return false;
    return source_json_with_rest_field(ctx, record.fields[0], "value", true, "T") &&
        source_json_with_rest_field(ctx, record.fields[1], "rest", false, "JSON.Object");
}

/* What borrowed syntax declares, which has no text to compare. */
static bool source_json_types_syntax(SourceContext *ctx, uint32_t module) {
    const SourceNode *program = source_module_root(ctx, module);
    const int count = (int)(sizeof(xir_json_enums) / sizeof(*xir_json_enums));
    if (!program || !source_is(program, XR_HIR_NODE_MODULE) || source_program_form(ctx, program).count != count + 1 ||
        !source_program_form(ctx, program).statements) return false;
    for (int i = 0; i < count; ++i) {
        if (!source_json_enum_syntax(ctx, source_program_form(ctx, program).statements[i], &xir_json_enums[i])) return false;
    }
    return source_json_with_rest_syntax(ctx, source_program_form(ctx, program).statements[count]);
}

static SourceName *source_prelude_name(SourceContext *ctx,const char *name) {
    if (!ctx->prelude_module || !ctx->names || !name) return NULL;
    bool known=source_prelude_written_name(ctx,NULL,name) || source_text_same(ctx,NULL,name,"Stringable");
    for (uint32_t e=0;e<xir_prelude_source.enum_count && !known;++e) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        known=source_text_same(ctx,NULL,name,xir_prelude_source.enums[e].name);
    }
    if (!known) return NULL;
    uint32_t module=ctx->prelude_module-1;
    if (module>=ctx->module_count) return NULL;
    bool dependency=ctx->module==module;
    const XrModuleSpec *consumer=&ctx->graph->specs[ctx->module];
    for (int i=0;i<consumer->dep_count && !dependency;++i) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return NULL;
        dependency=consumer->dep_indices[i]==(int)module;
    }
    return dependency ? find_name(ctx,ctx->names[module],name) : NULL;
}
/* True when the type is an instance of the prelude ContextKey class. */
static bool source_context_key_type(SourceContext *ctx,XrXirType type) {
    const SourceName *key=source_prelude_name(ctx,"ContextKey");
    const XrXirTypeNode *node=xr_xir_type_node(&ctx->types,type);
    return key && key->kind==SOURCE_NOMINAL && node && node->kind==XR_XIR_TYPE_NOMINAL &&
        node->nominal.declaration==key->index;
}
static SourceName *source_prelude_lookup(SourceContext *ctx,const char *name) {
    if (source_native_type_shadowed(ctx,name)) return NULL;
    return source_prelude_name(ctx,name);
}
static bool source_prelude_bind(SourceContext *ctx,SourceName *symbol,XrXirNominalDeclaration *record) {
    if (!ctx->prelude_module || ctx->module!=ctx->prelude_module-1) return true;
    const bool owned=source_module_declares(ctx,ctx->module,symbol->node);
    if(source_text_same(ctx,symbol->node,symbol->name,"ContextKey")) {
        if (!owned || source_item(ctx, symbol->node) != XR_HIR_DEF_CLASS || record->kind != XR_XIR_NOMINAL_CLASS ||
            record->exported != 1 || source_class_decl_form(ctx, symbol->node).type_param_count != 1)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical ContextKey source owner is invalid");
        return true;
    }
    if(source_text_same(ctx,symbol->node,symbol->name,"Context")) {
        if (!owned || source_item(ctx, symbol->node) != XR_HIR_DEF_CLASS || record->kind != XR_XIR_NOMINAL_CLASS ||
            record->exported != 1 || source_class_decl_form(ctx, symbol->node).type_param_count)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical Context source owner is invalid");
        return true;
    }
    if(source_text_same(ctx,symbol->node,symbol->name,"Range")) {
        if(!owned || source_item(ctx, symbol->node) != XR_HIR_DEF_CLASS || record->kind!=XR_XIR_NOMINAL_CLASS ||
            record->exported!=1 || source_class_decl_form(ctx, symbol->node).type_param_count!=1)
            return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical Range source owner is invalid");
        return true;
    }
    const bool failures=source_text_same(ctx,symbol->node,symbol->name,XIR_TASK_FAILURES_NAME);
    if (failures || source_text_same(ctx,symbol->node,symbol->name,XIR_TASK_FAILURE_NAME)) {
        const int parameters=!symbol->node ? 0 : failures ? source_enum_decl_form(ctx,symbol->node).type_param_count :
            source_class_decl_form(ctx,symbol->node).type_param_count;
        return (owned && record->exported==1 && parameters==1 &&
            source_item(ctx,symbol->node)==(uint32_t)(failures ? XR_HIR_DEF_ENUM : XR_HIR_DEF_STRUCT)) ||
            source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical TaskFailures source owner is invalid");
    }
    const XirPreludeEnum *expected=NULL;
    for (uint32_t e=0;e<xir_prelude_source.enum_count;++e) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_text_same(ctx,symbol->node,symbol->name,xir_prelude_source.enums[e].name)) expected=&xir_prelude_source.enums[e];
    }
    if (!owned || !expected || source_item(ctx, symbol->node) != XR_HIR_DEF_ENUM ||
        source_enum_decl_form(ctx, symbol->node).type_param_count!=(int)expected->parameter_count || record->kind!=XR_XIR_NOMINAL_ENUM || record->exported!=1)
        return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical prelude enum owner is invalid");
    /* CryptoError remains an ordinary owned enum with no native privileges. */
    if (!expected->native_id) return true;
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(expected->native_id);
    if (!source_native_admit(ctx,native) || !native || native->id!=expected->native_id ||
        !source_text_same(ctx,symbol->node,symbol->name,native->name) ||
        !source_span_same(ctx,symbol->node,(const char *)native->source_fingerprint.bytes,
            (const char *)xir_prelude_source.input_sha256,sizeof(xir_prelude_source.input_sha256)))
        return source_fail(ctx,symbol->node,XR_XIR_BAD_STRUCTURE,"canonical native prelude input differs");
    record->native.native_id=native->id;
    return source_copy_bytes(ctx,symbol->node,record->native.source_fingerprint,native->source_fingerprint.bytes,
        sizeof(record->native.source_fingerprint));
}

static bool source_ordering_type(SourceContext *ctx,XrXirType *type) {
    SourceName *name=source_prelude_name(ctx,"Ordering");
    if (!name || name->kind!=SOURCE_NOMINAL)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"governed Ordering type is outside this module's authority");
    *type=name->type;return true;
}
