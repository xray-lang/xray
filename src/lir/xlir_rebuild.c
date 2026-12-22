/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_rebuild.c - Copy finished SSA without borrowing its backing storage
 *
 * KEY CONCEPT:
 *   Predeclare functions, blocks and parameters, then construct ordinary values
 *   in entry-rooted discovery order. Dominators precede uses even when their
 *   storage ordinals do not; successor ordinals keep parallel edges distinct.
 */
#include "xlir_rebuild.h"
#include "xlir_rebuild_internal.h"
#include "xlir_builder.h"
#include "xlir_verify.h"
#include "xlir_state.h"
#include "xlir_array_copy.h"
#include "xlir_callable_copy.h"
#include "xlir_slice_copy.h"
#include "xlir_types.h"
#include "xlir_map.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"

/* tail is the last source block fused into this one, zero for itself. */
typedef struct { XrLirBlock handle; bool emitted; uint32_t tail; } RebuildBlock;
typedef struct { uint32_t block, next; } RebuildFrame;
typedef struct {
    const XrLirModule *input;
    XrLirModule *output;
    XrLirFunction *functions;
    XrLirFunction source;
    XrLirFunctionView view;
    RebuildBlock *blocks;
    RebuildFrame *stack;
    XrLirValue *values, *arguments;
    XrLirType *types;
    const XrLirCopyPlan *plan;
    LirSliceCopyCleanups cleanups;
} Rebuild;

struct XrLirCopyEmitter { Rebuild *rebuild; XrLirBlock block; };

static void *rebuild_storage(size_t count, size_t size) {
    return count && count <= SIZE_MAX / size ? xr_calloc(count, size) : NULL;
}

