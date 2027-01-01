/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_decl.c - Declaration formatting
 *
 * KEY CONCEPT:
 *   Declarations: var / multi-var / destructure / function / class /
 *   struct / interface / enum / type alias. Each function emits a full
 *   trailing newline so the statement-level dispatcher does not need
 *   to add one.
 */

#include "xfmt_internal.h"
#include "xfmt_literal.h"
#include "../parser/xattribute_registry.h"
#include "../types/xtype_names.h"
#include "../../shared/xnative_registry.h"
#include "../../shared/xr_derive_flags.h"
#include <string.h>

static const char *native_word(uint32_t flag) {
    switch (flag) {
        case XR_NATIVE_ENTRY_CTFE: return "ctfe";
        case XR_NATIVE_ENTRY_COUNTS_VALUES: return "counts_values";
        case XR_NATIVE_ENTRY_SUSPENDS: return "suspends";
        case XR_NATIVE_ENTRY_TARGET: return "target";
        case XR_NATIVE_ENTRY_MAIN: return "main";
        case XR_NATIVE_ENTRY_UNIMPLEMENTED: return "unimplemented";
        case XR_NATIVE_ENTRY_BUILTIN: return "builtin";
        case XR_NATIVE_ENTRY_NEVER_ALLOCATES: return "never_allocates";
        default: return NULL;
    }
}
static const char *derive_word(uint32_t flag) {
    switch (flag) {
        case XR_DERIVE_INSPECT: return "Inspect";
        case XR_DERIVE_JSON: return "JSON";
        case XR_DERIVE_EQ: return "Eq";
        case XR_DERIVE_ORD: return "Ord";
        case XR_DERIVE_HASH: return "Hash";
        case XR_DERIVE_CLONE: return "Clone";
        default: return NULL;
    }
}

static void xfmt_emit_attribute(XrFmtContext *ctx, const XrAttribute *attr) {
    if (!xfmt_healthy(ctx) || !attr) return;
    XrWordOrder order = attr->order;
    switch (attr->kind) {
        case ATTR_TEST:
            xfmt_write_str(ctx, "@test");
            break;
        case ATTR_TEST_SKIP:
            xfmt_write_str(ctx, "@test(skip)");
            break;
        case ATTR_TEST_TIMEOUT:
        case ATTR_TEST_PANICS:
            xfmt_write_str(ctx, attr->kind == ATTR_TEST_TIMEOUT ? "@test(timeout: " : "@test(panics: ");
            xfmt_emit_literal(ctx);
            xfmt_write_char(ctx, ')');
            break;
        case ATTR_BEFORE_EACH:
        case ATTR_AFTER_EACH:
        case ATTR_BEFORE_ALL:
        case ATTR_AFTER_ALL:
        case ATTR_INLINE:
        case ATTR_NOINLINE: {
            const XrPublicAttributeInfo *info = xr_public_attribute_by_kind(attr->kind);
            xfmt_write_char(ctx, '@');
            xfmt_write_str(ctx, info ? info->spelling : "unknown");
            break;
        }
        case ATTR_STRICT:
            xfmt_write_str(ctx, "@strict(");
            for (uint32_t flag, first = 1; (flag = xr_word_order_take(&order)) != 0; first = 0) {
                if (!first) xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, flag == XR_STRICT_SUSPEND ? "suspend" : "alloc");
            }
            xfmt_write_char(ctx, ')');
            break;
        case ATTR_DEPRECATED:
            xfmt_write_str(ctx, "@deprecated");
            if (attr->str_arg) {
                xfmt_write_char(ctx, '(');
                xfmt_emit_literal(ctx);
                xfmt_write_char(ctx, ')');
            }
            break;
        case ATTR_NATIVE:
            xfmt_write_str(ctx, "@native(");
            xfmt_emit_literal(ctx);
            for (uint32_t flag; (flag = xr_word_order_take(&order)) != 0;) {
                xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, native_word(flag));
            }
            xfmt_write_char(ctx, ')');
            break;
        case ATTR_BY_TYPE:
            xfmt_write_str(ctx, "@by_type");
            if (!attr->str_arg) break;
            xfmt_write_char(ctx, '(');
            xfmt_write_str(ctx, attr->str_arg);
            for (int i = 0; i < attr->type_count; ++i) {
                xfmt_write_str(ctx, ", ");
                xfmt_emit_type(ctx, attr->types[i]);
            }
            xfmt_write_char(ctx, ')');
            break;
        case ATTR_DERIVE:
            xfmt_write_str(ctx, "@derive(");
            for (uint32_t flag; (flag = xr_word_order_take(&order)) != 0;) {
                xfmt_write_str(ctx, derive_word(flag));
                if (order) xfmt_write_str(ctx, ", ");
            }
            xfmt_write_char(ctx, ')');
            break;
        default:
            break;
    }
}

