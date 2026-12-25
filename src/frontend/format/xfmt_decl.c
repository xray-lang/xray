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

static void xfmt_emit_attribute(XrFmtContext *ctx, const XrAttribute *attr) {
    if (!xfmt_healthy(ctx)) return;
    if (!ctx || !attr)
        return;
    switch (attr->kind) {
        case ATTR_TEST:
            xfmt_write_str(ctx, "@test");
            break;
        case ATTR_TEST_SKIP:
            xfmt_write_str(ctx, "@test(skip)");
            break;
        case ATTR_TEST_TIMEOUT:
            xfmt_write_fmt(ctx, "@test(timeout: %d)", attr->timeout);
            break;
        case ATTR_TEST_PANICS:
            xfmt_write_fmt(ctx, "@test(panics: \"E%04u\")", (unsigned)attr->panic_code);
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
        case ATTR_DEPRECATED:
            xfmt_write_str(ctx, "@deprecated");
            if (attr->str_arg) {
                xfmt_write_char(ctx, '(');
                xfmt_emit_escaped_inline_string(ctx, attr->str_arg, (int) xfmt_length(ctx, attr->str_arg));
                xfmt_write_char(ctx, ')');
            }
            break;
        case ATTR_NATIVE:
            xfmt_write_str(ctx, "@native(");
            xfmt_emit_escaped_inline_string(ctx, attr->str_arg, (int) xfmt_length(ctx, attr->str_arg));
            if (attr->native_flags & XR_NATIVE_ENTRY_CTFE) xfmt_write_str(ctx, ", ctfe");
            if (attr->native_flags & XR_NATIVE_ENTRY_COUNTS_VALUES) xfmt_write_str(ctx, ", counts_values");
            if (attr->native_flags & XR_NATIVE_ENTRY_SUSPENDS) xfmt_write_str(ctx, ", suspends");
            if (attr->native_flags & XR_NATIVE_ENTRY_TARGET) xfmt_write_str(ctx, ", target");
            if (attr->native_flags & XR_NATIVE_ENTRY_MAIN) xfmt_write_str(ctx, ", main");
            if (attr->native_flags & XR_NATIVE_ENTRY_UNIMPLEMENTED) xfmt_write_str(ctx, ", unimplemented");
            if (attr->native_flags & XR_NATIVE_ENTRY_BUILTIN) xfmt_write_str(ctx, ", builtin");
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
        case ATTR_DERIVE: {
            bool first = true;
            xfmt_write_str(ctx, "@derive(");
            if (attr->derive_flags & XR_DERIVE_INSPECT) {
                xfmt_write_str(ctx, "Inspect");
                first = false;
            }
            if (attr->derive_flags & XR_DERIVE_JSON) {
                if (!first)
                    xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, "JSON");
                first = false;
            }
            if (attr->derive_flags & XR_DERIVE_EQ) {
                if (!first)
                    xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, "Eq");
                first = false;
            }
            if (attr->derive_flags & XR_DERIVE_HASH) {
                if (!first)
                    xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, "Hash");
                first = false;
            }
            if (attr->derive_flags & XR_DERIVE_CLONE) {
                if (!first)
                    xfmt_write_str(ctx, ", ");
                xfmt_write_str(ctx, "Clone");
            }
            xfmt_write_char(ctx, ')');
            break;
        }
        default:
            break;
    }
}

static void xfmt_emit_method_conditions(XrFmtContext *ctx, const MethodDeclNode *method) {
    if (!xfmt_healthy(ctx)) return;
    for (int i = 0; xfmt_healthy(ctx) && (i < method->condition_count); ++i) {
        const XrGenericParam *condition = method->conditions[i];
        xfmt_write_str(ctx, i ? ", " : " where ");
        xfmt_write_str(ctx, condition->name); xfmt_write_str(ctx, ": ");
        for (int c = 0; xfmt_healthy(ctx) && (c < condition->constraint_count); ++c) {
            if (c) xfmt_write_str(ctx, " & ");
            xfmt_emit_type(ctx, condition->constraints[c]);
        }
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

XR_FUNC void xfmt_emit_var_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    VarDeclNode *decl = &node->as.var_decl;
    xfmt_emit_attributes(ctx, decl->attributes, decl->attr_count);
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");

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
    if (param->pattern)
        xfmt_emit_pattern(ctx, param->pattern);
    else
        xfmt_write_str(ctx, param->name);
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
        xfmt_write_str(ctx, "unsafe");
        xfmt_write_inline_block_comments(ctx, modifiers->unsafe.comments);
        xfmt_write_char(ctx, ' ');
    }
    if (xr_function_is_nosuspend(modifiers)) {
        xfmt_write_str(ctx, "nosuspend");
        xfmt_write_inline_block_comments(ctx, modifiers->nosuspend.comments);
        xfmt_write_char(ctx, ' ');
    }
    xfmt_write_str(ctx, "fn ");
    return true;
}

