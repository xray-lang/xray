/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xfmt_stmt.c - Statement, control-flow, block, and program formatting
 *
 * KEY CONCEPT:
 *   xfmt_emit_statement() is the per-node statement dispatcher. It
 *   routes to the appropriate helper. Declarations route to xfmt_decl.c; expressions to
 *   xfmt_expr.c. xfmt_emit_program() handles top-level node-level
 *   blank-line layout.
 */

#include "xfmt_internal.h"
#include "../../base/xchecks.h"
#include "xfmt_literal.h"
#include "../../base/xmalloc.h"
#include <string.h>

// ----------------------------------------------------------------------------
// Control-flow statements
// ----------------------------------------------------------------------------

static void fmt_loop_prefix(XrFmtContext *ctx, const char *label) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    if (label) {
        xfmt_write_str(ctx, label);
        xfmt_write_str(ctx, ": ");
    }
}

static void fmt_if_stmt(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    xfmt_write_str(ctx, "if (");
    xfmt_emit_expression(ctx, node->as.if_stmt.condition);
    xfmt_write_str(ctx, ") ");
    xfmt_emit_block(ctx, node->as.if_stmt.then_branch);

    if (node->as.if_stmt.else_branch) {
        xfmt_write_str(ctx, " else ");
        if (node->as.if_stmt.else_branch->type == AST_IF_STMT) {
            ctx->line_start = 0;
            fmt_if_stmt(ctx, node->as.if_stmt.else_branch);
            return;
        } else {
            xfmt_emit_block(ctx, node->as.if_stmt.else_branch);
        }
    }
    xfmt_write_newline(ctx);
}

static void fmt_while_stmt(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    fmt_loop_prefix(ctx, node->as.while_stmt.label);
    xfmt_write_str(ctx, "while (");
    xfmt_emit_expression(ctx, node->as.while_stmt.condition);
    xfmt_write_str(ctx, ") ");
    xfmt_emit_block(ctx, node->as.while_stmt.body);
    xfmt_write_newline(ctx);
}

void xfmt_emit_unvalued(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    switch (node->type) {
        case AST_DISCARD_STMT:
            xfmt_write_str(ctx, "_ = ");
            xfmt_emit_expression(ctx, node->as.expr_stmt);
            break;
        case AST_ASSIGNMENT:
            xfmt_write_str(ctx, node->as.assignment.name);
            xfmt_write_str(ctx, " = ");
            xfmt_emit_expression(ctx, node->as.assignment.value);
            break;
        case AST_MEMBER_SET:
            xfmt_emit_expression(ctx, node->as.member_set.object);
            xfmt_write_char(ctx, '.');
            xfmt_write_str(ctx, node->as.member_set.member);
            xfmt_write_str(ctx, " = ");
            xfmt_emit_expression(ctx, node->as.member_set.value);
            break;
        case AST_INDEX_SET:
            xfmt_emit_expression(ctx, node->as.index_set.array);
            xfmt_write_char(ctx, '[');
            xfmt_emit_expression(ctx, node->as.index_set.index);
            xfmt_write_str(ctx, "] = ");
            xfmt_emit_expression(ctx, node->as.index_set.value);
            break;
        case AST_COMPOUND_ASSIGNMENT: {
            const CompoundAssignmentNode *compound = &node->as.compound_assignment;
            if (compound->object) xfmt_emit_expression(ctx, compound->object);
            if (compound->index) {
                xfmt_write_char(ctx, '[');
                xfmt_emit_expression(ctx, compound->index);
                xfmt_write_char(ctx, ']');
            } else {
                if (compound->object) xfmt_write_char(ctx, '.');
                xfmt_write_str(ctx, compound->name);
            }
            xfmt_write_space(ctx);
            xfmt_write_str(ctx, xfmt_compound_op(compound->op));
            xfmt_write_space(ctx);
            xfmt_emit_expression(ctx, compound->value);
            break;
        }
        case AST_DESTRUCTURE_ASSIGN:
            xfmt_emit_pattern(ctx, node->as.destructure_assign.pattern);
            xfmt_write_str(ctx, " = ");
            xfmt_emit_expression(ctx, node->as.destructure_assign.value);
            break;
        case AST_INC:
            xfmt_write_str(ctx, node->as.inc.name);
            xfmt_write_str(ctx, "++");
            break;
        case AST_DEC:
            xfmt_write_str(ctx, node->as.dec.name);
            xfmt_write_str(ctx, "--");
            break;
        default:
            xfmt_emit_expression(ctx, node);
            break;
    }
}