static void xfmt_emit_attributes(XrFmtContext *ctx, XrAttribute **attrs, int count) {
    if (!xfmt_healthy(ctx)) return;
    for (int i = 0; xfmt_healthy(ctx) && (i < count); i++) {
        xfmt_write_indent(ctx);
        xfmt_emit_attribute(ctx, attrs[i]);
        xfmt_write_newline(ctx);
    }
}

XR_FUNC void xfmt_emit_binding(XrFmtContext *ctx, const VarDeclNode *decl) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_str(ctx, decl->is_const ? "const " : "var ");
    xfmt_write_str(ctx, decl->name);
    if (decl->type_annotation) {
        xfmt_write_str(ctx, ": ");
        xfmt_emit_type(ctx, decl->type_annotation);
    }
    if (decl->initializer) {
        xfmt_write_str(ctx, decl->borrows ? " = ref " : " = ");
        xfmt_emit_expression(ctx, decl->initializer);
    }
}

XR_FUNC void xfmt_emit_var_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    VarDeclNode *decl = &node->as.var_decl;
    xfmt_emit_attributes(ctx, decl->attributes, decl->attr_count);
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");

    xfmt_emit_binding(ctx, decl);
    xfmt_write_newline(ctx);
}

XR_FUNC void xfmt_emit_destructure_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    DestructureDeclNode *decl = &node->as.destructure_decl;

    xfmt_write_str(ctx, decl->is_const ? "const " : "var ");
    xfmt_emit_pattern(ctx, decl->pattern);
    xfmt_write_str(ctx, " = ");
    xfmt_emit_expression(ctx, decl->initializer);
    xfmt_write_newline(ctx);
}

XR_FUNC void xfmt_emit_param(XrFmtContext *ctx, const XrParamNode *param) {
    if (!xfmt_healthy(ctx)) return;
    if (!param)
        return;
    if (param->is_rest)
        xfmt_write_str(ctx, "...");
    if (param->written_pattern)
        xfmt_emit_pattern(ctx, param->written_pattern);
    else
        xfmt_write_str(ctx, param->name);
    if (!param->type_from_default)
        xfmt_emit_param_annotation(ctx, param->passing_mode, param->type);
    if (param->default_value) {
        xfmt_write_str(ctx, " = ");
        xfmt_emit_expression(ctx, param->default_value);
    }
}

static void xfmt_emit_borrow_origins(XrFmtContext *ctx, XrBorrowOriginSyntaxState syntax,
                                     const AstBorrowOriginRef *origins, int count) {
    if (!xfmt_healthy(ctx)) return;
    if (syntax != XR_BORROW_ORIGIN_EXPLICIT_SET || !origins || count <= 0)
        return;
    xfmt_write_str(ctx, " from ");
    for (int i = 0; xfmt_healthy(ctx) && (i < count); i++) {
        if (i > 0)
            xfmt_write_str(ctx, " | ");
        if (origins[i].kind == AST_BORROW_ORIGIN_RECEIVER)
            xfmt_write_str(ctx, "this");
        else if (origins[i].kind == AST_BORROW_ORIGIN_STATIC)
            xfmt_write_str(ctx, "static");
        else
            xfmt_write_str(ctx, origins[i].name ? origins[i].name : "<error>");
    }
}