static XrLirStatus rebuild_registry(Rebuild *c) {
    uint32_t count = xr_lir_intrinsic_count(c->input);
    XrLirIntrinsic *entries = count ? rebuild_storage(count, sizeof(*entries)) : NULL;
    if (count && !entries) return XR_LIR_OUT_OF_MEMORY;
    XrLirStatus status = XR_LIR_OK;
    for (uint32_t i = 0; i < count; ++i) {
        status = xr_lir_intrinsic_at(c->input, i, &entries[i]);
        if (status != XR_LIR_OK) break;
    }
    if (status == XR_LIR_OK) {
        XrLirRegistry registry = {entries, count};
        status = xr_lir_module_create(NULL, &c->output);
        if (status == XR_LIR_OK) status = xr_lir_copy_types(c->output, c->input);
        if (status == XR_LIR_OK) status = xr_lir_set_registry(c->output, &registry);
    }
    // The registry copied parameter slices while their source was still live.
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

static XrLirStatus rebuild_declarations(Rebuild *c, uint32_t count) {
    if (!count) return XR_LIR_OK;
    if ((uint64_t)count + 1 > SIZE_MAX / sizeof(*c->functions)) return XR_LIR_OUT_OF_MEMORY;
    c->functions = rebuild_storage((size_t)count + 1, sizeof(*c->functions));
    if (!c->functions) return XR_LIR_OUT_OF_MEMORY;
    for (uint32_t i = 0; i < count; ++i) {
        XrLirFunction function;
        XrLirFunctionView view;
        xr_lir_function_at(c->input, i, &function);
        xr_lir_function_view(c->input, function, &view);
        XrLirFunctionSpec spec = {.name = view.name, .name_length = view.name_length,
            .task_name_offset=view.task_name_offset, .task_name_length=view.task_name_length,
            .task_error_literal=view.task_error_literal,
            .parameters = view.parameter_types, .parameter_count = view.parameter_count,
            .task_parameter_errors = c->input->functions[function.id - 1].task_parameter_errors,
            .result = view.result, .kind = view.kind, .extern_kind = view.extern_kind, .error = view.error,
            .package_main_only = view.package_main_only,
            .package_pinned = view.package_pinned,
            .package_blocks = view.package_blocks,
            .generator = view.generator, .may_suspend = view.may_suspend,
            .suspend_conditional = view.suspend_conditional,
            .callable_parameters=view.callable_parameters, .callable_parameter_count=view.callable_parameter_count,
            .consumed_parameters=view.consumed_parameters, .consumed_parameter_count=view.consumed_parameter_count,
            .initializer_module=view.initializer_module, .cleanup_owner=view.cleanup_owner};
        XrLirStatus status = xr_lir_declare_function(c->output, &spec, &c->functions[function.id]);
        if (status == XR_LIR_OK) {
            XrLirFunctionData *output = &c->output->functions[c->functions[function.id].id - 1];
            const XrLirFunctionData *input = &c->input->functions[function.id - 1];
            output->strict_utf8 = input->strict_utf8;
            output->test_error_boundary = input->test_error_boundary;
            output->test_deadline_guarded = input->test_deadline_guarded;
        }
        if (status == XR_LIR_OK)
            status = lir_copy_array_signature(c->input, function, c->functions[function.id]);
        if (status == XR_LIR_OK)
            status = lir_copy_closure_target(c->input, function, c->functions[function.id]);
        if (status != XR_LIR_OK) return status;
    }
    XrLirFunction entry;
    XrLirStatus status = xr_lir_state_entry(c->input, &entry);
    if (status == XR_LIR_OK && entry.id) status = xr_lir_set_state_entry(c->output, c->functions[entry.id]);
    uint32_t module_count = 0;
    if (status == XR_LIR_OK) status = xr_lir_startup_entry(c->input, &entry, &module_count);
    if (status == XR_LIR_OK && entry.id)
        status = xr_lir_set_startup_entry(c->output, c->functions[entry.id], module_count);
    if (status == XR_LIR_OK) status = xr_lir_internal_slice_effects_copy(c->output, c->input, c->functions, count);
    return status;
}

static void rebuild_function_free(Rebuild *c) {
    xr_free(c->cleanups.items); c->cleanups = (LirSliceCopyCleanups){0};
    xr_free(c->blocks); c->blocks = NULL;
    xr_free(c->stack); c->stack = NULL;
    xr_free(c->values); c->values = NULL;
    xr_free(c->arguments); c->arguments = NULL;
    xr_free(c->types); c->types = NULL;
}

static XrLirStatus rebuild_function_storage(Rebuild *c) {
    XR_DCHECK(c->view.kind == XR_LIR_FUNCTION_DEFINITION, "Only definitions require body storage");
    uint64_t blocks = (uint64_t)c->view.block_count + 1;
    uint64_t values = (uint64_t)c->view.value_count + 1;
    if (blocks > SIZE_MAX / sizeof(*c->blocks) || values > SIZE_MAX / sizeof(*c->values))
        return XR_LIR_OUT_OF_MEMORY;
    c->blocks = rebuild_storage((size_t)blocks, sizeof(*c->blocks));
    c->stack = rebuild_storage(c->view.block_count, sizeof(*c->stack));
    c->values = rebuild_storage((size_t)values, sizeof(*c->values));
    c->types = c->view.value_count ? rebuild_storage(c->view.value_count, sizeof(*c->types)) : NULL;
    if (!c->blocks || !c->stack || !c->values || (c->view.value_count && !c->types))
        return XR_LIR_OUT_OF_MEMORY;
    uint64_t maximum = 0;
    const XrLirFunctionData *source = &c->input->functions[c->source.id - 1];
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->source, b, &block);
        xr_lir_block_view(c->input, block, &view);
        const XrLirCleanupBlock *cleanup = source->blocks[b].cleanup;
        if (cleanup && cleanup->capture_count > maximum) maximum = cleanup->capture_count;
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView instruction;
            xr_lir_instruction_view(c->input, block, n, &instruction);
            uint64_t count = instruction.operand_count;
            for (uint32_t e = 0; e < instruction.edge_count; ++e)
                count += instruction.edges[e].argument_count;
            if (count > maximum) maximum = count;
        }
    }
    if (maximum > SIZE_MAX / sizeof(*c->arguments)) return XR_LIR_OUT_OF_MEMORY;
    c->arguments = maximum ? rebuild_storage((size_t)maximum, sizeof(*c->arguments)) : NULL;
    return maximum && !c->arguments ? XR_LIR_OUT_OF_MEMORY : XR_LIR_OK;
}

static uint32_t rebuild_share_parameter(const Rebuild *c, uint32_t parameter) {
    return c->plan && c->plan->share_parameter ? c->plan->share_parameter(c->plan->context, parameter) : 0;
}
static bool rebuild_omit_parameter(const Rebuild *c, uint32_t parameter) {
    return (c->plan && c->plan->omit_parameter && c->plan->omit_parameter(c->plan->context, parameter)) ||
        rebuild_share_parameter(c, parameter);
}
/* A block's dominators are emitted before it, so a value its removed
 * parameters share already exists when the block starts. */
