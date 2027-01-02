/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xast_walk.c - Generic AST traversal
 *
 * KEY CONCEPT:
 *   One switch over AstNodeType names every AST child slot, in source order.
 *   It ends in a `default:` that reports "unknown", so a node type added to
 *   xast_types.h without being taught here fails loudly at the first consumer
 *   instead of being silently walked as a leaf.
 */

#include "xast_walk.h"
#include "xast_api.h"
#include "xtype_ref.h"
#include "../../base/xchecks.h"

#include <string.h>

/* ====================================================================== */
/* Child traversal                                                         */
/* ====================================================================== */

// Visit state threaded through the walk so a visitor can stop it early.
typedef struct {
    XrAstChildFn fn;
    void *user_data;
    bool stopped;
} ChildWalk;

static void emit(ChildWalk *w, AstNode *child) {
    if (w->stopped)
        return;
    if (!w->fn(child, w->user_data))
        w->stopped = true;
}

static void emit_array(ChildWalk *w, AstNode **nodes, int count) {
    for (int i = 0; i < count && !w->stopped; i++)
        emit(w, nodes ? nodes[i] : NULL);
}

// Parameter lists carry default-value expressions, which are real children.
static void emit_params(ChildWalk *w, XrParamNode **params, int count) {
    for (int i = 0; i < count && !w->stopped; i++)
        emit(w, params && params[i] ? params[i]->default_value : NULL);
}

// A fixed-array type annotation may carry a length expression.
static void emit_type_ref(ChildWalk *w, const XrTypeRef *ref) {
    if (!ref || w->stopped)
        return;
    if (ref->fixed_length_expr)
        emit(w, ref->fixed_length_expr);
    for (int i = 0; i < (int) ref->nchildren && !w->stopped; i++)
        emit_type_ref(w, ref->children ? ref->children[i] : NULL);
    emit_type_ref(w, ref->throws_clause.type);
}

static void emit_type_refs(ChildWalk *w, XrTypeRef **refs, int count) {
    for (int i = 0; i < count && !w->stopped; i++)
        emit_type_ref(w, refs ? refs[i] : NULL);
}