/* A member writes 'fn' only after a modifier; a function always writes it. */
static bool xfmt_emit_function_modifiers(XrFmtContext *ctx, const XrFunctionModifiers *modifiers) {
    if (!modifiers) return false;
    if (xr_function_is_unsafe(modifiers)) {
        xfmt_write_str(ctx, "unsafe ");
    }
    if (xr_function_is_suspend(modifiers)) {
        xfmt_write_str(ctx, "suspend ");
    }
    if (modifiers->thread.span.line) {
        xfmt_write_str(ctx, modifiers->is_main ? "main " : "pinned ");
    }
    xfmt_write_str(ctx, "fn ");
    return true;
}

static void emit_extern_qualifiers(XrFmtContext *ctx, const FunctionDeclNode *fn, bool behind) {
    XrWordOrder order = fn->extern_order;
    for (uint32_t flag; (flag = xr_word_order_take(&order)) != 0;) {
        const char *word = NULL;
        if (flag == XR_EXTERN_REENTERS || flag == XR_EXTERN_BLOCKS) {
            if (behind) word = flag == XR_EXTERN_BLOCKS ? " blocks" : " reenters";
        } else if (!behind) {
            word = flag == XR_EXTERN_MAIN ? "main " : flag == XR_EXTERN_PINNED ? "pinned " : "safe ";
        }
        xfmt_write_str(ctx, word);
    }
}

XR_FUNC void xfmt_emit_function_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    FunctionDeclNode *fn = &node->as.function_decl;
    xfmt_emit_attributes(ctx, fn->attributes, fn->attr_count);
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");
    emit_extern_qualifiers(ctx, fn, false);
    if (!xfmt_emit_function_modifiers(ctx, fn->modifiers)) xfmt_write_str(ctx, "fn ");
    xfmt_write_str(ctx, fn->name);
    xfmt_emit_generic_params(ctx, fn->type_params, fn->type_param_count);

    int pattern_count = 0;
    xfmt_write_char(ctx, '(');
    for (int i = 0; xfmt_healthy(ctx) && (i < fn->param_count); i++) {
        if (i > 0)
            xfmt_write_str(ctx, ", ");
        xfmt_emit_param(ctx, fn->params[i]);
        pattern_count += fn->params[i]->written_pattern != NULL;
    }
    xfmt_write_char(ctx, ')');

    xfmt_emit_throws_clause(ctx, &fn->throws_clause);
    if (fn->return_type) {
        xfmt_write_str(ctx, " -> ");
        xfmt_emit_type(ctx, fn->return_type);
        xfmt_emit_borrow_origins(ctx, fn->borrow_origin_syntax, fn->borrow_origins,
                                 fn->borrow_origin_count);
    }
    xfmt_emit_where(ctx, fn->where.items, fn->where.count);
    emit_extern_qualifiers(ctx, fn, true);
    if (fn->body) {
        /* The body begins with one binding for each pattern of a parameter. */
        AstNode body = *fn->body;
        XR_CHECK(body.type == AST_BLOCK && body.as.block.count >= pattern_count,
                 "a function body with the bindings of its parameters");
        if (pattern_count) body.as.block.statements += pattern_count;
        body.as.block.count -= pattern_count;
        xfmt_write_space(ctx);
        xfmt_emit_block(ctx, &body);
    }
    xfmt_write_newline(ctx);
}

