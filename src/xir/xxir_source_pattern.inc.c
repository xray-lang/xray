/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_pattern.inc.c - Typed constructor patterns and field authority
 *
 * KEY CONCEPT:
 *   Checking, coverage and projection share the same substituted pattern types.
 */
typedef struct SourceMatchPattern {
    SourceNode *node, *binding, *literal;
    const char *binding_name; /* `is T name` names its binding beside the type pattern node */
    SourceEnumSelection selection;
    SourceName *symbol;
    struct SourcePatternProduct *product;
    struct SourceMatchPattern **fields;
    XrXirType type;
    uint32_t count, field_declaration;
    bool any, boolean, truth;
    bool interval, empty, array;
    uint32_t array_prefix;
    uint64_t low, high;
    int64_t literal_payload;
} SourceMatchPattern;
static bool source_match_pattern(SourceContext *,SourceNode *,XrXirType,SourceMatchPattern *,uint32_t);
#include "xxir_source_pattern_product.inc.c"
static uint64_t source_pattern_integer_max(XrXirType type) {
    uint32_t width=xr_xir_integer_bits(type);
    return width==64?UINT64_MAX:(UINT64_C(1)<<width)-1;
}
static uint64_t source_pattern_integer_bias(XrXirType type) {
    return xr_xir_integer_signed(type)?UINT64_C(1)<<(xr_xir_integer_bits(type)-1):0;
}
static bool source_pattern_integer_key(SourceContext *ctx, SourceNode *node, XrXirType type, uint64_t *key) {
    SourceInteger literal; uint64_t bits;
    if (!source_direct_integer(ctx,node,&literal)) return false;
    if (!literal.present) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"range endpoint constant is not admitted");
    SourceNumericRequest request={&literal,NULL,{true,type,false,false},true};XrXirTypedLiteral checked={0};
    if (!source_hir_literal(ctx, node, &request, &checked))
        return false;
    bits = checked.bits;
    *key=(bits&source_pattern_integer_max(type))^source_pattern_integer_bias(type);
    return true;
}
static bool source_pattern_binding(const SourceContext *ctx, SourceNode *node) {
    return node && source_form(ctx, node) == AST_PATTERN_LITERAL && source_pattern_literal_form(ctx, node).value &&
        source_form(ctx, source_pattern_literal_form(ctx, node).value) == AST_VARIABLE;
}
static bool source_pattern_array(SourceContext *,SourceNode *,XrXirType,SourceMatchPattern *,uint32_t);
static bool source_pattern_field_types(SourceContext *ctx, XrXirType type, uint32_t variant,
    XrXirType **output, uint32_t *count) {
    XrXirNominalVariant v={0};const char *reason=NULL;
    XrXirStatus status=xr_xir_typed_nominal_variant(&ctx->types,type,variant,ctx->request,&v,&reason);
    if(!source_hir_nominal_status(ctx,NULL,status,reason))return false;
    *count=v.field_count; *output=NULL;
    if (!*count) return true;
    XrXirType *types=source_alloc(ctx,*count,sizeof(*types));
    if (!types) return false;
    XrXirTypedNominalPool pool=source_hir_nominal_pool(ctx);
    for(uint32_t i=0;i<*count;++i) {
        status=xr_xir_typed_nominal_field_type(&pool,type,v.field_begin+i,&types[i],&reason);
        if(!source_hir_nominal_status(ctx,NULL,status,reason))return false;
    }
    *output=types; return true;
}
static bool source_match_pattern(SourceContext *ctx, SourceNode *node, XrXirType type,
    SourceMatchPattern *out, uint32_t depth) {
    if (!node || !((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth>=128) return source_fail(ctx,node,XR_XIR_BUDGET,"pattern depth exhausted");
    out->node=node; out->type=type;
    if (source_form(ctx, node)==AST_PATTERN_RANGE) {
        SourcePatternRangeForm range = source_pattern_range_form(ctx, node);
        if (!xr_xir_type_is_integer(type)) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"range pattern requires integer fields");
        if (!source_pattern_integer_key(ctx,range.start,type,&out->low) ||
            !source_pattern_integer_key(ctx,range.end,type,&out->high) ||
            !source_query_expression(ctx,range.start,type) || !source_query_expression(ctx,range.end,type)) return false;
        out->interval=true;
        out->empty=range.inclusive_end?out->low>out->high:out->low>=out->high;
        if (!range.inclusive_end && !out->empty) --out->high;
        return true;
    }
    if (source_form(ctx, node)==AST_PATTERN_WILDCARD || source_pattern_binding(ctx, node)) {
        out->any=true;
        if (source_pattern_binding(ctx, node)) out->binding=source_pattern_literal_form(ctx, node).value;
        return true;
    }
    if (source_form(ctx, node)==AST_PATTERN_ARRAY) return source_pattern_array(ctx,node,type,out,depth);
    if (source_form(ctx, node)==AST_PATTERN_TUPLE)
        return source_pattern_product(ctx,node,type,out,depth);
    /* `is T` over a synthesized enum is one variant test. The canonical member
     * ordinal is the variant ordinal, so coverage sees the same constructor
     * space as a named enum. */
    if (source_form(ctx, node)==AST_PATTERN_TYPE) {
        if (!xr_xir_data_union_shape(&ctx->types,type))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"type pattern requires a data-union scrutinee");
        XrXirType target=XR_XIR_UNIT;
        if (!source_type(ctx,source_pattern_type_form(ctx, node).type,&target)) return false;
        uint32_t variant=0;
        if (!xr_xir_data_union_member_index(&ctx->types,type,target,&variant))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"type pattern is not a member of the union");
        out->selection=(SourceEnumSelection){NULL,NULL,NULL,type,variant};
        out->type=target;
        /* `is T name` binds the member value. It is the variant's one field,
         * so coverage, which never specializes synthesized-enum fields, is
         * unchanged by the binding. */
        if (source_pattern_type_form(ctx, node).binding_name) {
            SourceMatchPattern *child=source_alloc(ctx,1,sizeof(*child));
            SourceMatchPattern **fields=source_alloc(ctx,1,sizeof(*fields));
            if (!child || !fields) return false;
            *child=(SourceMatchPattern){.node=node,.binding=node,
                .binding_name=source_pattern_type_form(ctx, node).binding_name,.type=target,.any=true};
            fields[0]=child; out->fields=fields; out->count=1;
        }
        return true;
    }
    SourceNode *path=NULL; SourcePatternAdtForm shape={0}, *payload=NULL;
    if (source_form(ctx, node)==AST_PATTERN_ADT) {shape=source_pattern_adt_form(ctx, node);payload=&shape;path=payload->variant;}
    else if (source_form(ctx, node)==AST_PATTERN_LITERAL) path=source_pattern_literal_form(ctx, node).value;
    if (path && (source_form(ctx, path)==AST_LITERAL_TRUE || source_form(ctx, path)==AST_LITERAL_FALSE)) {
        if (type!=XR_XIR_BOOL) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"bool pattern requires bool");
        out->boolean=true; out->truth=source_form(ctx, path)==AST_LITERAL_TRUE;
        return source_query_expression(ctx,path,type);
    }
    SourceNode *atom=path;
    if (atom && source_form(ctx, atom)==AST_UNARY_NEG) atom=source_unary_form(ctx, atom).operand;
    if (atom && (source_form(ctx, atom)==AST_LITERAL_INT || source_form(ctx, atom)==AST_LITERAL_FLOAT ||
        (atom==path && (source_form(ctx, atom)==AST_LITERAL_STRING || source_form(ctx, atom)==AST_LITERAL_RUNE)))) {
        bool admitted=source_form(ctx, atom)==AST_LITERAL_INT?(xr_xir_type_is_integer(type) || xr_xir_float_bits(type)):
            source_form(ctx, atom)==AST_LITERAL_FLOAT?xr_xir_float_bits(type)!=0:
            source_form(ctx, atom)==AST_LITERAL_RUNE?type==XR_XIR_RUNE:type==XR_XIR_STRING;
        if (!admitted) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"literal pattern type differs from its field");
        out->literal=path;
        uint64_t bits=0;
        if (source_form(ctx, atom)==AST_LITERAL_INT) {
            SourceInteger integer;
            if (!source_direct_integer(ctx,path,&integer) || !integer.present) return false;
            SourceNumericRequest request={&integer,NULL,{true,type,false,false},true};XrXirTypedLiteral checked={0};
            if (!source_hir_literal(ctx, path, &request, &checked))
                return false;
            bits = checked.bits;
            if (xr_xir_type_is_integer(type)) {
                out->interval=true;
                out->low=(bits&source_pattern_integer_max(type))^source_pattern_integer_bias(type); out->high=out->low;
            }
        } else if (source_form(ctx, atom)==AST_LITERAL_FLOAT) {
            SourceDecimal decimal;
            if (!source_direct_decimal(ctx,path,&decimal) || !decimal.node) return false;
            SourceNumericRequest request={NULL,&decimal,{true,type,false,false},true};XrXirTypedLiteral checked={0};
            if (!source_hir_literal(ctx, path, &request, &checked))
                return false;
            bits = checked.bits;
        }
        if (!source_copy_bytes(ctx, path, &out->literal_payload, &bits, sizeof(bits))) return false;
        return source_query_expression(ctx,path,type);
    }
    if (!xr_xir_type_is_enum(&ctx->types,type) || !path || source_form(ctx, path)!=AST_MEMBER_ACCESS)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"pattern family is not admitted");
    SourceTypeArguments arguments={0}; SourceName *owner=NULL,*binding=NULL;
    if (!source_nominal_path(ctx,source_member_access_form(ctx, path).object,&arguments,&binding,&owner)) return false;
    uint32_t declaration=xr_xir_type_node(&ctx->types,type)->nominal.declaration;
    if (!owner || owner->kind!=SOURCE_NOMINAL || owner->index!=declaration)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"pattern must name the scrutinee enum declaration");
    XrXirType actual=type;
    if (arguments.count && (!source_nominal_apply(ctx,owner,arguments.refs,arguments.count,&actual) || actual!=type))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"pattern type arguments differ from the scrutinee");
    const XrXirNominalDeclaration *d=&ctx->nominals.declarations[declaration];
    uint32_t v=0;
    for (;v<d->variant_count;++v) {
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (source_text_size(ctx, source_member_access_form(ctx, path).name)==d->variants[v].name.length &&
            source_span_same(ctx, NULL, source_member_access_form(ctx, path).name, d->variants[v].name.bytes, d->variants[v].name.length)) break;
    }
    if (v==d->variant_count || (payload!=NULL)!=(d->variants[v].field_count!=0))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"pattern variant or payload syntax mismatch");
    out->selection=(SourceEnumSelection){owner,binding,source_member_access_form(ctx, path).object,type,v};
    if (!source_query_reference(ctx,out->selection.path,binding,owner,XR_XIR_SOURCE_TYPE_USE) ||
        !source_query_target_token_reference(ctx,path,ctx->nominal_variants[declaration][v],XR_XIR_SOURCE_READ)) return false;
    if (!payload) return true;
    if (payload->count<0) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"invalid pattern field count");
    XrXirType *types=NULL;
    if (!source_pattern_field_types(ctx,type,v,&types,&out->count)) return false;
    out->fields=source_alloc(ctx,out->count,sizeof(*out->fields));
    if (!out->fields) return false;
    XrXirNominalVariant variant=d->variants[v];
    for (int i=0;i<payload->count;++i) {
        const char *name=payload->field_names[i]; uint32_t field=0;
        for (;field<variant.field_count;++field) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            XrXirLiteral spelling=d->fields[variant.field_begin+field].name;
            if (source_text_size(ctx, name)==spelling.length && source_span_same(ctx, NULL, name, spelling.bytes, spelling.length)) break;
        }
        if (field==variant.field_count || out->fields[field])
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"unknown or duplicate pattern field");
        XrNameSpan span=payload->field_name_spans[i];
        XrXirSourceRange range={ctx->module,span.line,span.column,span.line,span.column};
        if (span.column>0 && source_text_size(ctx, name)<=(size_t)(INT_MAX-span.column)) range.end_column+=(int)source_text_size(ctx, name);
        if (!source_query_target_reference(ctx,range,ctx->nominal_members[declaration][variant.field_begin+field],XR_XIR_SOURCE_READ)) return false;
        SourceMatchPattern *child=source_alloc(ctx,1,sizeof(*child));
        if (!child || !source_match_pattern(ctx,payload->patterns[i],types[field],child,depth+1)) return false;
        /* Shorthand shares the exact parser token with its payload field. An
         * explicit alias has its own token even when its spelling is equal. */
        if (child->binding && source_span(ctx, child->binding).line==span.line && source_span(ctx, child->binding).column==span.column)
            child->field_declaration=ctx->nominal_members[declaration][variant.field_begin+field];
        out->fields[field]=child;
    }
    return true;
}