static XrLirStatus rebuild_shared_parameters(Rebuild *c, const XrLirBlockView *view) {
    if (!c->plan || !c->plan->share_parameter) return XR_LIR_OK;
    for (uint32_t p = 0; p < view->parameter_count; ++p) {
        uint32_t value = rebuild_share_parameter(c, view->parameters[p]);
        if (!value) continue;
        if (value > c->view.value_count || !c->values[value].id) return XR_LIR_VERIFY_ERROR;
        c->values[view->parameters[p]] = c->values[value];
    }
    return XR_LIR_OK;
}

static XrLirStatus rebuild_parameters(Rebuild *c) {
    XrLirFunction function = c->functions[c->source.id];
    XrLirStatus status = xr_lir_define_function(c->output, function);
    if (status != XR_LIR_OK) return status;
    for (uint32_t i = 0; i < c->view.parameter_count; ++i) {
        status = xr_lir_function_parameter(c->output, function, i, &c->values[c->view.parameters[i]]);
        if (status != XR_LIR_OK) return status;
    }
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->source, b, &block);
        xr_lir_block_view(c->input, block, &view);
        if (c->plan && !c->plan->keep_block(c->plan->context, block.id)) continue;
        uint32_t count = 0;
        for (uint32_t p = 0; p < view.parameter_count; ++p)
            if (!rebuild_omit_parameter(c, view.parameters[p]))
                xr_lir_value_type(c->input, (XrLirValue){c->input, c->source.id, view.parameters[p]}, &c->types[count++]);
        XrLirBlock *target = &c->blocks[block.id].handle;
        status = xr_lir_add_block(c->output, function, c->types, count, target);
        if (status != XR_LIR_OK) return status;
        count = 0;
        for (uint32_t p = 0; p < view.parameter_count; ++p) {
            if (rebuild_omit_parameter(c, view.parameters[p])) continue;
            status = xr_lir_block_parameter(c->output, *target, count++, &c->values[view.parameters[p]]);
            if (status == XR_LIR_OK) status = lir_copy_array_value(c->input,
                (XrLirValue){c->input, c->source.id, view.parameters[p]}, c->values[view.parameters[p]]);
            if (status == XR_LIR_OK && c->plan && c->plan->held &&
                c->plan->held(c->plan->context, block.id, view.parameters[p]))
                status = xr_lir_set_held(c->output, c->values[view.parameters[p]]);
            if (status != XR_LIR_OK) return status;
            if (c->types[count - 1] == XR_LIR_STATE_REF) {
                XrLirStateReference shape;
                status = xr_lir_state_reference_view(c->input,
                    (XrLirValue){c->input, c->source.id, view.parameters[p]}, &shape);
                if (status == XR_LIR_OK) status = xr_lir_set_state_reference(c->output,
                    c->values[view.parameters[p]], &shape);
                if (status != XR_LIR_OK) return status;
            }
        }
    }
    if (!c->blocks[c->view.entry].handle.id) return XR_LIR_VERIFY_ERROR;
    return xr_lir_set_entry(c->output, function, c->blocks[c->view.entry].handle);
}

static XrLirStatus rebuild_arguments(Rebuild *c, const uint32_t *ids, uint32_t count, size_t offset) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!ids[i] || ids[i] > c->view.value_count) return XR_LIR_VERIFY_ERROR;
        XrLirValue mapped = c->values[ids[i]];
        if (!mapped.id) return XR_LIR_VERIFY_ERROR;
        c->arguments[offset + i] = mapped;
    }
    return XR_LIR_OK;
}