XR_FUNC int xfmt_emit_extern_block(XrFmtContext *ctx, AstNode *const *statements, int count) {
    int written = 0;
    xfmt_write_indent(ctx);
    if (statements[0]->as.function_decl.extern_flags & XR_EXTERN_UNSAFE_BLOCK) xfmt_write_str(ctx, "unsafe ");
    xfmt_write_str(ctx, "extern ");
    xfmt_emit_literal(ctx);
    xfmt_write_str(ctx, " {");
    xfmt_write_newline(ctx);
    ctx->indent_level++;
    do {
        xfmt_emit_function_decl(ctx, statements[written++]);
    } while (written < count && statements[written]->type == AST_FUNCTION_DECL &&
             statements[written]->as.function_decl.shares_extern_block);
    ctx->indent_level--;
    xfmt_write_indent(ctx);
    xfmt_write_char(ctx, '}');
    xfmt_write_newline(ctx);
    return written;
}

/* Width of the modifiers and the name in front of the `:` of a field. */
static int field_prefix_width(XrFmtContext *ctx, const FieldDeclNode *field) {
    int width = (int) xfmt_length(ctx, field->name);
    if (field->is_private)
        width += 8;  // "private "
    if (field->is_protected)
        width += 10;  // "protected "
    if (field->is_static)
        width += 7;  // "static "
    if (field->is_const)
        width += 6;  // "const "
    if (field->is_weak)
        width += 5;  // "weak "
    if (field->is_unsafe)
        width += 7;  // "unsafe "
    return width;
}

/* `align_width` is the column of the `:` when the fields are aligned, or 0. */
static void emit_field(XrFmtContext *ctx, const FieldDeclNode *f, int align_width) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    if (f->is_private)
        xfmt_write_str(ctx, "private ");
    if (f->is_protected)
        xfmt_write_str(ctx, "protected ");
    if (f->is_static)
        xfmt_write_str(ctx, "static ");
    if (f->is_const)
        xfmt_write_str(ctx, "const ");
    if (f->is_weak)
        xfmt_write_str(ctx, "weak ");
    if (f->is_unsafe)
        xfmt_write_str(ctx, "unsafe ");
    xfmt_write_str(ctx, f->name);
    if (f->field_type) {
        for (int pad = field_prefix_width(ctx, f); xfmt_healthy(ctx) && pad < align_width; pad++)
            xfmt_write_char(ctx, ' ');
        xfmt_write_str(ctx, ": ");
        if (f->is_flexible)
            xfmt_write_str(ctx, "flex ");
        xfmt_emit_type(ctx, f->field_type);
    }
    if (f->initializer) {
        xfmt_write_str(ctx, " = ");
        xfmt_emit_expression(ctx, f->initializer);
    }
    xfmt_write_newline(ctx);
}

static void emit_method(XrFmtContext *ctx, const MethodDeclNode *m) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_emit_attributes(ctx, m->attributes, m->attr_count);
    xfmt_write_indent(ctx);
    if (m->is_private)
        xfmt_write_str(ctx, "private ");
    if (m->is_protected)
        xfmt_write_str(ctx, "protected ");
    if (m->is_override)
        xfmt_write_str(ctx, "override ");
    if (m->operator_kind)
        xfmt_write_str(ctx, "operator ");
    else if (m->is_static)
        xfmt_write_str(ctx, "static ");
    else if (!m->is_constructor && m->receiver_mode == XR_PARAM_REF)
        xfmt_write_str(ctx, "ref ");
    xfmt_emit_function_modifiers(ctx, m->modifiers);
    bool is_init = m->is_constructor || m->is_static_constructor;
    xfmt_write_str(ctx, is_init ? XR_INIT_MEMBER_NAME : m->name);
    xfmt_emit_generic_params(ctx, m->type_params, m->type_param_count);

    xfmt_write_char(ctx, '(');
    for (int j = 0; xfmt_healthy(ctx) && (j < m->param_count); j++) {
        if (j > 0)
            xfmt_write_str(ctx, ", ");
        xfmt_emit_param(ctx, m->params[j]);
    }
    xfmt_write_char(ctx, ')');

    xfmt_emit_throws_clause(ctx, &m->throws_clause);
    if (m->return_type) {
        xfmt_write_str(ctx, " -> ");
        xfmt_emit_type(ctx, m->return_type);
        xfmt_emit_borrow_origins(ctx, m->borrow_origin_syntax, m->borrow_origins,
                                 m->borrow_origin_count);
    }

    xfmt_emit_where(ctx, m->conditions, m->condition_count);
    if (m->body) {
        xfmt_write_space(ctx);
        xfmt_emit_block(ctx, m->body);
        xfmt_write_newline(ctx);
    }
}

