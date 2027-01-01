/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_inline.c - Direct call expansion with stable caller entries
 *
 * KEY CONCEPT:
 *   Plan original call sites before construction. Each instance owns separate
 *   maps; a local continuation cursor never replaces a caller's entry mapping.
 *   A short function that only compares values needs none of that. Its
 *   instructions take the place of each of its calls, in copies of the
 *   caller as well.
 */
#include "xlir_inline.h"
#include "xlir_loop_reads.h"
#include "xlir_builder.h"
#include "xlir_internal.h"
#include "xlir_verify.h"
#include "xlir_state.h"
#include "xlir_array_copy.h"
#include "xlir_callable_copy.h"
#include "xlir_slice_copy.h"
#include "xlir_types.h"
#include "xlir_map.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"

typedef struct {
    XrLirFunctionView view;
    size_t first, count;
    uint64_t instructions, scratch, length;
    uint32_t index, low, component, component_size;
    bool active, self, returns, eligible, cell_storage, managed_owners, borrow_scope, error_edges, failure_edges;
    /* The verifier fixes this function's block shape: the startup entry ends
     * every block in invoke, uncaught_error or ret, a test error boundary is
     * one invoke with its two exits, and a strict UTF-8 decoder starts with
     * its decode. An expansion would add blocks the shape forbids. */
    bool fixed_shape;
    /* A scalar `ref` formal reads and writes whatever binding its call site
     * passes, a frame Cell or module state, through one polymorphic type. An
     * expanded body would apply Cell operations to the caller's concrete
     * binding, so such a function is never a callee. */
    bool scalar_refs;
    /* Managed inlining still excludes Cell and Ref storage, Slice loans and an
     * entry block with parameters. */
    bool cells_or_refs, slices, entry_parameters;
    /* A closure of the function keeps its environment in the frame. */
    bool frame_closures;
    /* The function gives another type to a function value without taking it over. */
    bool lent_functions;
    /* A loop of the function has a call that this pass expands. */
    bool expands_in_loop;
    /* Every instruction compares values. It cannot fail or make an owner, so
     * nothing outside can tell that the function no longer runs on its own. */
    bool compares;
    /* The function is also one short block. Its instructions run inside the
     * block of the caller, and no loop is needed to pay for the copy. */
    bool straight;
} InlineFunction;
typedef struct { uint32_t function; size_t next; } InlineGraphFrame;
typedef struct {
    const XrLirModule *input;
    XrLirModule *output;
    InlineFunction *info;
    XrLirFunction *functions;
    uint32_t count, *edges, *active;
    uint32_t *finished, finished_count; /* every function behind those that it calls */
    InlineGraphFrame *graph_stack;
    size_t edge_count;
    /* Owners may cross an inlined call: the caller's surviving owners thread
     * through every cloned block and consumed formals enter as parameters. */
    bool managed;
    /* Some function value of the program can wait when it is called. */
    bool waiting_values;
} Inliner;
/* A pruned call ends in a plain branch. Its failure landing is dropped
 * only when none of the expanded callee's exits can reach it. */
typedef struct { XrLirBlock entry; size_t first; bool visited, pruned, normal_only, dropped; } InlineBlock;
typedef struct {
    uint32_t block, instruction, next;
    XrLirBlock cursor;
} InlineFrame;
typedef struct {
    Inliner *owner;
    uint32_t source;
    XrLirFunction destination;
    XrLirFunctionView view;
    InlineBlock *blocks;
    InlineFrame *stack;
    XrLirValue *values, *arguments;
    XrLirType *types;
    bool *sites;
    LirSliceCopyCleanups cleanups;
    size_t depth;
    uint64_t scratch;
    /* A clone at a call site. Each cloned block takes thread_count trailing
     * parameters for the caller's owners that survive the call (threads is
     * indexed by source block id), a borrowed managed formal reads the current
     * block's thread, and a consumed formal enters the cloned entry as its own
     * parameter that the adopt result names. */
    uint32_t thread_count, caller;
    const uint32_t *thread_source;
    XrLirBlock failure;
    const XrLirEdgeView *failure_edge;
    const XrLirValue *caller_values;
    XrLirValue *threads, *consumed, *exit;
    uint32_t *formal_thread;
    /* A synchronous caller proved its callbacks synchronous. Nothing in the
     * clone can suspend, so no clone block keeps a cancellation landing. */
    bool synchronous;
} InlineBody;

static void *inline_storage(uint64_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc((size_t)count, size) : NULL;
}
static XrLirBlock inline_source_block(const Inliner *c, uint32_t function, uint32_t block) {
    return (XrLirBlock){c->input, function, block};
}
static XrLirBlockView inline_block_view(const Inliner *c, uint32_t function, uint32_t block) {
    XrLirBlockView view;
    xr_lir_block_view(c->input, inline_source_block(c, function, block), &view);
    return view;
}
static XrLirInstructionView inline_view(const Inliner *c, uint32_t function,
    uint32_t block, uint32_t ordinal) {
    XrLirInstructionView view;
    xr_lir_instruction_view(c->input, inline_source_block(c, function, block), ordinal, &view);
    return view;
}
static uint64_t inline_scratch(const XrLirInstructionView *v) {
    uint64_t count = v->operand_count;
    for (uint32_t e = 0; e < v->edge_count; ++e) count += v->edges[e].argument_count;
    return count;
}

/* Whether no call in this caller may expand. Continuations cannot relocate
 * Cell storage or a Slice loan; without managed inlining they cannot carry
 * managed owners either; and a fixed verifier shape admits no new blocks. */
