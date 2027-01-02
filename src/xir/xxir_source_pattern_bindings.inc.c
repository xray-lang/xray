/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_pattern_bindings.inc.c - Common arm binding identities
 *
 * KEY CONCEPT:
 *   Every alternative checks the same immutable binding set before generation.
 */
typedef struct SourceMatchArm {
    SourceMatchPattern *patterns;
    uint32_t count;
    SourceName *bindings;
    XrXirTypedBodyScope typed_scope;
} SourceMatchArm;
/* Only the enum tag can reject this pattern. Payload bindings become live
 * together on the accepted edge, never while sibling patterns are tested. */
static bool source_pattern_flat_variant(const SourceMatchArm *arm) {
    if (arm->count != 1) return false;
    const SourceMatchPattern *variant = arm->patterns;
    if (!variant->selection.owner || !source_is_variant_pattern(variant->node)) return false;
    for (uint32_t i = 0; i < variant->count; ++i) {
        const SourceMatchPattern *field = variant->fields[i];
        if (field && !field->binding && !field->any) return false;
    }
    return true;
}
static bool source_pattern_bindings(SourceContext *ctx, SourceMatchPattern *pattern,
    SourceMatchArm *arm, uint32_t alternative, uint32_t depth) {
    if (!pattern) return true;
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (depth>=128) return source_fail(ctx,pattern->node,XR_XIR_BUDGET,"pattern binding depth exhausted");
    if (pattern->binding) {
        SourceNode *node=pattern->binding;
        const char *name=source_variable_form(ctx, node).name;
        SourceName *symbol=arm->bindings;
        for (;symbol;symbol=symbol->next) {
            if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
            if (source_text_same(ctx, NULL, symbol->name, name)) break;
        }
        if (!alternative) {
            if (symbol) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0302: this name is declared twice");
            symbol=source_alloc(ctx,1,sizeof(*symbol));
            if (!symbol) return false;
            *symbol=(SourceName){.next=arm->bindings,.name=name,.imported=NULL,.node=node,.kind=SOURCE_LOCAL,
            .index=1,.module=ctx->module,.type=pattern->type,.mutable=false,
            .construction=false,.declaration=0,.inferred=false,.checked_library=false};
            arm->bindings=symbol;
            if (!source_query_declare(ctx,symbol,XR_XIR_SOURCE_BINDING,ctx->bodies[ctx->function].declaration,
                source_query_range(ctx,node,name))) return false;
            XrXirTypedBodyBinding binding={0};if(!source_hir_binding_register(ctx,symbol,&binding))return false;
            source_query_binding_type(ctx,symbol);
        } else {
            if (!symbol || symbol->type!=pattern->type)
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"the alternatives of a pattern must bind the same names with the same types");
            if (symbol->index==alternative+1) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0302: this name is declared twice");
            symbol->index=alternative+1;
            if (!source_observe_name(ctx, source_query_range(ctx,node,name), symbol->declaration)) return false;
        }
        pattern->symbol=symbol;
    }
    for (uint32_t i=0;i<pattern->count;++i)
        if (!source_pattern_bindings(ctx,pattern->fields[i],arm,alternative,depth+1)) return false;
    return true;
}
/* E0371 lists the first missing values that fit the diagnostic; when there
 * are more than it lists, the message says so instead of counting them. */