static void emit_type_list(XrFmtContext *ctx, const char *word, XrTypeRef **types, int count) {
    for (int i = 0; xfmt_healthy(ctx) && i < count; i++) {
        xfmt_write_str(ctx, i > 0 ? ", " : word);
        xfmt_emit_type(ctx, types[i]);
    }
}

static void emit_class_header(XrFmtContext *ctx, const AstNode *node, const ClassDeclNode *cls) {
    bool is_struct = node->type == AST_STRUCT_DECL;
    bool is_union = node->type == AST_UNION_DECL;
    xfmt_emit_attributes(ctx, cls->attributes, cls->attr_count);
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");
    if (!is_struct && !is_union && cls->is_open)
        xfmt_write_str(ctx, "open ");
    if (is_struct && cls->is_move_only)
        xfmt_write_str(ctx, "move ");
    if (is_struct && cls->is_packed)
        xfmt_write_str(ctx, "packed ");
    xfmt_write_str(ctx, is_union ? "union " : is_struct ? "struct " : "class ");
    xfmt_write_str(ctx, cls->name);
    if (!is_union)
        xfmt_emit_generic_params(ctx, cls->type_params, cls->type_param_count);
    if ((is_struct || is_union) && cls->explicit_align != 0) {
        xfmt_write_str(ctx, " align(");
        xfmt_emit_literal(ctx);
        xfmt_write_char(ctx, ')');
    }

    if (!is_struct && !is_union && cls->super_name) {
        xfmt_write_str(ctx, " extends ");
        if (cls->super_module) {
            xfmt_write_str(ctx, cls->super_module);
            xfmt_write_char(ctx, '.');
        }
        xfmt_write_str(ctx, cls->super_name);
    }

    if (!is_union)
        emit_type_list(ctx, " implements ", cls->interfaces, cls->interface_count);
    xfmt_emit_where(ctx, cls->where.items, cls->where.count);
    xfmt_write_str(ctx, " {");
    xfmt_write_newline(ctx);
}

static bool stands_before(const AstNode *a, const AstNode *b) {
    return a->line != b->line ? a->line < b->line : a->column < b->column;
}

XR_FUNC void xfmt_emit_class_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    XR_CHECK(node, "a declaration to format");
    ClassDeclNode *cls = node->type == AST_UNION_DECL    ? &node->as.union_decl
                         : node->type == AST_STRUCT_DECL ? &node->as.struct_decl
                                                         : &node->as.class_decl;
    emit_class_header(ctx, node, cls);
    ctx->indent_level++;

    // When alignment is enabled, the `:` of every field with a type lands at
    // the same column. Fields without a type have no `:` and do not take part.
    int align_width = 0;
    if (ctx->config && ctx->config->align_struct_fields && cls->field_count > 1) {
        for (int i = 0; xfmt_healthy(ctx) && (i < cls->field_count); i++) {
            FieldDeclNode *f = &cls->fields[i]->as.field_decl;
            int width = f->field_type ? field_prefix_width(ctx, f) : 0;
            if (width > align_width)
                align_width = width;
        }
    }

    /* The tree keeps fields and methods apart. Members stay in the order of
     * the source, so a comment that introduces some of them stays in place. */
    int field = 0, method = 0;
    int method_count = node->type == AST_UNION_DECL ? 0 : cls->method_count;
    while (xfmt_healthy(ctx) && (field < cls->field_count || method < method_count)) {
        bool is_method = field == cls->field_count ||
            (method < method_count && stands_before(cls->methods[method], cls->fields[field]));
        if (method > 0 || (is_method && field > 0))
            xfmt_write_newline(ctx);
        if (is_method) {
            emit_method(ctx, &cls->methods[method++]->as.method_decl);
            continue;
        }
        do {
            emit_field(ctx, &cls->fields[field++]->as.field_decl, align_width);
        } while (xfmt_healthy(ctx) && field < cls->field_count &&
                 (method == method_count || !stands_before(cls->methods[method], cls->fields[field])));
    }

    ctx->indent_level--;
    xfmt_write_indent(ctx);
    xfmt_write_char(ctx, '}');
    xfmt_write_newline(ctx);
}

