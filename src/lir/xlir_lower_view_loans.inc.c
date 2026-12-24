/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_view_loans.inc.c - Bindings that lend their storage to a view
 *
 * KEY CONCEPT:
 *   An exclusive view writes through the address of its binding. While such a
 *   view can still be used, the owner of the binding lives in a Cell. A block
 *   that uses the view last takes the owner back behind that use, and an edge
 *   that leaves the last use behind takes it back on the way. A view whose
 *   uses cannot all be followed keeps its binding in a Cell for good.
 */
static uint32_t lower_operand_count(const Lower *, const XrXirFunction *, const XrXirInstruction *);
static XrLirType lower_slice_element(const Lower *, XrXirType);
static bool lower_exclusive_view(const Lower *, XrXirType);

static LowerViewSpan *lower_view_span(const LowerFunction *f, uint32_t b, uint32_t loan) {
    return &f->view_loans.spans[(size_t)b * f->view_loans.count + loan];
}
/* The loan that OP starts, plus one. */
static uint32_t lower_view_loan(const LowerFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_RANGE_BORROW || !f->view_loans.count) return 0;
    uint32_t value = f->source->parameter_count + (uint32_t)(op - f->source->instructions);
    uint32_t loan = f->view_loans.origins[value];
    return loan && f->view_loans.rows[loan - 1].borrow == value && !f->view_loans.rows[loan - 1].refused ? loan : 0;
}
static bool lower_view_loan_use(XrXirOp op) {
    return op == XR_XIR_ARRAY_LEN || op == XR_XIR_ARRAY_GET || op == XR_XIR_ARRAY_SET || op == XR_XIR_RANGE_COPY ||
        op == XR_XIR_LOCAL_NEW || op == XR_XIR_PLACE_READ || op == XR_XIR_VALUE_TAKE || op == XR_XIR_CALL ||
        op == XR_XIR_CALL_INDIRECT || op == XR_XIR_INVOKE || op == XR_XIR_INVOKE_INDIRECT;
}
/* Names every value that carries a loan. */
static void lower_view_origins(LowerFunction *f) {
    const XrXirFunction *source = f->source;
    LowerViewLoans *loans = &f->view_loans;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < source->block_count; ++b) for (uint32_t n = 0; f->reachable[b] && n < source->blocks[b].count; ++n) {
            uint32_t i = source->blocks[b].first + n, value = source->parameter_count + i;
            const XrXirInstruction *op = &source->instructions[i];
            uint32_t count = lower_operand_count(f->owner, source, op);
            bool views = lower_slice_element(f->owner, op->type) != XR_LIR_TYPE_INVALID;
            for (uint32_t a = op->op == XR_XIR_PHI; a < count; a += op->op == XR_XIR_PHI ? 2u : 1u) {
                uint32_t loan = loans->origins[lower_operand_at(source, op, a)];
                if (!loan) continue;
                LowerViewLoan *row = &loans->rows[loan - 1];
                bool carries = views && (op->op == XR_XIR_LOCAL_NEW || op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_VALUE_TAKE);
                row->refused |= !lower_view_loan_use(op->op) || views != carries ||
                    (carries && loans->origins[value] && loans->origins[value] != loan);
                if (!carries || loans->origins[value]) continue;
                loans->origins[value] = loan;
                changed = true;
            }
        }
    }
}
/* The last use of LOAN in block B in front of its terminator, plus one. */
static uint32_t lower_view_last_use(const LowerFunction *f, uint32_t b, uint32_t loan, bool *leaves) {
    const XrXirFunction *source = f->source;
    const XrXirBlock *block = &source->blocks[b];
    uint32_t last = 0;
    *leaves = false;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        bool uses = source->parameter_count + i == f->view_loans.rows[loan].borrow;
        for (uint32_t a = 0, count = op->op == XR_XIR_PHI ? 0 : lower_operand_count(f->owner, source, op); a < count; ++a)
            uses |= f->view_loans.origins[lower_operand_at(source, op, a)] == loan + 1;
        if (uses && i + 1 == block->first + block->count) *leaves = true;
        else if (uses) last = i + 1;
    }
    return last;
}
/* Finds where LOAN is open. Only its borrow starts it, so every way into a
 * block that still uses it comes past that borrow. */