static bool inline_caller_blocked(const Inliner *c, const InlineFunction *caller) {
    if (caller->fixed_shape) return true;
    return c->managed ? caller->cell_storage || caller->cells_or_refs || caller->slices :
        caller->managed_owners || caller->cell_storage;
}
/* Whether V makes a closure on the frame that borrows an owner. */
static bool inline_lends_to_closure(const Inliner *c, const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (v->op != XR_LIR_FUNCTION_REF || v->bits != XR_LIR_CLOSURE_FRAME) return false;
    for (uint32_t p = 0; p < v->operand_count; ++p)
        if (xr_lir_block_owner_type(c->input, f->values[v->operands[p] - 1].type)) return true;
    return false;
}
/* Whether F owns a function value that it lends to CALL. */
static bool inline_lends_function(const Inliner *c, const XrLirFunctionData *f, const XrLirInstructionView *call) {
    for (uint32_t p = 0; p < call->operand_count; ++p)
        if (xr_lir_function_owner_type(c->input, xr_lir_held_callable(c->input, f->values[call->operands[p] - 1].type)) &&
            !xr_lir_internal_unowned_value(f, call->operands[p])) return true;
    return false;
}
/* What only compares values: the comparisons of plain values and of text. */
static bool inline_compares(XrLirOp op) {
    return op == XR_LIR_CONST || op == XR_LIR_ICMP || op == XR_LIR_FCMP || op == XR_LIR_STRING_EQUAL ||
        op == XR_LIR_STRING_ORDER || op == XR_LIR_CALL || op == XR_LIR_RET;
}
static XrLirStatus inline_graph_storage(Inliner *c) {
    uint64_t count = (uint64_t)c->count + 1;
    c->info = inline_storage(count, sizeof(*c->info));
    c->functions = inline_storage(count, sizeof(*c->functions));
    c->active = inline_storage(count, sizeof(*c->active));
    c->finished = inline_storage(count, sizeof(*c->finished));
    c->graph_stack = inline_storage(count, sizeof(*c->graph_stack));
    if (!c->info || !c->functions || !c->active || !c->finished || !c->graph_stack) return XR_LIR_OUT_OF_MEMORY;
    XrLirFunction startup = {0};
    uint32_t module_count = 0;
    XrLirStatus status = xr_lir_startup_entry(c->input, &startup, &module_count);
    if (status != XR_LIR_OK) return status;
    for (uint32_t f = 0; f < c->count; ++f) {
        InlineFunction *info = &c->info[f + 1];
        xr_lir_function_view(c->input, (XrLirFunction){c->input, f + 1}, &info->view);
        const XrLirFunctionData *source = &c->input->functions[f];
        info->fixed_shape = startup.id == f + 1 || source->test_error_boundary || source->test_deadline_guarded;
        for (uint32_t v = 1; v <= info->view.value_count; ++v) {
            XrLirType type = XR_LIR_TYPE_INVALID;
            xr_lir_value_type(c->input, (XrLirValue){c->input, f + 1, v}, &type);
            /* Owners come from the shared block-local protocol, so a family the
             * verifier enforces cannot be split across an inlined call. */
            bool cell_or_ref = type == XR_LIR_STRING_CELL || type == XR_LIR_ARRAY_CELL ||
                type == XR_LIR_MAP_STRING_I64_CELL || xr_lir_collection_ref(c->input, type) ||
                type == XR_LIR_STRING_REF || type == XR_LIR_ARRAY_REF;
            info->managed_owners |= xr_lir_block_owner_type(c->input, type) || cell_or_ref;
            info->cells_or_refs |= cell_or_ref;
            info->scalar_refs |= type == XR_LIR_I64_REF;
            XrLirTypeView shape;
            info->slices |= type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(c->input, type, &shape) == XR_LIR_OK &&
                shape.kind == XR_LIR_TYPE_SLICE;
        }
        if (info->view.kind == XR_LIR_FUNCTION_DEFINITION && info->view.entry)
            info->entry_parameters = inline_block_view(c, f + 1, info->view.entry).parameter_count != 0;
        info->compares = true;
        info->first = c->edge_count;
        for (uint32_t b = 0; b < info->view.block_count; ++b) {
            XrLirBlockView block = inline_block_view(c, f + 1, b + 1);
            info->instructions += block.instruction_count;
            for (uint32_t n = 0; n < block.instruction_count; ++n) {
                XrLirInstructionView v = inline_view(c, f + 1, b + 1, n);
                uint64_t scratch = inline_scratch(&v);
                if (scratch > info->scratch) info->scratch = scratch;
                info->returns |= v.op == XR_LIR_RET;
                info->compares &= inline_compares(v.op);
                info->error_edges |= xr_lir_typed_invoke(v.op) || v.op == XR_LIR_UNCAUGHT_ERROR ||
                    (v.op == XR_LIR_PANIC_ERROR && v.operand_count);
                info->failure_edges |= v.op == XR_LIR_FAIL_RETURN;
                if (v.op == XR_LIR_FUNCTION_REF) {
                    const XrLirFunctionData *target = &c->input->functions[v.callee - 1];
                    info->frame_closures |= v.bits == XR_LIR_CLOSURE_FRAME && v.operand_count &&
                        !xr_lir_internal_state_operand(target, &v);
                    c->waiting_values |= target->may_suspend;
                }
                info->lent_functions |= v.result && (v.op == XR_LIR_FUNCTION_WEAKEN || v.op == XR_LIR_NULLABLE_SOME ||
                    v.op == XR_LIR_NULLABLE_UNWRAP) && xr_lir_internal_unowned_value(source, v.result);
                info->cell_storage |= v.op == XR_LIR_CELL_NEW && !xr_lir_inline_ref_payload(c->input, v.type);
                info->borrow_scope |= (v.op == XR_LIR_SLICE_CLEANUP &&
                    xr_lir_internal_formal_value(source, (uint32_t)v.bits)) || inline_lends_to_closure(c, source, &v);
                if (v.op != XR_LIR_CALL) continue;
                if (c->edge_count == SIZE_MAX) return XR_LIR_OUT_OF_MEMORY;
                ++c->edge_count;
                ++info->count;
                info->self |= v.callee == f + 1;
            }
        }
    }
    c->edges = inline_storage(c->edge_count, sizeof(*c->edges));
    return c->edge_count && !c->edges ? XR_LIR_OUT_OF_MEMORY : XR_LIR_OK;
}
static void inline_graph_edges(Inliner *c) {
    size_t offset = 0;
    for (uint32_t f = 0; f < c->count; ++f)
        for (uint32_t b = 0; b < c->info[f + 1].view.block_count; ++b) {
            XrLirBlockView block = inline_block_view(c, f + 1, b + 1);
            for (uint32_t n = 0; n < block.instruction_count; ++n) {
                XrLirInstructionView v = inline_view(c, f + 1, b + 1, n);
                if (v.op == XR_LIR_CALL) c->edges[offset++] = v.callee;
            }
        }
    XR_DCHECK(offset == c->edge_count, "Immutable direct calls match graph storage");
}
static void inline_graph_visit(Inliner *c, uint32_t f, uint32_t *sequence, size_t *top) {
    c->info[f].index = c->info[f].low = ++*sequence;
    c->info[f].active = true;
    c->active[(*top)++] = f;
}
static void inline_components(Inliner *c) {
    uint32_t sequence = 0;
    size_t top = 0;
    for (uint32_t root = 0; root < c->count; ++root) {
        if (c->info[root + 1].index) continue;
        size_t depth = 1;
        inline_graph_visit(c, root + 1, &sequence, &top);
        c->graph_stack[0] = (InlineGraphFrame){root + 1, c->info[root + 1].first};
        while (depth) {
            InlineGraphFrame *frame = &c->graph_stack[depth - 1];
            InlineFunction *info = &c->info[frame->function];
            if (frame->next < info->first + info->count) {
                uint32_t target = c->edges[frame->next++];
                if (!c->info[target].index) {
                    XR_DCHECK(depth < c->count, "Each graph frame discovers a new function");
                    inline_graph_visit(c, target, &sequence, &top);
                    c->graph_stack[depth++] = (InlineGraphFrame){target, c->info[target].first};
                } else if (c->info[target].active && c->info[target].index < info->low)
                    info->low = c->info[target].index;
                continue;
            }
            if (info->low == info->index) {
                uint32_t member, size = 0;
                do {
                    member = c->active[--top];
                    c->info[member].active = false;
                    c->info[member].component = frame->function;
                    c->finished[c->finished_count++] = member;
                    ++size;
                } while (member != frame->function);
                info->component_size = size;
            }
            --depth;
            if (depth) {
                InlineFunction *parent = &c->info[c->graph_stack[depth - 1].function];
                if (info->low < parent->low) parent->low = info->low;
            }
        }
    }
    // These caps control duplication, not the admission of otherwise valid programs.
    /* Formal cleanup belongs to its call's borrow scope. Aliasing the formal
     * directly to an actual would incorrectly end the caller's loan. A closure
     * on the frame may only borrow what the function itself borrows, and an
     * actual can be an owner. */
    for (uint32_t f = 0; f < c->count; ++f) {
        InlineFunction *info = &c->info[f + 1];
        bool owners = c->managed ? info->cells_or_refs || info->slices || info->entry_parameters :
            info->managed_owners;
        info->eligible = info->view.kind == XR_LIR_FUNCTION_DEFINITION && info->returns && !info->scalar_refs &&
            !info->view.error && !info->error_edges &&
            !info->self && !info->cell_storage && !owners && !info->borrow_scope &&
            c->info[info->component].component_size == 1 &&
            info->view.block_count <= 16 && info->view.value_count <= 128 &&
            info->instructions <= 256 && info->scratch <= 256;
    }
    /* A callee comes before its callers, so the length of a function already
     * includes what replaces its own calls. A caller tests for a failure behind
     * the call of a function that is declared to wait, even where its body does
     * nothing of the kind, and that test has to follow a call. */
    enum { STRAIGHT_LENGTH = 16 };
    for (uint32_t n = 0; n < c->finished_count; ++n) {
        InlineFunction *info = &c->info[c->finished[n]];
        if (!info->eligible || !info->compares || info->view.block_count != 1 || info->fixed_shape ||
            info->view.may_suspend || info->view.consumed_parameter_count || info->instructions > STRAIGHT_LENGTH) continue;
        info->length = info->instructions;
        bool whole = true;
        for (size_t e = info->first; e < info->first + info->count; ++e) {
            const InlineFunction *callee = &c->info[c->edges[e]];
            whole &= callee->straight;
            info->length += callee->length;
        }
        info->straight = whole && info->length <= STRAIGHT_LENGTH;
    }
}
static XrLirStatus inline_registry(Inliner *c) {
    uint32_t count = xr_lir_intrinsic_count(c->input);
    XrLirIntrinsic *entries = inline_storage(count, sizeof(*entries));
    if (count && !entries) return XR_LIR_OUT_OF_MEMORY;
    for (uint32_t i = 0; i < count; ++i) xr_lir_intrinsic_at(c->input, i, &entries[i]);
    XrLirRegistry registry = {entries, count};
    XrLirStatus status = xr_lir_module_create(NULL, &c->output);
    if (status == XR_LIR_OK) status = xr_lir_copy_types(c->output, c->input);
    if (status == XR_LIR_OK) status = xr_lir_set_registry(c->output, &registry);
    xr_free(entries);
    if (status == XR_LIR_OK) status = lir_copy_array_registry(c->input, c->output);
    if (status == XR_LIR_OK) status = xr_lir_map_literals_copy(c->output,c->input);
    if (status == XR_LIR_OK) {
        XrLirStateLayout layout;
        status = xr_lir_state_layout_view(c->input, &layout);
        if (status == XR_LIR_OK && layout.module_count) status = xr_lir_set_state_layout(c->output, &layout);
    }
    for (uint32_t i = 0; status == XR_LIR_OK && i < xr_lir_literal_count(c->input); ++i) {
        XrLirLiteral old = {0}, owned = {0};const uint8_t *bytes = NULL;size_t length = 0;
        status = xr_lir_literal_at(c->input, i, &old);
        if (status == XR_LIR_OK) status = xr_lir_literal_view(c->input, old, &bytes, &length);
        if (status == XR_LIR_OK) status = xr_lir_add_literal(c->output, bytes, length, &owned);
    }
    return status;
}
static XrLirStatus inline_declarations(Inliner *c) {
    for (uint32_t f = 0; f < c->count; ++f) {
        const XrLirFunctionView *v = &c->info[f + 1].view;
        XrLirFunctionSpec spec = {.name = v->name, .name_length = v->name_length,
            .task_name_offset=v->task_name_offset, .task_name_length=v->task_name_length,
            .task_error_literal=v->task_error_literal,
            .parameters = v->parameter_types, .parameter_count = v->parameter_count,
            .result = v->result, .result_lender = v->result_lender, .kind = v->kind, .extern_kind = v->extern_kind, .native_entry = v->native_entry, .error = v->error,
            .main_only = v->main_only,
            .package_pinned = v->package_pinned,
            .package_blocks = v->package_blocks,
            .generator = v->generator, .may_suspend = v->may_suspend,
            .suspend_conditional = v->suspend_conditional,
            .callable_parameters=v->callable_parameters, .callable_parameter_count=v->callable_parameter_count,
            .consumed_parameters=v->consumed_parameters, .consumed_parameter_count=v->consumed_parameter_count,
            .initializer_module=v->initializer_module};
        XrLirStatus status = xr_lir_declare_function(c->output, &spec, &c->functions[f + 1]);
        if (status == XR_LIR_OK) {
            XrLirFunctionData *output = &c->output->functions[c->functions[f + 1].id - 1];
            output->test_error_boundary = c->input->functions[f].test_error_boundary;
            output->test_deadline_guarded = c->input->functions[f].test_deadline_guarded;
        }
        if (status == XR_LIR_OK) status = lir_copy_array_signature(c->input,
            (XrLirFunction){c->input, f + 1}, c->functions[f + 1]);
        if (status == XR_LIR_OK) status = lir_copy_closure_target(c->input,
            (XrLirFunction){c->input, f + 1}, c->functions[f + 1]);
        if (status != XR_LIR_OK) return status;
    }
    XrLirFunction entry;
    XrLirStatus status = xr_lir_state_entry(c->input, &entry);
    if (status == XR_LIR_OK && entry.id) status = xr_lir_set_state_entry(c->output, c->functions[entry.id]);
    uint32_t module_count = 0;
    if (status == XR_LIR_OK) status = xr_lir_startup_entry(c->input, &entry, &module_count);
    if (status == XR_LIR_OK && entry.id)
        status = xr_lir_set_startup_entry(c->output, c->functions[entry.id], module_count);
    return status;
}

