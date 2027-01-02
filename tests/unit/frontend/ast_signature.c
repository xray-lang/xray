/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * ast_signature.c - What one AST node says besides its children
 *
 * KEY CONCEPT:
 *   One switch over AstNodeType writes every field that is NOT an AST child.
 *   It ends in a `default:` that reports "unknown", so a comparison fails for
 *   a node type that was added without being taught here.
 */
#include "ast_signature.h"
#include "frontend/parser/xast_api.h"
#include "frontend/parser/xtype_ref.h"
#include <stdarg.h>
#include <stdio.h>

// Bounded appender: every writer below goes through this, so an overflow is
// detected once instead of at ~90 call sites.
typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} SigBuf;

static void sig_add(SigBuf *s, const char *fmt, ...) XR_PRINTF_FMT(2, 3);

static void sig_add(SigBuf *s, const char *fmt, ...) {
    if (s->overflow || s->len >= s->cap)
        return;
    va_list ap;
    va_start(ap, fmt);
    int written = vsnprintf(s->buf + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (written < 0 || (size_t) written >= s->cap - s->len) {
        s->overflow = true;
        return;
    }
    s->len += (size_t) written;
}

// NULL and "" must not collide: a dropped name is a real difference.
static void sig_name(SigBuf *s, const char *label, const char *name) {
    sig_add(s, " %s=%s", label, name ? name : "<null>");
}

static void sig_thread(SigBuf *s, const XrFunctionModifiers *modifiers) {
    if (xr_function_is_main(modifiers)) sig_add(s, " main");
    if (xr_function_is_pinned(modifiers)) sig_add(s, " pinned");
}

static void sig_type_ref(SigBuf *s, const XrTypeRef *ref) {
    if (!ref) {
        sig_add(s, "<null>");
        return;
    }
    sig_add(s, "T%u", (unsigned) ref->kind);
    if (ref->name)
        sig_add(s, ":%s", ref->name);
    if (ref->scalar_rep)
        sig_add(s, "/s%u", (unsigned) ref->scalar_rep);
    if (ref->requires_nothrow)
        sig_add(s, "/nothrow");
    if (ref->may_suspend)
        sig_add(s, "/suspend");
    if (ref->callable_thread != XR_CALLABLE_THREAD_OMITTED)
        sig_add(s, "/root%u", (unsigned) ref->callable_thread);
    if (ref->parameter_escaping)
        sig_add(s, "/escaping");
    if (ref->function_rest) sig_add(s, "/rest");
    if (ref->throws_clause.type) {
        sig_add(s, "/throws");
        sig_type_ref(s, ref->throws_clause.type);
    }
    if (ref->fixed_length)
        sig_add(s, "/len%d", ref->fixed_length);
    for (int i = 0; i < (int) ref->nchildren; i++) {
        sig_add(s, i == 0 ? "<" : ",");
        sig_type_ref(s, ref->children ? ref->children[i] : NULL);
    }
    if (ref->nchildren)
        sig_add(s, ">");
}

static void sig_params(SigBuf *s, XrParamNode **params, int count) {
    sig_add(s, " params[%d]", count);
    for (int i = 0; i < count; i++) {
        const XrParamNode *p = params ? params[i] : NULL;
        sig_add(s, " (");
        sig_add(s, "%s", p && p->name ? p->name : "<null>");
        sig_add(s, ",mode%u,rest%d,", (unsigned) (p ? p->passing_mode : 0),
                p && p->is_rest ? 1 : 0);
        sig_type_ref(s, p ? p->type : NULL);
        sig_add(s, ")");
    }
}

static void sig_attributes(SigBuf *s, XrAttribute **attrs, int count) {
    if (count <= 0)
        return;
    sig_add(s, " attrs[%d]", count);
    for (int i = 0; i < count; i++) {
        const XrAttribute *a = attrs ? attrs[i] : NULL;
        if (a && a->kind == ATTR_TEST_PANICS) {
            sig_add(s, " (k%u,p%u)", (unsigned)a->kind, (unsigned)a->panic_code);
            continue;
        }
        sig_add(s, " (k%u,t%d,d%u,%s)", (unsigned) (a ? a->kind : 0), a ? a->timeout : 0,
                (unsigned) (a ? a->flags : 0), a && a->str_arg ? a->str_arg : "");
    }
}

static void sig_generic_params(SigBuf *s, XrGenericParam **tps, int count) {
    if (count <= 0)
        return;
    sig_add(s, " tparams[%d]", count);
    for (int i = 0; i < count; i++) {
        const XrGenericParam *g = tps ? tps[i] : NULL;
        sig_add(s, " %s{", g && g->name ? g->name : "<null>");
        for (int c = 0; g && c < g->constraint_count; c++) {
            sig_add(s, c == 0 ? "" : ",");
            sig_type_ref(s, g->constraints ? g->constraints[c] : NULL);
        }
        sig_add(s, "}");
    }
}

static void sig_borrow_origins(SigBuf *s, XrBorrowOriginSyntaxState syntax,
                               const AstBorrowOriginRef *origins, int count) {
    sig_add(s, " origins[%u,%d]", (unsigned) syntax, count);
    for (int i = 0; i < count; i++) {
        const AstBorrowOriginRef *origin = origins ? &origins[i] : NULL;
        sig_add(s, " (k%u,", (unsigned) (origin ? origin->kind : 0));
        sig_name(s, "name", origin ? origin->name : NULL);
        sig_add(s, ")");
    }
}

static void sig_destructure(SigBuf *s, const XrDestructurePattern *p) {
    if (!p) {
        sig_add(s, "<null>");
        return;
    }
    sig_add(s, "P%u", (unsigned) p->type);
    switch (p->type) {
        // PATTERN_TUPLE shares the `array` union arm — positional elements,
        // different surface syntax. Reading it as `identifier` would walk a
        // count as if it were a pointer.
        case PATTERN_ARRAY:
        case PATTERN_TUPLE:
            sig_add(s, "[%d]", p->as.array.element_count);
            for (int i = 0; i < p->as.array.element_count; i++)
                sig_destructure(s, p->as.array.elements ? p->as.array.elements[i] : NULL);
            break;
        case PATTERN_SKIP:
            break;
        case PATTERN_IDENTIFIER:
            sig_name(s, "id", p->as.identifier.name);
            sig_add(s, ":");
            sig_type_ref(s, p->as.identifier.type);
            break;
        default:
            // Fail-closed: an unrecognised pattern kind must not be read
            // through an arbitrary union arm.
            sig_add(s, "<unknown-pattern>");
            break;
    }
}

// Returns false only for an unrecognised node type.
static bool write_payload(const AstNode *n, SigBuf *s) {
    switch (n->type) {
        /* ---- Literals: the value IS the payload ---- */
        case AST_LITERAL_INT:
        case AST_LITERAL_DURATION:
            sig_add(s, " bits=%llu ovf=%d", (unsigned long long) n->as.literal.int_bits,
                    n->as.literal.int_overflows_i64 ? 1 : 0);
            return true;
        case AST_LITERAL_FLOAT:
            sig_add(s, " f=%.17g", n->as.literal.raw_value.float_val);
            if (n->as.literal.decimal_text) sig_name(s, "decimal", n->as.literal.decimal_text);
            return true;
        case AST_LITERAL_STRING:
            sig_add(s, " str[%zu]=", n->as.literal.string_length);
            if (!n->as.literal.raw_value.string_val) sig_add(s, "<null>");
            else for (size_t i = 0; i < n->as.literal.string_length && !s->overflow; ++i)
                sig_add(s, "%02x", (unsigned) (unsigned char) n->as.literal.raw_value.string_val[i]);
            sig_add(s, " esc=%u form=%u chunk=%d", (unsigned) n->as.literal.escape_mode,
                    (unsigned) n->as.literal.source_form, n->as.literal.is_template_chunk ? 1 : 0);
            return true;
        case AST_LITERAL_RUNE:
            sig_add(s, " rune=%u", (unsigned) n->as.literal.raw_value.rune_val);
            return true;
        case AST_LITERAL_REGEX:
            sig_name(s, "pat", n->as.literal.raw_value.regex_pattern);
            return true;
        case AST_LITERAL_NULL:
        case AST_LITERAL_TRUE:
        case AST_LITERAL_FALSE:
        case AST_THIS_EXPR:
        case AST_PATTERN_WILDCARD:
            return true;
        case AST_FIXED_BYTES_LITERAL:
            sig_add(s, " bytes=%zu nul=%d esc=%u form=%u", n->as.fixed_bytes_literal.payload_length,
                    n->as.fixed_bytes_literal.append_nul ? 1 : 0,
                    (unsigned) n->as.fixed_bytes_literal.escape_mode,
                    (unsigned) n->as.fixed_bytes_literal.source_form);
            for (size_t i = 0; i < n->as.fixed_bytes_literal.payload_length; i++)
                sig_add(s, "%02x",
                        n->as.fixed_bytes_literal.payload ? n->as.fixed_bytes_literal.payload[i]
                                                          : 0);
            return true;

        /* ---- Operator shapes: the node type already carries the operator ---- */
        case AST_BINARY_ADD:
        case AST_BINARY_SUB:
        case AST_BINARY_MUL:
        case AST_BINARY_DIV:
        case AST_BINARY_MOD:
        case AST_BINARY_BAND:
        case AST_BINARY_BOR:
        case AST_BINARY_BXOR:
        case AST_BINARY_LSHIFT:
        case AST_BINARY_RSHIFT:
        case AST_BINARY_EQ:
        case AST_BINARY_NE:
        case AST_BINARY_LT:
        case AST_BINARY_LE:
        case AST_BINARY_GT:
        case AST_BINARY_GE:
        case AST_BINARY_AND:
        case AST_BINARY_OR:
        case AST_NULLISH_COALESCE:
        case AST_UNARY_NEG:
        case AST_UNARY_NOT:
        case AST_UNARY_BNOT:
        case AST_COPY_EXPR:
        case AST_FORCE_UNWRAP:
        case AST_GROUPING:
        case AST_EXPR_STMT:
        case AST_DISCARD_STMT:
        case AST_SPREAD_EXPR:
        case AST_COMPTIME_EXPR:
        case AST_MOVE_EXPR:
        case AST_UNSAFE_EXPR:
        case AST_THROW_STMT:
        case AST_DEFER_STMT:
        case AST_YIELD_STMT:
        case AST_CHANNEL_NEW:
        case AST_PATTERN_LITERAL:
        case AST_TERNARY:
        case AST_INDEX_GET:
        case AST_INDEX_SET:
        case AST_SLICE_EXPR:
            return true;
        case AST_PROGRAM:
            if (n->as.program.entry_main.line) sig_add(s, " entry=main");
            return true;

        case AST_VARIABLE:
            sig_name(s, "name", n->as.variable.name);
            return true;
        case AST_BLOCK:
            return true;
        case AST_RETURN_STMT:
            sig_add(s, " n=%d", n->as.return_stmt.value_count);
            return true;

        case AST_VAR_DECL:
        case AST_CONST_DECL:
            sig_name(s, "name", n->as.var_decl.name);
            sig_add(s, " const=%d", n->as.var_decl.is_const ? 1 : 0);
            if (n->as.var_decl.borrows)
                sig_add(s, " ref");
            if (n->as.var_decl.shares_var)
                sig_add(s, " shared");
            sig_attributes(s, n->as.var_decl.attributes, n->as.var_decl.attr_count);
            return true;
        case AST_ASSIGNMENT:
            sig_name(s, "name", n->as.assignment.name);
            return true;
        case AST_COMPOUND_ASSIGNMENT:
            sig_name(s, "name", n->as.compound_assignment.name);
            sig_add(s, " op=%d", (int) n->as.compound_assignment.op);
            return true;
        case AST_INC:
            sig_name(s, "name", n->as.inc.name);
            return true;
        case AST_DEC:
            sig_name(s, "name", n->as.dec.name);
            return true;
        case AST_DESTRUCTURE_DECL:
            sig_add(s, " const=%d ", n->as.destructure_decl.is_const ? 1 : 0);
            sig_destructure(s, n->as.destructure_decl.pattern);
            return true;
        case AST_DESTRUCTURE_ASSIGN:
            sig_add(s, " ");
            sig_destructure(s, n->as.destructure_assign.pattern);
            return true;

        case AST_IF_STMT:
            return true;
        case AST_WHILE_STMT:
            sig_name(s, "label", n->as.while_stmt.label);
            return true;
        case AST_FOR_STMT:
            sig_name(s, "label", n->as.for_stmt.label);
            return true;
        case AST_FOR_IN_STMT:
            sig_name(s, "label", n->as.for_in_stmt.label);
            sig_name(s, "item", n->as.for_in_stmt.item_name);
            sig_name(s, "value", n->as.for_in_stmt.value_name);
            sig_add(s, " kv=%d", n->as.for_in_stmt.is_keyvalue ? 1 : 0);
            sig_add(s, " tuple=%d", n->as.for_in_stmt.is_tuple_head ? 1 : 0);
            return true;
        case AST_BREAK_STMT:
            sig_name(s, "label", n->as.break_stmt.label);
            return true;
        case AST_CONTINUE_STMT:
            sig_name(s, "label", n->as.continue_stmt.label);
            return true;

        case AST_TRY_EXPR:
            sig_add(s, " mode=%u", (unsigned) n->as.try_expr.mode);
            return true;
        case AST_TRY_CATCH:
            sig_add(s, " catches=%d", n->as.try_catch.catch_count);
            for (int i = 0; i < n->as.try_catch.catch_count; i++) {
                const XrCatchClause *c =
                    n->as.try_catch.catch_clauses ? n->as.try_catch.catch_clauses[i] : NULL;
                sig_name(s, "var", c ? c->var_name : NULL);
                if (c && c->forbidden_header) sig_add(s, " invalid-header");
            }
            return true;

        case AST_FUNCTION_REF:
            sig_add(s, " targs=%d", n->as.function_ref.type_arg_count);
            for (int i = 0; i < n->as.function_ref.type_arg_count; ++i)
                sig_type_ref(s, n->as.function_ref.type_args[i]);
            return true;
        case AST_CALL_EXPR:
            sig_add(s, " args=%d targs=%d", n->as.call_expr.arg_count,
                    n->as.call_expr.type_arg_count);
            for (int i = 0; i < n->as.call_expr.arg_count; i++)
                sig_add(s, " a%u",
                        (unsigned) (n->as.call_expr.arg_accesses ? n->as.call_expr.arg_accesses[i]
                                                                 : 0));
            if (n->as.call_expr.arg_labels) {
                for (int i = 0; i < n->as.call_expr.arg_count; ++i)
                    sig_name(s, "label", n->as.call_expr.arg_labels[i].name);
            }
            return true;
        case AST_NEW_EXPR:
            sig_name(s, "module", n->as.new_expr.module_name);
            sig_name(s, "class", n->as.new_expr.class_name);
            sig_add(s, " args=%d ns=%d", n->as.new_expr.arg_count,
                    n->as.new_expr.is_type_namespace ? 1 : 0);
            if (n->as.new_expr.arg_labels) {
                for (int i = 0; i < n->as.new_expr.arg_count; ++i)
                    sig_name(s, "label", n->as.new_expr.arg_labels[i].name);
            }
            return true;
        case AST_SUPER_CALL:
            sig_name(s, "method", n->as.super_call.method_name);
            sig_add(s, " args=%d", n->as.super_call.arg_count);
            if (n->as.super_call.arg_labels) {
                for (int i = 0; i < n->as.super_call.arg_count; ++i)
                    sig_name(s, "label", n->as.super_call.arg_labels[i].name);
            }
            return true;
        case AST_MEMBER_ACCESS:
            sig_name(s, "name", n->as.member_access.name);
            return true;
        case AST_ENUM_CONSTRUCT:
            sig_add(s, " fields=%d", n->as.enum_construct.field_count);
            for (int i = 0; i < n->as.enum_construct.field_count; i++)
                sig_name(s, "f",
                         n->as.enum_construct.field_names ? n->as.enum_construct.field_names[i]
                                                          : NULL);
            return true;
        case AST_MEMBER_SET:
            sig_name(s, "member", n->as.member_set.member);
            return true;
        case AST_ARRAY_LITERAL:
            sig_add(s, " n=%d repeat=%d", n->as.array_literal.count,
                    n->as.array_literal.is_repeat ? 1 : 0);
            return true;
        case AST_TUPLE_LITERAL:
            sig_add(s, " n=%d", n->as.tuple_literal.count);
            return true;
        case AST_MAP_LITERAL:
            sig_add(s, " n=%d", n->as.map_literal.count);
            return true;
        case AST_STRUCT_LITERAL:
            sig_name(s, "struct", n->as.struct_literal.struct_name);
            sig_add(s, " fields=%d", n->as.struct_literal.field_count);
            for (int i = 0; i < n->as.struct_literal.field_count; i++)
                sig_name(s, "f",
                         n->as.struct_literal.field_names ? n->as.struct_literal.field_names[i]
                                                          : NULL);
            return true;
        case AST_TEMPLATE_STRING:
            sig_add(s, " parts=%d esc=%u form=%u", n->as.template_str.part_count,
                    (unsigned) n->as.template_str.escape_mode,
                    (unsigned) n->as.template_str.source_form);
            return true;
        case AST_OPTIONAL_CHAIN:
            sig_name(s, "name", n->as.optional_chain.name);
            sig_add(s, " kind=%d", n->as.optional_chain.chain_type);
            return true;
        case AST_RANGE:
            sig_add(s, " inclusive=%d", n->as.range.inclusive_end ? 1 : 0);
            return true;
        case AST_IS_EXPR:
            return true;
        case AST_AS_EXPR:
            sig_add(s, " safe=%d", n->as.as_expr.is_safe ? 1 : 0);
            return true;

        case AST_FUNCTION_DECL:
        case AST_FUNCTION_EXPR:
            sig_name(s, "name", n->as.function_decl.name);
            if (xr_function_is_unsafe(n->as.function_decl.modifiers)) sig_add(s, " unsafe");
            if (xr_function_is_suspend(n->as.function_decl.modifiers)) sig_add(s, " suspend");
            sig_thread(s, n->as.function_decl.modifiers);
            if (n->as.function_decl.throws_clause.type) {
                sig_add(s, " throws");
                sig_type_ref(s, n->as.function_decl.throws_clause.type);
            }
            sig_add(s, " extern=%d req=%d", n->as.function_decl.is_extern ? 1 : 0,
                    n->as.function_decl.required_count);
            sig_name(s, "abi", n->as.function_decl.extern_abi);
            if (n->as.function_decl.extern_flags)
                sig_add(s, " foreign=%u", (unsigned)n->as.function_decl.extern_flags);
            sig_add(s, " exported=%d", n->is_exported ? 1 : 0);
            sig_params(s, n->as.function_decl.params, n->as.function_decl.param_count);
            sig_generic_params(s, n->as.function_decl.type_params,
                               n->as.function_decl.type_param_count);
            sig_borrow_origins(s, n->as.function_decl.borrow_origin_syntax,
                               n->as.function_decl.borrow_origins,
                               n->as.function_decl.borrow_origin_count);
            sig_attributes(s, n->as.function_decl.attributes, n->as.function_decl.attr_count);
            return true;
        case AST_CLASS_DECL:
        case AST_STRUCT_DECL:
        case AST_UNION_DECL:
            sig_name(s, "name", n->as.class_decl.name);
            sig_name(s, "super", n->as.class_decl.super_name);
            sig_name(s, "supermod", n->as.class_decl.super_module);
            sig_add(s, " open=%d packed=%d move=%d align=%u exported=%d",
                    n->as.class_decl.is_open ? 1 : 0, n->as.class_decl.is_packed ? 1 : 0,
                    n->as.class_decl.is_move_only ? 1 : 0,
                    (unsigned) n->as.class_decl.explicit_align, n->is_exported ? 1 : 0);
            sig_generic_params(s, n->as.class_decl.type_params, n->as.class_decl.type_param_count);
            sig_attributes(s, n->as.class_decl.attributes, n->as.class_decl.attr_count);
            return true;
        case AST_FIELD_DECL:
            sig_name(s, "name", n->as.field_decl.name);
            sig_add(s, " priv=%d prot=%d static=%d const=%d flex=%d unsafe=%d",
                    n->as.field_decl.is_private ? 1 : 0, n->as.field_decl.is_protected ? 1 : 0,
                    n->as.field_decl.is_static ? 1 : 0,
                    n->as.field_decl.is_const ? 1 : 0, n->as.field_decl.is_flexible ? 1 : 0,
                    n->as.field_decl.is_unsafe ? 1 : 0);
            return true;
        case AST_METHOD_DECL:
            sig_name(s, "name", n->as.method_decl.name);
            if (xr_function_is_unsafe(n->as.method_decl.modifiers)) sig_add(s, " unsafe");
            if (xr_function_is_suspend(n->as.method_decl.modifiers)) sig_add(s, " suspend");
            sig_thread(s, n->as.method_decl.modifiers);
            if (n->as.method_decl.throws_clause.type) {
                sig_add(s, " throws");
                sig_type_ref(s, n->as.method_decl.throws_clause.type);
            }
            sig_add(s,
                    " ctor=%d static=%d priv=%d prot=%d get=%d set=%d sctor=%d var=%d"
                    " req=%d recv=%u override=%d",
                    n->as.method_decl.is_constructor ? 1 : 0, n->as.method_decl.is_static ? 1 : 0,
                    n->as.method_decl.is_private ? 1 : 0, n->as.method_decl.is_protected ? 1 : 0,
                    n->as.method_decl.is_getter ? 1 : 0, n->as.method_decl.is_setter ? 1 : 0,
                    n->as.method_decl.is_static_constructor ? 1 : 0,
                    n->as.method_decl.is_variadic ? 1 : 0, n->as.method_decl.required_count,
                    (unsigned) n->as.method_decl.receiver_mode,
                    n->as.method_decl.is_override ? 1 : 0);
            sig_params(s, n->as.method_decl.params, n->as.method_decl.param_count);
            sig_generic_params(s, n->as.method_decl.type_params,
                               n->as.method_decl.type_param_count);
            sig_add(s, " conditions:");
            sig_generic_params(s, n->as.method_decl.conditions, n->as.method_decl.condition_count);
            sig_borrow_origins(s, n->as.method_decl.borrow_origin_syntax,
                               n->as.method_decl.borrow_origins,
                               n->as.method_decl.borrow_origin_count);
            sig_attributes(s, n->as.method_decl.attributes, n->as.method_decl.attr_count);
            return true;
        case AST_INTERFACE_DECL:
            sig_name(s, "name", n->as.interface_decl.name);
            sig_add(s, " exported=%d", n->is_exported ? 1 : 0);
            sig_generic_params(s, n->as.interface_decl.type_params,
                               n->as.interface_decl.type_param_count);
            return true;
        case AST_INTERFACE_METHOD:
            sig_name(s, "name", n->as.interface_method.name);
            if (xr_function_is_suspend(n->as.interface_method.modifiers)) sig_add(s, " suspend");
            sig_thread(s, n->as.interface_method.modifiers);
            if (n->as.interface_method.throws_clause.type) {
                sig_add(s, " throws");
                sig_type_ref(s, n->as.interface_method.throws_clause.type);
            }
            sig_add(s, " recv=%u", (unsigned) n->as.interface_method.receiver_mode);
            sig_params(s, n->as.interface_method.params, n->as.interface_method.param_count);
            sig_generic_params(s, n->as.interface_method.type_params,
                               n->as.interface_method.type_param_count);
            sig_borrow_origins(s, n->as.interface_method.borrow_origin_syntax,
                               n->as.interface_method.borrow_origins,
                               n->as.interface_method.borrow_origin_count);
            sig_attributes(s, n->as.interface_method.attributes, n->as.interface_method.attr_count);
            return true;

        case AST_ENUM_DECL:
            sig_name(s, "name", n->as.enum_decl.name);
            sig_add(s, " move=%d exported=%d", n->as.enum_decl.is_move_only ? 1 : 0, n->is_exported ? 1 : 0);
            sig_generic_params(s, n->as.enum_decl.type_params, n->as.enum_decl.type_param_count);
            sig_attributes(s, n->as.enum_decl.attributes, n->as.enum_decl.attr_count);
            return true;
        case AST_ENUM_MEMBER:
            sig_name(s, "name", n->as.enum_member.name);
            sig_add(s, " payload=%d", n->as.enum_member.payload_count);
            for (int i = 0; i < n->as.enum_member.payload_count; i++)
                sig_name(s, "p",
                         n->as.enum_member.payload_names ? n->as.enum_member.payload_names[i]
                                                         : NULL);
            return true;

        case AST_IMPORT_STMT:
            sig_name(s, "module", n->as.import_stmt.module_name);
            sig_name(s, "alias", n->as.import_stmt.alias);
            sig_add(s, " quoted=%d members=%d", n->as.import_stmt.is_quoted ? 1 : 0,
                    n->as.import_stmt.member_count);
            for (int i = 0; i < n->as.import_stmt.member_count; i++) {
                sig_name(s, "m",
                         n->as.import_stmt.members ? n->as.import_stmt.members[i].name : NULL);
                sig_name(s, "as",
                         n->as.import_stmt.members ? n->as.import_stmt.members[i].alias : NULL);
            }
            return true;
        case AST_EXPORT_STMT:
            sig_name(s, "from", n->as.export_stmt.from_path);
            sig_add(s, " quoted=%d all=%d n=%d", n->as.export_stmt.from_is_quoted ? 1 : 0,
                    n->as.export_stmt.is_reexport_all ? 1 : 0, n->as.export_stmt.reexport_count);
            for (int i = 0; i < n->as.export_stmt.reexport_count; i++) {
                sig_name(s, "m",
                         n->as.export_stmt.reexport_members
                             ? n->as.export_stmt.reexport_members[i].name
                             : NULL);
                sig_name(s, "as",
                         n->as.export_stmt.reexport_members
                             ? n->as.export_stmt.reexport_members[i].alias
                             : NULL);
            }
            return true;
        case AST_GLOBAL_ASM:
            sig_name(s, "asm", n->as.global_asm.text);
            return true;
        case AST_TYPE_ALIAS:
            sig_name(s, "name", n->as.type_alias.name);
            sig_add(s, " fields=%d exported=%d", n->as.type_alias.field_count,
                    n->is_exported ? 1 : 0);
            for (int i = 0; i < n->as.type_alias.field_count; i++) {
                sig_name(s, "f",
                         n->as.type_alias.field_names ? n->as.type_alias.field_names[i] : NULL);
            }
            sig_generic_params(s, n->as.type_alias.type_params, n->as.type_alias.type_param_count);
            return true;

        case AST_MATCH_EXPR:
            sig_add(s, " arms=%d", n->as.match_expr.arm_count);
            return true;
        case AST_MATCH_ARM:
            return true;
        case AST_PATTERN_RANGE:
            sig_add(s, " inclusive=%d", n->as.pattern_range.inclusive_end ? 1 : 0);
            return true;
        case AST_PATTERN_MULTI:
            sig_add(s, " n=%d", n->as.pattern_multi.count);
            return true;
        case AST_PATTERN_TUPLE:
            sig_add(s, " n=%d", n->as.pattern_tuple.count);
            return true;
        case AST_PATTERN_ARRAY:
            sig_add(s, " n=%d rest=%d", n->as.pattern_array.count,
                    n->as.pattern_array.has_rest ? 1 : 0);
            sig_name(s, "restname", n->as.pattern_array.rest_name);
            return true;
        case AST_PATTERN_ADT:
            sig_add(s, " n=%d", n->as.pattern_adt.count);
            for (int i = 0; i < n->as.pattern_adt.count; i++)
                sig_name(s, "f",
                         n->as.pattern_adt.field_names ? n->as.pattern_adt.field_names[i] : NULL);
            return true;
        case AST_PATTERN_TYPE:
            sig_name(s, "bind", n->as.pattern_type.binding_name);
            return true;

        case AST_GO_EXPR:
            sig_name(s, "name", n->as.go_expr.name);
            sig_add(s, " link=%u", (unsigned) n->as.go_expr.link_mode);
            if (n->as.go_expr.main_domain) sig_add(s, " main=1");
            if (n->as.go_expr.background) sig_add(s, " background=1");
            if (n->as.go_expr.pinned) sig_add(s, " pinned=1");
            return true;
        case AST_AWAIT_EXPR:
            sig_add(s, " any=%d all=%d anysuccess=%d", n->as.await_expr.is_any ? 1 : 0,
                    n->as.await_expr.is_all ? 1 : 0, n->as.await_expr.is_any_success ? 1 : 0);
            return true;
        case AST_SELECT_STMT:
            sig_add(s, " cases=%d", n->as.select_stmt.case_count);
            return true;
        case AST_SELECT_CASE:
            sig_name(s, "var", n->as.select_case.var_name);
            sig_add(s, " send=%d default=%d timeout=%d", n->as.select_case.kind == XR_SELECT_SEND,
                    n->as.select_case.kind == XR_SELECT_DEFAULT, n->as.select_case.kind == XR_SELECT_TIMEOUT);
            if (n->as.select_case.kind == XR_SELECT_CLOSED) sig_add(s, " closed");
            return true;
        case AST_PROVIDE_BLOCK:
            sig_add(s, " bindings=%d", n->as.provide_block.count);
            return true;
        case AST_SCOPE_BLOCK:
            sig_add(s, " mode=%u", (unsigned) n->as.scope_block.scope_mode);
            return true;

        default:
            return false;
    }
}

bool ast_node_signature(const AstNode *node, char *buf, size_t buf_size) {
    if (!node || !buf || buf_size == 0)
        return false;
    SigBuf s = {.buf = buf, .cap = buf_size, .len = 0, .overflow = false};
    buf[0] = '\0';
    sig_add(&s, "%s", xr_ast_typename(node->type));
    if (!write_payload(node, &s))
        return false;
    return !s.overflow;
}