static XrLirStatus rebuild_instruction(Rebuild *c, XrLirBlock block,
    const XrLirInstructionView *source, bool terminal) {
    if (source->op == XR_LIR_SLICE_CLEANUP || source->op == XR_LIR_SLICE_FORMAL_CLEANUP)
        return lir_slice_copy_cleanup_record(&c->cleanups, c->output, block, source);
    XR_DCHECK(source->edge_count <= 2, "Verified scalar control flow has at most two successors");
    XrLirInstruction instruction = {.op = source->op, .type = source->type,
        .predicate = source->predicate, .bits = source->bits, .intrinsic = source->intrinsic,
        .operands = source->operand_count ? c->arguments : NULL,
        .operand_count = source->operand_count, .edge_count = source->edge_count,
        .source = source->source};
    if (source->callee) instruction.callee = c->functions[source->callee];
    XrLirStatus status = rebuild_arguments(c, source->operands, source->operand_count, 0);
    if (status != XR_LIR_OK) return status;
    size_t offset = source->operand_count;
    for (uint32_t e = 0; e < source->edge_count; ++e) {
        XrLirEdgeView edge = source->edges[e];
        if (!edge.target || edge.target > c->view.block_count ||
            !c->blocks[edge.target].handle.id) return XR_LIR_VERIFY_ERROR;
        uint32_t count = edge.argument_count;
        if (c->plan && (c->plan->omit_parameter || c->plan->share_parameter)) {
            const XrLirBlockData *target = &c->input->functions[c->source.id - 1].blocks[edge.target - 1];
            uint32_t first = xr_lir_edge_parameter_offset(source, e);
            if (first > target->parameter_count || count != target->parameter_count - first)
                return XR_LIR_VERIFY_ERROR;
            count = 0;
            for (uint32_t a = 0; a < edge.argument_count; ++a) {
                if (rebuild_omit_parameter(c, target->parameters[first + a])) continue;
                status = rebuild_arguments(c, edge.arguments + a, 1, offset + count++);
                if (status != XR_LIR_OK) return status;
            }
        } else {
            status = rebuild_arguments(c, edge.arguments, count, offset);
            if (status != XR_LIR_OK) return status;
        }
        instruction.edges[e] = (XrLirEdge){c->blocks[edge.target].handle,
            count ? c->arguments + offset : NULL, count};
        offset += count;
    }
    if (terminal) return xr_lir_set_terminator(c->output, block, &instruction);
    if (source->result)
        return xr_lir_emit_value(c->output, block, &instruction, &c->values[source->result]);
    return xr_lir_emit_effect(c->output, block, &instruction);
}

static XrLirStatus rebuild_project(Rebuild *c, XrLirBlock block, uint32_t ordinal,
    XrLirInstructionView *view) {
    xr_lir_instruction_view(c->input, block, ordinal, view);
    uint64_t original = view->operand_count;
    for (uint32_t e = 0; e < view->edge_count; ++e) original += view->edges[e].argument_count;
    if (c->plan) c->plan->instruction(c->plan->context, block.id, ordinal, view);
    if (view->edge_count > 2) return XR_LIR_VERIFY_ERROR;
    uint64_t projected = view->operand_count;
    for (uint32_t e = 0; e < view->edge_count; ++e) projected += view->edges[e].argument_count;
    return projected <= original ? XR_LIR_OK : XR_LIR_VERIFY_ERROR;
}

/* An omitted result names the single same-typed operand it now shares. Output
 * verification still decides whether the resulting value flow is valid. */
static XrLirStatus rebuild_omit(Rebuild *c, const XrLirInstructionView *source, bool terminal) {
    if (terminal) return XR_LIR_VERIFY_ERROR;
    if (!source->result || !source->operand_count) return XR_LIR_OK;
    if (source->operand_count != 1 || source->edge_count) return XR_LIR_VERIFY_ERROR;
    uint32_t alias = source->operands[0];
    XrLirType type = XR_LIR_TYPE_INVALID;
    if (!alias || alias > c->view.value_count || !c->values[alias].id ||
        xr_lir_value_type(c->input, (XrLirValue){c->input, c->source.id, alias}, &type) != XR_LIR_OK ||
        type != source->type)
        return XR_LIR_VERIFY_ERROR;
    XR_DCHECK(source->result <= c->view.value_count, "verified results identify existing values");
    c->values[source->result] = c->values[alias];
    return XR_LIR_OK;
}