static void fmt_for_stmt(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    fmt_loop_prefix(ctx, node->as.for_stmt.label);
    xfmt_write_str(ctx, "for (");

    ForStmtNode *f = &node->as.for_stmt;
    if (f->initializer) {
        // Don't add newline for initializer
        int old_line_start = ctx->line_start;
        ctx->line_start = 0;
        if (f->initializer->type == AST_VAR_DECL || f->initializer->type == AST_CONST_DECL) {
            xfmt_emit_binding(ctx, &f->initializer->as.var_decl);
        } else {
            xfmt_emit_unvalued(ctx, f->initializer);
        }
        ctx->line_start = old_line_start;
    }
    xfmt_write_str(ctx, "; ");
    if (f->condition) {
        xfmt_emit_expression(ctx, f->condition);
    }
    xfmt_write_str(ctx, "; ");
    if (f->increment) {
        xfmt_emit_unvalued(ctx, f->increment);
    }
    xfmt_write_str(ctx, ") ");
    xfmt_emit_block(ctx, f->body);
    xfmt_write_newline(ctx);
}

static void fmt_for_in_stmt(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    fmt_loop_prefix(ctx, node->as.for_in_stmt.label);
    xfmt_write_str(ctx, "for (");

    ForInStmtNode *f = &node->as.for_in_stmt;
    AstNode body_view;
    AstNode *body = f->body;
    if (f->is_tuple_head) {
        XR_CHECK(body && body->type == AST_BLOCK && body->as.block.count > 0,
                 "tuple iteration head requires its synthesized binding");
        AstNode *binding = body->as.block.statements[0];
        XR_CHECK(binding && binding->type == AST_DESTRUCTURE_DECL,
                 "tuple iteration head requires a destructuring binding");
        xfmt_emit_pattern(ctx, binding->as.destructure_decl.pattern);
        /* Borrow a block view; never mutate the producer's AST. */
        body_view = *body;
        body_view.as.block.statements++;
        body_view.as.block.count--;
        body_view.as.block.capacity = body_view.as.block.count;
        body = &body_view;
    } else if (f->is_keyvalue) {
        xfmt_write_str(ctx, f->item_name);
        xfmt_write_str(ctx, ", ");
        xfmt_write_str(ctx, f->value_name);
    } else {
        xfmt_write_str(ctx, f->item_name);
    }

    xfmt_write_str(ctx, " in ");
    xfmt_emit_expression(ctx, f->collection);
    xfmt_write_str(ctx, ") ");
    xfmt_emit_block(ctx, body);
    xfmt_write_newline(ctx);
}

static void fmt_try_catch(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    TryCatchNode *tc = &node->as.try_catch;

    xfmt_write_str(ctx, "try ");
    xfmt_emit_block(ctx, tc->try_body);

    for (int ci = 0; xfmt_healthy(ctx) && (ci < tc->catch_count); ci++) {
        XrCatchClause *cc = tc->catch_clauses[ci];
        if (!cc)
            continue;
        xfmt_write_str(ctx, " catch");
        if (cc->forbidden_header)
            xfmt_write_str(ctx, " panic");
        if (cc->pattern) {
            xfmt_write_str(ctx, " (");
            xfmt_emit_expression(ctx, cc->pattern);
            xfmt_write_char(ctx, ')');
        } else if (cc->var_name) {
            xfmt_write_str(ctx, " (");
            xfmt_write_str(ctx, cc->var_name);
            if (cc->type) {
                xfmt_write_str(ctx, ": ");
                xfmt_emit_type(ctx, cc->type);
            }
            xfmt_write_char(ctx, ')');
        }
        xfmt_write_space(ctx);
        xfmt_emit_block(ctx, cc->body);
    }

    xfmt_write_newline(ctx);
}