// Returns false only for an unrecognised node type.
static bool walk_children(const AstNode *n, ChildWalk *w) {
    switch (n->type) {
        /* ---- Leaves: no AST children ---- */
        case AST_LITERAL_INT:
        case AST_LITERAL_FLOAT:
        case AST_LITERAL_DURATION:
        case AST_LITERAL_STRING:
        case AST_LITERAL_RUNE:
        case AST_LITERAL_REGEX:
        case AST_LITERAL_NULL:
        case AST_LITERAL_TRUE:
        case AST_LITERAL_FALSE:
        case AST_FIXED_BYTES_LITERAL:
        case AST_VARIABLE:
        case AST_INC:
        case AST_DEC:
        case AST_BREAK_STMT:
        case AST_CONTINUE_STMT:
        case AST_THIS_EXPR:
        case AST_IMPORT_STMT:
        case AST_GLOBAL_ASM:
        case AST_PATTERN_WILDCARD:
            return true;

        /* ---- Unary / binary shapes ---- */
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
            emit(w, n->as.binary.left);
            emit(w, n->as.binary.right);
            return true;

        case AST_UNARY_NEG:
        case AST_UNARY_NOT:
        case AST_UNARY_BNOT:
        case AST_COPY_EXPR:
        case AST_FORCE_UNWRAP:
            emit(w, n->as.unary.operand);
            return true;

        case AST_GROUPING:
            emit(w, n->as.grouping);
            return true;
        case AST_EXPR_STMT:
        case AST_DISCARD_STMT:
            emit(w, n->as.expr_stmt);
            return true;
        case AST_SPREAD_EXPR:
            emit(w, n->as.spread_expr.expr);
            return true;
        case AST_COMPTIME_EXPR:
            emit(w, n->as.comptime_expr.expr);
            return true;
        case AST_MOVE_EXPR:
            emit(w, n->as.move_expr.expr);
            return true;
        case AST_UNSAFE_EXPR:
            emit(w, n->as.unsafe_expr.operand);
            return true;
        case AST_THROW_STMT:
            emit(w, n->as.throw_stmt.expression);
            return true;
        case AST_DEFER_STMT:
            emit(w, n->as.defer_stmt.body);
            return true;
        case AST_YIELD_STMT:
            emit(w, n->as.yield_stmt.value);
            return true;
        case AST_CHANNEL_NEW:
            emit(w, n->as.channel_new.buffer_size);
            return true;
        case AST_PATTERN_LITERAL:
            emit(w, n->as.pattern_literal.value);
            return true;

        /* ---- Statement sequences ---- */
        case AST_PROGRAM:
            emit_array(w, n->as.program.statements, n->as.program.count);
            return true;
        case AST_BLOCK:
            emit_array(w, n->as.block.statements, n->as.block.count);
            return true;
        case AST_RETURN_STMT:
            emit_array(w, n->as.return_stmt.values, n->as.return_stmt.value_count);
            return true;

        /* ---- Bindings and assignment ---- */
        case AST_VAR_DECL:
        case AST_CONST_DECL:
            emit_type_ref(w, n->as.var_decl.type_annotation);
            emit(w, n->as.var_decl.initializer);
            return true;
        case AST_ASSIGNMENT:
            emit(w, n->as.assignment.value);
            return true;
        case AST_COMPOUND_ASSIGNMENT:
            emit(w, n->as.compound_assignment.object);
            emit(w, n->as.compound_assignment.index);
            emit(w, n->as.compound_assignment.value);
            return true;
        case AST_DESTRUCTURE_DECL:
            emit_type_ref(w, n->as.destructure_decl.type_annotation);
            emit(w, n->as.destructure_decl.initializer);
            return true;
        case AST_DESTRUCTURE_ASSIGN:
            emit(w, n->as.destructure_assign.value);
            return true;

        /* ---- Control flow ---- */
        case AST_IF_STMT:
            emit(w, n->as.if_stmt.condition);
            emit(w, n->as.if_stmt.then_branch);
            emit(w, n->as.if_stmt.else_branch);
            return true;
        case AST_WHILE_STMT:
            emit(w, n->as.while_stmt.condition);
            emit(w, n->as.while_stmt.body);
            return true;
        case AST_FOR_STMT:
            emit(w, n->as.for_stmt.initializer);
            emit(w, n->as.for_stmt.condition);
            emit(w, n->as.for_stmt.increment);
            emit(w, n->as.for_stmt.body);
            return true;
        case AST_FOR_IN_STMT:
            emit_type_ref(w, n->as.for_in_stmt.item_type);
            emit(w, n->as.for_in_stmt.collection);
            emit(w, n->as.for_in_stmt.body);
            return true;

        /* ---- Exceptions ---- */
        case AST_TRY_EXPR:
            emit(w, n->as.try_expr.operand);
            return true;
        case AST_TRY_CATCH: {
            emit(w, n->as.try_catch.try_body);
            for (int i = 0; i < n->as.try_catch.catch_count && !w->stopped; i++) {
                const XrCatchClause *c =
                    n->as.try_catch.catch_clauses ? n->as.try_catch.catch_clauses[i] : NULL;
                emit_type_ref(w, c ? c->type : NULL);
                emit(w, c ? c->pattern : NULL);
                emit(w, c ? c->body : NULL);
            }
            return true;
        }

        case AST_FUNCTION_REF:
            emit(w, n->as.function_ref.callee);
            emit_type_refs(w, n->as.function_ref.type_args, n->as.function_ref.type_arg_count);
            return true;

        /* ---- Calls, access, aggregates ---- */
        case AST_CALL_EXPR:
            emit(w, n->as.call_expr.callee);
            emit_type_refs(w, n->as.call_expr.type_args, n->as.call_expr.type_arg_count);
            emit_array(w, n->as.call_expr.arguments, n->as.call_expr.arg_count);
            return true;
        case AST_NEW_EXPR:
            emit_type_refs(w, n->as.new_expr.type_args, n->as.new_expr.type_arg_count);
            emit_array(w, n->as.new_expr.arguments, n->as.new_expr.arg_count);
            return true;
        case AST_SUPER_CALL:
            emit_array(w, n->as.super_call.arguments, n->as.super_call.arg_count);
            return true;
        case AST_MEMBER_ACCESS:
            emit(w, n->as.member_access.object);
            return true;
        case AST_ENUM_CONSTRUCT:
            emit(w, n->as.enum_construct.variant_path);
            emit_array(w, n->as.enum_construct.field_values, n->as.enum_construct.field_count);
            return true;
        case AST_MEMBER_SET:
            emit(w, n->as.member_set.object);
            emit(w, n->as.member_set.value);
            return true;
        case AST_INDEX_GET:
            emit(w, n->as.index_get.array);
            emit(w, n->as.index_get.index);
            return true;
        case AST_INDEX_SET:
            emit(w, n->as.index_set.array);
            emit(w, n->as.index_set.index);
            emit(w, n->as.index_set.value);
            return true;
        case AST_SLICE_EXPR:
            emit(w, n->as.slice_expr.source);
            emit(w, n->as.slice_expr.start);
            emit(w, n->as.slice_expr.end);
            return true;
        case AST_ARRAY_LITERAL:
            emit_array(w, n->as.array_literal.elements, n->as.array_literal.count);
            emit(w, n->as.array_literal.repeat_value);
            emit(w, n->as.array_literal.repeat_count);
            return true;
        case AST_TUPLE_LITERAL:
            emit_array(w, n->as.tuple_literal.elements, n->as.tuple_literal.count);
            return true;
        case AST_MAP_LITERAL:
            for (int i = 0; i < n->as.map_literal.count && !w->stopped; i++) {
                emit(w, n->as.map_literal.keys ? n->as.map_literal.keys[i] : NULL);
                emit(w, n->as.map_literal.values ? n->as.map_literal.values[i] : NULL);
            }
            return true;
        case AST_STRUCT_LITERAL:
            emit(w, n->as.struct_literal.type_path);
            emit_type_refs(w, n->as.struct_literal.type_args, n->as.struct_literal.type_arg_count);
            emit_array(w, n->as.struct_literal.field_values, n->as.struct_literal.field_count);
            return true;
        case AST_TEMPLATE_STRING:
            emit_array(w, n->as.template_str.parts, n->as.template_str.part_count);
            return true;

        /* ---- Other operators ---- */
        case AST_TERNARY:
            emit(w, n->as.ternary.condition);
            emit(w, n->as.ternary.true_expr);
            emit(w, n->as.ternary.false_expr);
            return true;
        case AST_OPTIONAL_CHAIN:
            emit(w, n->as.optional_chain.object);
            emit(w, n->as.optional_chain.index);
            return true;
        case AST_RANGE:
            emit(w, n->as.range.start);
            emit(w, n->as.range.end);
            return true;
        case AST_IS_EXPR:
            emit(w, n->as.is_expr.expr);
            emit_type_ref(w, n->as.is_expr.type);
            return true;
        case AST_AS_EXPR:
            emit(w, n->as.as_expr.expr);
            emit_type_ref(w, n->as.as_expr.type);
            return true;

        /* ---- Functions and OOP ---- */
        case AST_FUNCTION_DECL:
        case AST_FUNCTION_EXPR:
            emit_params(w, n->as.function_decl.params, n->as.function_decl.param_count);
            emit_type_ref(w, n->as.function_decl.return_type);
            emit_type_ref(w, n->as.function_decl.throws_clause.type);
            emit(w, n->as.function_decl.body);
            return true;
        case AST_CLASS_DECL:
        case AST_STRUCT_DECL:
        case AST_UNION_DECL:
            emit_type_refs(w, n->as.class_decl.interfaces, n->as.class_decl.interface_count);
            emit_array(w, n->as.class_decl.fields, n->as.class_decl.field_count);
            emit_array(w, n->as.class_decl.methods, n->as.class_decl.method_count);
            return true;
        case AST_FIELD_DECL:
            emit_type_ref(w, n->as.field_decl.field_type);
            emit(w, n->as.field_decl.initializer);
            return true;
        case AST_METHOD_DECL:
            emit_params(w, n->as.method_decl.params, n->as.method_decl.param_count);
            emit_type_ref(w, n->as.method_decl.return_type);
            emit_type_ref(w, n->as.method_decl.throws_clause.type);
            emit_array(w, n->as.method_decl.base_args, n->as.method_decl.base_arg_count);
            emit(w, n->as.method_decl.body);
            return true;
        case AST_INTERFACE_DECL:
            emit_type_refs(w, n->as.interface_decl.extends, n->as.interface_decl.extends_count);
            emit_array(w, n->as.interface_decl.methods, n->as.interface_decl.method_count);
            return true;
        case AST_INTERFACE_METHOD:
            emit_params(w, n->as.interface_method.params, n->as.interface_method.param_count);
            emit_type_ref(w, n->as.interface_method.throws_clause.type);
            emit_type_ref(w, n->as.interface_method.return_type);
            return true;

        /* ---- Enums ---- */
        case AST_ENUM_DECL:
            emit_type_refs(w, n->as.enum_decl.interfaces, n->as.enum_decl.interface_count);
            emit_array(w, n->as.enum_decl.members, n->as.enum_decl.member_count);
            emit_array(w, n->as.enum_decl.methods, n->as.enum_decl.method_count);
            return true;
        case AST_ENUM_MEMBER:
            emit_type_refs(w, n->as.enum_member.payload_types, n->as.enum_member.payload_count);
            return true;

        /* ---- Modules ---- */
        case AST_EXPORT_STMT:
            return true;
        case AST_TYPE_ALIAS:
            emit_type_refs(w, n->as.type_alias.field_types, n->as.type_alias.field_count);
            emit_type_ref(w, n->as.type_alias.resolved_type);
            return true;

        /* ---- Match and patterns ---- */
        case AST_MATCH_EXPR:
            emit(w, n->as.match_expr.expr);
            emit_array(w, n->as.match_expr.arms, n->as.match_expr.arm_count);
            return true;
        case AST_MATCH_ARM:
            emit(w, n->as.match_arm.pattern);
            emit(w, n->as.match_arm.guard);
            emit(w, n->as.match_arm.body);
            return true;
        case AST_PATTERN_RANGE:
            emit(w, n->as.pattern_range.start);
            emit(w, n->as.pattern_range.end);
            return true;
        case AST_PATTERN_MULTI:
            emit_array(w, n->as.pattern_multi.patterns, n->as.pattern_multi.count);
            return true;
        case AST_PATTERN_TUPLE:
            emit_array(w, n->as.pattern_tuple.patterns, n->as.pattern_tuple.count);
            return true;
        case AST_PATTERN_ARRAY:
            emit(w, n->as.pattern_array.rest_binding);
            emit_array(w, n->as.pattern_array.patterns, n->as.pattern_array.count);
            return true;
        case AST_PATTERN_ADT:
            emit(w, n->as.pattern_adt.variant);
            emit_array(w, n->as.pattern_adt.patterns, n->as.pattern_adt.count);
            return true;
        case AST_PATTERN_TYPE:
            emit_type_ref(w, n->as.pattern_type.type);
            return true;

        /* ---- Coroutines ---- */
        case AST_GO_EXPR:
            emit(w, n->as.go_expr.expr);
            return true;
        case AST_AWAIT_EXPR:
            emit(w, n->as.await_expr.expr);
            emit(w, n->as.await_expr.timeout);
            emit(w, n->as.await_expr.into);
            return true;
        case AST_SELECT_STMT:
            emit_array(w, n->as.select_stmt.cases, n->as.select_stmt.case_count);
            return true;
        case AST_SELECT_CASE:
            emit(w, n->as.select_case.channel);
            emit(w, n->as.select_case.value);
            emit(w, n->as.select_case.body);
            return true;
        case AST_PROVIDE_BLOCK:
            for (int i = 0; i < n->as.provide_block.count; ++i) {
                if (n->as.provide_block.bindings[i].key) emit(w, n->as.provide_block.bindings[i].key);
                emit(w, n->as.provide_block.bindings[i].value);
            }
            emit(w, n->as.provide_block.body);
            return true;
        case AST_SCOPE_BLOCK:
            emit(w, n->as.scope_block.body);
            return true;

        default:
            return false;
    }
}

bool xr_ast_for_each_child(const AstNode *node, XrAstChildFn fn, void *user_data) {
    if (!node)
        return false;
    ChildWalk w = {.fn = fn, .user_data = user_data, .stopped = false};
    if (!walk_children(node, &w))
        return false;
    return !w.stopped;
}
