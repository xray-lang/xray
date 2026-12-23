/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * JSON is a compiler prelude namespace, never a Class or a value binding.
 */
#include "xxir_typed_conversion.h"
#include "xxir_prelude_source_internal.h"
static bool source_json_namespace_available(SourceContext *ctx) {
    if(source_native_type_shadowed(ctx,"JSON"))return false;
    /* Alias declarations occupy the ordinary type namespace as well. */
    SourceNode *module=source_module_root(ctx, ctx->module);
    for(int i=0;i<source_program_form(ctx, module).count;++i) {
        SourceNode *item=source_program_form(ctx, module).statements[i];
        if(!source_request_poll(ctx,item))return false;
        if(source_form(ctx, item)==AST_TYPE_ALIAS && source_text_same(ctx,item,source_type_alias_form(ctx, item).name,"JSON"))return false;
    }
    return ctx->diagnostic.status==XR_XIR_OK;
}
static SourceName *source_json_declaration(SourceContext *ctx, uint32_t module, const char *name) {
    if (!module) return NULL;
    uint32_t owner = module - 1;
    /* The declaration graph includes dependencies of synthesized readers. */
    const XrXirSourceModule *consumer = &ctx->modules[ctx->module];
    for (uint32_t i = 0; i < consumer->dependency_count; ++i) {
        if (!source_request_poll(ctx, NULL)) return NULL;
        if (consumer->dependencies[i] == owner)
            return find_name(ctx, ctx->names[owner], name);
    }
    return NULL;
}
static XrXirType source_json_optional_record_payload(const SourceContext *ctx, XrXirType type) {
    XrXirType payload = xr_xir_nullable_element(&ctx->types, type);
    return xr_xir_type_is_struct(&ctx->types, payload) || xr_xir_type_is_class(&ctx->types, payload) ?
        payload : XR_XIR_UNIT;
}
static bool source_json_enum_name(SourceContext *ctx, const char *name) {
    for (size_t i = 0; i < sizeof(xir_json_enums) / sizeof(*xir_json_enums); ++i) {
        if (source_text_same(ctx, NULL, name, xir_json_enums[i].name)) return true;
    }
    return false;
}
static bool source_json_nominal_name(SourceContext *ctx, const char *name) {
    return source_text_same(ctx, NULL, name, "WithRest") || source_json_enum_name(ctx, name);
}

static SourceName *source_json_nominal(SourceContext *ctx, const char *space, const char *name) {
    if (!ctx->json_types_module || !source_text_same(ctx, NULL, space, "JSON") ||
        !source_json_nominal_name(ctx, name) || !source_json_namespace_available(ctx))
        return NULL;
    return source_json_declaration(ctx, ctx->json_types_module, name);
}
typedef struct SourceJsonInspector {
    const char *member;
    const char *declaration;
    XrXirType result;
} SourceJsonInspector;

static const SourceJsonInspector *source_json_inspector(SourceContext *ctx, const char *name) {
    static const SourceJsonInspector inspectors[] = {
        {"kindOf", "jsonKindOf", XR_XIR_STRING},
        {"isNull", "jsonIsNull", XR_XIR_BOOL},
        {"isBool", "jsonIsBool", XR_XIR_BOOL},
        {"isInt", "jsonIsInt", XR_XIR_BOOL},
        {"isFloat", "jsonIsFloat", XR_XIR_BOOL},
        {"isString", "jsonIsString", XR_XIR_BOOL},
        {"isArray", "jsonIsArray", XR_XIR_BOOL},
        {"isObject", "jsonIsObject", XR_XIR_BOOL},
    };
    for (size_t i=0; i<sizeof(inspectors)/sizeof(*inspectors); ++i) {
        if (source_text_same(ctx, NULL, name, inspectors[i].member)) return &inspectors[i];
    }
    return NULL;
}
static const char *source_json_dynamic_declaration(SourceContext *ctx, const char *name) {
    if (source_text_same(ctx, NULL, name, "parseValue")) return "jsonParseDynamicValue";
    if (source_text_same(ctx, NULL, name, "parseObject")) return "jsonParseDynamicObject";
    return NULL;
}