XR_FUNC void xfmt_emit_interface_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    InterfaceDeclNode *iface = &node->as.interface_decl;

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");
    xfmt_write_str(ctx, "interface ");
    xfmt_write_str(ctx, iface->name);
    xfmt_emit_generic_params(ctx, iface->type_params, iface->type_param_count);

    emit_type_list(ctx, " extends ", iface->extends, iface->extends_count);
    xfmt_emit_where(ctx, iface->where.items, iface->where.count);
    xfmt_write_str(ctx, " {");
    xfmt_write_newline(ctx);
    ctx->indent_level++;

    // Same alignment rule as class fields: pad `(const )?name` so that every
    // `:` of a typed property lines up. Properties without a type are skipped.
    int max_prop_prefix = 0;
    bool align_props = ctx->config && ctx->config->align_struct_fields && iface->property_count > 1;
    if (align_props) {
        for (int i = 0; xfmt_healthy(ctx) && (i < iface->property_count); i++) {
            InterfacePropertyNode *p = &iface->properties[i]->as.interface_property;
            if (!p->prop_type)
                continue;
            int w = (int) xfmt_length(ctx, p->name);
            if (p->is_readonly)
                w += 6;  // "const "
            if (w > max_prop_prefix)
                max_prop_prefix = w;
        }
    }

    // Properties first, then methods — matches the canonical order class bodies
    // emit (fields before methods) and keeps parsed-order semantics stable.
    for (int i = 0; xfmt_healthy(ctx) && (i < iface->property_count); i++) {
        AstNode *prop = iface->properties[i];
        InterfacePropertyNode *p = &prop->as.interface_property;
        xfmt_write_indent(ctx);
        if (p->is_readonly)
            xfmt_write_str(ctx, "const ");
        xfmt_write_str(ctx, p->name);
        if (p->prop_type) {
            if (align_props) {
                int prefix = (int) xfmt_length(ctx, p->name);
                if (p->is_readonly)
                    prefix += 6;
                int pad = max_prop_prefix - prefix;
                for (int j = 0; xfmt_healthy(ctx) && (j < pad); j++)
                    xfmt_write_char(ctx, ' ');
            }
            xfmt_write_str(ctx, ": ");
            xfmt_emit_type(ctx, p->prop_type);
        }
        xfmt_write_newline(ctx);
    }

    for (int i = 0; xfmt_healthy(ctx) && (i < iface->method_count); i++) {
        AstNode *method = iface->methods[i];
        InterfaceMethodNode *m = &method->as.interface_method;

        xfmt_emit_attributes(ctx, m->attributes, m->attr_count);
        xfmt_write_indent(ctx);
        if (m->receiver_mode == XR_PARAM_REF)
            xfmt_write_str(ctx, "ref ");
        xfmt_emit_function_modifiers(ctx, m->modifiers);
        xfmt_write_str(ctx, m->name);
        xfmt_emit_generic_params(ctx, m->type_params, m->type_param_count);
        xfmt_write_char(ctx, '(');
        for (int j = 0; xfmt_healthy(ctx) && (j < m->param_count); j++) {
            if (j > 0)
                xfmt_write_str(ctx, ", ");
            xfmt_emit_param(ctx, m->params[j]);
        }
        xfmt_write_char(ctx, ')');
        xfmt_emit_throws_clause(ctx, &m->throws_clause);
        if (m->return_type) {
            xfmt_write_str(ctx, " -> ");
            xfmt_emit_type(ctx, m->return_type);
            xfmt_emit_borrow_origins(ctx, m->borrow_origin_syntax, m->borrow_origins,
                                     m->borrow_origin_count);
        }
        xfmt_emit_where(ctx, m->where.items, m->where.count);
        xfmt_write_newline(ctx);
    }

    ctx->indent_level--;
    xfmt_write_indent(ctx);
    xfmt_write_char(ctx, '}');
    xfmt_write_newline(ctx);
}