static int fmt_select_case_head(XrFmtContext *ctx, SelectCaseNode *sc) {
    if (!xfmt_healthy(ctx)) return 0;
    size_t saved_len = ctx->length;
    int indent_chars =
        xfmt_indent_width(ctx);

    xfmt_write_indent(ctx);
    if (sc->kind == XR_SELECT_DEFAULT) {
        xfmt_write_char(ctx, '_');
    } else if (sc->kind == XR_SELECT_TIMEOUT) {
        xfmt_write_str(ctx, "after ");
        xfmt_emit_expression(ctx, sc->value);
    } else if (sc->kind == XR_SELECT_CLOSED) {
        xfmt_write_str(ctx, "closed ");
        xfmt_emit_expression(ctx, sc->channel);
    } else if (sc->kind == XR_SELECT_SEND) {
        xfmt_emit_expression(ctx, sc->value);
        xfmt_write_str(ctx, " to ");
        xfmt_emit_expression(ctx, sc->channel);
    } else {
        xfmt_write_str(ctx, sc->var_name);
        xfmt_write_str(ctx, " from ");
        xfmt_emit_expression(ctx, sc->channel);
    }

    for (size_t k = saved_len; xfmt_healthy(ctx) && (k < ctx->length); k++) {
        if (ctx->output[k] == '\n')
            return -1;
    }
    int width = (int) (ctx->length - saved_len) - indent_chars;
    return width < 0 ? 0 : width;
}

static void fmt_select_case_body(XrFmtContext *ctx, SelectCaseNode *sc) {
    if (sc->body->type == AST_BLOCK)
        xfmt_emit_block(ctx, sc->body);
    else
        xfmt_emit_unvalued(ctx, sc->body);
}

static void fmt_select_stmt(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    xfmt_write_indent(ctx);
    xfmt_write_str(ctx, "select {");
    xfmt_write_newline(ctx);
    ctx->indent_level++;

    SelectStmtNode *sel = &node->as.select_stmt;
    int *widths = NULL;
    int max_width = 0;
    bool align = !ctx->measuring && ctx->config->align_branch_arrows && sel->case_count > 1;
    if (align) {
        widths = xfmt_alloc_array(ctx, (size_t)sel->case_count, sizeof(int));
        if (!widths) return;
    }
    /* Measures the heads as a match does it, and writes the bodies for the
     * same reason. */
    if (align) {
        XfmtSnapshot before;
        xfmt_snapshot(ctx, &before);
        ctx->measuring = true;
        for (int i = 0; xfmt_healthy(ctx) && (i < sel->case_count); i++) {
            SelectCaseNode *sc = &sel->cases[i]->as.select_case;
            widths[i] = fmt_select_case_head(ctx, sc);
            if (widths[i] > max_width)
                max_width = widths[i];
            fmt_select_case_body(ctx, sc);
            xfmt_rollback_text(ctx, &before);
        }
        xfmt_rollback(ctx, &before);
        ctx->measuring = false;
    }

    for (int i = 0; xfmt_healthy(ctx) && (i < sel->case_count); i++) {
        AstNode *c = sel->cases[i];
        SelectCaseNode *sc = &c->as.select_case;

        int w = fmt_select_case_head(ctx, sc);
        if (align && widths && widths[i] >= 0 && w >= 0) {
            int pad = max_width - w;
            for (int j = 0; xfmt_healthy(ctx) && (j < pad); j++)
                xfmt_write_char(ctx, ' ');
        }
        xfmt_write_str(ctx, " => ");

        fmt_select_case_body(ctx, sc);
        xfmt_write_newline(ctx);
    }

    ctx->indent_level--;
    xfmt_write_indent(ctx);
    xfmt_write_char(ctx, '}');
    xfmt_write_newline(ctx);
    if (widths)
        xr_compile_state_free(widths);
}

// ----------------------------------------------------------------------------
// Block & dispatch
// ----------------------------------------------------------------------------

static void fmt_provide_entry(XrFmtContext *ctx, const ProvideBinding *binding) {
    if (!binding->key) {
        xfmt_write_str(ctx, "...");
    } else {
        xfmt_emit_expression(ctx, binding->key);
        xfmt_write_str(ctx, ": ");
    }
    xfmt_emit_expression(ctx, binding->value);
}

XR_FUNC void xfmt_emit_block(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    if (!node || node->type != AST_BLOCK) {
        xfmt_write_str(ctx, "{}");
        return;
    }

    xfmt_write_char(ctx, '{');
    xfmt_write_newline(ctx);
    ctx->indent_level++;

    BlockNode *block = &node->as.block;
    for (int i = 0; xfmt_healthy(ctx) && (i < block->count); i++) {
        const int shared = xfmt_emit_shared_var(ctx, block->statements + i, block->count - i);
        if (shared) i += shared - 1;
        else xfmt_emit_statement(ctx, block->statements[i]);
    }

    ctx->indent_level--;
    xfmt_write_indent(ctx);
    xfmt_write_char(ctx, '}');
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_name_byte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || is_digit(c);
}