static bool source_json_member(SourceContext *ctx, SourceNode *member, const char *name) {
    if (!member || source_form(ctx, member) != AST_MEMBER_ACCESS) return false;
    SourceNode *object = source_member_access_form(ctx, member).object;
    return object && source_form(ctx, object) == AST_VARIABLE &&
        source_text_same(ctx, object, source_variable_form(ctx, object).name, "JSON") &&
        source_text_same(ctx, member, source_member_access_form(ctx, member).name, name) &&
        source_json_namespace_available(ctx);
}
static bool source_json_value_arguments(SourceContext *ctx, SourceNode *node) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.arg_count != 1 || !call.arguments || !call.arguments[0] ||
        call.default_arg_count || call.type_arg_count < 0 || call.type_arg_count > 1 ||
        (call.type_arg_count && (!call.type_args || !call.type_args[0])) ||
        (call.arg_accesses && call.arg_accesses[0] != XR_CALL_ARG_PLAIN))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.value requires one READ value and at most one type argument");
    if (call.arg_labels && call.arg_labels[0].name &&
        !source_text_same(ctx, node, call.arg_labels[0].name, "value"))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "JSON.value has no parameter with this label");
    if (source_form(ctx, call.arguments[0]) == AST_SPREAD_EXPR)
        return source_fail(ctx, node, XR_XIR_UNSUPPORTED, "JSON.value argument spread is not implemented");
    return ctx->diagnostic.status == XR_XIR_OK;
}
static bool source_json_object_type(SourceContext *ctx,XrXirType *output) {
    /* The alias binds the governed constructor at its definition, independently
     * of a user's local declaration named Map at the use site. */
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_MAP,
        .element=XR_XIR_STRING,.result=XR_XIR_JSON_VALUE},output);
}
/* A literal at an explicit JSON encoding boundary can request the exact carrier. */
static bool source_json_encoding_hint(SourceContext *ctx, SourceNode *node, SourceExpectedType *hint) {
    while (node && source_form(ctx, node) == AST_GROUPING) {
        if (!source_request_poll(ctx, node)) return false;
        node = source_grouping_form(ctx, node);
    }
    if (!node) return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "JSON encoding lacks an input expression");
    switch (source_form(ctx, node)) {
    case AST_LITERAL_NULL:
        *hint = (SourceExpectedType){.present=true,.type=XR_XIR_JSON_VALUE};
        return true;
    case AST_ARRAY_LITERAL:
        hint->present = true;
        return source_intern_type(ctx, (XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_JSON_VALUE}, &hint->type);
    case AST_MAP_LITERAL:
        hint->present = true;
        return source_json_object_type(ctx, &hint->type);
    default:
        return true;
    }
}
static bool source_json_path_type(SourceContext *ctx,XrXirType *output) {
    XrXirCallableParameter *members=source_alloc(ctx,2,sizeof(*members));
    if(!members)return false;
    members[0]=(XrXirCallableParameter){.type=XR_XIR_STRING};
    members[1]=(XrXirCallableParameter){.type=XR_XIR_I64};
    XrXirType element=XR_XIR_UNIT;
    bool valid=source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_DATA_UNION,
        .parameters=members,.parameter_count=2},&element);
    source_retire_array(ctx,members);
    return valid && source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=element},output);
}
static bool source_json_type_ref(SourceContext *ctx,const char *name,bool *matched,XrXirType *output) {
    *matched=false;
    bool value=source_text_same(ctx,NULL,name,"JSON.Value");
    bool object=source_text_same(ctx,NULL,name,"JSON.Object");
    bool path=source_text_same(ctx,NULL,name,"JSON.Path");
    bool bare=source_text_same(ctx,NULL,name,"JSON");
    if(!(value||object||path||bare) || !source_json_namespace_available(ctx))return ctx->diagnostic.status==XR_XIR_OK;
    *matched=true;
    if(bare)return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"JSON is a namespace, not a value type");
    if(value){*output=XR_XIR_JSON_VALUE;return true;}
    return object?source_json_object_type(ctx,output):source_json_path_type(ctx,output);
}
static bool source_json_compare_arm(SourceContext *ctx, SourceValue input,
    XrXirJsonArm arm, bool equal, SourceValue *output) {
    SourceValue tag, ordinal;
    return source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_ENUM_TAG,
            .type=XR_XIR_I64, .args={input.id}}, &tag) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CONST_INT,
            .type=XR_XIR_I64, .immediate=arm}, &ordinal) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=equal ? XR_XIR_EQ_INT : XR_XIR_NE_INT,
            .type=XR_XIR_BOOL, .args={tag.id, ordinal.id}}, output);
}

static bool source_json_test_arm(SourceContext *ctx, SourceValue input,
    XrXirJsonArm arm, SourceValue *output) {
    return source_json_compare_arm(ctx, input, arm, true, output);
}

static bool source_json_null(SourceContext *ctx,SourceNode *site,SourceValue *output) {
    XrXirSourceRange range=source_query_range(ctx,site,NULL);
    XrXirTypedConversionOrigin origin={source_origin(ctx, site),range.module,range.line,range.column,range.end_line,range.end_column};
    XrXirInstruction instruction={0};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_json_null_check(origin,true,XR_XIR_JSON_VALUE,ctx->request,&instruction,&reason);
    return status==XR_XIR_OK?source_recipe_record(ctx,instruction,output):source_fail(ctx,site,status,reason);
}