XR_FUNC void xfmt_emit_enum_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    EnumDeclNode *en = &node->as.enum_decl;
    xfmt_emit_attributes(ctx, en->attributes, en->attr_count);
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");
    xfmt_write_str(ctx, en->is_move_only ? "move enum " : "enum ");
    xfmt_write_str(ctx, en->name);
    xfmt_emit_generic_params(ctx, en->type_params, en->type_param_count);
    emit_type_list(ctx, " implements ", en->interfaces, en->interface_count);
    xfmt_emit_where(ctx, en->where.items, en->where.count);
    xfmt_write_str(ctx, " {");
    xfmt_write_newline(ctx);
    ctx->indent_level++;

    for (int i = 0; xfmt_healthy(ctx) && (i < en->member_count); i++) {
        AstNode *member = en->members[i];
        EnumMemberNode *m = &member->as.enum_member;

        xfmt_write_indent(ctx);
        xfmt_write_str(ctx, m->name);
        if (m->payload_count > 0) {
            xfmt_write_str(ctx, " { ");
            for (int pi = 0; xfmt_healthy(ctx) && (pi < m->payload_count); pi++) {
                if (pi > 0)
                    xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, m->payload_names[pi]);
                xfmt_write_str(ctx, ": ");
                if (m->payload_types && m->payload_types[pi])
                    xfmt_emit_type(ctx, m->payload_types[pi]);
            }
            xfmt_write_str(ctx, " }");
        }
        if (i < en->member_count - 1) {
            xfmt_write_char(ctx, ',');
        }
        xfmt_write_newline(ctx);
    }

    if (en->member_count > 0 && en->method_count > 0)
        xfmt_write_newline(ctx);
    for (int i = 0; xfmt_healthy(ctx) && (i < en->method_count); i++) {
        emit_method(ctx, &en->methods[i]->as.method_decl);
        if (i < en->method_count - 1)
            xfmt_write_newline(ctx);
    }

    ctx->indent_level--;
    xfmt_write_indent(ctx);
    xfmt_write_char(ctx, '}');
    xfmt_write_newline(ctx);
}

XR_FUNC void xfmt_emit_type_alias(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    TypeAliasNode *ta = &node->as.type_alias;

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");
    xfmt_write_str(ctx, "type ");
    xfmt_write_str(ctx, ta->name);
    xfmt_emit_generic_params(ctx, ta->type_params, ta->type_param_count);
    xfmt_write_str(ctx, " = ");

    if (ta->resolved_type) {
        xfmt_emit_type(ctx, ta->resolved_type);
        xfmt_write_newline(ctx);
        return;
    }

    xfmt_write_str(ctx, "{ ");

    for (int i = 0; xfmt_healthy(ctx) && (i < ta->field_count); i++) {
        if (i > 0)
            xfmt_write_str(ctx, ", ");
        xfmt_write_str(ctx, ta->field_names[i]);
        xfmt_write_str(ctx, ": ");
        xfmt_emit_type(ctx, ta->field_types[i]);
    }

    xfmt_write_str(ctx, " }");
    xfmt_write_newline(ctx);
}