static void lower_view_spans(LowerFunction *f, uint32_t loan) {
    const XrXirFunction *source = f->source;
    LowerViewLoan *row = &f->view_loans.rows[loan];
    uint32_t born = f->value_blocks[row->borrow];
    for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
        LowerViewSpan *span = lower_view_span(f, b, loan);
        span->close = lower_view_last_use(f, b, loan, &span->left);
        span->held = b != born && (span->close || span->left);
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t n = f->ordered; n; --n) {
            uint32_t b = f->order[n - 1];
            const XrXirInstruction *term = lower_term(f->owner, source, b);
            LowerViewSpan *span = lower_view_span(f, b, loan);
            for (uint32_t e = 0; term && e < lower_edge_count(f->owner, source, term); ++e)
                span->left |= lower_view_span(f, term->targets[e], loan)->held;
            changed |= span->left && b != born && !span->held;
            span->held |= span->left && b != born;
        }
    }
    for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b]) {
        const XrXirInstruction *term = lower_term(f->owner, source, b);
        LowerViewSpan *span = lower_view_span(f, b, loan);
        uint32_t tree = lower_unwind_target(f, b);
        row->refused |= !term || (tree && lower_view_span(f, tree - 1, loan)->held);
        if (!term || !span->left) {
            /* The end of the view follows its last use. */
            if (span->close && source->instructions[span->close].op == XR_XIR_BORROW_END) ++span->close;
            continue;
        }
        span->close = 0;
        for (uint32_t e = 0; e < lower_edge_count(f->owner, source, term); ++e)
            row->refused |= !lower_view_span(f, term->targets[e], loan)->held && term->op != XR_XIR_BRANCH &&
                term->op != XR_XIR_INVOKE && term->op != XR_XIR_INVOKE_INDIRECT;
    }
}
/* Collects the exclusive views of promoted bindings. */
static bool lower_view_loan_inventory(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    LowerViewLoans *loans = &f->view_loans;
    uint32_t count = 0;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t found = 0;
        for (uint32_t i = 0; i < source->instruction_count; ++i) {
            const XrXirInstruction *op = &source->instructions[i];
            uint32_t value = source->parameter_count + i;
            if (op->op != XR_XIR_RANGE_BORROW || f->value_blocks[value] == UINT32_MAX || !lower_exclusive_view(c, op->type)) continue;
            uint32_t binding = lower_operand_at(source, op, 0);
            if (binding < source->parameter_count || !f->promoted_arrays[binding]) continue;
            if (pass) {
                loans->rows[found] = (LowerViewLoan){.borrow=value, .binding=binding};
                loans->origins[value] = found + 1;
            }
            ++found;
        }
        if (pass || !found) break;
        count = found;
        if (source->block_count > SIZE_MAX / count) return lower_error(c, XR_LIR_OUT_OF_MEMORY, "exclusive view state size"), false;
        loans->rows = lower_alloc(c, count, sizeof(*loans->rows));
        loans->origins = lower_alloc(c, f->value_count, sizeof(*loans->origins));
        loans->spans = lower_alloc(c, (size_t)source->block_count * count, sizeof(*loans->spans));
        if (!loans->rows || !loans->origins || !loans->spans) return false;
    }
    loans->count = count;
    if (count) lower_view_origins(f);
    for (uint32_t loan = 0; loan < count; ++loan) lower_view_spans(f, loan);
    return true;
}
/* Finds the blocks in loops. Every way from a header back to it leads over an
 * edge against the order, and an inner loop finds its own blocks. */