static bool source_match_incomplete(SourceContext *ctx, SourceNode *node, XrXirType type,
    SourceMatchPattern **rows, uint32_t count) {
    static const char prefix[]="E0371: Non-exhaustive match: missing ";
    static const char more[]=" and more";
    SourcePatternMissing missing;
    if (!source_pattern_missing(ctx,(SourcePatternMatrix){&type,rows,1,count},0,&missing)) return false;
    if (!missing.count) return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"incomplete match has no missing value");
    char message[sizeof(ctx->diagnostic.message)];
    size_t used=sizeof(prefix)-1; uint32_t listed=0;
    memcpy(message,prefix,used);
    for (;listed<missing.count && listed+1<SOURCE_PATTERN_MISSING_LIMIT;++listed) {
        const char *text=missing.rows[listed][0]; size_t length=strlen(text);
        if ((listed?2:0)+length+2>sizeof(message)-sizeof(more)-used) break;
        if (listed) {memcpy(message+used,", ",2);used+=2;}
        message[used++]='\''; memcpy(message+used,text,length); used+=length; message[used++]='\'';
    }
    if (!listed) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0371: Non-exhaustive match: missing values are too long to list");
    if (listed<missing.count) {memcpy(message+used,more,sizeof(more)-1);used+=sizeof(more)-1;}
    message[used]=0;
    return source_fail(ctx,node,XR_XIR_BAD_TYPE,message);
}
static bool source_match_normalize_arms(SourceContext *ctx, SourceNode *node, XrXirType type,
    SourceMatchArm **output, bool *exhaustive) {
    SourceMatchExprForm match = source_match_expr_form(ctx, node); uint32_t count=(uint32_t)match.arm_count,total=0;
    SourceMatchArm *arms=source_alloc(ctx,count,sizeof(*arms));
    if (!arms) return false;
    for (uint32_t i=0;i<count;++i) {
        SourceNode *arm=match.arms[i];
        if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
        if (!arm || !source_is(arm, XR_HIR_NODE_ARM) || !source_match_arm_form(ctx, arm).pattern)
            return source_fail(ctx,arm,XR_XIR_BAD_STRUCTURE,"invalid match arm");
        SourceNode *pattern=source_match_arm_form(ctx, arm).pattern;
        int alternatives=source_is(pattern, XR_HIR_NODE_ALTERNATIVES)?source_pattern_multi_form(ctx, pattern).count:1;
        if (alternatives<=0 || (uint32_t)alternatives>UINT32_MAX/2-total)
            return source_fail(ctx,pattern,XR_XIR_BUDGET,"pattern alternative capacity exhausted");
        arms[i].count=(uint32_t)alternatives; total+=arms[i].count;
        arms[i].patterns=source_alloc(ctx,arms[i].count,sizeof(*arms[i].patterns));
        if (!arms[i].patterns) return false;
    }
    SourceMatchPattern **rows=source_alloc(ctx,total,sizeof(*rows));
    if (!rows) return false;
    uint32_t row_count=0; bool complete=false;
    bool explicit_variants=xr_xir_type_is_enum(&ctx->types,type);
    for (uint32_t i=0;i<count;++i) {
        SourceMatchArmForm arm = source_match_arm_form(ctx, match.arms[i]); SourceNode *root=arm.pattern;
        /* A trailing default after named variants is still an ordinary arm.
         * Keep its body in the checked control flow, including moves and effects. */
        if (complete && !(explicit_variants && i+1==count && !arm.guard && source_is(root, XR_HIR_NODE_ANY)))
            return source_fail(ctx,root,XR_XIR_BAD_STRUCTURE,"this arm can never be reached: the arms before it take every value");
        XrXirTypedBodyScope previous_scope={0};
        if (!source_hir_scope_declare(ctx,match.arms[i],&previous_scope,&arms[i].typed_scope)) return false;
        ctx->bodies[ctx->function].typed_scope=arms[i].typed_scope;
        for (uint32_t j=0;j<arms[i].count;++j) {
            SourceNode *pattern=source_is(root, XR_HIR_NODE_ALTERNATIVES)?source_pattern_multi_form(ctx, root).patterns[j]:root;
            if (!source_match_pattern(ctx,pattern,type,&arms[i].patterns[j],0) ||
                !source_pattern_bindings(ctx,&arms[i].patterns[j],&arms[i],j,0)) return false;
            for (SourceName *p=arms[i].bindings;p;p=p->next) {
                if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
                if (p->index!=j+1) return source_fail(ctx,pattern,XR_XIR_BAD_TYPE,"alternative is missing a common binding");
            }
            if (!arm.guard) {
                SourceMatchPattern *row=&arms[i].patterns[j];
                if (!row->selection.owner) explicit_variants=false;
                rows[row_count++]=row;
            }
        }
        if (!arm.guard && !source_pattern_coverage(ctx,(SourcePatternMatrix){&type,rows,1,row_count},0,&complete)) return false;
        ctx->bodies[ctx->function].typed_scope=previous_scope;
    }
    bool closed=xr_xir_data_union_shape(&ctx->types,type);
    if (!complete && !closed && !source_pattern_closed(ctx,type,0,&closed)) return false;
    if (!complete && closed) return source_match_incomplete(ctx,node,type,rows,row_count);
    *output=arms; *exhaustive=complete; return true;
}