/* A line that ends in `a.b` or `A<T>` takes a `{` on the next line as the start
 * of a literal of that type, so the semicolon between the statements stays. */
static void separate_from_block(XrFmtContext *ctx) {
    size_t end = ctx->length;
    while (end && ctx->output[end - 1] == '\n') --end;
    if (!xfmt_healthy(ctx) || !end) return;
    size_t name = end;
    while (name && is_name_byte(ctx->output[name - 1])) --name;
    bool path = name && name < end && ctx->output[name - 1] == '.' && !is_digit(ctx->output[name]);
    if (!path && ctx->output[end - 1] != '>') return;
    ctx->length = end;
    xfmt_write_char(ctx, ';');
    xfmt_write_newline(ctx);
}

XR_FUNC void xfmt_emit_statement(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    if (!node)
        return;

    switch (node->type) {
        case AST_VAR_DECL:
        case AST_CONST_DECL:
            xfmt_emit_var_decl(ctx, node);
            break;

        case AST_DESTRUCTURE_DECL:
            xfmt_emit_destructure_decl(ctx, node);
            break;

        case AST_DESTRUCTURE_ASSIGN:
            xfmt_write_indent(ctx);
            xfmt_emit_unvalued(ctx, node);
            xfmt_write_char(ctx, ';');
            xfmt_write_newline(ctx);
            break;

        case AST_FUNCTION_DECL:
            if (node->as.function_decl.is_extern && !node->as.function_decl.native)
                (void) xfmt_emit_extern_block(ctx, &node, 1);
            else
                xfmt_emit_function_decl(ctx, node);
            break;

        case AST_CLASS_DECL:
        case AST_STRUCT_DECL:
        case AST_UNION_DECL:
            xfmt_emit_class_decl(ctx, node);
            break;

        case AST_INTERFACE_DECL:
            xfmt_emit_interface_decl(ctx, node);
            break;

        case AST_ENUM_DECL:
            xfmt_emit_enum_decl(ctx, node);
            break;

        case AST_TYPE_ALIAS:
            xfmt_emit_type_alias(ctx, node);
            break;

        case AST_GLOBAL_ASM:
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "asm {");
            xfmt_write_newline(ctx);
            ctx->indent_level++;
            for (int i = 0; xfmt_healthy(ctx) && i < node->as.global_asm.fragment_count; ++i) {
                xfmt_write_indent(ctx);
                xfmt_emit_literal(ctx);
                xfmt_write_newline(ctx);
            }
            ctx->indent_level--;
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "}");
            xfmt_write_newline(ctx);
            break;

        case AST_IF_STMT:
            fmt_if_stmt(ctx, node);
            break;

        case AST_WHILE_STMT:
            fmt_while_stmt(ctx, node);
            break;

        case AST_FOR_STMT:
            fmt_for_stmt(ctx, node);
            break;

        case AST_FOR_IN_STMT:
            fmt_for_in_stmt(ctx, node);
            break;

        case AST_RETURN_STMT: {
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "return");
            ReturnStmtNode *ret = &node->as.return_stmt;
            if (ret->value_count > 0) {
                xfmt_write_space(ctx);
                for (int i = 0; xfmt_healthy(ctx) && (i < ret->value_count); i++) {
                    if (i > 0)
                        xfmt_write_str(ctx, ", ");
                    xfmt_emit_expression(ctx, ret->values[i]);
                }
            }
            xfmt_write_newline(ctx);
            break;
        }

        case AST_BREAK_STMT:
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "break");
            if (node->as.break_stmt.label) {
                xfmt_write_space(ctx);
                xfmt_write_str(ctx, node->as.break_stmt.label);
            }
            xfmt_write_newline(ctx);
            break;

        case AST_CONTINUE_STMT:
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "continue");
            if (node->as.continue_stmt.label) {
                xfmt_write_space(ctx);
                xfmt_write_str(ctx, node->as.continue_stmt.label);
            }
            xfmt_write_newline(ctx);
            break;

        case AST_TRY_CATCH:
            fmt_try_catch(ctx, node);
            break;

        case AST_THROW_STMT:
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "throw ");
            xfmt_emit_expression(ctx, node->as.throw_stmt.expression);
            xfmt_write_newline(ctx);
            break;

        case AST_IMPORT_STMT: {
            xfmt_write_indent(ctx);
            ImportStmtNode *imp = &node->as.import_stmt;

            if (imp->member_count > 0) {
                xfmt_write_str(ctx, "import { ");
                for (int i = 0; xfmt_healthy(ctx) && (i < imp->member_count); i++) {
                    if (i > 0)
                        xfmt_write_str(ctx, ", ");
                    xfmt_write_str(ctx, imp->members[i].name);
                    if (imp->members[i].alias) {
                        xfmt_write_str(ctx, " as ");
                        xfmt_write_str(ctx, imp->members[i].alias);
                    }
                }
                xfmt_write_str(ctx, " } from ");
            } else {
                xfmt_write_str(ctx, "import ");
            }

            if (imp->is_quoted)
                xfmt_emit_literal(ctx);
            else
                xfmt_write_str(ctx, imp->module_name);

            // An alias that the module name gives is not in the source.
            if (imp->member_count == 0 && imp->alias_span.line > 0) {
                xfmt_write_str(ctx, " as ");
                xfmt_write_str(ctx, imp->alias);
            }
            xfmt_write_newline(ctx);
            break;
        }

        case AST_EXPORT_STMT: {
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "export ");
            ExportStmtNode *exp = &node->as.export_stmt;

            if (exp->from_path) {
                // Re-export: export { a, b as c } from "./file"
                //        or: export * from "./file"
                if (exp->is_reexport_all) {
                    xfmt_write_str(ctx, "* from ");
                } else {
                    xfmt_write_str(ctx, "{ ");
                    for (int i = 0; xfmt_healthy(ctx) && (i < exp->reexport_count); i++) {
                        if (i > 0)
                            xfmt_write_str(ctx, ", ");
                        xfmt_write_str(ctx, exp->reexport_members[i].name);
                        if (exp->reexport_members[i].alias) {
                            xfmt_write_str(ctx, " as ");
                            xfmt_write_str(ctx, exp->reexport_members[i].alias);
                        }
                    }
                    xfmt_write_str(ctx, " } from ");
                }
                if (exp->from_is_quoted)
                    xfmt_emit_literal(ctx);
                else
                    xfmt_write_str(ctx, exp->from_path);
                xfmt_write_newline(ctx);
            }
            break;
        }

        case AST_SELECT_STMT:
            fmt_select_stmt(ctx, node);
            break;

        case AST_DEFER_STMT:
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "defer ");
            xfmt_emit_block(ctx, node->as.defer_stmt.body);
            xfmt_write_newline(ctx);
            break;

        case AST_PROVIDE_BLOCK: {
            const ProvideBlockNode *block = &node->as.provide_block;
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "provide ");
            bool wrap = ctx->config && ctx->config->wrap_long_lines;
            XfmtSnapshot snap, close;
            xfmt_snapshot(ctx, &snap);
            xfmt_write_char(ctx, '(');
            for (int i = 0; xfmt_healthy(ctx) && i < block->count; ++i) {
                if (i) xfmt_write_str(ctx, ", ");
                fmt_provide_entry(ctx, &block->bindings[i]);
            }
            xfmt_snapshot(ctx, &close);
            /* The opening brace counts toward the line width. */
            xfmt_write_str(ctx, ") {");
            if (!wrap || xfmt_fits_on_line(ctx, &snap)) {
                xfmt_rollback(ctx, &close);
            } else {
                /* One entry per line with a trailing comma, like a wrapped call. */
                xfmt_rollback(ctx, &snap);
                xfmt_write_char(ctx, '(');
                xfmt_write_newline(ctx);
                ctx->indent_level++;
                for (int i = 0; xfmt_healthy(ctx) && i < block->count; ++i) {
                    xfmt_write_indent(ctx);
                    fmt_provide_entry(ctx, &block->bindings[i]);
                    if (ctx->config->multiline_trailing_comma || i < block->count - 1)
                        xfmt_write_char(ctx, ',');
                    xfmt_write_newline(ctx);
                }
                ctx->indent_level--;
                xfmt_write_indent(ctx);
            }
            xfmt_write_char(ctx, ')');
            xfmt_write_space(ctx);
            xfmt_emit_block(ctx, block->body);
            xfmt_write_newline(ctx);
            break;
        }
        case AST_SCOPE_BLOCK: {
            xfmt_write_indent(ctx);
            xfmt_scope(ctx, node);
            xfmt_write_newline(ctx);
            break;
        }

        case AST_YIELD_STMT:
            xfmt_write_indent(ctx);
            xfmt_write_str(ctx, "yield");
            if (node->as.yield_stmt.value) {
                xfmt_write_space(ctx);
                xfmt_emit_expression(ctx, node->as.yield_stmt.value);
            }
            xfmt_write_newline(ctx);
            break;

        case AST_BLOCK:
            /* A bare block in statement position owns its own indent; the
             * control-flow callers of xfmt_emit_block have already written
             * theirs along with the `if (...) ` / `while (...) ` prefix. */
            separate_from_block(ctx);
            xfmt_write_indent(ctx);
            xfmt_emit_block(ctx, node);
            xfmt_write_newline(ctx);
            break;

        case AST_EXPR_STMT:
            xfmt_write_indent(ctx);
            xfmt_emit_expression(ctx, node->as.expr_stmt);
            xfmt_write_newline(ctx);
            break;

        case AST_DISCARD_STMT:
        case AST_ASSIGNMENT:
        case AST_MEMBER_SET:
        case AST_INDEX_SET:
        case AST_COMPOUND_ASSIGNMENT:
        case AST_INC:
        case AST_DEC:
            xfmt_write_indent(ctx);
            xfmt_emit_unvalued(ctx, node);
            xfmt_write_newline(ctx);
            break;

        default:
            xfmt_write_indent(ctx);
            xfmt_write_fmt(ctx, "/* unsupported statement: %d */", node->type);
            xfmt_write_newline(ctx);
            break;
    }
}