static void inline_body_free(InlineBody *b) {
    xr_free(b->cleanups.items);
    xr_free(b->blocks); xr_free(b->stack); xr_free(b->values);
    xr_free(b->arguments); xr_free(b->types); xr_free(b->sites);
    xr_free(b->threads); xr_free(b->consumed); xr_free(b->formal_thread); xr_free(b->exit);
}
/* Held owner threads are block parameters just like ordinary ones. Their
 * view survives a successful clone and must end inside its failure pad. */
static XrLirOp inline_thread_release(const XrLirModule *m, const XrLirValueData *value) {
    if (value->held)
        return value->type == XR_LIR_ARRAY || value->type == XR_LIR_STRING ? XR_LIR_HELD_DROP : XR_LIR_OP_INVALID;
    if (value->type == XR_LIR_ARRAY) return XR_LIR_ARRAY_DROP;
    return xr_lir_internal_failure_release(m, value->type);
}

static bool inline_used_after(const XrLirBlockData *data, uint32_t at, uint32_t id) {
    for (uint32_t n = at + 1; n < data->instruction_count; ++n) {
        const XrLirInstructionView *v = &data->instructions[n].view;
        for (uint32_t a = 0; a < v->operand_count; ++a) if (v->operands[a] == id) return true;
        for (uint32_t e = 0; e < v->edge_count; ++e)
            for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                if (v->edges[e].arguments[a] == id) return true;
    }
    return false;
}
/* Whether the block uses a sum after the call whose String it took before
 * the call. What is left of such a sum is dropped in the same block and
 * cannot travel through the blocks of an expansion. */