static XrLirStatus rebuild_body(Rebuild *c) {
    size_t depth = 1;
    c->stack[0] = (RebuildFrame){c->view.entry, 0};
    while (depth) {
        RebuildFrame *frame = &c->stack[depth - 1];
        XrLirBlock block = {c->input, c->source.id, frame->block};
        XrLirBlockView view;
        xr_lir_block_view(c->input, block, &view);
        XrLirInstructionView instruction = {0};
        if (!c->blocks[block.id].emitted) {
            c->blocks[block.id].emitted = true;
            XrLirCopyEmitter emitter = {c, c->blocks[block.id].handle};
            bool around = c->plan && c->plan->around;
            XrLirBlock current = block;
            XrLirBlockView body = view;
            XrLirStatus shared = rebuild_shared_parameters(c, &body);
            if (shared != XR_LIR_OK) return shared;
            for (uint32_t n = 0; n < body.instruction_count; ++n) {
                bool terminal = n + 1 == body.instruction_count;
                if (terminal && c->plan && c->plan->fuse && c->plan->fuse(c->plan->context, current.id)) {
                    XrLirStatus status = rebuild_project(c, current, n, &instruction);
                    if (status != XR_LIR_OK) return status;
                    if (instruction.op != XR_LIR_FAIL_BR || !instruction.edge_count) return XR_LIR_VERIFY_ERROR;
                    XrLirEdgeView edge = instruction.edges[0];
                    XrLirBlockView next;
                    if (!edge.target || edge.target > c->view.block_count || c->blocks[edge.target].emitted)
                        return XR_LIR_VERIFY_ERROR;
                    current = (XrLirBlock){c->input, c->source.id, edge.target};
                    xr_lir_block_view(c->input, current, &next);
                    if (next.parameter_count != edge.argument_count) return XR_LIR_VERIFY_ERROR;
                    for (uint32_t p = 0; p < next.parameter_count; ++p) {
                        uint32_t argument = edge.arguments[p];
                        if (!argument || argument > c->view.value_count || !c->values[argument].id)
                            return XR_LIR_VERIFY_ERROR;
                        c->values[next.parameters[p]] = c->values[argument];
                    }
                    c->blocks[edge.target].emitted = true;
                    c->blocks[block.id].tail = edge.target;
                    body = next;
                    n = UINT32_MAX;
                    continue;
                }
                XrLirStatus status = around ? c->plan->around(c->plan->context, &emitter, current.id, n, false) : XR_LIR_OK;
                if (status == XR_LIR_OK) status = rebuild_project(c, current, n, &instruction);
                if (status != XR_LIR_OK) return status;
                if (instruction.op == XR_LIR_OP_INVALID) status = rebuild_omit(c, &instruction, terminal);
                else status = rebuild_instruction(c, c->blocks[block.id].handle, &instruction, terminal);
                if (status == XR_LIR_OK && around && !terminal)
                    status = c->plan->around(c->plan->context, &emitter, current.id, n, true);
                if (status != XR_LIR_OK) return status;
            }
        }
        if (c->blocks[block.id].tail) {
            block.id = c->blocks[block.id].tail;
            xr_lir_block_view(c->input, block, &view);
        }
        XrLirStatus status = rebuild_project(c, block, view.instruction_count - 1, &instruction);
        if (status != XR_LIR_OK) return status;
        if (frame->next < instruction.edge_count) {
            uint32_t target = instruction.edges[frame->next++].target;
            if (!c->blocks[target].emitted) {
                XR_DCHECK(depth < c->view.block_count, "DFS contains no repeated active block");
                c->stack[depth++] = (RebuildFrame){target, 0};
            }
        } else --depth;
    }
    return XR_LIR_OK;
}

static XrLirStatus rebuild_cleanups(Rebuild *c) {
    size_t kept = 0;
    for (size_t n = 0; n < c->cleanups.count; ++n) {
        XrLirSliceCleanupInsertion item = c->cleanups.items[n];
        uint32_t old = item.target.id;
        if (!old || old > c->view.value_count) return XR_LIR_VERIFY_ERROR;
        if (!c->values[old].id) {
            const XrLirFunctionData *source = &c->input->functions[c->source.id - 1];
            uint32_t block = source->values[old - 1].block;
            if (!c->plan || !block || c->plan->keep_block(c->plan->context, block)) return XR_LIR_VERIFY_ERROR;
            continue;
        }
        c->cleanups.items[kept++] = item;
    }
    c->cleanups.count = kept;
    return lir_slice_copy_cleanup_finish(&c->cleanups, c->output, c->functions[c->source.id], c->values, c->view.value_count);
}