static uint8_t *lower_looped_blocks(const LowerFunction *f) {
    uint32_t count = f->source->block_count;
    uint8_t *looped = lower_alloc(f->owner, count, 1);
    uint32_t *reaches = lower_alloc(f->owner, count, sizeof(*reaches)), loop = 0;
    for (uint32_t n = 0; looped && reaches && n < f->ordered; ++n) {
        const XrXirInstruction *term = lower_term(f->owner, f->source, f->order[n]);
        for (uint32_t e = 0; term && e < lower_edge_count(f->owner, f->source, term); ++e) {
            uint32_t header = f->next[term->targets[e]];
            if (header > n) continue;
            reaches[f->order[n]] = ++loop;
            looped[f->order[n]] = looped[f->order[header]] = 1;
            for (uint32_t at = n; at-- > header + 1;) {
                uint32_t block = f->order[at];
                const XrXirInstruction *leave = lower_term(f->owner, f->source, block);
                for (uint32_t s = 0; leave && s < lower_edge_count(f->owner, f->source, leave); ++s)
                    if (reaches[leave->targets[s]] == loop) reaches[block] = loop, looped[block] = 1;
            }
        }
    }
    if (looped && !reaches) { xr_free(looped); looped = NULL; }
    xr_free(reaches);
    return looped;
}
/* A binding that loops lend and use in no other way stays in a Cell: nothing
 * there gains from the plain owner, which would move in and out each time. */