static bool inline_splits_taken_sum(const Inliner *c, uint32_t function, uint32_t block, uint32_t call) {
    const XrLirBlockData *data = &c->input->functions[function - 1].blocks[block - 1];
    for (uint32_t n = 0; n < call; ++n) {
        const XrLirInstructionView *v = &data->instructions[n].view;
        if (v->op == XR_LIR_SUM_TAKE && inline_used_after(data, call, v->operands[0])) return true;
    }
    return false;
}

/* Owners the caller still holds after a call at ordinal call of its block:
 * block parameters and earlier results that a later instruction or an edge of
 * the same block uses. Each block owns its own managed values, so these must
 * travel through every block an inlined callee adds. Function formals are
 * borrowed in every block and never travel. */
/* The caller owners that stay alive across a call. A cloned failure landing
 * releases them, so releasable reports whether each has a single release. */
static uint32_t inline_threads(const Inliner *c, uint32_t function, uint32_t block, uint32_t call,
    uint32_t *output, bool *releasable) {
    const XrLirFunctionData *f = &c->input->functions[function - 1];
    const XrLirBlockData *data = &f->blocks[block - 1];
    uint32_t count = 0;
    for (uint32_t k = 0; k < data->parameter_count + call; ++k) {
        uint32_t id = k < data->parameter_count ? data->parameters[k] :
            data->instructions[k - data->parameter_count].view.result;
        if (!id || !xr_lir_block_owner_type(c->input, f->values[id - 1].type) ||
            xr_lir_internal_unowned_value(f, id)) continue;
        if (!inline_used_after(data, call, id)) continue;
        if (releasable && inline_thread_release(c->input, &f->values[id - 1]) == XR_LIR_OP_INVALID)
            *releasable = false;
        if (output) output[count] = id;
        ++count;
    }
    return count;
}
static bool inline_block_in_loop(const XrLirLoopReads *loops, uint32_t block) {
    for (uint32_t l = 0; l < loops->loop_count; ++l)
        if (loops->inside[(size_t)l * (loops->block_count + 1) + block]) return true;
    return false;
}
/* Finds the functions with a loop whose calls this pass expands. A copy of such
 * a function would have those calls as they were before, and would pay for them
 * in every round of the loop to save the one call of the function. A call of
 * such a function stays, so it does not count for the loops around it. */
static XrLirStatus inline_loop_expansions(Inliner *c) {
    for (uint32_t n = 0; n < c->finished_count; ++n) {
        InlineFunction *info = &c->info[c->finished[n]];
        bool calls = false;
        for (size_t e = info->first; info->eligible && e < info->first + info->count; ++e) {
            const InlineFunction *callee = &c->info[c->edges[e]];
            calls |= callee->eligible && !callee->straight && !callee->expands_in_loop;
        }
        if (!calls || inline_caller_blocked(c, info)) continue;
        XrLirLoopReads loops = {0};
        XrLirStatus status = xr_lir_loop_reads(c->input, (XrLirFunction){c->input, c->finished[n]}, &loops);
        // An unanalysable caller keeps its calls.
        if (status != XR_LIR_OK) loops.loop_count = 0;
        for (uint32_t block = 0; loops.loop_count && block < info->view.block_count; ++block) {
            if (!inline_block_in_loop(&loops, block + 1)) continue;
            const XrLirBlockView view = inline_block_view(c, c->finished[n], block + 1);
            for (uint32_t i = 0; i < view.instruction_count; ++i) {
                const XrLirInstructionView v = inline_view(c, c->finished[n], block + 1, i);
                info->expands_in_loop |= v.op == XR_LIR_CALL && c->info[v.callee].eligible &&
                    !c->info[v.callee].straight && !c->info[v.callee].expands_in_loop;
            }
        }
        xr_lir_loop_reads_free(&loops);
        if (status == XR_LIR_OUT_OF_MEMORY) return status;
    }
    return XR_LIR_OK;
}
/* Managed inlining expands only calls inside a natural loop of the caller.
 * That is where removing a call pays; elsewhere a call runs once per entry,
 * while each expansion copies the callee and threads every surviving owner
 * through its blocks, which made straight-line library functions several
 * times larger and their C slow to compile. */
static XrLirStatus inline_plan(InlineBody *b) {
    uint64_t added_blocks = 0, added_values = 0, added_instructions = 0;
    size_t offset = 0;
    XrLirLoopReads loops = {0};
    if (b->owner->managed) {
        XrLirStatus status = xr_lir_loop_reads(b->owner->input, (XrLirFunction){b->owner->input, b->source}, &loops);
        if (status == XR_LIR_OUT_OF_MEMORY) {
            xr_lir_loop_reads_free(&loops);
            return status;
        }
        // An unanalysable caller keeps its calls.
        if (status != XR_LIR_OK) loops.loop_count = 0;
    }
    for (uint32_t block = 0; block < b->view.block_count; ++block) {
        b->blocks[block + 1].first = offset;
        XrLirBlockView view = inline_block_view(b->owner, b->source, block + 1);
        bool looped = !b->owner->managed || inline_block_in_loop(&loops, block + 1);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView v = inline_view(b->owner, b->source, block + 1, n);
            if (v.op != XR_LIR_CALL || !looped) continue;
            const InlineFunction *callee = &b->owner->info[v.callee];
            if (!callee->eligible || callee->straight ||
                inline_caller_blocked(b->owner, &b->owner->info[b->source])) continue;
            if (b->owner->managed && callee->expands_in_loop) continue;
            /* A function that waits comes back on another C stack, and there a
             * call that takes such a closure is one that may wait. */
            if (callee->frame_closures && b->view.may_suspend && b->owner->waiting_values) continue;
            /* What the callee makes of a formal has no owner of its own, and here the formal becomes one. */
            if (callee->lent_functions &&
                inline_lends_function(b->owner, &b->owner->input->functions[b->source - 1], &v)) continue;
            /* Without threads nothing would release owners the edge carries. */
            if (!b->owner->managed && n + 2 < view.instruction_count &&
                inline_view(b->owner, b->source, block + 1, n + 1).op == XR_LIR_FAIL_STATUS) {
                XrLirInstructionView term = inline_view(b->owner, b->source, block + 1, n + 2);
                if (term.edges[1].argument_count) continue;
            }
            if (callee->view.value_count < callee->view.parameter_count) {
                xr_lir_loop_reads_free(&loops);
                return XR_LIR_VERIFY_ERROR;
            }
            uint64_t blocks = (uint64_t)callee->view.block_count + 1;
            bool releasable = true;
            uint64_t threads = b->owner->managed ?
                inline_threads(b->owner, b->source, block + 1, n, NULL, &releasable) : 0;
            if (b->owner->managed && inline_splits_taken_sum(b->owner, b->source, block + 1, n)) continue;
            /* A callee's failure landing must be able to release the caller's owners. */
            if (callee->failure_edges && b->view.may_suspend && !releasable) continue;
            uint64_t values = callee->view.value_count - callee->view.parameter_count +
                blocks * threads + (b->owner->managed ? callee->view.parameter_count : 0);
            if (blocks > 32 - added_blocks || values > 256 - added_values ||
                callee->instructions > 512 - added_instructions ||
                (uint64_t)b->view.block_count + added_blocks + blocks > UINT32_MAX ||
                (uint64_t)b->view.value_count + added_values + values > UINT32_MAX) continue;
            b->sites[offset + n] = true;
            added_blocks += blocks; added_values += values; added_instructions += callee->instructions;
            if (callee->scratch > b->scratch) b->scratch = callee->scratch;
        }
        offset += view.instruction_count;
    }
    xr_lir_loop_reads_free(&loops);
    return XR_LIR_OK;
}
static XrLirStatus inline_body_storage(InlineBody *b, bool plan) {
    uint64_t blocks = (uint64_t)b->view.block_count + 1;
    uint64_t values = (uint64_t)b->view.value_count + 1;
    b->blocks = inline_storage(blocks, sizeof(*b->blocks));
    b->stack = inline_storage(b->view.block_count, sizeof(*b->stack));
    b->values = inline_storage(values, sizeof(*b->values));
    b->types = inline_storage(b->view.value_count, sizeof(*b->types));
    if (!b->blocks || !b->stack || !b->values || (b->view.value_count && !b->types))
        return XR_LIR_OUT_OF_MEMORY;
    if (plan) {
        b->sites = inline_storage(b->owner->info[b->source].instructions, sizeof(*b->sites));
        if (!b->sites) return XR_LIR_OUT_OF_MEMORY;
        XrLirStatus status = inline_plan(b);
        if (status != XR_LIR_OK) return status;
    }
    b->arguments = inline_storage(b->scratch, sizeof(*b->arguments));
    return b->scratch && !b->arguments ? XR_LIR_OUT_OF_MEMORY : XR_LIR_OK;
}
/* Every source block gets its own parameters, then the call site's threads
 * and, for the entry, the consumed formals. Facts follow their source values. */