XR_FUNC void xfmt_scope(XrFmtContext *ctx, AstNode *node) {
    if (!node || node->type != AST_SCOPE_BLOCK ||
        (node->as.scope_block.scope_mode != XR_SOURCE_SCOPE_NORMAL &&
         node->as.scope_block.scope_mode != XR_SOURCE_SCOPE_ISOLATED)) {
        xfmt_fail(ctx, XR_COMPILE_RESOURCE_BAD_ARGUMENT);
        return;
    }
    xfmt_write_str(ctx, node->as.scope_block.scope_mode == XR_SOURCE_SCOPE_ISOLATED ?
        "scope(isolated) " : "scope ");
    xfmt_emit_block(ctx, node->as.scope_block.body);
}

// ----------------------------------------------------------------------------
// Program
// ----------------------------------------------------------------------------

XR_FUNC void xfmt_emit_program(XrFmtContext *ctx, AstNode *node) {
    if (!xfmt_healthy(ctx)) return;
    if (!node || node->type != AST_PROGRAM)
        return;

    ProgramNode *prog = &node->as.program;
    int last_was_decl = 0;
    if (prog->entry_main.line) {
        xfmt_write_str(ctx, "@entry(main)");
        xfmt_write_newline(ctx);
        if (prog->count) xfmt_write_newline(ctx);
    }

    for (int i = 0; xfmt_healthy(ctx) && (i < prog->count); i++) {
        AstNode *stmt = prog->statements[i];

        int is_decl = (stmt->type == AST_FUNCTION_DECL || stmt->type == AST_CLASS_DECL ||
                       stmt->type == AST_STRUCT_DECL || stmt->type == AST_UNION_DECL ||
                       stmt->type == AST_INTERFACE_DECL || stmt->type == AST_ENUM_DECL ||
                       stmt->type == AST_GLOBAL_ASM);

        if (i > 0 && (is_decl || last_was_decl)) {
            xfmt_write_newline(ctx);
        }

        if (stmt->type == AST_FUNCTION_DECL && stmt->as.function_decl.is_extern && !stmt->as.function_decl.native)
            i += xfmt_emit_extern_block(ctx, prog->statements + i, prog->count - i) - 1;
        else {
            const int shared = xfmt_emit_shared_var(ctx, prog->statements + i, prog->count - i);
            if (shared) i += shared - 1;
            else xfmt_emit_statement(ctx, stmt);
        }
        last_was_decl = is_decl;
    }
}