XR_FUNC void xfmt_emit_function_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    FunctionDeclNode *fn = &node->as.function_decl;
    if (fn->is_extern && !fn->native) {
        xfmt_write_indent(ctx);
        if (fn->extern_flags & XR_EXTERN_UNSAFE_BLOCK) xfmt_write_str(ctx, "unsafe ");
        xfmt_write_str(ctx, "extern ");
        const char *abi = fn->extern_abi ? fn->extern_abi : "C";
        xfmt_emit_escaped_inline_string(ctx, abi, (int) xfmt_length(ctx, abi));
        xfmt_write_str(ctx, " {");
        xfmt_write_newline(ctx);
        ctx->indent_level++;
        xfmt_emit_attributes(ctx, fn->attributes, fn->attr_count);
    } else {
        xfmt_emit_attributes(ctx, fn->attributes, fn->attr_count);
    }
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");

    if (fn->extern_flags & XR_EXTERN_MAIN) xfmt_write_str(ctx, "main ");
    if (fn->extern_flags & XR_EXTERN_PINNED) xfmt_write_str(ctx, "pinned ");
    if (fn->extern_flags & XR_EXTERN_SAFE) xfmt_write_str(ctx, "safe ");
    if (!xfmt_emit_function_modifiers(ctx, fn->modifiers)) xfmt_write_str(ctx, "fn ");
    xfmt_write_str(ctx, fn->name);
    xfmt_emit_generic_params(ctx, fn->type_params, fn->type_param_count);

    xfmt_write_char(ctx, '(');
    for (int i = 0; xfmt_healthy(ctx) && (i < fn->param_count); i++) {
        if (i > 0)
            xfmt_write_str(ctx, ", ");
        xfmt_emit_param(ctx, fn->params[i]);
    }
    xfmt_write_char(ctx, ')');

    xfmt_emit_throws_clause(ctx, &fn->throws_clause);
    if (fn->return_type) {
        xfmt_write_str(ctx, " -> ");
        xfmt_emit_type(ctx, fn->return_type);
        xfmt_emit_borrow_origins(ctx, fn->borrow_origin_syntax, fn->borrow_origins,
                                 fn->borrow_origin_count);
    }

    if (fn->extern_flags & XR_EXTERN_REENTERS) xfmt_write_str(ctx, " reenters");
    if (fn->extern_flags & XR_EXTERN_BLOCKS) xfmt_write_str(ctx, " blocks");
    if (fn->body) {
        xfmt_write_space(ctx);
        xfmt_emit_block(ctx, fn->body);
    }
    xfmt_write_newline(ctx);
    if (fn->is_extern && !fn->native) {
        ctx->indent_level--;
        xfmt_write_indent(ctx);
        xfmt_write_char(ctx, '}');
        xfmt_write_newline(ctx);
    }
}