static bool lower_loans_worth(LowerFunction *f) {
    enum { LENT = 1, USED = 2 };
    const XrXirFunction *source = f->source;
    uint8_t *facts = NULL, *looped = NULL;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t b = 0; b < source->block_count; ++b) if (f->reachable[b] && (!pass || looped[b])) {
            for (uint32_t i = source->blocks[b].first; i < source->blocks[b].first + source->blocks[b].count; ++i) {
                const XrXirInstruction *op = &source->instructions[i];
                if (op->op == XR_XIR_PHI || op->op == XR_XIR_PLACE_BORROW || op->op == XR_XIR_RELEASE || op->op == XR_XIR_BORROW_END) continue;
                for (uint32_t a = 0, count = lower_operand_count(f->owner, source, op); a < count; ++a) {
                    uint32_t value = lower_operand_at(source, op, a);
                    if (value < source->parameter_count || !f->promoted_arrays[value]) continue;
                    bool lent = lower_lent_binding(f->owner, source, op, a) == value || lower_view_loan(f, op);
                    if (pass) facts[value] |= lent ? LENT : USED;
                    else if (lent && !facts && !(facts = lower_alloc(f->owner, f->value_count, 1))) return false;
                }
            }
        }
        if (!facts) return true;
        if (!pass && !(looped = lower_looped_blocks(f))) { xr_free(facts); return false; }
    }
    for (uint32_t v = 0; v < f->value_count; ++v) if (facts[v] == LENT) f->promoted_arrays[v] = 0;
    xr_free(facts); xr_free(looped);
    return true;
}
/* A binding that stays in a Cell for another reason lends nothing. */
static void lower_view_loans_settle(LowerFunction *f) {
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan)
        f->view_loans.rows[loan].refused |= !f->promoted_arrays[f->view_loans.rows[loan].binding];
}
/* The loan that keeps the owner of state CELL at one end of block B, plus one. */
static uint32_t lower_view_loan_at(const LowerFunction *f, uint32_t b, uint32_t cell, bool end) {
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan) {
        const LowerViewLoan *row = &f->view_loans.rows[loan];
        const LowerViewSpan *span = lower_view_span(f, b, loan);
        if (!row->refused && f->cell_for[row->binding] == cell && (end ? span->left : span->held)) return loan + 1;
    }
    return 0;
}
/* Whether some edge out of block B has to take an owner back. */
static bool lower_view_loans_leave(const LowerFunction *f, uint32_t b) {
    const XrXirInstruction *term = f->view_loans.count ? lower_term(f->owner, f->source, b) : NULL;
    for (uint32_t loan = 0; term && loan < f->view_loans.count; ++loan)
        for (uint32_t e = 0; !f->view_loans.rows[loan].refused && lower_view_span(f, b, loan)->left &&
            e < lower_edge_count(f->owner, f->source, term); ++e)
            if (!lower_view_span(f, term->targets[e], loan)->held) return true;
    return false;
}
/* Whether the edges behind the call that ends block B take owners back. */
static bool lower_leaves_loans(const LowerFunction *f, uint32_t b, const XrXirInstruction *call) {
    return lower_lends(f, call) || lower_view_loans_leave(f, b);
}
/* A block that starts inside a loan has no owner of its own. */
static void lower_view_loan_define(LowerFunction *f, uint32_t b) {
    for (uint32_t cell = 0; f->view_loans.count && cell < f->cell_count; ++cell)
        if (lower_view_loan_at(f, b, cell, false)) f->define[(size_t)b * f->cell_count + cell] = 1;
}
/* Makes the Cells of the loans open at one end of block B the current ones. */
static void lower_view_loans_enter(LowerFunction *f, uint32_t b, bool end) {
    if (f->cell_count) memset(f->loans, 0, (size_t)f->cell_count * sizeof(*f->loans));
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan) {
        const LowerViewLoan *row = &f->view_loans.rows[loan];
        if (!row->refused) f->values[row->binding] = (XrLirValue){0};
    }
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan) {
        const LowerViewLoan *row = &f->view_loans.rows[loan];
        const LowerViewSpan *span = lower_view_span(f, b, loan);
        if (row->refused || !(end ? span->left : span->held)) continue;
        XR_CHECK(row->cell.id, "a view is used behind its borrow");
        f->loans[f->cell_for[row->binding]] = f->values[row->binding] = row->cell;
    }
}
/* The liveness of a binding ends where a view borrows it. */
static void lower_view_loan_liveness(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    uint32_t loan = lower_view_loan(f, op);
    if (!loan) return;
    size_t at = (size_t)b * f->cell_count + f->cell_for[f->view_loans.rows[loan - 1].binding];
    if (!f->define[at]) f->use[at] = 1;
    f->define[at] = 1;
}
static bool lower_view_loan_open(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    uint32_t loan = lower_view_loan(f, op);
    if (!loan) return true;
    LowerViewLoan *row = &f->view_loans.rows[loan - 1];
    if (!lower_loan_open(f, b, f->cell_for[row->binding], row->binding)) return false;
    row->cell = f->values[row->binding];
    return true;
}
/* Takes back in BLOCK what LOAN keeps. The physical views of the loan end first. */
static bool lower_view_loan_take(LowerFunction *f, XrLirBlock block, uint32_t loan, XrLirValue *owner) {
    const LowerViewLoan *row = &f->view_loans.rows[loan];
    const LowerViews *views = &f->views;
    for (uint32_t value = 0; value < f->value_count; ++value) {
        if (f->view_loans.origins[value] != loan + 1) continue;
        uint32_t cell = f->cell_for[value];
        size_t store = cell != UINT32_MAX && views->heads ? views->heads[cell] : SIZE_MAX;
        XrLirValue view = cell == UINT32_MAX ? f->values[value] : store == SIZE_MAX ? (XrLirValue){0} : views->stores[store].value;
        while (view.id) {
            const XrLirInstruction end = {.op=XR_LIR_SLICE_CLEANUP, .type=XR_LIR_UNIT, .bits=view.id, .source=lower_source(f->owner)};
            if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, block, &end))) return false;
            store = store == SIZE_MAX ? SIZE_MAX : views->stores[store].next;
            view = store == SIZE_MAX ? (XrLirValue){0} : views->stores[store].value;
        }
    }
    return lower_loan_take(f, block, f->cell_for[row->binding], owner);
}
/* Ends the loans whose last use in block B lies in the instructions FROM to TO. */
static bool lower_view_loans_close(LowerFunction *f, uint32_t b, uint32_t from, uint32_t to) {
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan) {
        const LowerViewLoan *row = &f->view_loans.rows[loan];
        uint32_t close = lower_view_span(f, b, loan)->close, cell = f->cell_for[row->binding];
        if (row->refused || close <= from || close > to + 1) continue;
        if (!lower_loan_take(f, f->blocks[b], cell, &f->current[cell])) return false;
        f->loans[cell] = f->values[row->binding] = (XrLirValue){0};
    }
    return true;
}
/* The call that ends block B turned out to have one way out. */
static bool lower_view_loans_land(LowerFunction *f, uint32_t b, uint32_t target) {
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan) {
        const LowerViewLoan *row = &f->view_loans.rows[loan];
        uint32_t cell = f->cell_for[row->binding];
        if (row->refused || !lower_view_span(f, b, loan)->left || lower_view_span(f, target, loan)->held) continue;
        if (!lower_view_loan_take(f, f->blocks[b], loan, &f->current[cell])) return false;
        f->loans[cell] = f->values[row->binding] = (XrLirValue){0};
    }
    return true;
}