static XrLirStatus rebuild_cleanup_roles(Rebuild *c, const XrLirFunctionData *source) {
    if (!source->has_cleanups) return XR_LIR_OK;
    for (uint32_t b = 0; b < source->block_count; ++b) {
        const XrLirCleanupBlock *cleanup = source->blocks[b].cleanup;
        if (!cleanup) continue;
        XrLirStatus status = rebuild_arguments(c, cleanup->captures, cleanup->capture_count, 0);
        if (status != XR_LIR_OK) return status;
        uint32_t frontier = cleanup->frontier ? c->functions[cleanup->frontier].id : 0;
        uint32_t registration = cleanup->registration ? c->functions[cleanup->registration].id : 0;
        status = xr_lir_internal_cleanup_block(c->output, c->blocks[b + 1].handle,
            frontier, registration, c->arguments, cleanup->capture_count);
        if (status != XR_LIR_OK) return status;
    }
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_copy_emit(XrLirCopyEmitter *emitter, XrLirOp op, XrLirType type, uint64_t bits,
    const uint32_t *operands, uint32_t count, uint32_t bind) {
    Rebuild *c = emitter ? emitter->rebuild : NULL;
    XrLirValue mapped[3];
    if (!c || count > sizeof(mapped) / sizeof(*mapped) || (count && !operands) || bind > c->view.value_count ||
        xr_lir_internal_terminal(op)) return XR_LIR_VERIFY_ERROR;
    for (uint32_t n = 0; n < count; ++n) {
        if (!operands[n] || operands[n] > c->view.value_count || !c->values[operands[n]].id) return XR_LIR_VERIFY_ERROR;
        mapped[n] = c->values[operands[n]];
    }
    XrLirInstruction instruction = {.op=op,.type=type,.bits=bits,.operands=count ? mapped : NULL,.operand_count=count};
    if (type == XR_LIR_UNIT) return bind ? XR_LIR_VERIFY_ERROR : xr_lir_emit_effect(c->output, emitter->block, &instruction);
    XrLirValue result = {0};
    XrLirStatus status = xr_lir_emit_value(c->output, emitter->block, &instruction, &result);
    if (status == XR_LIR_OK && bind) c->values[bind] = result;
    return status;
}

XR_FUNC XrLirStatus xr_lir_internal_copy(const XrLirModule *input, XrLirModule **output,
    const XrLirCopyPlan *plan) {
    if (!output || *output || !xr_lir_module_is_readable(input)) return XR_LIR_INVALID_ARGUMENT;
    XrLirStatus status = XR_LIR_OK;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    status = xr_lir_verify(input, NULL);
    if (status != XR_LIR_OK) return status;
#endif
    Rebuild c = {.input = input};
    status = rebuild_registry(&c);
    uint32_t count = xr_lir_function_count(input);
    if (status == XR_LIR_OK) status = rebuild_declarations(&c, count);
    for (uint32_t f = 0; f < count && status == XR_LIR_OK; ++f) {
        xr_lir_function_at(input, f, &c.source);
        xr_lir_function_view(input, c.source, &c.view);
        if (c.view.kind == XR_LIR_FUNCTION_EXTERNAL) continue;
        const XrLirFunctionData *source = &input->functions[f];
        /* Instruction and block transforms cannot rewrite registration
         * frontiers. Keep the proved cleanup functions and remap their SSA. */
        c.plan = source->has_cleanups || source->cleanup_owner || source->strict_utf8 ||
            source->test_error_boundary ? NULL : plan;
        if (c.plan) status = c.plan->begin(c.plan->context, input, c.source);
        if (status == XR_LIR_OK) status = rebuild_function_storage(&c);
        if (status == XR_LIR_OK) status = rebuild_parameters(&c);
        if (status == XR_LIR_OK) status = rebuild_body(&c);
        if (status == XR_LIR_OK) status = rebuild_cleanups(&c);
        if (status == XR_LIR_OK) status = rebuild_cleanup_roles(&c, source);
        rebuild_function_free(&c);
        if (c.plan) c.plan->end(c.plan->context);
    }
    if (status == XR_LIR_OK) status = xr_lir_module_finish(c.output, NULL);
    xr_free(c.functions);
    if (status == XR_LIR_OK) *output = c.output;
    else xr_lir_module_destroy(c.output);
    return status;
}

XR_FUNC XrLirStatus xr_lir_rebuild(const XrLirModule *input, XrLirModule **output) {
    return xr_lir_internal_copy(input, output, NULL);
}