XR_FUNC void xfmt_emit_class_decl(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    bool is_struct = node && node->type == AST_STRUCT_DECL;
    bool is_union = node && node->type == AST_UNION_DECL;
    ClassDeclNode *cls = is_union    ? &node->as.union_decl
                         : is_struct ? &node->as.struct_decl
                                     : &node->as.class_decl;
    xfmt_emit_attributes(ctx, cls->attributes, cls->attr_count);
    xfmt_write_indent(ctx);

    if (node->is_exported)
        xfmt_write_str(ctx, "export ");
    if (!is_struct && !is_union && cls->explicit_final)
        xfmt_write_str(ctx, "final ");
    if (is_struct && cls->is_move_only)
        xfmt_write_str(ctx, "move ");
    if (is_struct && cls->is_packed)
        xfmt_write_str(ctx, "packed ");
    xfmt_write_str(ctx, is_union ? "union " : is_struct ? "struct " : "class ");
    xfmt_write_str(ctx, cls->name);
    if (!is_union)
        xfmt_emit_generic_params(ctx, cls->type_params, cls->type_param_count);
    if ((is_struct || is_union) && cls->explicit_align != 0)
        xfmt_write_fmt(ctx, " align(%u)", (unsigned) cls->explicit_align);

    if (!is_struct && !is_union && cls->super_name) {
        xfmt_write_str(ctx, " extends ");
        if (cls->super_module) {
            xfmt_write_str(ctx, cls->super_module);
            xfmt_write_char(ctx, '.');
        }
        xfmt_write_str(ctx, cls->super_name);
    }

    if (!is_union && cls->interface_count > 0) {
        xfmt_write_str(ctx, " implements ");
        for (int i = 0; xfmt_healthy(ctx) && (i < cls->interface_count); i++) {
            if (i > 0)
                xfmt_write_str(ctx, ", ");
            xfmt_emit_type(ctx, cls->interfaces[i]);
        }
    }

    xfmt_write_str(ctx, " {");
    xfmt_write_newline(ctx);
    ctx->indent_level++;

    // When alignment is enabled, compute the widest `(private )?(static )?name`
    // prefix across fields that carry a `: type` annotation; the `:` of every
    // such field then lands at the same column. Fields without a type are
    // not aligned (no `:` to align), so they don't participate.
    int max_field_prefix = 0;
    bool align_fields = ctx->config && ctx->config->align_struct_fields && cls->field_count > 1;
    if (align_fields) {
        for (int i = 0; xfmt_healthy(ctx) && (i < cls->field_count); i++) {
            FieldDeclNode *f = &cls->fields[i]->as.field_decl;
            if (!f->field_type)
                continue;
            int w = (int) xfmt_length(ctx, f->name);
            if (f->is_private)
                w += 8;  // "private "
            if (f->is_static)
                w += 7;  // "static "
            if (w > max_field_prefix)
                max_field_prefix = w;
        }
    }

    // Fields
    for (int i = 0; xfmt_healthy(ctx) && (i < cls->field_count); i++) {
        AstNode *field = cls->fields[i];
        FieldDeclNode *f = &field->as.field_decl;

        if (field->leading_comments)
            xfmt_write_leading_comments(ctx, field->leading_comments);
        xfmt_write_indent(ctx);
        if (f->is_private)
            xfmt_write_str(ctx, "private ");
        if (f->is_protected)
            xfmt_write_str(ctx, "protected ");
        if (f->is_static)
            xfmt_write_str(ctx, "static ");
        if (f->is_const)
            xfmt_write_str(ctx, "const ");
        xfmt_write_str(ctx, f->name);
        if (f->field_type) {
            if (align_fields) {
                int prefix = (int) xfmt_length(ctx, f->name);
                if (f->is_private)
                    prefix += 8;
                if (f->is_static)
                    prefix += 7;
                int pad = max_field_prefix - prefix;
                for (int j = 0; xfmt_healthy(ctx) && (j < pad); j++)
                    xfmt_write_char(ctx, ' ');
            }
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
        if (field->trailing_comments)
            xfmt_write_trailing_comment(ctx, field->trailing_comments);
    }

    if (!is_union && cls->field_count > 0 && cls->method_count > 0) {
        xfmt_write_newline(ctx);
    }

    // Methods — getter/setter pairs are emitted as property accessor syntax:
    //   propname: type { fn() { ... } fn(v: type) { ... } }
    for (int i = 0; xfmt_healthy(ctx) && (!is_union && i < cls->method_count); i++) {
        AstNode *method = cls->methods[i];
        MethodDeclNode *m = &method->as.method_decl;

        if (method->leading_comments)
            xfmt_write_leading_comments(ctx, method->leading_comments);

        // Property accessor: emit getter/setter pair in fn() block syntax
        if (m->is_getter || m->is_setter) {
            // Extract base property name (strip "get:" or "set:" prefix)
            const char *prop_name = m->name;
            if (prop_name &&
                (strncmp(prop_name, "get:", 4) == 0 || strncmp(prop_name, "set:", 4) == 0)) {
                prop_name = prop_name + 4;
            }

            if (!prop_name) {
                continue;  // Skip if property name is NULL
            }

            // Find the matching setter (if we are the getter) or skip if
            // we already emitted this property from a preceding getter
            MethodDeclNode *getter = m->is_getter ? m : NULL;
            MethodDeclNode *setter = m->is_setter ? m : NULL;
            int pair_idx = -1;

            for (int j = i + 1; xfmt_healthy(ctx) && (j < cls->method_count); j++) {
                MethodDeclNode *other = &cls->methods[j]->as.method_decl;
                if ((other->is_getter || other->is_setter) && other->name) {
                    const char *oname = other->name;
                    if (strncmp(oname, "get:", 4) == 0 || strncmp(oname, "set:", 4) == 0)
                        oname = oname + 4;
                    if (oname && xfmt_compare(ctx, oname, prop_name) == 0) {
                        if (other->is_getter)
                            getter = other;
                        if (other->is_setter)
                            setter = other;
                        pair_idx = j;
                        break;
                    }
                }
            }

            // If this is a setter and its getter already emitted it, skip
            if (m->is_setter && i > 0) {
                int already_emitted = 0;
                for (int j = 0; xfmt_healthy(ctx) && (j < i); j++) {
                    MethodDeclNode *prev = &cls->methods[j]->as.method_decl;
                    if (prev->is_getter && prev->name) {
                        const char *pname = prev->name;
                        if (strncmp(pname, "get:", 4) == 0)
                            pname = pname + 4;
                        if (xfmt_compare(ctx, pname, prop_name) == 0) {
                            already_emitted = 1;
                            break;
                        }
                    }
                }
                if (already_emitted) {
                    if (i < cls->method_count - 1)
                        xfmt_write_newline(ctx);
                    continue;
                }
            }

            xfmt_write_indent(ctx);
            if (m->is_private)
                xfmt_write_str(ctx, "private ");
            if (m->is_protected)
                xfmt_write_str(ctx, "protected ");
            if (m->is_static)
                xfmt_write_str(ctx, "static ");
            xfmt_write_str(ctx, prop_name);

            // Property type from getter return type or setter param type
            XrTypeRef *prop_type = getter ? getter->return_type : NULL;
            if (!prop_type && setter && setter->param_count > 0 && setter->params &&
                setter->params[0])
                prop_type = setter->params[0]->type;
            if (prop_type) {
                xfmt_write_str(ctx, ": ");
                xfmt_emit_type(ctx, prop_type);
            }

            xfmt_write_str(ctx, " {");
            xfmt_write_newline(ctx);
            ctx->indent_level++;

            // Emit getter fn
            if (getter && getter->body) {
                xfmt_write_indent(ctx);
                xfmt_write_str(ctx, "fn() ");
                xfmt_emit_block(ctx, getter->body);
                xfmt_write_newline(ctx);
            }

            // Emit setter fn
            if (setter && setter->body) {
                xfmt_write_indent(ctx);
                xfmt_write_str(ctx, "fn(");
                for (int j = 0; xfmt_healthy(ctx) && (j < setter->param_count); j++) {
                    if (j > 0)
                        xfmt_write_str(ctx, ", ");
                    xfmt_emit_param(ctx, setter->params[j]);
                }
                xfmt_write_str(ctx, ") ");
                xfmt_emit_block(ctx, setter->body);
                xfmt_write_newline(ctx);
            }

            ctx->indent_level--;
            xfmt_write_indent(ctx);
            xfmt_write_char(ctx, '}');
            xfmt_write_newline(ctx);
            if (method->trailing_comments)
                xfmt_write_trailing_comment(ctx, method->trailing_comments);

            // Skip the paired method index
            if (pair_idx > i) {
                // Mark it so the loop skips — swap with i+1 not feasible,
                // rely on the "already_emitted" check above for the setter
            }

            if (i < cls->method_count - 1)
                xfmt_write_newline(ctx);
            continue;
        }

        xfmt_emit_attributes(ctx, m->attributes, m->attr_count);
        xfmt_write_indent(ctx);
        if (m->is_private)
            xfmt_write_str(ctx, "private ");
        if (m->is_protected)
            xfmt_write_str(ctx, "protected ");
        if (m->is_override)
            xfmt_write_str(ctx, "override ");
        if (m->is_static)
            xfmt_write_str(ctx, "static ");
        else if (!m->is_constructor && m->receiver_mode == XR_PARAM_REF)
            xfmt_write_str(ctx, "ref ");
        else if (!m->is_constructor && m->receiver_mode == XR_PARAM_MOVE)
            xfmt_write_str(ctx, "move ");
        xfmt_emit_function_modifiers(ctx, m->modifiers);
        if (m->is_constructor || m->is_static_constructor) {
            xfmt_write_str(ctx, XR_INIT_MEMBER_NAME);
        } else if (m->is_operator && m->op_type == OPTYPE_LEN) {
            /* `operator len` is stored as `__operator_len` to keep the named
             * operator out of the ordinary member namespace; op_type carries
             * the spelling the source used. */
            xfmt_write_str(ctx, "operator len");
        } else if (m->is_operator) {
            xfmt_write_str(ctx, "operator");
            xfmt_write_str(ctx, m->name);
        } else {
            xfmt_write_str(ctx, m->name);
        }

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

        xfmt_emit_method_conditions(ctx, m);
        if (m->body) {
            xfmt_write_space(ctx);
            xfmt_emit_block(ctx, m->body);
            xfmt_write_newline(ctx);
        }
        if (method->trailing_comments)
            xfmt_write_trailing_comment(ctx, method->trailing_comments);

        if (i < cls->method_count - 1) {
            xfmt_write_newline(ctx);
        }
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

    if (iface->extends_count > 0) {
        xfmt_write_str(ctx, " extends ");
        for (int i = 0; xfmt_healthy(ctx) && (i < iface->extends_count); i++) {
            if (i > 0)
                xfmt_write_str(ctx, ", ");
            xfmt_emit_type(ctx, iface->extends[i]);
        }
    }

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
        if (prop->leading_comments)
            xfmt_write_leading_comments(ctx, prop->leading_comments);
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
        if (prop->trailing_comments)
            xfmt_write_trailing_comment(ctx, prop->trailing_comments);
    }

    for (int i = 0; xfmt_healthy(ctx) && (i < iface->method_count); i++) {
        AstNode *method = iface->methods[i];
        InterfaceMethodNode *m = &method->as.interface_method;

        if (method->leading_comments)
            xfmt_write_leading_comments(ctx, method->leading_comments);
        xfmt_emit_attributes(ctx, m->attributes, m->attr_count);
        xfmt_write_indent(ctx);
        if (m->receiver_mode == XR_PARAM_REF)
            xfmt_write_str(ctx, "ref ");
        else if (m->receiver_mode == XR_PARAM_MOVE)
            xfmt_write_str(ctx, "move ");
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
        xfmt_write_newline(ctx);
        if (method->trailing_comments)
            xfmt_write_trailing_comment(ctx, method->trailing_comments);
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
        AstNode *method = en->methods[i];
        MethodDeclNode *m = &method->as.method_decl;
        if (method->leading_comments)
            xfmt_write_leading_comments(ctx, method->leading_comments);
        xfmt_emit_attributes(ctx, m->attributes, m->attr_count);
        xfmt_write_indent(ctx);
        if (m->is_static) {
            xfmt_write_str(ctx, "static ");
        } else if (m->receiver_mode == XR_PARAM_REF) {
            xfmt_write_str(ctx, "ref ");
        } else if (m->receiver_mode == XR_PARAM_MOVE) {
            xfmt_write_str(ctx, "move ");
        }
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
        xfmt_emit_method_conditions(ctx, m);
        xfmt_write_char(ctx, ' ');
        xfmt_emit_block(ctx, m->body);
        xfmt_write_newline(ctx);
        if (method->trailing_comments)
            xfmt_write_trailing_comment(ctx, method->trailing_comments);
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