static XrLirStatus inline_blocks(InlineBody *b, uint32_t caller) {
    const Inliner *c = b->owner;
    const XrLirModule *input = c->input;
    uint32_t consumed = 0;
    for (uint32_t p = 0; b->consumed && p < b->view.parameter_count; ++p)
        consumed += xr_lir_function_consumes(&b->view, p);
    for (uint32_t block = 0; block < b->view.block_count; ++block) {
        if (b->blocks[block + 1].dropped) continue;
        XrLirBlockView view = inline_block_view(c, b->source, block + 1);
        bool entry = block + 1 == b->view.entry;
        uint64_t count = (uint64_t)view.parameter_count + b->thread_count + (entry ? consumed : 0);
        XrLirType *types = count ? inline_storage(count, sizeof(*types)) : NULL;
        if (count && !types) return XR_LIR_OUT_OF_MEMORY;
        uint32_t n = 0;
        for (uint32_t p = 0; p < view.parameter_count; ++p)
            xr_lir_value_type(input, (XrLirValue){input, b->source, view.parameters[p]}, &types[n++]);
        for (uint32_t k = 0; k < b->thread_count; ++k)
            xr_lir_value_type(input, (XrLirValue){input, caller, b->thread_source[k]}, &types[n++]);
        for (uint32_t p = 0; entry && b->consumed && p < b->view.parameter_count; ++p)
            if (xr_lir_function_consumes(&b->view, p)) types[n++] = b->view.parameter_types[p];
        XrLirStatus status = xr_lir_add_block(c->output, b->destination, types, (uint32_t)count,
            &b->blocks[block + 1].entry);
        xr_free(types);
        if (status != XR_LIR_OK) return status;
        n = 0;
        for (uint32_t p = 0; p < view.parameter_count; ++p, ++n) {
            XrLirType type = XR_LIR_TYPE_INVALID;
            xr_lir_value_type(input, (XrLirValue){input, b->source, view.parameters[p]}, &type);
            status = xr_lir_block_parameter(c->output, b->blocks[block + 1].entry, n, &b->values[view.parameters[p]]);
            if (status == XR_LIR_OK) status = lir_copy_array_value(input,
                (XrLirValue){input, b->source, view.parameters[p]}, b->values[view.parameters[p]]);
            if (status != XR_LIR_OK) return status;
            if (type == XR_LIR_STATE_REF) {
                XrLirStateReference shape;
                status = xr_lir_state_reference_view(input,
                    (XrLirValue){input, b->source, view.parameters[p]}, &shape);
                if (status == XR_LIR_OK) status = xr_lir_set_state_reference(c->output,
                    b->values[view.parameters[p]], &shape);
                if (status != XR_LIR_OK) return status;
            }
        }
        for (uint32_t k = 0; k < b->thread_count; ++k, ++n) {
            XrLirValue *thread = &b->threads[(size_t)(block + 1) * b->thread_count + k];
            status = xr_lir_block_parameter(c->output, b->blocks[block + 1].entry, n, thread);
            if (status == XR_LIR_OK) status = lir_copy_array_value(input,
                (XrLirValue){input, caller, b->thread_source[k]}, *thread);
            if (status != XR_LIR_OK) return status;
        }
        for (uint32_t p = 0; entry && b->consumed && p < b->view.parameter_count; ++p) {
            if (!xr_lir_function_consumes(&b->view, p)) continue;
            status = xr_lir_block_parameter(c->output, b->blocks[block + 1].entry, n++, &b->consumed[p]);
            if (status == XR_LIR_OK) status = lir_copy_array_value(input,
                (XrLirValue){input, b->source, b->view.parameters[p]}, b->consumed[p]);
            if (status != XR_LIR_OK) return status;
        }
    }
    return XR_LIR_OK;
}
static void inline_walk_start(InlineBody *b) {
    b->depth = 1;
    b->blocks[b->view.entry].visited = true;
    b->stack[0] = (InlineFrame){b->view.entry, 0, 0, b->blocks[b->view.entry].entry};
}
static bool inline_next(InlineBody *b, InlineFrame **location, XrLirInstructionView *instruction) {
    while (b->depth) {
        InlineFrame *frame = &b->stack[b->depth - 1];
        XrLirBlockView view = inline_block_view(b->owner, b->source, frame->block);
        if (frame->instruction < view.instruction_count) {
            *location = frame;
            *instruction = inline_view(b->owner, b->source, frame->block, frame->instruction++);
            return true;
        }
        XrLirInstructionView term = inline_view(b->owner, b->source, frame->block, view.instruction_count - 1);
        uint32_t edges = b->blocks[frame->block].normal_only ? 1u : term.edge_count;
        if (frame->next < edges) {
            uint32_t target = term.edges[frame->next++].target;
            if (!b->blocks[target].visited) {
                XR_DCHECK(b->depth < b->view.block_count, "Entry DFS discovers each source block once");
                b->blocks[target].visited = true;
                b->stack[b->depth++] = (InlineFrame){target, 0, 0, b->blocks[target].entry};
            }
        } else --b->depth;
    }
    return false;
}
static XrLirStatus inline_arguments(InlineBody *b, const uint32_t *ids, uint32_t count, size_t offset) {
    if ((uint64_t)count + offset > b->scratch) return XR_LIR_VERIFY_ERROR;
    for (uint32_t i = 0; i < count; ++i) {
        if (!ids[i] || ids[i] > b->view.value_count || !b->values[ids[i]].id)
            return XR_LIR_VERIFY_ERROR;
        b->arguments[offset + i] = b->values[ids[i]];
    }
    return XR_LIR_OK;
}
static XrLirStatus inline_jump(Inliner *c, XrLirBlock from, XrLirBlock to,
    const XrLirValue *arguments, uint32_t count, XrLirSource source) {
    XrLirInstruction branch = {.op = XR_LIR_BR, .type = XR_LIR_UNIT,
        .edges = {{to, count ? arguments : NULL, count}}, .edge_count = 1, .source = source};
    return xr_lir_set_terminator(c->output, from, &branch);
}
/* A borrowed managed formal reads the thread its block received. */
static void inline_formals(InlineBody *b, uint32_t block) {
    if (!b->formal_thread || !b->thread_count) return;
    const XrLirValue *threads = &b->threads[(size_t)block * b->thread_count];
    for (uint32_t p = 0; p < b->view.parameter_count; ++p)
        if (b->formal_thread[p] != UINT32_MAX) b->values[b->view.parameters[p]] = threads[b->formal_thread[p]];
}
static XrLirStatus inline_instruction(InlineBody *b, XrLirBlock cursor,
    const XrLirInstructionView *v, XrLirBlock continuation, uint32_t block);
/* The call becomes the instructions of the function. Every value of the
 * caller stays in its block, and the result is whatever the function returned. */
static XrLirStatus inline_straight(InlineBody *caller, XrLirBlock cursor, const XrLirInstructionView *call,
    uint32_t block) {
    const InlineFunction *info = &caller->owner->info[call->callee];
    InlineBody clone = {.owner = caller->owner, .source = call->callee, .caller = caller->source,
        .destination = caller->destination, .view = info->view, .scratch = info->scratch,
        .synchronous = caller->synchronous};
    XrLirStatus status = inline_body_storage(&clone, false);
    inline_formals(caller, block);
    for (uint32_t p = 0; p < call->operand_count && status == XR_LIR_OK; ++p) {
        uint32_t id = call->operands[p];
        if (!id || id > caller->view.value_count || !caller->values[id].id) status = XR_LIR_VERIFY_ERROR;
        else clone.values[clone.view.parameters[p]] = caller->values[id];
    }
    const XrLirBlockView body = inline_block_view(caller->owner, clone.source, clone.view.entry);
    for (uint32_t n = 0; n < body.instruction_count && status == XR_LIR_OK; ++n) {
        const XrLirInstructionView v = inline_view(caller->owner, clone.source, clone.view.entry, n);
        if (v.op != XR_LIR_RET) status = inline_instruction(&clone, cursor, &v, (XrLirBlock){0}, clone.view.entry);
        else if (call->result) caller->values[call->result] = clone.values[v.operands[0]];
    }
    inline_body_free(&clone);
    return status;
}
static XrLirStatus inline_copy(InlineBody *b, XrLirBlock cursor,
    const XrLirInstructionView *v, XrLirBlock continuation, uint32_t block) {
    if (v->op == XR_LIR_SLICE_CLEANUP)
        return lir_slice_copy_cleanup_record(&b->cleanups, b->owner->output, cursor, v);
    /* No cancellation can reach a synchronous caller, so its cleanups have
     * none to hold off, and a function that nothing cancels has no mask. */
    if (b->synchronous && (v->op == XR_LIR_CANCEL_MASK || v->op == XR_LIR_CANCEL_UNMASK)) return XR_LIR_OK;
    XrLirInstructionView normal;
    if (b->blocks[block].pruned && v->op == XR_LIR_FAIL_STATUS) return XR_LIR_OK;
    if (b->blocks[block].pruned && v->op == XR_LIR_FAIL_BR) {
        normal = (XrLirInstructionView){.op = XR_LIR_BR, .type = XR_LIR_UNIT, .edge_count = 1, .source = v->source};
        normal.edges[0] = v->edges[0];
        v = &normal;
    }
    const XrLirValue *threads = b->thread_count ? &b->threads[(size_t)block * b->thread_count] : NULL;
    inline_formals(b, block);
    if (b->consumed && v->op == XR_LIR_PARAMETER_ADOPT) {
        /* The consumed formal already entered as this clone's own owner. */
        for (uint32_t p = 0; p < b->view.parameter_count; ++p)
            if (b->view.parameters[p] == v->operands[0] && b->consumed[p].id) {
                b->values[v->result] = b->consumed[p];
                return XR_LIR_OK;
            }
        return XR_LIR_VERIFY_ERROR;
    }
    if (continuation.id && v->op == XR_LIR_RET) {
        uint32_t count = 0;
        if (v->operand_count) {
            XrLirValue value = b->values[v->operands[0]];
            if (!value.id) return XR_LIR_VERIFY_ERROR;
            b->exit[count++] = value;
        }
        for (uint32_t k = 0; k < b->thread_count; ++k) b->exit[count++] = threads[k];
        return inline_jump(b->owner, cursor, continuation, b->exit, count, v->source);
    }
    /* A failed clone enters the caller's original landing with the callee's
     * status. It may release live Tasks even when the edge has no explicit
     * arguments. Forward each managed owner from this clone's current block. */
    if (v->op == XR_LIR_FAIL_RETURN && b->failure_edge) {
        b->exit[0] = b->values[v->operands[0]];
        for (uint32_t a = 0; a < b->failure_edge->argument_count; ++a) {
            uint32_t id = b->failure_edge->arguments[a];
            b->exit[a + 1] = b->caller_values[id];
            for (uint32_t k = 0; k < b->thread_count; ++k)
                if (b->thread_source[k] == id) b->exit[a + 1] = threads[k];
        }
        return inline_jump(b->owner, cursor, b->failure, b->exit, b->failure_edge->argument_count + 1, v->source);
    }
    /* Leaving the callee with a failure leaves the caller: the landing also
     * releases the caller owners it received, latest first. */
    for (uint32_t k = b->thread_count; continuation.id && v->op == XR_LIR_FAIL_RETURN && k-- > 0;) {
        const XrLirModule *input = b->owner->input;
        const XrLirValueData *value = &input->functions[b->caller - 1].values[b->thread_source[k] - 1];
        XrLirInstruction release = {.op = inline_thread_release(input, value),
            .type = XR_LIR_UNIT, .operands = &threads[k], .operand_count = 1, .source = v->source};
        XrLirStatus status = release.op == XR_LIR_OP_INVALID ? XR_LIR_VERIFY_ERROR :
            xr_lir_emit_effect(b->owner->output, cursor, &release);
        if (status != XR_LIR_OK) return status;
    }
    XrLirInstruction copy = {.op = v->op, .type = v->type, .predicate = v->predicate,
        .operands = v->operand_count ? b->arguments : NULL, .operand_count = v->operand_count,
        .bits = v->bits, .intrinsic = v->intrinsic, .edge_count = v->edge_count, .source = v->source};
    if (v->callee) copy.callee = b->owner->functions[v->callee];
    XrLirStatus status = inline_arguments(b, v->operands, v->operand_count, 0);
    if (status != XR_LIR_OK) return status;
    size_t offset = v->operand_count;
    for (uint32_t e = 0; e < v->edge_count; ++e) {
        XrLirEdgeView edge = v->edges[e];
        if (!edge.target || edge.target > b->view.block_count || !b->blocks[edge.target].entry.id)
            return XR_LIR_VERIFY_ERROR;
        status = inline_arguments(b, edge.arguments, edge.argument_count, offset);
        if (status != XR_LIR_OK) return status;
        /* Every cloned edge carries the caller's threads after its own arguments. */
        uint32_t count = edge.argument_count + b->thread_count;
        if ((uint64_t)offset + count > b->scratch) return XR_LIR_VERIFY_ERROR;
        for (uint32_t k = 0; k < b->thread_count; ++k) b->arguments[offset + edge.argument_count + k] = threads[k];
        copy.edges[e] = (XrLirEdge){b->blocks[edge.target].entry, count ? b->arguments + offset : NULL, count};
        offset += count;
    }
    if (xr_lir_internal_terminal(v->op))
        return xr_lir_set_terminator(b->owner->output, cursor, &copy);
    if (v->result) return xr_lir_emit_value(b->owner->output, cursor, &copy, &b->values[v->result]);
    return xr_lir_emit_effect(b->owner->output, cursor, &copy);
}
static XrLirStatus inline_instruction(InlineBody *b, XrLirBlock cursor,
    const XrLirInstructionView *v, XrLirBlock continuation, uint32_t block) {
    const bool straight = v->op == XR_LIR_CALL && b->owner->info[v->callee].straight &&
        !b->owner->info[b->source].fixed_shape;
    return straight ? inline_straight(b, cursor, v, block) : inline_copy(b, cursor, v, continuation, block);
}
static void inline_prune(InlineBody *b);
static XrLirStatus inline_site(InlineBody *caller, XrLirBlock *cursor,
    const XrLirInstructionView *call, uint32_t block, uint32_t index) {
    Inliner *c = caller->owner;
    const InlineFunction *info = &c->info[call->callee];
    InlineBody clone = {.owner = c, .source = call->callee, .caller = caller->source, .destination = caller->destination,
        .view = info->view, .scratch = info->scratch, .synchronous = !caller->view.may_suspend};
    uint32_t *threads = NULL;
    XrLirValue *outgoing = NULL, *landing = NULL;
    XrLirType *types = NULL;
    uint32_t formals = clone.view.parameter_count;
    if (c->managed) {
        const XrLirBlockData *data = &c->input->functions[caller->source - 1].blocks[block - 1];
        uint64_t bound = (uint64_t)data->parameter_count + data->instruction_count;
        threads = inline_storage(bound ? bound : 1, sizeof(*threads));
        if (!threads) return XR_LIR_OUT_OF_MEMORY;
        clone.thread_count = inline_threads(c, caller->source, block, index, threads, NULL);
        clone.thread_source = threads;
        clone.scratch += 2u * (uint64_t)clone.thread_count;
    }
    uint32_t tail = clone.thread_count;
    if (caller->blocks[block].pruned && info->failure_edges) {
        const XrLirBlockData *data = &c->input->functions[caller->source - 1].blocks[block - 1];
        if (index + 3 == data->instruction_count) {
            clone.failure_edge = &data->instructions[index + 2].view.edges[1];
            clone.failure = caller->blocks[clone.failure_edge->target].entry;
            clone.caller_values = caller->values;
            if (clone.failure_edge->argument_count > tail) tail = clone.failure_edge->argument_count;
        }
    }
    XrLirStatus status = inline_body_storage(&clone, false);
    if (status == XR_LIR_OK && clone.synchronous) inline_prune(&clone);
    if (status == XR_LIR_OK) {
        clone.exit = inline_storage((uint64_t)tail + 1, sizeof(*clone.exit));
        if (!clone.exit) status = XR_LIR_OUT_OF_MEMORY;
    }
    if (status == XR_LIR_OK && c->managed) {
        uint64_t slots = ((uint64_t)clone.view.block_count + 1) * (clone.thread_count ? clone.thread_count : 1);
        clone.threads = inline_storage(slots, sizeof(*clone.threads));
        clone.consumed = inline_storage(formals ? formals : 1, sizeof(*clone.consumed));
        clone.formal_thread = inline_storage(formals ? formals : 1, sizeof(*clone.formal_thread));
        outgoing = inline_storage((uint64_t)clone.thread_count + formals + 1, sizeof(*outgoing));
        landing = inline_storage((uint64_t)clone.thread_count + 1, sizeof(*landing));
        types = inline_storage((uint64_t)clone.thread_count + 1, sizeof(*types));
        if (!clone.threads || !clone.consumed || !clone.formal_thread || !outgoing || !landing || !types)
            status = XR_LIR_OUT_OF_MEMORY;
        for (uint32_t p = 0; status == XR_LIR_OK && p < formals; ++p) clone.formal_thread[p] = UINT32_MAX;
    }
    XrLirBlock continuation = {0};
    uint32_t sent = 0;
    for (uint32_t k = 0; status == XR_LIR_OK && k < clone.thread_count; ++k) outgoing[sent++] = caller->values[threads[k]];
    for (uint32_t p = 0; p < call->operand_count && status == XR_LIR_OK; ++p) {
        uint32_t id = call->operands[p];
        if (!id || id > caller->view.value_count || !caller->values[id].id) { status = XR_LIR_VERIFY_ERROR; break; }
        if (clone.consumed && xr_lir_function_consumes(&clone.view, p)) continue;
        uint32_t thread = UINT32_MAX;
        for (uint32_t k = 0; k < clone.thread_count; ++k)
            if (threads[k] == id) thread = k;
        if (clone.formal_thread) clone.formal_thread[p] = thread;
        if (thread == UINT32_MAX) {
            /* A managed formal must read an unowned value or a thread. */
            const XrLirFunctionData *from = &c->input->functions[caller->source - 1];
            if (c->managed && xr_lir_block_owner_type(c->input, from->values[id - 1].type) &&
                !xr_lir_internal_unowned_value(from, id))
                status = XR_LIR_VERIFY_ERROR;
            clone.values[clone.view.parameters[p]] = caller->values[id];
        }
    }
    /* Consumed actuals enter after the threads, in formal order. */
    for (uint32_t p = 0; clone.consumed && p < call->operand_count && status == XR_LIR_OK; ++p)
        if (xr_lir_function_consumes(&clone.view, p)) outgoing[sent++] = caller->values[call->operands[p]];
    if (status == XR_LIR_OK) {
        /* The continuation takes the result, then the threads. */
        uint32_t count = 0;
        const XrLirType *signature = &call->type;
        if (types) {
            if (call->result) types[count++] = call->type;
            for (uint32_t k = 0; k < clone.thread_count; ++k)
                xr_lir_value_type(c->input, (XrLirValue){c->input, caller->source, threads[k]}, &types[count++]);
            signature = types;
        } else count = call->result ? 1u : 0u;
        status = xr_lir_add_block(c->output, caller->destination, count ? signature : NULL, count, &continuation);
    }
    if (status == XR_LIR_OK && call->result) {
        status = xr_lir_block_parameter(c->output, continuation, 0, &caller->values[call->result]);
        if (status == XR_LIR_OK && c->managed) status = lir_copy_array_value(c->input,
            (XrLirValue){c->input, caller->source, call->result}, caller->values[call->result]);
    }
    for (uint32_t k = 0; status == XR_LIR_OK && k < clone.thread_count; ++k) {
        status = xr_lir_block_parameter(c->output, continuation, (call->result ? 1u : 0u) + k, &landing[k]);
        if (status == XR_LIR_OK) status = lir_copy_array_value(c->input,
            (XrLirValue){c->input, caller->source, threads[k]}, landing[k]);
    }
    if (status == XR_LIR_OK) status = inline_blocks(&clone, caller->source);
    if (status == XR_LIR_OK)
        status = inline_jump(c, *cursor, clone.blocks[clone.view.entry].entry, outgoing, sent, call->source);
    if (status == XR_LIR_OK) {
        inline_walk_start(&clone);
        InlineFrame *frame; XrLirInstructionView v;
        while (status == XR_LIR_OK && inline_next(&clone, &frame, &v))
            status = inline_instruction(&clone, frame->cursor, &v, continuation, frame->block);
    }
    if (status == XR_LIR_OK)
        status = lir_slice_copy_cleanup_finish(&clone.cleanups, c->output,
            clone.destination, clone.values, clone.view.value_count);
    /* The rest of the caller's block owns the threads through the continuation. */
    for (uint32_t k = 0; status == XR_LIR_OK && k < clone.thread_count; ++k) caller->values[threads[k]] = landing[k];
    // Original incoming edges still target the prefix; only emission advances.
    if (status == XR_LIR_OK) *cursor = continuation;
    inline_body_free(&clone);
    xr_free(threads); xr_free(outgoing); xr_free(landing); xr_free(types);
    return status;
}

/* An expanded call no longer tests a status after the clone returns.
 * Its failed exits can still need the caller's landing. A clone in a
 * synchronous caller tests no status at all. */
static void inline_prune(InlineBody *b) {
    const XrLirModule *input = b->owner->input;
    /* Walk the edges the copy will actually emit. A landing can have
     * several predecessors or own a whole chain of cleanup blocks. The
     * expansion walk below reuses this scratch stack after planning. */
    uint32_t depth = 0;
    b->stack[depth++].block = b->view.entry;
    b->blocks[b->view.entry].visited = true;
    while (depth) {
        uint32_t block = b->stack[--depth].block;
        XrLirBlockView view = inline_block_view(b->owner, b->source, block);
        XrLirInstructionView term = inline_view(b->owner, b->source, block, view.instruction_count - 1);
        if (term.op == XR_LIR_FAIL_BR && view.instruction_count >= 3) {
            uint32_t index = view.instruction_count - 3;
            XrLirInstructionView point = inline_view(b->owner, b->source, block, index);
            if (b->synchronous) {
                b->blocks[block].pruned = b->blocks[block].normal_only = true;
            } else if (point.op == XR_LIR_CALL && point.callee) {
                bool expanded = b->sites && b->sites[b->blocks[block].first + index];
                b->blocks[block].pruned = expanded || !input->functions[point.callee - 1].may_suspend;
                b->blocks[block].normal_only = expanded ? !b->owner->info[point.callee].failure_edges :
                    b->blocks[block].pruned;
            }
        }
        uint32_t edges = b->blocks[block].normal_only ? 1u : term.edge_count;
        for (uint32_t e = 0; e < edges; ++e) {
            uint32_t target = term.edges[e].target;
            if (b->blocks[target].visited) continue;
            XR_DCHECK(depth < b->view.block_count, "Pruning visits each block at most once");
            b->blocks[target].visited = true;
            b->stack[depth++].block = target;
        }
    }
    for (uint32_t i = 0; i < b->view.block_count; ++i) {
        b->blocks[i + 1].dropped = !b->blocks[i + 1].visited;
        b->blocks[i + 1].visited = false;
    }
}
static XrLirStatus inline_definition(Inliner *c, uint32_t id) {
    InlineBody body = {.owner = c, .source = id, .destination = c->functions[id],
        .view = c->info[id].view, .scratch = c->info[id].scratch};
    XrLirStatus status = inline_body_storage(&body, true);
    if (status == XR_LIR_OK) inline_prune(&body);
    if (status == XR_LIR_OK) status = xr_lir_define_function(c->output, body.destination);
    for (uint32_t p = 0; p < body.view.parameter_count && status == XR_LIR_OK; ++p) {
        status = xr_lir_function_parameter(c->output, body.destination, p, &body.values[body.view.parameters[p]]);
    }
    if (status == XR_LIR_OK) status = inline_blocks(&body, 0);
    if (status == XR_LIR_OK)
        status = xr_lir_set_entry(c->output, body.destination, body.blocks[body.view.entry].entry);
    if (status == XR_LIR_OK) {
        inline_walk_start(&body);
        InlineFrame *frame; XrLirInstructionView v;
        while (status == XR_LIR_OK && inline_next(&body, &frame, &v)) {
            size_t site = body.blocks[frame->block].first + frame->instruction - 1;
            if (body.sites && body.sites[site])
                status = inline_site(&body, &frame->cursor, &v, frame->block, frame->instruction - 1);
            else status = inline_instruction(&body, frame->cursor, &v, (XrLirBlock){0}, frame->block);
        }
    }
    if (status == XR_LIR_OK)
        status = lir_slice_copy_cleanup_finish(&body.cleanups, c->output,
            body.destination, body.values, body.view.value_count);
    inline_body_free(&body);
    return status;
}

/* Any call of a straight function goes. Other managed expansion requires a
 * natural loop in the caller. The verifier rejects every edge into the entry,
 * so a one-block caller cannot loop. Leave multi-block callers to inline_plan,
 * including its size limits. */
static bool inline_candidates(const Inliner *c) {
    for (uint32_t f = 1; f <= c->count; ++f) {
        const InlineFunction *caller = &c->info[f];
        if (caller->view.kind != XR_LIR_FUNCTION_DEFINITION || caller->fixed_shape) continue;
        const bool loops = caller->view.block_count > 1 && !inline_caller_blocked(c, caller);
        for (size_t e = caller->first; e < caller->first + caller->count; ++e)
            if (c->info[c->edges[e]].straight || (loops && c->info[c->edges[e]].eligible)) return true;
    }
    return false;
}
static void inline_free(Inliner *c) {
    xr_free(c->info); xr_free(c->functions); xr_free(c->edges);
    xr_free(c->active); xr_free(c->finished); xr_free(c->graph_stack);
}
static XrLirStatus inline_module(const XrLirModule *input, XrLirModule **output, bool managed) {
    if (!output || *output || !xr_lir_module_is_readable(input)) return XR_LIR_INVALID_ARGUMENT;
    XrLirStatus status = XR_LIR_OK;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    status = xr_lir_verify(input, NULL);
    if (status != XR_LIR_OK) return status;
#endif
    Inliner c = {.input = input, .count = xr_lir_function_count(input), .managed = managed};
    status = inline_graph_storage(&c);
    if (status == XR_LIR_OK) { inline_graph_edges(&c); inline_components(&c); }
    /* With nothing to expand the managed entry publishes no copy. */
    bool unchanged = status == XR_LIR_OK && managed && !inline_candidates(&c);
    if (unchanged) {
        inline_free(&c);
        return XR_LIR_OK;
    }
    if (status == XR_LIR_OK && managed) status = inline_loop_expansions(&c);
    if (status == XR_LIR_OK) status = inline_registry(&c);
    if (status == XR_LIR_OK) status = inline_declarations(&c);
    for (uint32_t f = 0; f < c.count && status == XR_LIR_OK; ++f)
        if (c.info[f + 1].view.kind == XR_LIR_FUNCTION_DEFINITION) status = inline_definition(&c, f + 1);
    if (status == XR_LIR_OK) status = xr_lir_module_finish(c.output, NULL);
    inline_free(&c);
    if (status == XR_LIR_OK) *output = c.output;
    else xr_lir_module_destroy(c.output);
    return status;
}
XR_FUNC XrLirStatus xr_lir_inline(const XrLirModule *input, XrLirModule **output) {
    return inline_module(input, output, false);
}
XR_FUNC XrLirStatus xr_lir_inline_managed(const XrLirModule *input, XrLirModule **output) {
    return inline_module(input, output, true);
}
