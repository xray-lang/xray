/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_lir.c - Scalar SSA to register bytecode with parallel edge copies.
 *
 * KEY CONCEPT:
 *   Permanent SSA slots stay below edge scratch and the top call window.
 *   Callee growth therefore cannot overwrite a caller's live SSA values.
 */
#include "shared/xr_integer_conversion_core.h"
#include "shared/xr_text_kernel.h"
#include "xrbc_lir.h"
#include "xrbc_internal.h"
#include "runtime/native/xnative_execution.h"
#include "os/os_file_metadata.h"
#include "lir/xlir_string.h"
#include "lir/xlir_range.h"
#include "lir/xlir_verify.h"
#include "lir/xlir_state.h"
#include "lir/xlir_array.h"
#include "lir/xlir_loop_reads.h"
#include "lir/xlir_map.h"
#include "xray_native_map.h"
#include "xray_native_channel.h"
#include "xray_native_iterator.h"
#include "lir/xlir_view.h"
#include "lir/xlir_display.h"
#include "lir/xlir_pod.h"
#include "lir/xlir_builtin_admission.h"
#include "lir/xlir_value_layout.h"
#include "xrbc_value_homes.h"
#include "xrbc_value_code.h"
#include "xrbc_code_owner.h"
#include "lir/xlir_state_projection.h"
#include "lir/xlir_value_image.h"
#include "lir/xlir_internal.h"
#include "base/xmalloc.h"
#include "base/xchecks.h"
#include <string.h>
#include <stdatomic.h>

_Static_assert(XR_LIR_TASK_OWNER_MAX == UINT8_MAX + 1u,
    "LIR local Task owners fit the encoded slot width");
_Static_assert(XRT_TASK_LOCAL_OWNER_MAX == UINT8_MAX + 1u,
    "Register local Task owners fit the encoded slot width");

/* A generator call carries its arguments in the runtime's fixed producer record. */
XR_STATIC_ASSERT(XR_LIR_GENERATOR_ARGUMENTS == XRT_GENERATOR_ARGUMENTS, "LIR and runtime agree on generator arguments");
XR_STATIC_ASSERT(XR_LIR_STREAM_SOURCES == XRT_STREAM_SOURCES, "LIR and runtime agree on merge sources");

/* Code leases retain only executable assets and raw descriptions. No runtime
 * plan, Ops, Layout or State points back through this code owner. */
typedef struct XrRbcCodeImage {
    XrRbcCodeOwner code;
    XrRbcModule module;
    XrtLocationOwner *locations;
    XrLirValueHomes **value_homes;
    XrRbcValueCode **value_codes;
    XrLirValueImage *value_image;
    XrLirStateProjection *state_projection;
    XrRbcCallableEntry *callable_entries;
    uint32_t *type_callables;
    bool *uncaught_error_roots, *deadline_roots;
    XrRbcNativeKind natives[XR_RBC_NATIVE_COUNT];
} XrRbcCodeImage;
XR_STATIC_ASSERT(offsetof(XrRbcCodeImage, code) == 0, "the real code owner is the enclosing allocation prefix");

struct XrRbcProgram {
    XrRbcModule module;
    XrtLocationOwner *locations;
    XrRbcNativeKind natives[XR_RBC_NATIVE_COUNT];
    /* Entry parameter types the host arguments are checked against. Owned,
     * because an entry may take more parameters than one register window. */
    XrLirType *parameters;
    uint32_t parameter_count;
    uint32_t *physical_aggregates;
    uint32_t *physical_callables;
    XrRbcCodeImage *image;
    XrLirValueHomes **value_homes;
    XrRbcValueCode **value_codes;
    XrLirValueImage *value_image;
    XrLirStateProjection *state_projection;
    XrRbcPackageI64Bindings *package_i64;
    XrRbcCallableEntry *callable_entries;
    size_t callable_entry_count;
    uint32_t *type_callables;
};

#define RBC_LIR_ASSERT_ENTRY (UINT32_MAX - 2)
#define RBC_LIR_NATIVE_BASE (RBC_LIR_ASSERT_ENTRY - XR_RBC_NATIVE_COUNT)
#define RBC_LIR_PACKAGE_BASE (RBC_LIR_NATIVE_BASE - 65536u)
XR_STATIC_ASSERT(RBC_LIR_NATIVE_BASE + XR_RBC_NATIVE_COUNT <= RBC_LIR_ASSERT_ENTRY,
    "native mappings do not overlap the special call entries");
XR_STATIC_ASSERT(RBC_LIR_PACKAGE_BASE > 65536u, "package bindings do not overlap physical functions");

static XrRbcNativeKind rbc_lir_math_native(XrLirExternKind kind) {
    switch (kind) {
#define XR_MATH_RBC_EXTERN(tag, name, arity) \
    case XR_LIR_EXTERN_MATH_##tag: return XR_RBC_NATIVE_MATH_##tag;
    XR_MATH_HOST_OPERATIONS(XR_MATH_RBC_EXTERN)
#undef XR_MATH_RBC_EXTERN
    case XR_LIR_EXTERN_MATH_RANDOM: return XR_RBC_NATIVE_MATH_RANDOM;
    case XR_LIR_EXTERN_MATH_RANDOM_INT: return XR_RBC_NATIVE_MATH_RANDOM_INT;
    default: return XR_RBC_NATIVE_COUNT;
    }
}

static XrRbcNativeKind rbc_lir_scalar_host_native(XrLirExternKind kind) {
    switch (kind) {
    case XR_LIR_EXTERN_OS_CPU_COUNT: return XR_RBC_NATIVE_OS_CPU_COUNT;
    case XR_LIR_EXTERN_OS_TOTAL_MEMORY: return XR_RBC_NATIVE_OS_TOTAL_MEMORY;
    case XR_LIR_EXTERN_OS_FREE_MEMORY: return XR_RBC_NATIVE_OS_FREE_MEMORY;
    case XR_LIR_EXTERN_OS_GETPID: return XR_RBC_NATIVE_OS_GETPID;
    case XR_LIR_EXTERN_OS_PPID: return XR_RBC_NATIVE_OS_PPID;
    case XR_LIR_EXTERN_OS_UPTIME: return XR_RBC_NATIVE_OS_UPTIME;
    case XR_LIR_EXTERN_SYS_THREAD_YIELD: return XR_RBC_NATIVE_SYS_THREAD_YIELD;
    case XR_LIR_EXTERN_RUNTIME_FINALIZER_COUNT: return XR_RBC_NATIVE_RUNTIME_FINALIZER_COUNT;
    case XR_LIR_EXTERN_RUNTIME_LIVE_BYTES: return XR_RBC_NATIVE_RUNTIME_LIVE_BYTES;
    case XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS: return XR_RBC_NATIVE_RUNTIME_LIVE_OBJECTS;
    case XR_LIR_EXTERN_RUNTIME_SHARED_BYTES: return XR_RBC_NATIVE_RUNTIME_SHARED_BYTES;
    default: return XR_RBC_NATIVE_COUNT;
    }
}

static bool rbc_lir_native(uint32_t mapping) {
    return mapping >= RBC_LIR_NATIVE_BASE && mapping < RBC_LIR_NATIVE_BASE + XR_RBC_NATIVE_COUNT;
}
static bool rbc_lir_package(uint32_t mapping) {
    return mapping >= RBC_LIR_PACKAGE_BASE && mapping < RBC_LIR_NATIVE_BASE;
}

typedef struct {
    uint8_t *uses;
} RbcLirOutputValues;

typedef struct {
    XrRbcProgram *program;
    const XrLirValueLayouts *layouts;
    uint32_t *mapping;
    size_t capacity;
} RbcLirLiteralPool;

typedef struct { size_t pc; uint32_t block; } RbcLirPatch;
typedef struct {
    int16_t value;
    uint16_t constant;
    bool known, pooled, materialize;
} RbcLirImmediate;
typedef struct {
    const XrLirModule *input;
    XrLirFunction function;
    XrLirFunctionView view;
    const uint32_t *functions;
    RbcLirOutputValues output;
    RbcLirLiteralPool *literals;
    const XrLirValueHomes *homes;
    XrRbcValueCode *value_code;
    uint32_t *value_edges;
    size_t value_access_capacity, value_argument_capacity, value_display_capacity, value_call_cursor;
    size_t value_region_access_capacity;
    size_t binding_event_cursor, binding_forwarding_cursor, array_local_cursor;
    bool typed_values, invoke_edges, deadline_root;
    /* In a recovered function: the JMP word of the RECOVERY_MARK that waits
     * for its failure point's FAIL_STATUS, and of the UNWIND_BEGIN that waits
     * for its UNWIND_END; SIZE_MAX when none waits. */
    size_t recovery_mark, unwind_skip;
    /* The marked point is a cleanup call, whose landing restores the
     * cancellation mask the call raised. */
    bool recovery_masked;
    /* Per block: the JMP word of the RECOVERY_MARK a call or await left for the
     * dispatch block its error edge enters, which reads the status first;
     * SIZE_MAX when none waits. */
    size_t *dispatch_marks;
    /* In a recovered function: per task group value, where its join starts,
     * or SIZE_MAX; and the RECOVERY_MARK words of the operations in its body that
     * land there, with the group in place of a block. */
    uint32_t *failure_arguments;
    size_t failure_capacity;
    size_t *scope_joins;
    RbcLirPatch *scope_failures;
    size_t scope_failure_count, scope_failure_capacity;
    uint32_t *slots, *spill_home, *edge_spill;
    /* Values that exist only on a failure edge, which the interpreter never
     * takes: a failure status and everything in a failure landing. */
    uint8_t *failure_only;
    uint32_t *aggregate_home, *aggregate_scratch;
    uint32_t *scope_home;
    uint32_t *aggregate_parameters, *aggregate_arguments;
    uint32_t scalar_parameter_count, aggregate_parameter_count;
    /* Scalar parameters received in the spill bank, and the bits temporary a
     * spilled direct-call argument is reloaded through (UINT32_MAX if none). */
    uint32_t spill_parameter_count, argument_scratch;
    size_t aggregate_argument_count, aggregate_argument_capacity;
    XrRbcAggregateValue *aggregate_values;
    uint32_t aggregate_value_count;
    size_t aggregate_size;
    XrRbcAggregateAccess *aggregate_accesses;
    XrRbcArrayLocation *aggregate_operands;
    size_t aggregate_access_count, aggregate_access_capacity, aggregate_operand_count, aggregate_operand_capacity;
    RbcLirImmediate *immediates;
    bool guarded_sleep;
    uint32_t spill_count, reference_spill_count, temporary_strings, temporary_bits, temporary_refs, temporary_maps;
    uint32_t temporary_arrays[XR_RBC_ARRAY_FAMILY_COUNT];
    bool typed_spills;
    uint32_t slot_count, scratch_count, register_count, source_id, current_source_id, cell_count;
    uint32_t *code, *source_ids;
    uint64_t *constants;
    XrRbcRegisterKind *register_kinds, *cell_kinds;
    uint32_t *register_callables;
    XrRbcCallableValue *captures;
    XrRbcEnvironment *environments;
    size_t environment_count, environment_capacity;
    uint32_t environment_size;
    XrRbcStateAccess *state_accesses;
    size_t state_access_count, state_access_capacity;
    XrRbcRegisterKind *reference_spill_kinds;
    size_t code_count, code_capacity, source_id_capacity, constant_count, constant_capacity;
    size_t *blocks;
    RbcLirPatch *patches;
    size_t patch_count, patch_capacity;
    XrRbcCompileDiagnostic *diagnostic;
    XrRbcCompileStatus status;
    bool map_scratch, string_scratch, control_scratch, state_scratch, state_ref_scratch, binding_scratch;
    bool array_scratch[XR_RBC_ARRAY_FAMILY_COUNT];
    /* Map reads kept across one entry into their loop: the n-th Map index
     * among the loop reads owns the set flag memo_base + 2n and the kept
     * result after it. memo_open is one past the position of the MAP_MEMO
     * word awaiting its read, or zero. */
    XrLirLoopReads loop_reads;
    uint32_t memo_base;
    size_t memo_open;
} RbcLirCompiler;

static XrRbcCompileStatus rbc_lir_error(XrRbcCompileDiagnostic *d,
    XrRbcCompileStatus status, const char *message, XrLirSource source) {
    d->status = status;
    d->line = source.line;
    d->column = source.column;
    size_t length = source.path_length;
    if (length >= sizeof(d->path)) length = sizeof(d->path) - 1;
    if (length && source.path) memcpy(d->path, source.path, length);
    d->path[length] = 0;
    snprintf(d->message, sizeof(d->message), "%s", message);
    return status;
}

static bool rbc_lir_fail(RbcLirCompiler *c, XrRbcCompileStatus status, const char *message) {
    if (c->status == XR_RBC_COMPILE_OK) {
        c->status = status;
        c->diagnostic->status = status;
        snprintf(c->diagnostic->message, sizeof(c->diagnostic->message), "%s", message);
    }
    return false;
}

static bool rbc_lir_grow(RbcLirCompiler *c, void **data, size_t *capacity,
    size_t count, size_t size) {
    if (count <= *capacity) return true;
    if (count > SIZE_MAX / size)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "bytecode storage exceeds address space");
    size_t next = *capacity ? *capacity : 16;
    while (next < count && next <= SIZE_MAX / 2) next *= 2;
    if (next < count || next > SIZE_MAX / size) next = count;
    void *grown = xr_realloc(*data, next * size);
    if (!grown)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate bytecode storage");
    *data = grown;
    *capacity = next;
    return true;
}

static bool rbc_lir_emit(RbcLirCompiler *c, XrRbcOp op, uint32_t a,
    uint32_t b, uint32_t third, int64_t immediate) {
    uint32_t word;
    if (!xr_rbc_encode(&word, (XrRbcOperands) {op, a, b, third, immediate}))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "operand exceeds bytecode encoding");
    if (op == XR_RBC_MOV && a == b) return true;
    void *storage = c->code;
    if (c->code_count == SIZE_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "instruction count exceeds address space");
    if (!rbc_lir_grow(c, &storage, &c->code_capacity,
            c->code_count + 1, sizeof(*c->code))) return false;
    c->code = storage;
    storage = c->source_ids;
    if (!rbc_lir_grow(c, &storage, &c->source_id_capacity,
            c->code_count + 1, sizeof(*c->source_ids))) return false;
    c->source_ids = storage;
    c->code[c->code_count] = word;
    c->source_ids[c->code_count++] = c->current_source_id;
    return true;
}

static bool rbc_lir_jump(RbcLirCompiler *c, uint32_t target) {
    void *storage = c->patches;
    if (c->patch_count == SIZE_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "branch count exceeds address space");
    if (!rbc_lir_grow(c, &storage, &c->patch_capacity,
            c->patch_count + 1, sizeof(*c->patches))) return false;
    c->patches = storage;
    c->patches[c->patch_count++] = (RbcLirPatch) {c->code_count, target};
    return rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0);
}

static bool rbc_lir_unsigned_scalar(XrLirType type) {
    return type >= XR_LIR_U8 && type <= XR_LIR_U64;
}
static bool rbc_lir_scalar(XrLirType type) {
    // Slot transport carries the exact scalar bits. Operation admission remains separate.
    return type == XR_LIR_I64 || rbc_lir_unsigned_scalar(type) || type == XR_LIR_I1 ||
        type == XR_LIR_F64 || type == XR_LIR_I8 || type == XR_LIR_I16 || type == XR_LIR_I32 ||
        type == XR_LIR_F32 || type == XR_LIR_RUNE;
}
static bool rbc_lir_captured_scalar(XrLirType type) {
    return type != XR_LIR_U16 && type != XR_LIR_U32 && rbc_lir_scalar(type);
}

static bool rbc_lir_callable_type(const XrLirModule *module, XrLirType type) {
    XrLirCallableType signature;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_callable_type_view(module, type, &signature) == XR_LIR_OK;
}
static bool rbc_lir_slice_type(const XrLirModule *module, XrLirType type) {
    XrLirTypeView shape = {0};
    return type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(module,type,&shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_SLICE;
}
static bool rbc_lir_captured_cell(const XrLirModule *module, XrLirType type) {
    XrLirCellType cell;
    return xr_lir_cell_type_view(module, type, &cell) == XR_LIR_OK && (cell.payload == XR_LIR_I64 || cell.payload == XR_LIR_MAP_STRING_I64);
}
static bool rbc_lir_captured_cell_point(const XrLirModule *module, XrLirFunction function,
    const XrLirInstructionView *instruction) {
    if (instruction->op == XR_LIR_CELL_NEW) return rbc_lir_captured_cell(module, instruction->type);
    if (instruction->op != XR_LIR_CELL_READ && instruction->op != XR_LIR_CELL_WRITE) return false;
    XrLirType type = XR_LIR_TYPE_INVALID;
    xr_lir_value_type(module, (XrLirValue){module, function.id, instruction->operands[0]}, &type);
    return rbc_lir_captured_cell(module, type);
}

static uint32_t rbc_lir_callable_ordinal(const RbcLirCompiler *c, XrLirType type) {
    return c->literals->program->physical_callables[type - XR_LIR_TYPE_COUNT];
}

static bool rbc_lir_unsigned_operation(const XrLirModule *input, XrLirFunction function,
    const XrLirInstructionView *i) {
    XrLirType source = XR_LIR_TYPE_INVALID;
    bool unsigned_value = rbc_lir_unsigned_scalar(i->type);
    for (uint32_t p = 0; p < i->operand_count; ++p) {
        XrLirType type = XR_LIR_TYPE_INVALID;
        if (xr_lir_value_type(input, (XrLirValue){input, function.id, i->operands[p]}, &type) != XR_LIR_OK) return false;
        if (!p) source = type;
        unsigned_value |= rbc_lir_unsigned_scalar(type);
    }
    if (!unsigned_value) return true;
    switch (i->op) {
    case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME:
    case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP:
    case XR_LIR_FIXED_ARRAY_NEW: case XR_LIR_FIXED_ARRAY_GET:
    case XR_LIR_FIXED_ARRAY_UPDATE:
    case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE: case XR_LIR_STATE_GROUP_INITIALIZE:
    case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_INITIALIZE:
    case XR_LIR_CONST: case XR_LIR_CALL: case XR_LIR_INVOKE: case XR_LIR_CALL_INDIRECT: case XR_LIR_CALL_INTRINSIC:
    case XR_LIR_FUNCTION_REF: case XR_LIR_BR: case XR_LIR_RET:
    case XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED: case XR_LIR_HOST_DIRECTORY_RETURN_GUARD:
    case XR_LIR_HOST_DIRECTORY_FAIL: case XR_LIR_MANAGED_FAILURE: case XR_LIR_CHECKED_ARRAY_PUSH:
    case XR_LIR_ARRAY_HELD_GET: case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH:
    case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN: case XR_LIR_FAIL_DOUBLE: return true;
    case XR_LIR_RUNE_ORDINAL:
        return source == XR_LIR_RUNE && i->type == XR_LIR_U32;
    case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
        return rbc_lir_unsigned_scalar(i->type);
    case XR_LIR_NEG:
        return i->type == XR_LIR_U64 || i->type == XR_LIR_U8;
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
    case XR_LIR_SHL: case XR_LIR_SHR: case XR_LIR_INTCAST: case XR_LIR_ITOF: return true;
    case XR_LIR_ICMP: return rbc_lir_unsigned_scalar(source) ||
        i->predicate == XR_LIR_EQ || i->predicate == XR_LIR_NE;
    default: return false;
    }
}

#include "xrbc_lir_array.inc.c"
#include "xrbc_lir_map.inc.c"
#include "xrbc_lir_set.inc.c"
#include "xrbc_lir_map_literals.inc.c"
#include "xrbc_lir_aggregate.inc.c"
/* The handler that a dispatch block continues into, or 0. A dispatch block
 * only reads the status an INVOKE's error edge delivers; a failure never
 * returns as a status in the VM, so that edge enters the handler directly
 * and the block, which forwards its formals unchanged, is not emitted. The
 * call's error receiver builds the error in the handler's formal; the other
 * formals must be registers, because the value homes plan a homed or
 * aggregate formal's transfer on the edges as written. */
static uint32_t rbc_lir_dispatch_handler(const RbcLirCompiler *c, uint32_t target) {
    if (c->view.recovered) return 0;
    XrLirBlock block = {c->input, c->function.id, target};
    XrLirBlockView view;
    xr_lir_block_view(c->input, block, &view);
    if (view.instruction_count != 2) return 0;
    for (uint32_t p = 1; p < view.parameter_count; ++p) {
        XrLirType type = XR_LIR_TYPE_INVALID;
        xr_lir_value_type(c->input, (XrLirValue){c->input, c->function.id, view.parameters[p]}, &type);
        if ((c->homes && c->homes->values[view.parameters[p]].type) || rbc_lir_aggregate_type(c->input, type))
            return 0;
    }
    XrLirInstructionView read, branch;
    xr_lir_instruction_view(c->input, block, 0, &read);
    xr_lir_instruction_view(c->input, block, 1, &branch);
    return read.op == XR_LIR_FAIL_STATUS && branch.op == XR_LIR_FAIL_BR ? branch.edges[0].target : 0;
}
static XrLirEdgeView rbc_lir_error_edge(const RbcLirCompiler *c, XrLirEdgeView edge) {
    uint32_t handler = rbc_lir_dispatch_handler(c, edge.target);
    if (handler) edge.target = handler;
    return edge;
}
#include "xrbc_lir_callable_scope.inc.c"

/* PRINT kinds by LIR operand type; registers keep a U8 zero-extended. */
static XrRbcPrintKind rbc_lir_print_kind(XrLirType type) {
    switch (type) {
    case XR_LIR_I64: case XR_LIR_U8: return XR_RBC_PRINT_I64;
    case XR_LIR_F64: return XR_RBC_PRINT_F64;
    case XR_LIR_RUNE: return XR_RBC_PRINT_RUNE;
    case XR_LIR_I1: return XR_RBC_PRINT_BOOL;
    case XR_LIR_STRING: return XR_RBC_PRINT_STRING;
    default: return XR_RBC_PRINT_KIND_COUNT;
    }
}

/* A program's root may continue on any worker unless a function it reaches
 * needs the main thread. */
static bool rbc_lir_root_roams(const XrLirModule *input, const uint32_t *ids, uint32_t count) {
    for (uint32_t f = 0; f < count; ++f) {
        XrLirFunction function = {input, ids[f]};
        XrLirFunctionView view;
        if (xr_lir_function_view(input, function, &view) != XR_LIR_OK) return false;
        for (uint32_t b = 0; b < view.block_count; ++b) {
            XrLirBlock block;
            XrLirBlockView bv;
            xr_lir_block_at(input, function, b, &block);
            xr_lir_block_view(input, block, &bv);
            for (uint32_t n = 0; n < bv.instruction_count; ++n) {
                XrLirInstructionView i;
                xr_lir_instruction_view(input, block, n, &i);
                if (xr_lir_instruction_needs_main(input, &i)) return false;
            }
        }
    }
    return true;
}

static void rbc_lir_output_free(RbcLirOutputValues *output) {
    xr_free(output->uses);
    *output=(RbcLirOutputValues){0};
}
static void rbc_lir_count_use(RbcLirOutputValues *output, uint32_t value) {
    // Only uniqueness matters, so counts saturate at two.
    if (output->uses[value] < 2)
        ++output->uses[value];
}
static bool rbc_lir_output_values(const XrLirModule *input, XrLirFunction f,
    const XrLirFunctionView *view, RbcLirOutputValues *output, XrRbcCompileDiagnostic *d) {
    *output = (RbcLirOutputValues) {0};
    size_t count=(size_t)view->value_count+1;
    if (!count || count>SIZE_MAX/sizeof(*output->uses)) {
        rbc_lir_error(d,XR_RBC_COMPILE_LIMIT,"SSA bookkeeping exceeds address space",(XrLirSource){0});
        return false;
    }
    output->uses=xr_calloc(count,sizeof(*output->uses));
    if (!output->uses) {
        rbc_lir_output_free(output);
        rbc_lir_error(d,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot allocate SSA output bookkeeping",(XrLirSource){0});
        return false;
    }
    for (uint32_t b = 0; b < view->block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView bv;
        xr_lir_block_at(input, f, b, &block);
        xr_lir_block_view(input, block, &bv);
        for (uint32_t n = 0; n < bv.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(input, block, n, &i);
            for (uint32_t a = 0; a < i.operand_count; ++a)
                rbc_lir_count_use(output, i.operands[a]);
            for (uint32_t e = 0; e < i.edge_count; ++e)
                for (uint32_t a = 0; a < i.edges[e].argument_count; ++a)
                    rbc_lir_count_use(output, i.edges[e].arguments[a]);
        }
    }
    return true;
}

static bool rbc_lir_pool(RbcLirCompiler *c, uint64_t bits, uint32_t *index) {
    if (c->constant_count > UINT16_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "constant pool exceeds encoding");
    void *storage = c->constants;
    if (!rbc_lir_grow(c, &storage, &c->constant_capacity,
            c->constant_count + 1, sizeof(*c->constants))) return false;
    c->constants = storage;
    *index = (uint32_t)c->constant_count;
    c->constants[c->constant_count++] = bits;
    return true;
}

// Return the operand encoded in the instruction, or operand_count if both
// operands still require registers. Selection depends only on immutable SSA.
static uint32_t rbc_lir_immediate_operand(const RbcLirCompiler *c,
    const XrLirInstructionView *i) {
    if (i->operand_count != 2) return i->operand_count;
    if (i->op == XR_LIR_FCMP && i->predicate == XR_LIR_LE &&
        c->immediates[i->operands[1]].pooled) return 1;
    bool comparison = i->op == XR_LIR_ICMP || i->op == XR_LIR_CONDBR;
    if (!comparison && ((i->type != XR_LIR_I64 && i->type != XR_LIR_U8) ||
        (i->op != XR_LIR_ADD && i->op != XR_LIR_SUB &&
         i->op != XR_LIR_MUL && i->op != XR_LIR_REM))) return i->operand_count;
    for (uint32_t n = 2; n; --n) {
        uint32_t a = n - 1;
        const RbcLirImmediate *value = &c->immediates[i->operands[a]];
        if (value->known && (comparison ||
            ((a == 1 || i->op == XR_LIR_ADD || i->op == XR_LIR_MUL) &&
             value->value >= INT8_MIN && value->value <= INT8_MAX))) return a;
    }
    return i->operand_count;
}

static bool rbc_lir_immediates(RbcLirCompiler *c) {
    size_t count = (size_t)c->view.value_count + 1;
    if (count > SIZE_MAX / sizeof(*c->immediates))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "immediate table exceeds address space");
    c->immediates = xr_calloc(count, sizeof(*c->immediates));
    if (!c->immediates)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate immediate table");
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, n, &i);
            // Reuse entries at every other use of the same SSA constant. Only
            // reserve values that already need LOADK, preserving pool limits.
            if (i.op == XR_LIR_CONST && i.type == XR_LIR_F64 &&
                i.bits > INT16_MAX && i.bits < UINT64_MAX - 32767 &&
                c->constant_count <= UINT8_MAX) {
                uint32_t index;
                if (!rbc_lir_pool(c, i.bits, &index)) return false;
                c->immediates[i.result].pooled = true;
                c->immediates[i.result].constant = (uint16_t)index;
            }
            if (i.op != XR_LIR_CONST) continue;
            bool signed_immediate = i.type == XR_LIR_I64 &&
                (i.bits <= INT16_MAX || i.bits >= UINT64_MAX - 32767);
            bool byte_immediate = i.type == XR_LIR_U8 && i.bits <= INT8_MAX;
            if (!signed_immediate && !byte_immediate) continue;
            c->immediates[i.result].known = true;
            c->immediates[i.result].value = (int16_t)(i.bits <= INT16_MAX ?
                (int64_t)i.bits : -1 - (int64_t)~i.bits);
        }
    }
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, n, &i);
            uint32_t selected = rbc_lir_immediate_operand(c, &i);
            for (uint32_t a = 0; a < i.operand_count; ++a)
                if (a != selected) c->immediates[i.operands[a]].materialize = true;
            for (uint32_t e = 0; e < i.edge_count; ++e)
                for (uint32_t a = 0; a < i.edges[e].argument_count; ++a)
                    c->immediates[i.edges[e].arguments[a]].materialize = true;
        }
    }
    return true;
}

static XrLirSource rbc_lir_value_source(const XrLirModule *input, XrLirFunction f,
    const XrLirFunctionView *view, uint32_t value, XrRbcCompileDiagnostic *d) {
    XrLirSource fallback = {0};
    uint32_t fallback_block = 0, fallback_instruction = 0;
    for (uint32_t b = 0; b < view->block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView bv;
        xr_lir_block_at(input, f, b, &block);
        xr_lir_block_view(input, block, &bv);
        for (uint32_t n = 0; n < bv.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(input, block, n, &i);
            if (!i.source.path_length || !i.source.line || !i.source.column) continue;
            if (!fallback.path_length) {
                fallback = i.source;
                fallback_block = block.id;
                fallback_instruction = n + 1;
            }
            bool selected = !value || i.result == value;
            for (uint32_t a = 0; a < i.operand_count && !selected; ++a)
                selected = i.operands[a] == value;
            if (selected) {
                d->block = block.id;
                d->instruction = n + 1;
                return i.source;
            }
        }
    }
    d->block = fallback_block;
    d->instruction = fallback_instruction;
    return fallback;
}

static bool rbc_lir_admit(const XrLirModule *input, XrLirFunction f,
    const XrLirFunctionView *v, XrRbcCompileDiagnostic *d, RbcLirOutputValues *output) {
    d->function = f.id;
    d->block = d->instruction = 0;
    bool slice_boundary=rbc_lir_slice_type(input,v->result);
    for (uint32_t p=0;p<v->parameter_count;++p) slice_boundary|=rbc_lir_slice_type(input,v->parameter_types[p]);
    if (slice_boundary) {
        XrLirSliceFunctionFact fact={0};
        if (xr_lir_slice_function_fact(input,f.id,&fact)!=XR_LIR_OK || !fact.available ||
            fact.parameter_count!=v->parameter_count) {
            rbc_lir_error(d,XR_RBC_COMPILE_UNSUPPORTED,"Slice boundary has no checked caller loan",(XrLirSource){0});
            return false;
        }
    }
    for (uint32_t p = 0; p < v->callable_parameter_count; ++p) {
        XrLirCallableParameter contract = v->callable_parameters[p].contract;
        if (contract.mode != XR_PARAM_READ) {
            rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
                "owned callable invocation parameters require lifetime transport", (XrLirSource){0});
            return false;
        }
    }
    if(v->value_count==UINT32_MAX) {
        rbc_lir_error(d,XR_RBC_COMPILE_LIMIT,"SSA index space is exhausted",(XrLirSource){0});
        return false;
    }
    XrLirClosureTarget closure = {0};
    if (xr_lir_closure_target_view(input, f, &closure) == XR_LIR_OK)
        for (uint32_t p = 0; p < closure.capture_count; ++p)
            if (!rbc_lir_captured_scalar(v->parameter_types[p]) &&
                v->parameter_types[p] != XR_LIR_I64_CELL && v->parameter_types[p] != XR_LIR_ATOMIC_I64 &&
                v->parameter_types[p] != XR_LIR_MAP_STRING_I64 && v->parameter_types[p] != XR_LIR_STRING &&
                !xr_lir_json_scalar_type(input, v->parameter_types[p]) &&
                !rbc_lir_captured_cell(input, v->parameter_types[p]) && !rbc_lir_callable_type(input, v->parameter_types[p])) {
                rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
                    "captured payload has no receiving bytecode carrier", (XrLirSource){0});
                return false;
            }
    if (v->kind != XR_LIR_FUNCTION_DEFINITION ||
        (v->result != XR_LIR_UNIT && v->result != XR_LIR_STRING && v->result != XR_LIR_ARRAY &&
         !xr_lir_map_element(v->result) && v->result != XR_LIR_SET_I64 && v->result != XR_LIR_SLICE_I64 &&
         !rbc_lir_inline_type(input, v->result) && !rbc_lir_scalar(v->result) && !rbc_lir_callable_type(input, v->result) && !rbc_lir_slice_type(input,v->result) && !rbc_lir_aggregate_type(input, v->result))) {
        rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
            "execution requires a supported typed function definition",
            rbc_lir_value_source(input, f, v, 0, d));
        return false;
    }
    if (!rbc_lir_output_values(input, f, v, output,d)) return false;
    if (v->result==XR_LIR_STRING_CELL || v->result==XR_LIR_STRING_REF) {
        rbc_lir_error(d,XR_RBC_COMPILE_UNSUPPORTED,"String bindings have no escaping result receiver",(XrLirSource){0});
        return false;
    }
    if (v->result == XR_LIR_ARRAY) {
        XrLirArrayShape shape = {0};
        if (xr_lir_array_result_view(input, f, &shape) != XR_LIR_OK ||
            (shape.element != XR_LIR_RUNE && rbc_lir_array_family(shape.element) == XR_RBC_ARRAY_FAMILY_COUNT &&
                !xr_lir_inline_array_ordinal(input, shape.element))) {
            rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED, "Array result has no bytecode element implementation", (XrLirSource){0});
            return false;
        }
    }
    for (uint32_t value = 1; value <= v->value_count; ++value) {
        XrLirType type;
        if (xr_lir_value_type(input, (XrLirValue) {input, f.id, value}, &type) != XR_LIR_OK ||
            (!rbc_lir_scalar(type) && !xr_lir_channel_endpoint(type) && !xr_lir_failure_snapshot(type) && !xr_lir_atomic_handle(type) && !xr_lir_iterator_handle(type) && !xr_lir_task_handle(type) && type != XR_LIR_TASK_GROUP && type != XR_LIR_I64_CELL && type != XR_LIR_I64_REF && type != XR_LIR_STRING && type != XR_LIR_STRING_CELL &&
             type != XR_LIR_STATE && type != XR_LIR_STATE_REF &&
             type != XR_LIR_VIEW_FRAME && type != XR_LIR_VIEW_CELL && type != XR_LIR_SLICE_I64 && type != XR_LIR_FUNCTION_SCOPE &&
             !xr_lir_map_value_type(input,type) && !xr_lir_map_local_cell(input, type) && type != XR_LIR_MAP_STRING_I64_REF &&
             type != XR_LIR_SET_I64 && type != XR_LIR_SET_I64_CELL && type != XR_LIR_SET_I64_REF &&
             type != XR_LIR_ARRAY && type != XR_LIR_ARRAY_CELL && type != XR_LIR_ARRAY_REF && type != XR_LIR_STRING_REF &&
             !rbc_lir_inline_type(input, type) && !rbc_lir_aggregate_type(input, type) && !rbc_lir_callable_type(input, type) && !rbc_lir_captured_cell(input, type) && !rbc_lir_slice_type(input,type) &&
             !xr_lir_class_ref_payload(input, type))) {
            rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
                "value type is not an admitted scalar",
                rbc_lir_value_source(input, f, v, value, d));
            return false;
        }
        if (type == XR_LIR_STATE_REF) {
            XrLirStateReference shape = {0};
            if (xr_lir_state_reference_view(input, (XrLirValue){input, f.id, value}, &shape) != XR_LIR_OK ||
                (!xr_lir_channel_endpoint(shape.payload) && !xr_lir_atomic_handle(shape.payload) && shape.payload != XR_LIR_STRING && shape.payload != XR_LIR_ARRAY &&
                 shape.payload != XR_LIR_MAP_STRING_I64 && shape.payload != XR_LIR_MAP_STRING_STRING &&
                 shape.payload != XR_LIR_SET_I64 &&
                 !rbc_lir_scalar(shape.payload) && shape.payload != XR_LIR_UNIT &&
                 !rbc_lir_aggregate_type(input,shape.payload) && !rbc_lir_inline_type(input,shape.payload) &&
                 !rbc_lir_callable_type(input,shape.payload))) {
                rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED, "module reference has no bytecode element implementation", (XrLirSource){0});
                return false;
            }
        }
    }
    return true;
}

static bool rbc_lir_operation(const XrLirModule *input, XrLirFunction function,
    const XrLirInstructionView *i) {
    uint32_t string_role = xr_lir_string_role(input,i);
    if (string_role >= XR_LIR_STRING_OP_END) return false;
    if (i->op == XR_LIR_RECORD_NEW || i->op == XR_LIR_RECORD_FIELD ||
        i->op == XR_LIR_CLASS_NEW || i->op == XR_LIR_PROTECTED_SLOT_NEW || i->op == XR_LIR_PROTECTED_SLOT_READ ||
        i->op == XR_LIR_PROTECTED_I64_CALL || i->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE ||
        i->op == XR_LIR_GUARDED_CLASS_SLOT_READ || i->op == XR_LIR_CLASS_FIELD || i->op == XR_LIR_CLASS_SCALAR_WRITE ||
        i->op == XR_LIR_CLASS_REFERENCE_CLEAR || i->op == XR_LIR_CLASS_I64_REF_CALL ||
        i->op == XR_LIR_CLASS_STRING_WRITE || i->op == XR_LIR_CLASS_ARRAY_WRITE ||
        i->op == XR_LIR_CLASS_ARRAY_SHIFT_I64 || i->op == XR_LIR_CLASS_ARRAY_PUSH || i->op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES ||
        i->op == XR_LIR_CLASS_ARRAY_SET || i->op == XR_LIR_CLEANUP_CLASS_BOOL_CLEAR ||
        i->op == XR_LIR_CLEANUP_CLASS_READ_RELEASE ||
        i->op == XR_LIR_CLASS_ARRAY_PUSH_STATUS ||
        i->op == XR_LIR_CLASS_ATOMIC_I64_RMW || i->op == XR_LIR_VALUE_RETAIN || i->op == XR_LIR_VALUE_DROP ||
        i->op == XR_LIR_CLASS_ADOPT || i->op == XR_LIR_CLASS_IS ||
        i->op == XR_LIR_SUM_NEW || i->op == XR_LIR_SUM_TAG || i->op == XR_LIR_SUM_GET || i->op == XR_LIR_SUM_TAKE ||
        i->op == XR_LIR_SUM_WIDEN ||
        xr_lir_typed_invoke(i->op) || i->op == XR_LIR_RETURN_ERROR || i->op == XR_LIR_PANIC_ERROR ||
        i->op == XR_LIR_UNCAUGHT_ERROR || i->op == XR_LIR_REPLACED_ERROR_ENTER ||
        (i->op == XR_LIR_FAIL_DOUBLE && i->bits) || i->op == XR_LIR_PANIC_INFO_REPLACED_ERROR ||
        i->op == XR_LIR_ERROR_IS || i->op == XR_LIR_ERROR_NARROW ||
        i->op == XR_LIR_HOST_FILE_OPEN_WRITE || i->op == XR_LIR_HOST_FILE_CLOSE || i->op == XR_LIR_HOST_FILE_WRITE ||
        i->op == XR_LIR_HOST_FILE_STANDARD || i->op == XR_LIR_HOST_FILE_FLUSH ||
        i->op == XR_LIR_HOST_PATH_CLASS || i->op == XR_LIR_HOST_FILE_READ || i->op == XR_LIR_HOST_OPTIONAL_STRING_QUERY ||
        i->op == XR_LIR_HOST_PROCESS_EXIT || i->op == XR_LIR_HOST_PROCESS_SIGNAL ||
        i->op == XR_LIR_HOST_EXEC_SHELL_SPAWN || i->op == XR_LIR_HOST_PROCESS_SPAWN ||
        i->op == XR_LIR_HOST_ENVIRONMENT_EDIT || i->op == XR_LIR_HOST_ENVIRONMENT_SNAPSHOT ||
        i->op == XR_LIR_HOST_CHDIR || i->op == XR_LIR_HOST_CHMOD ||
        i->op == XR_LIR_HOST_IDENTITY_QUERY || i->op == XR_LIR_HOST_PROCESS_TRY_WAIT ||
        i->op == XR_LIR_HOST_LOAD_AVERAGE || i->op == XR_LIR_NET_RESOLVE ||
        i->op == XR_LIR_HOST_TEXT_RESULT || i->op == XR_LIR_HOST_STRING_QUERY || i->op == XR_LIR_HOST_DIRECTORY ||
        i->op == XR_LIR_UNICODE_PROPERTY_ID || i->op == XR_LIR_UNICODE_HAS_PROPERTY ||
        i->op == XR_LIR_NET_UDP_PEER_HOST || i->op == XR_LIR_NET_UDP_PEER_PORT ||
        i->op == XR_LIR_NET_CONNECT || i->op == XR_LIR_NET_SOCKET_FD || i->op == XR_LIR_NET_SOCKET_ERRNO ||
        i->op == XR_LIR_NET_CONN_CODE || i->op == XR_LIR_NET_CONN_CLOSE ||
        i->op == XR_LIR_NET_CONN_IS_TLS || i->op == XR_LIR_NET_TLS_PROTOCOL ||
        i->op == XR_LIR_BUFFER_ALLOC || i->op == XR_LIR_BUFFER_LENGTH || i->op == XR_LIR_BUFFER_BORROW_PTR ||
        i->op == XR_LIR_BUFFER_RESIZE || xr_lir_buffer_pointer_op(i->op) || i->op == XR_LIR_MEM_FENCE ||
        i->op == XR_LIR_NET_TLS_SERVER_CONTEXT || i->op == XR_LIR_NET_LISTEN || i->op == XR_LIR_NET_UDP_BIND || i->op == XR_LIR_NET_UDP_MULTICAST_BIND ||
        i->op == XR_LIR_NET_LISTENER_PORT || i->op == XR_LIR_NET_LISTENER_CODE ||
        i->op == XR_LIR_NET_LISTENER_CLOSE ||
        i->op == XR_LIR_NET_ACCEPT || i->op == XR_LIR_NET_ACCEPT_DEADLINE ||
        i->op == XR_LIR_NET_TLS_HANDSHAKE || i->op == XR_LIR_NET_TLS_READ_OWNED || i->op == XR_LIR_NET_TCP_READ_OWNED ||
        i->op == XR_LIR_NET_STREAM_READ_OWNED || i->op == XR_LIR_NET_WRITE || i->op == XR_LIR_NET_UDP_SEND || i->op == XR_LIR_NET_READ_INTO ||
        i->op == XR_LIR_NET_CONN_SET_DEADLINE || i->op == XR_LIR_NET_CONN_SHUTDOWN ||
        i->op == XR_LIR_HOST_PIPE_OPEN || i->op == XR_LIR_HOST_PIPE_CLOSE ||
        i->op == XR_LIR_HOST_PIPE_CLEANUP_CLOSE || i->op == XR_LIR_HOST_PIPE_CLEANUP_FINISH ||
        i->op == XR_LIR_HOST_PIPE_READ || i->op == XR_LIR_HOST_PIPE_WRITE ||
        i->op == XR_LIR_HOST_ONCE_GATE || i->op == XR_LIR_HOST_ONCE_ACQUIRE ||
        i->op == XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE || i->op == XR_LIR_HOST_DIRECTORY_CLEANUP_POLL ||
        (i->op >= XR_LIR_HOST_DIRECTORY_FRAME && i->op <= XR_LIR_HOST_DIRECTORY_FAIL) ||
        xr_lir_checked_managed(i->op) || i->op == XR_LIR_CHECKED_EMPTY_ARRAY || i->op == XR_LIR_CHECKED_ARRAY_PUSH ||
        xr_lir_atomic_op(i->op) || xr_lir_generator_op(i->op) ||
        xr_lir_channel_stream(i->op) ||
        (i->op >= XR_LIR_CHANNEL_NEW && i->op <= XR_LIR_CHANNEL_CLOSE) ||
        i->op == XR_LIR_CHANNEL_SEND_TIMEOUT || i->op == XR_LIR_CHANNEL_RECV_TIMEOUT ||
        xr_lir_channel_wait_guard(i->op) || i->op == XR_LIR_CHANNEL_SEND_RAISE || i->op == XR_LIR_CHANNEL_SELECT || i->op == XR_LIR_CHANNEL_SEND || i->op == XR_LIR_CHANNEL_RECV || i->op == XR_LIR_CHANNEL_RECV_OR ||
        i->op == XR_LIR_SCOPE_BEGIN || i->op == XR_LIR_SCOPE_JOIN || i->op == XR_LIR_SCOPED_GO ||
        i->op == XR_LIR_SCOPE_DRAIN_SLEEP || i->op == XR_LIR_SCOPE_RAISE_DRAINED ||
        i->op == XR_LIR_SCOPE_DRAIN_PENDING || i->op == XR_LIR_SCOPE_CAPTURE_DRAINED ||
        i->op == XR_LIR_SCOPE_CAPTURE_OPEN || i->op == XR_LIR_SCOPE_PROPAGATE_PENDING ||
        i->op == XR_LIR_SCOPE_JOIN_CHECK || i->op == XR_LIR_SCOPE_FINISH_OK ||
        i->op == XR_LIR_SCOPE_OPEN_FAILED || i->op == XR_LIR_SCOPE_RAISE_OPEN ||
        i->op == XR_LIR_SCOPE_SUBMIT_FAILED || i->op == XR_LIR_SCOPE_DRAIN_SUBMIT || i->op == XR_LIR_SCOPE_OPEN_STATUS ||
        i->op == XR_LIR_SCOPE_WATCH_UNIT || i->op == XR_LIR_SCOPE_AWAIT_UNIT || i->op == XR_LIR_SCOPE_WATCH_RESULT ||
        i->op == XR_LIR_TASK_YIELD || i->op == XR_LIR_SLEEP_GUARD || i->op == XR_LIR_SLEEP_RAISE ||
        i->op == XR_LIR_SLEEP || i->op == XR_LIR_GO || i->op == XR_LIR_PANIC_INFO_CODE || i->op == XR_LIR_PANIC_INFO_MESSAGE || i->op == XR_LIR_TASK_ERROR_EXACT ||
        i->op == XR_LIR_TASK_LOCAL_LOOKUP || i->op == XR_LIR_TASK_LOCAL_PUSH || i->op == XR_LIR_TASK_LOCAL_POP ||
        i->op == XR_LIR_CONTEXT_CAPTURE || i->op == XR_LIR_CONTEXT_SPREAD ||
        i->op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || i->op == XR_LIR_TASK_GUARDED_I64 || i->op == XR_LIR_TASK_AWAIT_RAISE ||
        xr_lir_task_timeout(i->op) ||
        i->op == XR_LIR_TASK_WAIT_RESULT || i->op == XR_LIR_TASK_AWAIT || i->op == XR_LIR_TASK_TRACK || i->op == XR_LIR_TASK_POLL || i->op == XR_LIR_TASK_CANCEL || i->op == XR_LIR_TASK_CHECK_CANCELLED || i->op == XR_LIR_TASK_BEGIN_CANCEL_UNWIND || i->op == XR_LIR_TASK_RAISE_CANCEL || i->op == XR_LIR_TASK_RELEASE || i->op == XR_LIR_TASK_IS_MAIN ||
        i->op == XR_LIR_THREAD_JOIN || i->op == XR_LIR_THREAD_DONE ||
        i->op == XR_LIR_TASK_UNWIND_RELEASE || i->op == XR_LIR_MANAGED_FAILURE) return true;
    if (xr_lir_parallel_op(i->op) || rbc_lir_captured_cell_point(input, function, i)) return true;
    if (i->op==XR_LIR_MAP_BORROW && i->operand_count) {
        XrLirType type=XR_LIR_TYPE_INVALID;
        xr_lir_value_type(input,(XrLirValue){input,function.id,i->operands[0]},&type);
        if (rbc_lir_captured_cell(input,type)) return true;
    }
    if (i->op == XR_LIR_PRINT) return true;
    RbcLirCompiler set = {.input=input,.function=function};
    if (rbc_lir_set_point(&set,i)) return true;
    if (!rbc_lir_unsigned_operation(input, function, i)) return false;
    XrLirSliceIntrinsic slice = {0};
    bool slice_operation = i->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_slice_intrinsic_view(input, i->intrinsic, &slice) == XR_LIR_OK && slice.id;
    XrLirArrayIntrinsic array = {0};
    bool array_operation = i->op == XR_LIR_CALL_INTRINSIC &&
        xr_lir_array_intrinsic_view(input, i->intrinsic, &array) == XR_LIR_OK && array.id;
    bool inline_array_operation = array_operation &&
        ((array.operation == XR_LIR_ARRAY_OP_NEW && i->type == XR_LIR_ARRAY &&
            xr_lir_inline_array_ordinal(input, array.result_element)) ||
         (i->type == XR_LIR_UNIT && i->operand_count &&
            array.parameter_count == i->operand_count && array.parameter_elements &&
            xr_lir_inline_array_mutation_element(input, array.parameter_elements[0], array.operation)));
    XrLirType first_operand = XR_LIR_TYPE_INVALID;
    if (i->op == XR_LIR_CELL_READ || i->op == XR_LIR_CELL_WRITE || i->op == XR_LIR_MAP_CELL_DROP)
        xr_lir_value_type(input, (XrLirValue){input, function.id, i->operands[0]}, &first_operand);
    bool typed_map = (i->op == XR_LIR_MAP_LITERAL_NEW &&
        (xr_lir_json_map_element(input,i->type) || xr_lir_record_map_element(input,i->type))) ||
        (i->op == XR_LIR_CELL_NEW && (i->type == XR_LIR_MAP_JSON_CELL ||
            xr_lir_local_map_binding_payload(input, i->type))) ||
        first_operand == XR_LIR_MAP_JSON_CELL || xr_lir_local_map_binding_payload(input, first_operand) ||
        rbc_lir_map_role(input,i);
    if (xr_lir_constructed_type_count(input) && !slice_operation && !inline_array_operation && !typed_map &&
        i->op != XR_LIR_CLASS_REF_STATE && i->op != XR_LIR_CLASS_CELL_DROP &&
        !xr_lir_class_ref_payload(input, i->type) && !xr_lir_class_ref_payload(input, first_operand) &&
        !rbc_lir_aggregate_point(i) && !xr_lir_display_point(input, i) &&
        !rbc_lir_aggregate_state(input, function, i) && i->op != XR_LIR_CALL && i->op != XR_LIR_RET &&
        i->op != XR_LIR_FUNCTION_REF && i->op != XR_LIR_CALL_INDIRECT && !xr_lir_guarded_call(i->op) &&
        i->op != XR_LIR_FUNCTION_WEAKEN &&
        i->op != XR_LIR_FUNCTION_SCOPE_ENTER && i->op != XR_LIR_FUNCTION_SCOPE_LEAVE && i->op != XR_LIR_FUNCTION_BIND &&
        i->op != XR_LIR_STATE_READ && i->op != XR_LIR_STATE_WRITE &&
        i->op != XR_LIR_STATE_CONSTRUCT && i->op != XR_LIR_STATE_INITIALIZE && i->op != XR_LIR_STATE_GROUP_INITIALIZE &&
        i->op != XR_LIR_BR && i->op != XR_LIR_CONDBR) {
        for (uint32_t p = 0; p < i->operand_count; ++p) {
            XrLirType type = XR_LIR_TYPE_INVALID;
            xr_lir_value_type(input, (XrLirValue){input, function.id, i->operands[p]}, &type);
            if (type >= XR_LIR_TYPE_COUNT) return false;
        }
    }
    switch (i->op) {
    case XR_LIR_FUNCTION_REF: {
        XrLirClosureTarget target;
        XrLirFunctionView callee;
        XrLirFunction code = {input, i->callee};
        if (i->bits > XR_LIR_CLOSURE_OWNED || xr_lir_closure_target_view(input, code, &target) != XR_LIR_OK ||
            xr_lir_function_view(input, code, &callee) != XR_LIR_OK ||
            !xr_lir_callable_accepts(input, i->type, target.callable)) return false;
        if (i->bits==XR_LIR_CLOSURE_OWNED && target.state_capture) return false;
        for (uint32_t p = 0; p < target.capture_count; ++p)
            if (!rbc_lir_captured_scalar(callee.parameter_types[p]) &&
                !rbc_lir_captured_cell(input,callee.parameter_types[p]) &&
                !rbc_lir_callable_type(input,callee.parameter_types[p]) &&
                !(i->bits == XR_LIR_CLOSURE_OWNED && (callee.parameter_types[p] == XR_LIR_MAP_STRING_I64 ||
                    callee.parameter_types[p] == XR_LIR_STRING ||
                    callee.parameter_types[p] == XR_LIR_ATOMIC_I64 || xr_lir_json_scalar_type(input, callee.parameter_types[p]))) &&
                (i->bits != XR_LIR_CLOSURE_FRAME || callee.parameter_types[p] != XR_LIR_I64_CELL)) return false;
        return true;
    }
    case XR_LIR_CALL_INDIRECT: case XR_LIR_GUARDED_I64_CALL: case XR_LIR_GUARDED_UNIT_CALL: case XR_LIR_FUNCTION_WEAKEN: return true;
    case XR_LIR_FUNCTION_SCOPE_ENTER: case XR_LIR_FUNCTION_SCOPE_LEAVE: case XR_LIR_FUNCTION_BIND: return true;
    case XR_LIR_CALL_INTRINSIC:
        if (string_role || slice_operation || rbc_lir_map_role(input, i) || array_operation) return true;
        return xr_lir_range_point(input, i) || xr_lir_display_point(input, i);
    case XR_LIR_MAP_LITERAL_NEW:
        return xr_lir_map_value_type(input,i->type) && i->bits && i->bits <= xr_lir_map_literal_count(input);
    case XR_LIR_MAP_RETAIN: case XR_LIR_MAP_DROP: case XR_LIR_MAP_CELL_DROP:
    case XR_LIR_MAP_BORROW: case XR_LIR_MAP_REF_READ: case XR_LIR_MAP_REF_WRITE: return true;
    case XR_LIR_CLASS_REF_STATE: case XR_LIR_CLASS_CELL_DROP: return true;
    case XR_LIR_ARRAY_RETAIN: case XR_LIR_ARRAY_DROP: case XR_LIR_ARRAY_CELL_DROP:
    case XR_LIR_ARRAY_BORROW: case XR_LIR_ARRAY_REF_READ: case XR_LIR_ARRAY_REF_WRITE: return true;
    case XR_LIR_SLICE_CLEANUP: case XR_LIR_SLICE_FORMAL_CLEANUP: return true;
    case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_ARRAY_HELD_GET:
    case XR_LIR_ARRAY_HELD_DROP:
    case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH: case XR_LIR_ARRAY_HELD_LEN: return true;
    case XR_LIR_PARAMETER_ADOPT: return xr_lir_consumable_type(i->type);
    case XR_LIR_STRING_HELD_DROP:
    case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_APPEND: case XR_LIR_STRING_HELD_LEN:
        return true;
    case XR_LIR_VIEW_FRAME_ENTER: case XR_LIR_VIEW_FRAME_LEAVE: return false;
    case XR_LIR_MODULE_BEGIN: case XR_LIR_MODULE_READY:
    case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_PUBLISH:
    case XR_LIR_STATE_INITIALIZE: case XR_LIR_STATE_REFERENCE:
    case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE: case XR_LIR_STATE_GROUP_INITIALIZE:
        return true;
    case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME:
    case XR_LIR_NULLABLE_IS_SOME: case XR_LIR_NULLABLE_UNWRAP:
    case XR_LIR_SUM_NEW: case XR_LIR_SUM_TAG: case XR_LIR_SUM_GET: case XR_LIR_SUM_TAKE: case XR_LIR_SUM_WIDEN:
    case XR_LIR_FIXED_ARRAY_NEW: case XR_LIR_FIXED_ARRAY_GET:
    case XR_LIR_FIXED_ARRAY_UPDATE:
    case XR_LIR_RUNE_IS_LETTER:
    case XR_LIR_RUNE_IS_NUMBER:
    case XR_LIR_RUNE_IS_ALPHANUMERIC:
    case XR_LIR_RUNE_FROM_I64: case XR_LIR_RUNE_ORDINAL: case XR_LIR_RUNE_IS_WHITESPACE:
    case XR_LIR_CONST: case XR_LIR_ADD: case XR_LIR_SUB: case XR_LIR_MUL:
    case XR_LIR_BIT_AND: case XR_LIR_BIT_OR: case XR_LIR_BIT_XOR:
    case XR_LIR_SHL: case XR_LIR_SHR:
    case XR_LIR_NEG: case XR_LIR_DIV: case XR_LIR_REM: case XR_LIR_ICMP: case XR_LIR_INTCAST:
    case XR_LIR_CALL: case XR_LIR_BR: case XR_LIR_CONDBR: case XR_LIR_RET:
    case XR_LIR_ARITHMETIC_PANIC:
    case XR_LIR_FAIL_STATUS: case XR_LIR_FAIL_BR: case XR_LIR_FAIL_RETURN: case XR_LIR_FAIL_DOUBLE:
    case XR_LIR_RECOVERY_SET: case XR_LIR_UNWIND_BEGIN: case XR_LIR_UNWIND_END: case XR_LIR_PANIC_TAKE:
    case XR_LIR_INVOKE: case XR_LIR_INVOKE_INDIRECT: case XR_LIR_RETURN_ERROR: case XR_LIR_PANIC_ERROR: case XR_LIR_UNCAUGHT_ERROR:
    case XR_LIR_REPLACED_ERROR_ENTER: case XR_LIR_REPLACED_ERROR_LEAVE:
    case XR_LIR_CELL_NEW: case XR_LIR_CELL_READ: case XR_LIR_CELL_WRITE:
    case XR_LIR_STRING_LITERAL: case XR_LIR_STRING_I64: case XR_LIR_STRING_F64: case XR_LIR_STRING_RUNE: case XR_LIR_STRING_CONCAT:
    case XR_LIR_STRING_SLICE: case XR_LIR_STRING_REPLACE:
    case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_DROP: case XR_LIR_STRING_CELL_DROP:
    case XR_LIR_PRINT: case XR_LIR_STRING_LEN: case XR_LIR_STRING_BYTE_LEN: case XR_LIR_STRING_EQUAL:
    case XR_LIR_STRING_INDEX_OF: case XR_LIR_STRING_TEST: case XR_LIR_STRING_LAST_INDEX_OF:
    case XR_LIR_STRING_ORDER:
    case XR_LIR_I64_TRY_PARSE: case XR_LIR_F64_TRY_PARSE: case XR_LIR_BOOL_TRY_PARSE:
    case XR_LIR_ASSERT_CONDITION: case XR_LIR_HOST_PATH_BOOL:
        return true;
    case XR_LIR_FNEG: case XR_LIR_FCAST: {
        XrLirType source = XR_LIR_TYPE_INVALID;
        if (i->operand_count != 1 || xr_lir_value_type(input,
            (XrLirValue){input, function.id, i->operands[0]}, &source) != XR_LIR_OK) return false;
        return (i->type == XR_LIR_F64 || i->type == XR_LIR_F32) &&
            (source == XR_LIR_F64 || source == XR_LIR_F32) &&
            (i->op == XR_LIR_FNEG ? source == i->type : source != i->type);
    }
    case XR_LIR_ITOF: case XR_LIR_FTOI: {
        XrLirType source = XR_LIR_TYPE_INVALID;
        if (i->operand_count != 1 || xr_lir_value_type(input,
            (XrLirValue){input, function.id, i->operands[0]}, &source) != XR_LIR_OK) return false;
        if (i->op == XR_LIR_FTOI) return i->type == XR_LIR_I64 && source == XR_LIR_F64;
        return (i->type == XR_LIR_F32 || i->type == XR_LIR_F64) &&
            source >= XR_LIR_I8 && source <= XR_LIR_U64;
    }
    case XR_LIR_FADD: case XR_LIR_FSUB: case XR_LIR_FMUL: case XR_LIR_FDIV: case XR_LIR_FCMP: {
        XrLirType left=XR_LIR_TYPE_INVALID,right=XR_LIR_TYPE_INVALID;
        return i->operand_count==2 &&
            xr_lir_value_type(input,(XrLirValue){input,function.id,i->operands[0]},&left)==XR_LIR_OK &&
            xr_lir_value_type(input,(XrLirValue){input,function.id,i->operands[1]},&right)==XR_LIR_OK &&
            (left==XR_LIR_F32 || left==XR_LIR_F64) && left==right &&
            i->type==(i->op==XR_LIR_FCMP ? XR_LIR_I1 : left);
    }
    default: return false;
    }
}

static XrRbcCompileStatus rbc_lir_bind_package(const XrLirModule *input,
    const XrRbcLirPackageI64Provider *provider, uint32_t *mapping, XrRbcProgram *program,
    XrRbcCompileDiagnostic *d) {
    if (!provider) return XR_RBC_COMPILE_OK;
    if (!provider->symbols || !provider->symbol_count || provider->symbol_count > 65536u)
        return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "invalid package C binding directory", (XrLirSource){0});
    XrRbcPackageI64Entry *entries = xr_malloc(provider->symbol_count * sizeof(*entries));
    if (!entries)
        return rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot copy package C bindings", (XrLirSource){0});
    XrRbcStatus bound = XR_RBC_INVALID;
    size_t index = 0;
    for (; index < provider->symbol_count; ++index) {
        const XrRbcLirPackageI64Symbol *symbol = &provider->symbols[index];
        XrLirFunction declaration = symbol->declaration;
        XrLirFunctionView view;
        if (xr_lir_function_view(input, declaration, &view) != XR_LIR_OK ||
            view.kind != XR_LIR_FUNCTION_EXTERNAL || view.extern_kind != XR_LIR_EXTERN_PACKAGE_C_I64 ||
            view.parameter_count != 1 || view.parameter_types[0] != XR_LIR_I64 || view.result != XR_LIR_I64 ||
            mapping[declaration.id - 1] || !symbol->symbol || !symbol->bridge ||
            symbol->symbol_length != view.name_length || memcmp(symbol->symbol, view.name, view.name_length))
            break;
        mapping[declaration.id - 1] = RBC_LIR_PACKAGE_BASE + (uint32_t)index;
        entries[index] = (XrRbcPackageI64Entry){
            .bridge=symbol->bridge, .main_only=view.package_main_only, .pinned_only=view.package_pinned,
            .blocks=view.package_blocks};
    }
    if (index == provider->symbol_count)
        bound = xr_rbc_package_i64_bindings_new(entries, index, provider->lease, &program->package_i64);
    xr_free(entries);
    if (bound == XR_RBC_OK) return XR_RBC_COMPILE_OK;
    if (bound == XR_RBC_OUT_OF_MEMORY)
        return rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own package C bindings", (XrLirSource){0});
    if (bound == XR_RBC_VALUE_FAILURE)
        return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "cannot retain package C provider", (XrLirSource){0});
    return rbc_lir_error(d, XR_RBC_COMPILE_INVALID,
        "package C binding does not match an exact external declaration", (XrLirSource){0});
}

static bool rbc_lir_closure(const XrLirModule *input, uint32_t *ids, uint32_t *mapping,
    uint32_t *count, XrRbcCompileDiagnostic *d) {
    XrLirCallableFacts *facts = NULL;
    for (uint32_t index = 0; index < *count; ++index) {
        XrLirFunction f = {input, ids[index]};
        XrLirFunctionView v;
        RbcLirOutputValues output={0};
        XrLirCallableFunctionFacts callable = {0};
        if (xr_lir_function_view(input, f, &v) != XR_LIR_OK ||
            !rbc_lir_admit(input, f, &v, d, &output)) goto rejected;
        for (uint32_t b = 0; b < v.block_count; ++b) {
            XrLirBlock block;
            XrLirBlockView bv;
            xr_lir_block_at(input, f, b, &block);
            xr_lir_block_view(input, block, &bv);
            for (uint32_t n = 0; n < bv.instruction_count; ++n) {
                XrLirInstructionView i;
                xr_lir_instruction_view(input, block, n, &i);
                d->block = block.id;
                d->instruction = n + 1;
                if (i.op==XR_LIR_CELL_NEW && i.type==XR_LIR_I64_CELL) {
                    bool may_repeat=true;
                    if (xr_lir_block_may_repeat(input,block,&may_repeat)!=XR_LIR_OK) {
                        rbc_lir_error(d,XR_RBC_COMPILE_INVALID,
                            "Frame scalar Cell lost its finished block construction fact",i.source);
                        goto rejected;
                    }
                    if (may_repeat) {
                        rbc_lir_error(d,XR_RBC_COMPILE_UNSUPPORTED,
                            "Frame scalar Cell constructor may repeat in this activation",i.source);
                        goto rejected;
                    }
                }
                if (i.op == XR_LIR_FUNCTION_REF && i.bits==XR_LIR_CLOSURE_FRAME && i.operand_count) {
                    if (!facts) {
                        XrLirStatus status=xr_lir_callable_facts_create(input,&facts);
                        if (status!=XR_LIR_OK) {
                            rbc_lir_error(d,status==XR_LIR_OUT_OF_MEMORY ? XR_RBC_COMPILE_OUT_OF_MEMORY :
                                XR_RBC_COMPILE_INVALID,"cannot receive final Frame construction facts",i.source);
                            goto rejected;
                        }
                    }
                    if (!facts || (!callable.values && xr_lir_callable_facts_function(facts,f.id,&callable)!=XR_LIR_OK))
                        goto frame_unproven;
                    if (!callable.values || !i.result || i.result>callable.value_count) goto frame_unproven;
                    const XrLirCallableValueFact *row=&callable.values[i.result];
                    if (row->kind!=XR_LIR_SCOPED_VALUE_FUNCTION || row->operation!=XR_LIR_FUNCTION_REF ||
                        row->type!=i.type || row->block!=block.id || row->instruction!=n+1 ||
                        row->known_target!=i.callee || row->constructor_storage!=XR_LIR_CLOSURE_FRAME ||
                        row->capture_count!=i.operand_count || row->first_capture>callable.capture_count ||
                        row->capture_count>callable.capture_count-row->first_capture || !callable.captures)
                        goto frame_unproven;
                    for (uint32_t p=0;p<i.operand_count;++p)
                        if (callable.captures[row->first_capture+p]!=i.operands[p]) goto frame_unproven;
                    if (row->constructor_may_repeat) goto frame_rejected;
                }
                if (!rbc_lir_operation(input, f, &i)) {
                    /* Name the operation: "no admitted bytecode" alone cannot
                     * distinguish a missing lowering from a wrong shape, and the
                     * first diagnostic is what a caller acts on. */
                    char message[192];
                    (void)snprintf(message, sizeof(message),
                        "operation has no admitted bytecode implementation: %s",
                        xr_lir_op_name((XrLirOp)i.op));
                    rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED, message, i.source);
                    goto rejected;
                }
                if (i.op == XR_LIR_GO || i.op == XR_LIR_SCOPED_GO || i.op == XR_LIR_CALL ||
                    i.op == XR_LIR_INVOKE || i.op == XR_LIR_FUNCTION_REF || i.op == XR_LIR_GENERATOR_NEW ||
                    i.op == XR_LIR_CHECKED_DIRECT_CALL || i.op == XR_LIR_CLASS_I64_REF_CALL || xr_lir_checked_sync_call(i.op)) {
                    uint32_t mapped = mapping[i.callee - 1];
                    if (rbc_lir_package(mapped) && i.op != XR_LIR_CALL) {
                        rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED, "package C binding requires a direct call", i.source);
                        goto rejected;
                    }
                    if (mapped) continue;
                    XrLirFunctionView callee;
                    xr_lir_function_view(input, (XrLirFunction) {input, i.callee}, &callee);
                    if (callee.kind != XR_LIR_FUNCTION_DEFINITION) {
                        if (callee.kind == XR_LIR_FUNCTION_EXTERNAL && callee.extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION) {
                            mapping[i.callee - 1] = RBC_LIR_ASSERT_ENTRY;
                            continue;
                        }
                        if (callee.kind == XR_LIR_FUNCTION_EXTERNAL &&
                            callee.extern_kind == XR_LIR_EXTERN_STDLIB_MATH_LERP && i.op == XR_LIR_CALL &&
                            xr_rbc_native_shape(XR_RBC_NATIVE_MATH_LERP).window_inputs) {
                            mapping[i.callee - 1] = RBC_LIR_NATIVE_BASE + XR_RBC_NATIVE_MATH_LERP;
                            continue;
                        }
                        XrRbcNativeKind native = rbc_lir_scalar_host_native(callee.extern_kind);
                        if (callee.kind == XR_LIR_FUNCTION_EXTERNAL && i.op == XR_LIR_CALL &&
                            native != XR_RBC_NATIVE_COUNT) {
                            mapping[i.callee - 1] = RBC_LIR_NATIVE_BASE + native;
                            continue;
                        }
                        XrRbcNativeKind math = rbc_lir_math_native(callee.extern_kind);
                        if (callee.kind == XR_LIR_FUNCTION_EXTERNAL && i.op == XR_LIR_CALL &&
                            math != XR_RBC_NATIVE_COUNT) {
                            mapping[i.callee - 1] = RBC_LIR_NATIVE_BASE + math;
                            continue;
                        }
                        if (callee.kind != XR_LIR_FUNCTION_EXTERNAL ||
                            (callee.extern_kind < XR_LIR_EXTERN_CLOCK_REALTIME ||
                             callee.extern_kind > XR_LIR_EXTERN_UTC_OFFSET_AT)) {
                            rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
                                callee.extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64 ?
                                    "package C call has no verified VM binding" : "native call has no registered runtime leaf",
                                i.source);
                            goto rejected;
                        }
                        mapping[i.callee - 1] = RBC_LIR_NATIVE_BASE +
                            XR_RBC_NATIVE_CLOCK_REALTIME + callee.extern_kind - XR_LIR_EXTERN_CLOCK_REALTIME;
                        continue;
                    }
                    if (*count == 65536) {
                        rbc_lir_error(d, XR_RBC_COMPILE_LIMIT,
                            "call closure exceeds function encoding", i.source);
                        goto rejected;
                    }
                    mapping[i.callee - 1] = *count + 1;
                    ids[(*count)++] = i.callee;
                }
            }
        }
        rbc_lir_output_free(&output);
        continue;
frame_unproven:
        rbc_lir_error(d, XR_RBC_COMPILE_INVALID,
            "Frame constructor has no exact common construction proof", (XrLirSource){0});
        goto rejected;
frame_rejected:
        rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
            "frame environments require a single activation construction", (XrLirSource){0});
rejected:
        rbc_lir_output_free(&output);
        xr_lir_callable_facts_destroy(facts);
        return false;
    }
    xr_lir_callable_facts_destroy(facts);
    return true;
}

/* Parallel copies run with no staged instruction operands. Reuse the first
 * temporary of the matching bank, never a slot from the other typed pool. */
/* A field borrowed from its sum is the sum's pointer in a bits register. */
static bool rbc_lir_borrowed_field(RbcLirCompiler *c, uint32_t value) {
    XrLirType type = XR_LIR_TYPE_INVALID;
    return c->homes && value && value <= c->homes->value_count && c->homes->values[value].borrow_source &&
        xr_lir_value_type(c->input, (XrLirValue){c->input, c->function.id, value}, &type) == XR_LIR_OK &&
        !rbc_lir_callable_type(c->input, type);
}
static bool rbc_lir_module_array(RbcLirCompiler *c, uint32_t value) {
    return c->homes && c->homes->values[value].module_array_slot;
}
static XrRbcRegisterKind rbc_lir_register_kind(RbcLirCompiler *c, uint32_t value, XrLirType type) {
    /* A field borrowed from its sum holds the field's address whatever its type,
     * so it is decided before any type-specific bank. */
    if (rbc_lir_borrowed_field(c, value) || rbc_lir_module_array(c, value)) return XR_RBC_BITS;
    if (type == XR_LIR_SET_I64) return XR_RBC_SET_I64;
    if (type == XR_LIR_SET_I64_CELL || type == XR_LIR_SET_I64_REF) return XR_RBC_BITS;
    if (type == XR_LIR_MAP_STRING_I64) return XR_RBC_MAP_STRING_I64;
    if (xr_lir_map_local_cell(c->input, type) || type == XR_LIR_MAP_STRING_I64_REF ||
        type == XR_LIR_STRING_CELL || type == XR_LIR_STRING_REF) return XR_RBC_BITS;
    if (type == XR_LIR_TASK_BOOL) return XR_RBC_TASK_BOOL;
    if (type == XR_LIR_TASK_I64) return XR_RBC_TASK_I64;
    if (type == XR_LIR_TASK_UNIT) return XR_RBC_TASK_UNIT;
    if (type == XR_LIR_TASK_STRING) return XR_RBC_TASK_STRING;
    if (type == XR_LIR_TASK_ARRAY_I64) return XR_RBC_TASK_ARRAY_I64;
    if (type == XR_LIR_TASK_CAPTURE) return XR_RBC_TASK_CAPTURE;
    if (type == XR_LIR_TASK_GROUP) return XR_RBC_TASK_GROUP;
    if (type == XR_LIR_I64_CELL) return XR_RBC_I64_BINDING;
    if (rbc_lir_callable_type(c->input, type)) return XR_RBC_FUNCTION;
    if (type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF) return XR_RBC_BITS;
    if (type == XR_LIR_ARRAY) {
        XrLirArrayShape shape = {0};
        /* A held value's register is its borrowed view, never an owner. */
        if (xr_lir_value_held(c->input, (XrLirValue){c->input, c->function.id, value}) ||
            xr_lir_array_shape_view(c->input, (XrLirValue){c->input, c->function.id, value}, &shape) != XR_LIR_OK)
            return XR_RBC_BITS;
        uint32_t family = rbc_lir_array_family(shape.element);
        return xr_rbc_array_kind_at(family);
    }
    return type == XR_LIR_STRING ? XR_RBC_STRING : type == XR_LIR_STATE ? XR_RBC_STATE :
        type == XR_LIR_STATE_REF ? XR_RBC_STATE_REF : XR_RBC_BITS;
}

static uint32_t rbc_lir_copy_temporary(RbcLirCompiler *c, XrRbcRegisterKind kind) {
    if (kind == XR_RBC_MAP_STRING_I64)
        return c->slot_count + (c->typed_spills ? c->temporary_strings + (uint32_t)rbc_lir_array_temporaries(c, XR_RBC_ARRAY_FAMILY_COUNT) : 12u);
    if (kind == XR_RBC_I64_BINDING)
        return c->slot_count + (c->typed_spills ? c->scratch_count - 1 : 11u);
    uint32_t family = xr_rbc_array_family(kind);
    uint32_t offset = kind == XR_RBC_STRING ? 1u : kind == XR_RBC_STATE ? 2u :
        kind == XR_RBC_STATE_REF ? 3u : family < XR_RBC_ARRAY_FAMILY_COUNT ? 4u + family : 0u;
    if (c->typed_spills) {
        if ((kind == XR_RBC_STRING && !c->temporary_strings) ||
            (kind == XR_RBC_STATE_REF && !c->temporary_refs) ||
            (family < XR_RBC_ARRAY_FAMILY_COUNT && !c->temporary_arrays[family]) ||
            (kind == XR_RBC_BITS && !c->temporary_bits && !c->control_scratch)) {
            rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "parallel copy has no matching typed scratch");
            return UINT32_MAX;
        }
        uint32_t arrays = (uint32_t)rbc_lir_array_temporaries(c, XR_RBC_ARRAY_FAMILY_COUNT);
        offset = kind == XR_RBC_STRING ? 0u : family < XR_RBC_ARRAY_FAMILY_COUNT ?
            c->temporary_strings + (uint32_t)rbc_lir_array_temporaries(c, family) :
            kind == XR_RBC_STATE_REF ? c->temporary_strings + arrays + c->temporary_maps : c->temporary_strings + arrays + c->temporary_maps + c->temporary_refs;
        if (kind == XR_RBC_STATE) offset += c->temporary_bits + (c->control_scratch ? 1u : 0u);
        if (offset >= c->scratch_count) {
            rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "parallel copy exceeds typed scratch budget");
            return UINT32_MAX;
        }
    }
    return c->slot_count + offset;
}

static bool rbc_lir_value_edge(RbcLirCompiler *, XrLirEdgeView, uint32_t, uint32_t, bool);
#include "xrbc_lir_registers.inc.c"

/* Registers carry 64-bit lanes. A narrow integer keeps its mathematical value
 * in the lane: zero-extended when unsigned, sign-extended when signed. */
static unsigned rbc_lir_lane_width(XrLirType type) {
    switch (type) {
    case XR_LIR_I8: case XR_LIR_U8: return 8;
    case XR_LIR_I16: case XR_LIR_U16: return 16;
    case XR_LIR_I32: case XR_LIR_U32: return 32;
    default: return 0;
    }
}

/* Wrapping operations compute at full width and normalize the declared-width
 * result in place. Right shifts and bitwise operations of normalized inputs
 * already stay inside the lane, so they need no normalization. */
static bool rbc_lir_normalize(RbcLirCompiler *c, XrLirType type, uint32_t destination,
    uint32_t source) {
    unsigned width = rbc_lir_lane_width(type);
    if (!width) return rbc_lir_emit(c, XR_RBC_MOV, destination, source, 0, 0);
    bool sign = type == XR_LIR_I8 || type == XR_LIR_I16 || type == XR_LIR_I32;
    return rbc_lir_emit(c, sign ? XR_RBC_SEXT : XR_RBC_ZEXT, destination, source, 0, width);
}

/* The register window carries at most XR_RBC_REGISTER_PARAMETER_MAX physical
 * scalar arguments; the rest travel as outgoing spill arguments. */
static uint32_t rbc_lir_window_arguments(uint32_t physical) {
    return physical < XR_RBC_REGISTER_PARAMETER_MAX ? physical : XR_RBC_REGISTER_PARAMETER_MAX;
}

/* Managed spawns read the checked argument table directly; even a long
 * argument list needs no contiguous register window or spill temporaries. */
static bool rbc_lir_owned_spawn(RbcLirCompiler *c, const XrLirInstructionView *i) {
    if (i->op != XR_LIR_GO && i->op != XR_LIR_SCOPED_GO) return false;
    /* A worker that may throw reports its error through its typed code. Only
     * the access row carries the mark that starts a Thread. */
    if (i->type == XR_LIR_TASK_STRING || i->type == XR_LIR_TASK_ARRAY_I64 || i->type == XR_LIR_TASK_CAPTURE ||
        (i->bits & XR_LIR_GO_THREAD) ||
        c->input->functions[i->callee - 1].error) return true;
    for (uint32_t p = i->op == XR_LIR_SCOPED_GO; p < i->operand_count; ++p) {
        XrLirType type = rbc_lir_value_type(c, i->operands[p]);
        if (xr_lir_task_callable_argument(c->input, type) || xr_lir_task_class_argument(c->input,type) || xr_lir_failure_snapshot(type) || xr_lir_channel_endpoint(type) ||
            xr_lir_task_handle(type) || type == XR_LIR_ARRAY || type == XR_LIR_STRING ||
            xr_lir_task_atomic_argument(type)) return true;
    }
    return false;
}

/* A direct call to compiled code whose arguments are all scalars moves each
 * argument straight into its window register or outgoing spill argument. A
 * spilled argument reloads through one bits temporary, so the call needs no
 * staging register per operand. */
static bool rbc_lir_direct_scalar_call(RbcLirCompiler *c, const XrLirInstructionView *i) {
    if (i->op != XR_LIR_CALL || rbc_lir_aggregate_call(c->input, i)) return false;
    uint32_t mapped = c->functions[i->callee - 1];
    if (rbc_lir_native(mapped) || rbc_lir_package(mapped)) return false;
    for (uint32_t a = 0; a < i->operand_count; ++a)
        if (!rbc_lir_scalar(rbc_lir_value_type(c, i->operands[a]))) return false;
    return true;
}

/* Beyond the register window a plain callee receives scalar lanes in its
 * spill bank. A typed worker additionally borrows its endpoint arguments from
 * its retained capture; their physical spill lanes remain placeholders. */
static bool rbc_lir_spill_parameters(RbcLirCompiler *c) {
    if (c->scalar_parameter_count <= XR_RBC_REGISTER_PARAMETER_MAX) return true;
    XrLirClosureTarget target = {0};
    xr_lir_closure_target_view(c->input, c->function, &target);
    if (c->aggregate_parameter_count || target.capture_count || c->view.error)
        return rbc_lir_fail(c, XR_RBC_COMPILE_UNSUPPORTED,
            "only a plain function receives parameters beyond the register window");
    bool mixed = xr_lir_task_mixed_parameters(c->input, xr_lir_worker_arguments(c->view.parameter_count, c->view.parameter_types), c->view.parameter_types);
    for (uint32_t p = 0; !mixed && p < c->view.parameter_count; ++p)
        if (!rbc_lir_scalar(c->view.parameter_types[p]))
            return rbc_lir_fail(c, XR_RBC_COMPILE_UNSUPPORTED,
                "parameters beyond the register window require scalars or i64 channel worker arguments");
    c->spill_parameter_count = c->scalar_parameter_count - XR_RBC_REGISTER_PARAMETER_MAX;
    c->scalar_parameter_count = XR_RBC_REGISTER_PARAMETER_MAX;
    return true;
}

/* The register pair of a loop read that is a Map index, or UINT32_MAX. */
static uint32_t rbc_lir_memo_pair(const RbcLirCompiler *c, uint32_t read) {
    if (read >= c->loop_reads.count || c->loop_reads.kind[read] != XR_LIR_LOOP_READ_MAP_INDEX) return UINT32_MAX;
    uint32_t pair = 0;
    for (uint32_t r = 0; r < read; ++r) pair += c->loop_reads.kind[r] == XR_LIR_LOOP_READ_MAP_INDEX;
    return c->memo_base + 2u * pair;
}
/* Each Map read that repeats unchanged across a loop gets a set flag and a
 * kept result right after the value slots, when both still fit. */
static bool rbc_lir_memo_layout(RbcLirCompiler *c, uint64_t *registers) {
    if (!c->typed_values) return true;
    XrLirStatus status = xr_lir_loop_reads(c->input, c->function, &c->loop_reads);
    if (status == XR_LIR_OUT_OF_MEMORY)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot analyse loop-invariant Map reads");
    uint64_t memo = 0;
    for (uint32_t r = 0; status == XR_LIR_OK && r < c->loop_reads.count; ++r)
        memo += 2u * (c->loop_reads.kind[r] == XR_LIR_LOOP_READ_MAP_INDEX);
    if (status != XR_LIR_OK || !memo || *registers + memo > XR_RBC_REGISTER_COUNT_MAX) {
        xr_lir_loop_reads_free(&c->loop_reads);
        return true;
    }
    c->memo_base = c->slot_count;
    c->slot_count += (uint32_t)memo;
    *registers += memo;
    return true;
}
static bool rbc_lir_failure_edge(RbcLirCompiler *, const XrLirInstructionView *, XrLirEdgeView *);
static bool rbc_lir_layout(RbcLirCompiler *c) {
    uint32_t window = 0;
    for(uint32_t b=0;b<c->view.block_count;++b) {
        XrLirBlock block;XrLirBlockView view;
        xr_lir_block_at(c->input,c->function,b,&block);xr_lir_block_view(c->input,block,&view);
        for(uint32_t n=0;n<view.instruction_count;++n) {
            XrLirInstructionView i;xr_lir_instruction_view(c->input,block,n,&i);
            for(uint32_t e=0;e<i.edge_count;++e)
                for(uint32_t a=0;a<i.edges[e].argument_count;++a) {
                    uint32_t value=i.edges[e].arguments[a];
                    if(rbc_lir_value_type(c,value)==XR_LIR_ARRAY) {
                        uint32_t family=xr_rbc_array_family(rbc_lir_register_kind(c,value,XR_LIR_ARRAY));
                        if (family < XR_RBC_ARRAY_FAMILY_COUNT) {
                            if (!c->temporary_arrays[family]) c->temporary_arrays[family]=1;
                        } else if (!rbc_lir_common_value(c,value))
                            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Array edge lacks an exact common home");
                    } else if (rbc_lir_value_type(c, value) == XR_LIR_MAP_STRING_I64) {
                        if (!c->temporary_maps) c->temporary_maps = 1;
                    } else if (rbc_lir_value_type(c, value) == XR_LIR_STRING) {
                        if (!c->temporary_strings) c->temporary_strings = 1;
                    } else if (rbc_lir_scalar(rbc_lir_value_type(c, value))) {
                        if (!c->temporary_bits) c->temporary_bits = 1;
                    }
                }
            uint64_t strings=0,bits=0,refs=0,maps=0,arrays[XR_RBC_ARRAY_FAMILY_COUNT]={0};
            if (rbc_lir_callable_scope_point(&i) || xr_lir_range_point(c->input, &i) || xr_lir_string_role(c->input, &i) || xr_lir_display_point(c->input, &i) || rbc_lir_map_point(c, &i) || rbc_lir_set_point(c, &i) || rbc_lir_array_point(c, &i) || rbc_lir_aggregate_point(&i) ||
                rbc_lir_aggregate_state(c->input, c->function, &i)) continue;
            if (rbc_lir_owned_spawn(c, &i)) continue;
            bool direct = rbc_lir_direct_scalar_call(c, &i);
            for(uint32_t a=0;!direct && a<i.operand_count;++a) {
                uint32_t v=i.operands[a];XrLirType type=rbc_lir_value_type(c,v);
                if(xr_lir_map_local_cell(c->input, type) || type==XR_LIR_MAP_STRING_I64_REF || type==XR_LIR_SET_I64_CELL || type==XR_LIR_SET_I64_REF || type==XR_LIR_STRING_CELL || type==XR_LIR_ARRAY_CELL || type==XR_LIR_ARRAY_REF || type==XR_LIR_STRING_REF ||
                    type==XR_LIR_I64_CELL || type==XR_LIR_STATE ||
                    type==XR_LIR_VIEW_FRAME || type==XR_LIR_VIEW_CELL || type==XR_LIR_SLICE_I64 || type>=XR_LIR_TYPE_COUNT)continue;
                if(type==XR_LIR_MAP_STRING_I64)++maps;else if(type==XR_LIR_STRING)++strings;else if(type==XR_LIR_STATE_REF)++refs;
                else if(type==XR_LIR_ARRAY) {
                    uint32_t family=xr_rbc_array_family(rbc_lir_register_kind(c,v,type));
                    if (family < XR_RBC_ARRAY_FAMILY_COUNT) ++arrays[family];
                    else if (rbc_lir_borrowed_field(c,v) || rbc_lir_module_array(c,v)) ++bits;
                    else if (!rbc_lir_common_value(c,v))
                        return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Array operand lacks an exact common home");
                } else ++bits;
            }
            if(i.result) {
                if(i.type==XR_LIR_MAP_STRING_I64)++maps;
                else if(i.type==XR_LIR_STRING)++strings;
                else if(i.type==XR_LIR_ARRAY) {
                    uint32_t family=xr_rbc_array_family(rbc_lir_register_kind(c,i.result,i.type));
                    if (family < XR_RBC_ARRAY_FAMILY_COUNT) ++arrays[family];
                    else if (rbc_lir_borrowed_field(c,i.result) || rbc_lir_module_array(c,i.result)) ++bits;
                    else if (!rbc_lir_common_value(c,i.result))
                        return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"Array result lacks an exact common home");
                }
                else if(i.type==XR_LIR_STATE_REF)++refs;
                else if(!xr_lir_map_local_cell(c->input, i.type) && i.type!=XR_LIR_MAP_STRING_I64_REF && i.type!=XR_LIR_SET_I64_CELL && i.type!=XR_LIR_SET_I64_REF && i.type!=XR_LIR_STRING_CELL && i.type!=XR_LIR_ARRAY_CELL && i.type!=XR_LIR_ARRAY_REF && i.type!=XR_LIR_STRING_REF &&
                    i.type!=XR_LIR_I64_CELL && i.type!=XR_LIR_STATE && i.type!=XR_LIR_VIEW_FRAME &&
                    i.type!=XR_LIR_VIEW_CELL && i.type!=XR_LIR_SLICE_I64 && i.type<XR_LIR_TYPE_COUNT)++bits;
            }
            if (direct && bits < 2) bits = 2;
            if(strings>UINT32_MAX || bits>UINT32_MAX)
                return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"instruction temporary count exceeds index space");
            if(c->temporary_maps<maps)c->temporary_maps=(uint32_t)maps;
            if(c->temporary_strings<strings)c->temporary_strings=(uint32_t)strings;
            if(c->temporary_bits<bits)c->temporary_bits=(uint32_t)bits;
            if(c->temporary_refs<refs)c->temporary_refs=(uint32_t)refs;
            for (uint32_t a=0;a<XR_RBC_ARRAY_FAMILY_COUNT;++a) {
                if(arrays[a]>UINT32_MAX)return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"Array temporaries exceed index space");
                if(c->temporary_arrays[a]<arrays[a])c->temporary_arrays[a]=(uint32_t)arrays[a];
            }
            if(i.op==XR_LIR_CONDBR)c->control_scratch=true;
            if ((i.op == XR_LIR_HOST_DIRECTORY_NEXT_CHECKED || i.op == XR_LIR_CHECKED_EMPTY_ARRAY || xr_lir_checked_managed(i.op)) && !window) window = 1;
            if ((i.op == XR_LIR_TASK_AWAIT || i.op == XR_LIR_INVOKE_INDIRECT) && !window) window = 1;
            if ((i.op == XR_LIR_GO || i.op == XR_LIR_CALL_INDIRECT) && window < i.operand_count) window = i.operand_count;
            if (i.op == XR_LIR_SCOPED_GO && window < i.operand_count - 1) window = i.operand_count - 1;
            if(i.op==XR_LIR_CALL || i.op==XR_LIR_INVOKE) {
                uint32_t mapped=c->functions[i.callee-1];
                if (rbc_lir_package(mapped)) continue;
                uint32_t physical=rbc_lir_native(mapped)?
                    xr_rbc_native_shape((XrRbcNativeKind)(mapped - RBC_LIR_NATIVE_BASE)).window_inputs :
                    rbc_lir_window_arguments(rbc_lir_scalar_arguments(c->input, &i));
                if(physical==UINT32_MAX)
                    return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"call window exceeds index space");
                if(window<physical+1)window=physical+1;
            }
        }
    }
    if(c->view.value_count>XR_RBC_REGISTER_COUNT_MAX || c->spill_parameter_count)
        return rbc_lir_spill_slots(c,window);
    if (!rbc_lir_assign_slots(c)) return false;
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView bv;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &bv);
        for (uint32_t n = 0; n < bv.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, n, &i);
            if (rbc_lir_owned_spawn(c, &i)) continue;
            if ((i.op == XR_LIR_TASK_AWAIT || i.op == XR_LIR_INVOKE_INDIRECT) && !window) window = 1;
            if ((i.op == XR_LIR_GO || i.op == XR_LIR_CALL_INDIRECT) && window < i.operand_count) window = i.operand_count;
            if (i.op == XR_LIR_SCOPED_GO && window < i.operand_count - 1) window = i.operand_count - 1;
            if (i.op == XR_LIR_CALL || i.op == XR_LIR_INVOKE) {
                uint32_t mapped = c->functions[i.callee - 1];
                if (rbc_lir_package(mapped)) continue;
                uint32_t physical = rbc_lir_native(mapped) ?
                    xr_rbc_native_shape((XrRbcNativeKind)(mapped - RBC_LIR_NATIVE_BASE)).window_inputs :
                    rbc_lir_window_arguments(rbc_lir_scalar_arguments(c->input, &i));
                if (window < physical + 1) window = physical + 1;
            }
            if (i.op == XR_LIR_CONDBR && !c->scratch_count) c->scratch_count = 1;
            for (uint32_t e = 0; e < i.edge_count; ++e) {
                bool scratch = false;
                uint32_t offset = xr_lir_edge_parameter_offset(&i,e);
                XrLirEdgeView edge = i.edges[e];
                if (i.op == XR_LIR_FAIL_BR && e && c->view.recovered) {
                    if (!rbc_lir_failure_edge(c, &i, &edge)) return false;
                    offset = 0;
                }
                if ((!offset || i.op == XR_LIR_TASK_AWAIT || xr_lir_failure_landed(&i)) && !xr_lir_typed_invoke(i.op) &&
                    !rbc_lir_copies(c,edge,e+1,offset,false,&scratch)) return false;
                if (scratch) {
                    uint32_t count = c->state_ref_scratch ? 4u : c->state_scratch ? 3u : c->string_scratch ? 2u : 1u;
                    for (uint32_t a = 0; a < XR_RBC_ARRAY_FAMILY_COUNT; ++a)
                        if (c->array_scratch[a]) count = 5u + a;
                    if (c->binding_scratch) count = 12;
                    if (c->map_scratch) count = 13;
                    if (c->scratch_count < count) c->scratch_count = count;
                }
            }
        }
    }
    uint64_t registers = (uint64_t) c->slot_count + c->scratch_count + window;
    if (registers > XR_RBC_REGISTER_COUNT_MAX)
        return rbc_lir_spill_slots(c,window);
    if (!rbc_lir_memo_layout(c, &registers)) return false;
    c->register_count = registers ? (uint32_t) registers : 1;
    return true;
}

static bool rbc_lir_kinds(RbcLirCompiler *c) {
    c->register_kinds = xr_calloc(c->register_count, sizeof(*c->register_kinds));
    c->cell_kinds = xr_calloc(c->view.value_count ? c->view.value_count : 1, sizeof(*c->cell_kinds));
    if (!c->register_kinds || !c->cell_kinds)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate typed register declarations");
    bool assigned[XR_RBC_REGISTER_COUNT_MAX] = {0};
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        XrLirType type = XR_LIR_TYPE_INVALID;
        xr_lir_value_type(c->input, (XrLirValue){c->input, c->function.id, v}, &type);
        if (rbc_lir_aggregate_type(c->input, type) ||
            type == XR_LIR_FUNCTION_SCOPE || c->failure_only[v]) continue;
        if (rbc_lir_common_value(c, v) && c->slots[v] == UINT32_MAX) continue;
        XrRbcRegisterKind kind = rbc_lir_register_kind(c, v, type);
        uint32_t slot = c->slots[v];
        if(c->typed_spills && c->spill_home[v]!=UINT32_MAX)continue;
        if (slot >= c->register_count)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "typed value has no register or spill location");
        if (kind == XR_RBC_FUNCTION) {
            if (!c->register_callables) {
                c->register_callables = xr_calloc(c->register_count, sizeof(*c->register_callables));
                if (!c->register_callables)
                    return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own register invocation signatures");
            }
            uint32_t signature = rbc_lir_callable_ordinal(c, type) + 1;
            if (c->register_callables[slot] && c->register_callables[slot] != signature)
                return rbc_lir_fail(c, XR_RBC_COMPILE_UNSUPPORTED, "register coalescing crosses invocation signatures");
            c->register_callables[slot] = signature;
        }
        if (assigned[slot] && c->register_kinds[slot] != kind)
            return rbc_lir_fail(c, XR_RBC_COMPILE_UNSUPPORTED, "edge merges distinct register kinds");
        assigned[slot] = true;
        c->register_kinds[slot] = kind;
    }
    if(c->typed_spills) {
        uint32_t arrays=(uint32_t)rbc_lir_array_temporaries(c,XR_RBC_ARRAY_FAMILY_COUNT);
        for(uint32_t r=0;r<c->temporary_strings;++r)c->register_kinds[c->slot_count+r]=XR_RBC_STRING;
        for(uint32_t a=0;a<XR_RBC_ARRAY_FAMILY_COUNT;++a)
            for(uint32_t r=0;r<c->temporary_arrays[a];++r)
                c->register_kinds[c->slot_count+c->temporary_strings+(uint32_t)rbc_lir_array_temporaries(c,a)+r]=xr_rbc_array_kind_at(a);
        for(uint32_t r=0;r<c->temporary_maps;++r)
            c->register_kinds[c->slot_count+c->temporary_strings+arrays+r]=XR_RBC_MAP_STRING_I64;
        for(uint32_t r=0;r<c->temporary_refs;++r)
            c->register_kinds[c->slot_count+c->temporary_strings+arrays+c->temporary_maps+r]=XR_RBC_STATE_REF;
        if(c->state_scratch)c->register_kinds[c->slot_count+c->scratch_count-1-c->binding_scratch]=XR_RBC_STATE;
    } else {
        if(c->map_scratch)c->register_kinds[c->slot_count+12]=XR_RBC_MAP_STRING_I64;
        if(c->string_scratch)c->register_kinds[c->slot_count+1]=XR_RBC_STRING;
        if(c->state_scratch)c->register_kinds[c->slot_count+2]=XR_RBC_STATE;
        if(c->state_ref_scratch)c->register_kinds[c->slot_count+3]=XR_RBC_STATE_REF;
        for(uint32_t a=0;a<XR_RBC_ARRAY_FAMILY_COUNT;++a)
            if(c->array_scratch[a])c->register_kinds[c->slot_count+4+a]=xr_rbc_array_kind_at(a);
    }
    if (c->binding_scratch)
        c->register_kinds[c->slot_count + (c->typed_spills ? c->scratch_count - 1 : 11u)] = XR_RBC_I64_BINDING;
    if(c->reference_spill_count) {
        c->reference_spill_kinds=xr_malloc((size_t)c->reference_spill_count*sizeof(*c->reference_spill_kinds));
        if(!c->reference_spill_kinds)return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot allocate managed spill shapes");
        for(uint32_t v=1;v<=c->view.value_count;++v)
            if(c->spill_home[v]<c->reference_spill_count)
                c->reference_spill_kinds[c->spill_home[v]]=rbc_lir_register_kind(c,v,rbc_lir_value_type(c,v));
        for (uint32_t v = 1; c->edge_spill && v <= c->view.value_count; ++v)
            if (c->edge_spill[v] < c->reference_spill_count)
                c->reference_spill_kinds[c->edge_spill[v]] = rbc_lir_register_kind(c, v, rbc_lir_value_type(c, v));
    }
    for (uint32_t r = c->slot_count + c->scratch_count; r < c->register_count; ++r)
        c->register_kinds[r] = XR_RBC_CALL_WINDOW;
    return true;
}

static bool rbc_lir_constant(RbcLirCompiler *c, uint32_t slot, uint64_t bits) {
    // Small signed constants use the immediate form without a pool entry.
    if (bits <= INT16_MAX || bits >= UINT64_MAX - 32767)
        return rbc_lir_emit(c, XR_RBC_LOADI, slot, 0, 0,
            bits <= INT16_MAX ? (int64_t) bits : -1 - (int64_t) ~bits);
    uint32_t index;
    return rbc_lir_pool(c, bits, &index) &&
        rbc_lir_emit(c, XR_RBC_LOADK, slot, 0, 0, index);
}

static bool rbc_lir_shift(RbcLirCompiler *c, const XrLirInstructionView *i, uint32_t result) {
    uint32_t left = c->slots[i->operands[0]], right = c->slots[i->operands[1]];
    if (i->op == XR_LIR_SHR)
        return rbc_lir_emit(c, i->type <= XR_LIR_I64 ? XR_RBC_SHR : XR_RBC_USHR, result, left, right, 0);
    return rbc_lir_emit(c, XR_RBC_SHL, result, left, right, 0) && rbc_lir_normalize(c, i->type, result, result);
}

static bool rbc_lir_predicate(RbcLirCompiler *c, const XrLirInstructionView *i) {
    XR_DCHECK(i->operand_count == 2, "integer predicates have two verified operands");
    XrLirType left = XR_LIR_TYPE_INVALID, right = XR_LIR_TYPE_INVALID;
    (void)xr_lir_value_type(c->input, (XrLirValue){c->input, c->function.id, i->operands[0]}, &left);
    (void)xr_lir_value_type(c->input, (XrLirValue){c->input, c->function.id, i->operands[1]}, &right);
    bool unsigned_compare = left == XR_LIR_U64 || right == XR_LIR_U64;
    uint32_t selected = rbc_lir_immediate_operand(c, i);
    if (selected < 2) {
        XrRbcOp op = XR_RBC_EQI;
        bool reverse = selected == 0;
        if (i->predicate == XR_LIR_LT) op = reverse ? XR_RBC_GTI : XR_RBC_LTI;
        if (i->predicate == XR_LIR_LE) op = reverse ? XR_RBC_GEI : XR_RBC_LEI;
        if (i->predicate == XR_LIR_GT) op = reverse ? XR_RBC_LTI : XR_RBC_GTI;
        if (i->predicate == XR_LIR_GE) op = reverse ? XR_RBC_LEI : XR_RBC_GEI;
        return rbc_lir_emit(c, op, c->slots[i->operands[1u - selected]], 0, 0,
            c->immediates[i->operands[selected]].value);
    }
    uint32_t a = c->slots[i->operands[0]], b = c->slots[i->operands[1]];
    XrRbcOp op = XR_RBC_EQ;
    if (i->predicate == XR_LIR_GT || i->predicate == XR_LIR_GE) {
        uint32_t swap = a; a = b; b = swap;
    }
    if (i->predicate == XR_LIR_LT || i->predicate == XR_LIR_GT) op = XR_RBC_LT;
    if (i->predicate == XR_LIR_LE || i->predicate == XR_LIR_GE) op = XR_RBC_LE;
    if (unsigned_compare) {
        if (i->predicate == XR_LIR_LT || i->predicate == XR_LIR_GT) op = XR_RBC_LTU;
        if (i->predicate == XR_LIR_LE || i->predicate == XR_LIR_GE) op = XR_RBC_LEU;
    }
    return rbc_lir_emit(c, op, a, b, 0, 0);
}

static bool rbc_lir_comparison(RbcLirCompiler *c, const XrLirInstructionView *i) {
    bool inverse = i->predicate == XR_LIR_NE;
    uint32_t result = c->slots[i->result];
    return rbc_lir_emit(c, XR_RBC_LOADI, result, 0, 0, inverse ? 1 : 0) &&
        rbc_lir_predicate(c, i) &&
        rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 1) &&
        rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 1) &&
        rbc_lir_emit(c, XR_RBC_LOADI, result, 0, 0, inverse ? 0 : 1);
}

/* An edge that enters the loop of a kept Map read clears what an earlier
 * entry kept. Both registers are written so every path into the loop holds
 * plain bits in them. */
static bool rbc_lir_memo_enter(RbcLirCompiler *c, uint32_t target) {
    for (uint32_t r = 0; r < c->loop_reads.count; ++r) {
        uint32_t pair = rbc_lir_memo_pair(c, r);
        if (pair != UINT32_MAX && xr_lir_loop_read_entry(&c->loop_reads, r, c->diagnostic->block, target) &&
            (!rbc_lir_emit(c, XR_RBC_LOADI, pair, 0, 0, 0) || !rbc_lir_emit(c, XR_RBC_LOADI, pair + 1u, 0, 0, 0)))
            return false;
    }
    return true;
}
static bool rbc_lir_edge(RbcLirCompiler *c, XrLirEdgeView edge, uint32_t ordinal) {
    bool scratch = false;
    return rbc_lir_copies(c, edge, ordinal, 0, true, &scratch) && rbc_lir_memo_enter(c, edge.target) &&
        rbc_lir_jump(c, edge.target);
}

/* A block that leaves with a failure status is entered only by a failure
 * edge, which this interpreter never takes. */
static void rbc_lir_failure_values(RbcLirCompiler *c) {
    /* A recovered function takes its failure edges. */
    if (c->view.recovered) return;
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &view);
        if (!view.instruction_count) continue;
        XrLirInstructionView last;
        xr_lir_instruction_view(c->input, block, view.instruction_count - 1, &last);
        bool landing = last.op == XR_LIR_FAIL_RETURN || rbc_lir_dispatch_handler(c, block.id);
        for (uint32_t p = 0; landing && p < view.parameter_count; ++p) c->failure_only[view.parameters[p]] = 1;
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, n, &i);
            if (i.result && (landing || i.op == XR_LIR_FAIL_STATUS)) c->failure_only[i.result] = 1;
        }
    }
}
static bool rbc_lir_failure_landing(const RbcLirCompiler *c, XrLirBlock block, const XrLirBlockView *view) {
    if (c->view.recovered) return false;
    XrLirInstructionView last;
    xr_lir_instruction_view(c->input, block, view->instruction_count - 1, &last);
    return last.op == XR_LIR_FAIL_RETURN || rbc_lir_dispatch_handler(c, block.id);
}

static bool rbc_lir_conditional(RbcLirCompiler *c, const XrLirInstructionView *i) {
    // A two-operand internal conditional carries its sole-use integer predicate.
    bool comparison = i->operand_count == 2;
    if (comparison) {
        if (!rbc_lir_predicate(c, i)) return false;
    } else {
        if (!rbc_lir_emit(c, XR_RBC_EQI, c->slots[i->operands[0]], 0, 0, 0))
            return false;
    }
    uint32_t taken = comparison && i->predicate != XR_LIR_NE ? 0u : 1u;
    size_t taken_jump = c->code_count;
    if (!rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0) ||
        !rbc_lir_edge(c, i->edges[1u - taken],2u - taken)) return false;
    size_t taken_start = c->code_count;
    if (!rbc_lir_edge(c, i->edges[taken],taken + 1)) return false;
    if (!xr_rbc_jump(&c->code[taken_jump], taken_jump, taken_start, c->code_count))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "conditional edge exceeds jump encoding");
    return true;
}

/* A recovered failure edge as its copies see it: the status its block
 * receives first, then the edge's own arguments. */
static bool rbc_lir_failure_edge(RbcLirCompiler *c, const XrLirInstructionView *i,
    XrLirEdgeView *edge) {
    XrLirEdgeView failure = i->edges[1];
    /* Owners in homes and spilled values do not consume registers here.
     * Both the layout pass and emission borrow this array for one edge. */
    if (failure.argument_count == UINT32_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure edge argument count overflow");
    void *buffer = c->failure_arguments;
    if (!rbc_lir_grow(c, &buffer, &c->failure_capacity, failure.argument_count + 1,
            sizeof(*c->failure_arguments))) return false;
    uint32_t *storage = c->failure_arguments = buffer;
    storage[0] = i->operands[0];
    if (failure.argument_count) memcpy(storage + 1, failure.arguments, failure.argument_count * sizeof(*storage));
    *edge = (XrLirEdgeView){failure.target, storage, failure.argument_count + 1};
    return true;
}
/* Only a business error defines E. A failure still transfers every other
 * argument to the dispatch block before entering its status landing. */
static bool rbc_lir_dispatch_landing(RbcLirCompiler *c, size_t mark, XrLirEdgeView edge) {
    if (mark == SIZE_MAX || c->dispatch_marks[edge.target] != SIZE_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "dispatch requires exactly one marked failure point");
    if (!xr_rbc_jump(&c->code[mark], mark, c->code_count, c->code_count + 1))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure point exceeds jump encoding");
    if (edge.argument_count && !rbc_lir_value_edge(c, edge, 2, 1, false)) return false;
    c->dispatch_marks[edge.target] = c->code_count;
    return rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0);
}
/* The pending status is defined at the marked landing, never along
 * the ordinary path. Publish a spilled status here before the edge can
 * reload its scalar snapshot. */
static bool rbc_lir_landing_status(RbcLirCompiler *c, uint32_t value) {
    uint32_t spill = c->spill_home[value];
    uint32_t slot = spill == UINT32_MAX ? c->slots[value] : rbc_lir_copy_temporary(c, XR_RBC_BITS);
    if (slot == UINT32_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure status needs a scalar register");
    return rbc_lir_emit(c, XR_RBC_FAIL_STATUS, slot, 0, 0, 0) &&
        (spill == UINT32_MAX || rbc_lir_emit(c, XR_RBC_SPILL, slot, 0, 0, spill));
}

/* A landed await is a failure point whose failure edge is its last edge.
 * Its mark precedes the await; its landing follows the ordinary paths,
 * forwards the edge's arguments and reads the status into the target's
 * first parameter. */
static bool rbc_lir_await_mark(RbcLirCompiler *c, const XrLirInstructionView *i) {
    if (!xr_lir_failure_landed(i) && !(c->view.recovered && xr_lir_await_error(i))) return true;
    if (!c->view.recovered || c->recovery_mark != SIZE_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "landed await outside one marked failure point");
    c->recovery_mark = c->code_count + 1;
    return rbc_lir_emit(c, XR_RBC_RECOVERY_MARK, 0, 0, 0, 0) && rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0);
}
static bool rbc_lir_await_landing(RbcLirCompiler *c, const XrLirInstructionView *i) {
    bool dispatch = c->view.recovered && xr_lir_await_error(i);
    if (!xr_lir_failure_landed(i) && !dispatch) return true;
    size_t mark = c->recovery_mark;
    c->recovery_mark = SIZE_MAX;
    XrLirEdgeView failure = i->edges[i->edge_count - 1];
    if (dispatch) return rbc_lir_dispatch_landing(c, mark, failure);
    XrLirBlockView target;
    xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, failure.target}, &target);
    if (mark == SIZE_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "landed await has no marked failure point");
    size_t landing = c->code_count;
    bool scratch = false;
    if (!rbc_lir_copies(c, failure, i->edge_count, 1, true, &scratch) ||
        !rbc_lir_landing_status(c, target.parameters[0]) ||
        !rbc_lir_memo_enter(c, failure.target) || !rbc_lir_jump(c, failure.target)) return false;
    if (!xr_rbc_jump(&c->code[mark], mark, landing, c->code_count))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure point exceeds jump encoding");
    return true;
}

static bool rbc_lir_task_error_edge(RbcLirCompiler *, const XrLirInstructionView *);
static bool rbc_lir_value_append(RbcLirCompiler *, XrRbcValueAccess);
/* An await's ordinary paths: the business error edge, when the worker has
 * one, then the value edge. */
static bool rbc_lir_task_await(RbcLirCompiler *c, const XrLirInstructionView *i) {
    if (i->edge_count - xr_lir_await_landed(i) == 2 && !rbc_lir_task_error_edge(c, i)) return false;
    XrLirEdgeView edge = i->edges[0];
    bool owned = i->bits == XR_LIR_AWAIT_CONSUME;
    if (i->type == XR_LIR_UNIT)
        return rbc_lir_emit(c, XR_RBC_TASK_AWAIT, 0, c->slots[i->operands[0]],
            owned ? XR_RBC_AWAIT_OWNED_UNIT : XR_RBC_AWAIT_UNIT, 0) &&
            rbc_lir_edge(c, edge, 1);
    XrLirBlockView target;
    xr_lir_block_view(c->input, (XrLirBlock){c->input,c->function.id,edge.target}, &target);
    uint32_t formal = target.parameters[0], home = c->slots[formal];
    if (xr_lir_capture_result_type(c->input, i->type)) {
        bool scratch = false;
        return rbc_lir_emit(c, XR_RBC_TASK_AWAIT, 0, c->slots[i->operands[0]],
            owned ? XR_RBC_AWAIT_OWNED_CAPTURE : XR_RBC_AWAIT_MANAGED, 0) &&
            (!edge.argument_count || rbc_lir_copies(c, edge, 1, 1, true, &scratch)) &&
            rbc_lir_value_append(c, (XrRbcValueAccess){.operation=XR_RBC_VALUE_TASK_CAPTURE_RESULT,.result=formal}) &&
            rbc_lir_memo_enter(c, edge.target) && rbc_lir_jump(c, edge.target);
    }
    if (i->type == XR_LIR_STRING || i->type == XR_LIR_ARRAY) {
        bool array = i->type == XR_LIR_ARRAY;
        bool scratch = false;
        return rbc_lir_emit(c, XR_RBC_TASK_AWAIT, 0, c->slots[i->operands[0]], XR_RBC_AWAIT_MANAGED, 0) &&
            (!edge.argument_count || rbc_lir_copies(c, edge, 1, 1, true, &scratch)) &&
            rbc_lir_value_append(c, (XrRbcValueAccess){.operation=array ? XR_RBC_VALUE_TASK_ARRAY_RESULT : XR_RBC_VALUE_TASK_STRING_RESULT,.result=formal}) &&
            rbc_lir_memo_enter(c, edge.target) && rbc_lir_jump(c, edge.target);
    }
    uint32_t result_slot = (!edge.argument_count && home != UINT32_MAX) ? home : c->register_count - 1;
    bool scratch = false;
    /* Forward the existing owners before publishing the new scalar. The
     * outgoing window cannot alias any of the live incoming registers. */
    if (!rbc_lir_emit(c, XR_RBC_TASK_AWAIT, result_slot, c->slots[i->operands[0]],
            owned ? XR_RBC_AWAIT_OWNED_I64 : XR_RBC_AWAIT_I64, 0) ||
        (edge.argument_count && !rbc_lir_copies(c, edge, 1, 1, true, &scratch))) return false;
    if (home == UINT32_MAX) {
        if (c->spill_home[formal] == UINT32_MAX ||
            !rbc_lir_emit(c, XR_RBC_SPILL, result_slot, 0, 0, c->spill_home[formal])) return false;
    } else if (result_slot != home && !rbc_lir_emit(c, XR_RBC_MOV, home, result_slot, 0, 0)) return false;
    return rbc_lir_memo_enter(c, edge.target) && rbc_lir_jump(c, edge.target);
}

/* A failure point that completes takes the ordinary edge: a failure never
 * returns as a status here. Its landing, which RECOVERY_MARK names and which
 * only a failure reaches, reads the pending status and takes the failure
 * edge. */
static bool rbc_lir_failure_branch(RbcLirCompiler *c, const XrLirInstructionView *i) {
    XrLirEdgeView failure;
    size_t mark = c->recovery_mark;
    c->recovery_mark = SIZE_MAX;
    if (mark == SIZE_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure edge has no marked failure point");
    if (!rbc_lir_failure_edge(c, i, &failure) || !rbc_lir_edge(c, i->edges[0], 1)) return false;
    size_t landing = c->code_count;
    bool masked = c->recovery_masked;
    c->recovery_masked = false;
    if ((masked && !rbc_lir_emit(c, XR_RBC_TASK_RESTORE_CLEANUP, 0, 0, 0, 0)) ||
        !rbc_lir_landing_status(c, i->operands[0])) return false;
    /* A result landing already owns the consumed argument. Retire it on
     * this call's failure path, including a failure before callee entry. */
    if (c->homes && c->value_call_cursor) {
        const XrLirHomeCall *call = &c->homes->calls[c->value_call_cursor - 1];
        if (call->landing_argument && call->block == c->diagnostic->block &&
            call->instruction + 2 == c->diagnostic->instruction &&
            !rbc_lir_value_append(c, (XrRbcValueAccess){.operation=XR_RBC_VALUE_DROP,.source=call->result}))
            return false;
    }
    if (!rbc_lir_edge(c, failure, 2)) return false;
    if (!xr_rbc_jump(&c->code[mark], mark, landing, c->code_count))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure point exceeds jump encoding");
    return true;
}

/* A mapping entry is the output ordinal plus one. Error metadata is stored
 * rewritten to this module's value image ids, so an entry made for it carries
 * this bit and is never handed out as the literal's own bytes, or the reverse.
 * The literal table never exceeds UINT16_MAX entries. */
#define RBC_LIR_ERROR_METADATA UINT32_C(0x80000000)
static bool rbc_lir_literal_store(RbcLirCompiler *c, uint32_t origin, uint32_t tag, const uint8_t *bytes,
    size_t length, uint32_t *ordinal);
static bool rbc_lir_literal_mapped(RbcLirCompiler *c, uint32_t origin, uint32_t tag, uint32_t *ordinal,
    bool *found) {
    RbcLirLiteralPool *pool = c->literals;
    if (!origin || origin > xr_lir_literal_count(c->input) || !pool->mapping)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "literal has no verified output identity");
    uint32_t entry = pool->mapping[origin - 1];
    *found = entry != 0;
    if (!entry) return true;
    if ((entry & RBC_LIR_ERROR_METADATA) != tag)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "literal is used both as bytes and as error metadata");
    *ordinal = (entry & ~RBC_LIR_ERROR_METADATA) - 1;
    return true;
}
static bool rbc_lir_literal(RbcLirCompiler *c, uint32_t origin, uint32_t *ordinal) {
    bool found = false;
    if (!rbc_lir_literal_mapped(c, origin, 0, ordinal, &found)) return false;
    if (found) return true;
    XrLirLiteral literal = {0};
    const uint8_t *bytes = NULL;
    size_t length = 0;
    if (xr_lir_literal_at(c->input, origin - 1, &literal) != XR_LIR_OK ||
        xr_lir_literal_view(c->input, literal, &bytes, &length) != XR_LIR_OK)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "cannot read verified literal bytes");
    return rbc_lir_literal_store(c, origin, 0, bytes, length, ordinal);
}
/* Error metadata is rewritten here, beside the module value image built from
 * the same layout set, so admission and every reporter read the image form. */
static bool rbc_lir_error_literal(RbcLirCompiler *c, uint32_t origin, uint32_t *ordinal) {
    bool found = false;
    if (!rbc_lir_literal_mapped(c, origin, RBC_LIR_ERROR_METADATA, ordinal, &found)) return false;
    if (found) return true;
    XrLirLiteral literal = {0};
    const uint8_t *bytes = NULL;
    size_t length = 0, written = 0;
    if (xr_lir_literal_at(c->input, origin - 1, &literal) != XR_LIR_OK ||
        xr_lir_literal_view(c->input, literal, &bytes, &length) != XR_LIR_OK || !c->literals->layouts ||
        xr_lir_error_metadata_resolve(c->literals->layouts, bytes, length, NULL, 0, &written) != XR_LIR_VALUE_LAYOUT_OK)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "error metadata does not resolve in the module value image");
    uint8_t *resolved = xr_malloc(written);
    if (!resolved) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate error metadata");
    bool stored = xr_lir_error_metadata_resolve(c->literals->layouts, bytes, length, resolved, written, &written) ==
        XR_LIR_VALUE_LAYOUT_OK && rbc_lir_literal_store(c, origin, RBC_LIR_ERROR_METADATA, resolved, written, ordinal);
    xr_free(resolved);
    return stored || rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "error metadata does not resolve in the module value image");
}
static bool rbc_lir_literal_store(RbcLirCompiler *c, uint32_t origin, uint32_t tag, const uint8_t *bytes,
    size_t length, uint32_t *ordinal) {
    RbcLirLiteralPool *pool = c->literals;
    XrRbcModule *module = &pool->program->module;
    if (module->literal_count > UINT16_MAX)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "literal table exceeds bytecode encoding");
    void *storage = (void *)module->literals;
    if (!rbc_lir_grow(c, &storage, &pool->capacity,
            module->literal_count + 1, sizeof(*module->literals))) return false;
    module->literals = storage;
    char *copy = length ? xr_malloc(length) : NULL;
    if (length && !copy)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate immutable literal bytes");
    if (length) memcpy(copy, bytes, length);
    *ordinal = (uint32_t)module->literal_count;
    ((XrRbcLiteral *)module->literals)[module->literal_count++] = (XrRbcLiteral) {copy, length};
    pool->mapping[origin - 1] = (*ordinal + 1) | tag;
    return true;
}

#include "xrbc_lir_value_code.inc.c"
#include "xrbc_lir_state.inc.c"
#include "xrbc_lir_aggregate_call.inc.c"
#include "xrbc_lir_callable_emit.inc.c"

/* Held element words address the view register of operand zero. A set or
 * push carries its complete copy-on-write update as the following typed
 * access, which the word skips when it could write in place. */
static bool rbc_lir_held_emit(RbcLirCompiler *c, const XrLirInstructionView *i, uint32_t result) {
    XrLirArrayShape shape = {0};
    uint32_t view = c->slots[i->operands[0]];
    if (!c->typed_values || view == UINT32_MAX ||
        xr_lir_array_shape_view(c->input, (XrLirValue){c->input, c->function.id, i->operands[0]}, &shape) != XR_LIR_OK ||
        !xr_lir_array_holdable(shape.element))
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "held Array operation has no view register");
    bool byte = shape.element == XR_LIR_U8;
    for (uint32_t a = 1; a < i->operand_count; ++a)
        if (c->slots[i->operands[a]] == UINT32_MAX)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "held Array operand has no register");
    switch (i->op) {
    case XR_LIR_ARRAY_HELD_GET:
        return rbc_lir_emit(c, byte ? XR_RBC_ARRAY_HELD_GET_U8 : XR_RBC_ARRAY_HELD_GET, result, view,
            c->slots[i->operands[1]], 0);
    case XR_LIR_ARRAY_HELD_SET:
        return rbc_lir_emit(c, byte ? XR_RBC_ARRAY_HELD_SET_U8 : XR_RBC_ARRAY_HELD_SET, view,
                c->slots[i->operands[1]], c->slots[i->operands[2]], 0) &&
            rbc_lir_value_append(c, (XrRbcValueAccess){.operation=XR_RBC_VALUE_ARRAY_HELD_WRITE,
                .source=i->operands[0], .window=view});
    case XR_LIR_ARRAY_HELD_LEN:
        return rbc_lir_emit(c, XR_RBC_ARRAY_HELD_LEN, result, view, 0, 0);
    case XR_LIR_ARRAY_HELD_PUSH:
        return rbc_lir_emit(c, byte ? XR_RBC_ARRAY_HELD_PUSH_U8 : XR_RBC_ARRAY_HELD_PUSH, view,
                c->slots[i->operands[1]], 0, 0) &&
            rbc_lir_value_append(c, (XrRbcValueAccess){.operation=XR_RBC_VALUE_ARRAY_HELD_WRITE,
                .source=i->operands[0], .window=view});
    default:
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "held Array operation is unknown");
    }
}

static bool rbc_lir_deadline_guard(const RbcLirCompiler *c, const XrLirInstructionView *i) {
    return c->deadline_root && (!c->input->functions[c->function.id - 1].test_deadline_guarded ||
        xr_lir_test_deadline_guard(i->op, i->bits));
}

static bool rbc_lir_instruction(RbcLirCompiler *c, const XrLirInstructionView *i) {
    if (xr_lir_test_deadline_guard(i->op, i->bits) && !c->deadline_root) return false;
    uint32_t result = i->result ? c->slots[i->result] : 0;
    switch (i->op) {
    case XR_LIR_SCOPE_BEGIN:
        return rbc_lir_emit(c, XR_RBC_SCOPE_BEGIN, result, (uint32_t)i->bits, 0, 0);
    case XR_LIR_SCOPE_OPEN_FAILED:
        return rbc_lir_emit(c, XR_RBC_SCOPE_OPEN_FAILED, c->slots[i->operands[0]], result, 0, 0);
    case XR_LIR_SCOPE_OPEN_STATUS:
        return rbc_lir_emit(c, XR_RBC_SCOPE_OPEN_STATUS, c->slots[i->operands[0]], result, 0, 0);
    case XR_LIR_SCOPE_SUBMIT_FAILED:
        return rbc_lir_emit(c, XR_RBC_SCOPE_SUBMIT_FAILED, c->slots[i->operands[0]], result, 0, 0);
    /* A landed scope failure is marked as a failure point; it resumes at the
     * landing that reads the status. */
    case XR_LIR_SCOPE_RAISE_OPEN:
        return rbc_lir_await_mark(c, i) &&
            rbc_lir_emit(c, XR_RBC_SCOPE_RAISE_OPEN, c->slots[i->operands[0]], c->slots[i->operands[1]], 0, 0) &&
            rbc_lir_await_landing(c, i);
    case XR_LIR_SCOPE_CAPTURE_OPEN:
        return rbc_lir_emit(c, XR_RBC_SCOPE_CAPTURE_OPEN, c->slots[i->operands[0]], c->slots[i->operands[1]], 0, 0);
    case XR_LIR_SCOPE_PROPAGATE_PENDING:
        return rbc_lir_emit(c, XR_RBC_SCOPE_PROPAGATE_PENDING, 0, 0, 0, 0);
    case XR_LIR_SCOPE_JOIN:
        /* Block order need not place a channel operation before its join. */
        if (c->view.recovered) {
            if (!c->scope_joins) {
                size_t count = (size_t)c->view.value_count + 1;
                if (!count || count > SIZE_MAX / sizeof(*c->scope_joins))
                    return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "scope join table");
                c->scope_joins = xr_malloc(count * sizeof(*c->scope_joins));
                if (!c->scope_joins) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "scope join table");
                for (size_t v = 0; v < count; ++v) c->scope_joins[v] = SIZE_MAX;
            }
            c->scope_joins[i->operands[0]] = c->code_count;
        }
        if (xr_lir_await_error(i)) return rbc_lir_await_mark(c, i) && rbc_lir_scope_error_join(c, i) &&
            rbc_lir_await_landing(c, i);
        return rbc_lir_await_mark(c, i) && rbc_lir_emit(c, XR_RBC_SCOPE_JOIN, c->slots[i->operands[0]], 0, 0, 0) &&
            rbc_lir_edge(c, i->edges[0], 1) && rbc_lir_await_landing(c, i);
    case XR_LIR_SCOPE_DRAIN_SLEEP:
        return rbc_lir_emit(c, XR_RBC_SCOPE_DRAIN_SLEEP, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_SCOPE_DRAIN_SUBMIT:
        return rbc_lir_emit(c, XR_RBC_SCOPE_DRAIN_SUBMIT, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_SCOPE_DRAIN_PENDING:
        return rbc_lir_emit(c, XR_RBC_SCOPE_DRAIN_PENDING, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_SCOPE_CAPTURE_DRAINED:
        return rbc_lir_emit(c, XR_RBC_SCOPE_CAPTURE_DRAINED, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_SCOPE_WATCH_UNIT:
        return rbc_lir_emit(c, XR_RBC_SCOPE_WATCH_UNIT, c->slots[i->operands[0]], c->slots[i->operands[1]], 0, 0);
    case XR_LIR_SCOPE_WATCH_RESULT:
        return rbc_lir_emit(c, XR_RBC_SCOPE_WATCH_RESULT, c->slots[i->operands[0]], c->slots[i->operands[1]], (uint32_t)i->bits, 0);
    case XR_LIR_SCOPE_AWAIT_UNIT:
        return rbc_lir_emit(c, XR_RBC_SCOPE_AWAIT_UNIT, c->slots[i->operands[0]], result, 0, 0);
    case XR_LIR_SCOPE_JOIN_CHECK:
        return rbc_lir_emit(c, XR_RBC_SCOPE_JOIN_CHECK, c->slots[i->operands[0]], result, 0, 0);
    case XR_LIR_SCOPE_FINISH_OK:
        return rbc_lir_emit(c, XR_RBC_SCOPE_FINISH_OK, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_SCOPE_RAISE_DRAINED:
        return rbc_lir_await_mark(c, i) && rbc_lir_emit(c, XR_RBC_SCOPE_RAISE_DRAINED, c->slots[i->operands[0]], 0, 0, 0) &&
            rbc_lir_await_landing(c, i);
    case XR_LIR_SCOPED_GO: {
        XrLirInstructionView spawn = *i;
        spawn.op = XR_LIR_GO;
        ++spawn.operands;
        --spawn.operand_count;
        return rbc_lir_instruction(c, &spawn) &&
            rbc_lir_emit(c, XR_RBC_SCOPE_MEMBER, c->slots[i->operands[0]], result, 0, 0);
    }
    case XR_LIR_GO: {
        bool main = (i->bits & XR_LIR_GO_MAIN) != 0;
        bool background = (i->bits & XR_LIR_GO_BACKGROUND) != 0;
        bool pinned = (i->bits & XR_LIR_GO_PINNED) != 0;
        if (rbc_lir_owned_spawn(c, i)) {
            XrRbcValueAccess access = {.operation=XR_RBC_VALUE_TASK_OWNER_SPAWN, .count=i->operand_count,
                .result=i->result, .index=c->functions[i->callee-1]-1,
                .window=(main ? XR_RBC_SPAWN_MAIN : 0u) | (background ? XR_RBC_SPAWN_BACKGROUND : 0u) |
                    (pinned ? XR_RBC_SPAWN_PINNED : 0u) | ((i->bits & XR_LIR_GO_THREAD) ? XR_RBC_SPAWN_THREAD : 0u)};
            return rbc_lir_value_arguments(c, i->operands, access.count, &access.first) && rbc_lir_value_append(c, access);
        }
        if (i->operand_count > XR_RBC_REGISTER_PARAMETER_MAX || i->operand_count >= c->register_count)
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "task arguments exceed the scalar register window");
        uint32_t first = c->register_count - i->operand_count;
        for (uint32_t a = 0; a < i->operand_count; ++a) {
            if (!rbc_lir_emit(c, XR_RBC_MOV, first + a, c->slots[i->operands[a]], 0, 0)) return false;
        }
        XrRbcOp spawn = pinned ? (background ? XR_RBC_TASK_SPAWN_PINNED_BACKGROUND : XR_RBC_TASK_SPAWN_PINNED) :
            background ? (main ? XR_RBC_TASK_SPAWN_MAIN_BACKGROUND : XR_RBC_TASK_SPAWN_BACKGROUND) :
            main ? XR_RBC_TASK_SPAWN_MAIN : XR_RBC_TASK_SPAWN;
        return rbc_lir_emit(c, spawn, result, 0, 0, c->functions[i->callee - 1] - 1);
    }
    case XR_LIR_SLEEP:
        return rbc_lir_emit(c, XR_RBC_SLEEP, i->operand_count ? c->slots[i->operands[0]] : 0,
            !i->operand_count, 0, 0);
    case XR_LIR_TASK_YIELD:
        return rbc_lir_emit(c,XR_RBC_TASK_YIELD,0,0,0,0);
    case XR_LIR_SLEEP_GUARD:
        c->guarded_sleep = true;
        return rbc_lir_emit(c, XR_RBC_SLEEP_GUARD, result, i->operand_count ? c->slots[i->operands[0]] : 0,
            !i->operand_count, 0);
    case XR_LIR_SLEEP_RAISE:
        return rbc_lir_emit(c, XR_RBC_SLEEP_RAISE, 0, 0, 0, 0);
    case XR_LIR_TASK_BEGIN_CANCEL_UNWIND:
        return rbc_lir_emit(c, rbc_lir_deadline_guard(c, i) ? XR_RBC_TEST_BEGIN_DEADLINE_UNWIND : XR_RBC_TASK_BEGIN_CANCEL_UNWIND,
            result, 0, 0, 0);
    case XR_LIR_CHANNEL_SEND_RAISE:
        return rbc_lir_emit(c, XR_RBC_CHANNEL_SEND_RAISE, 0, 0, 0, 0);
    case XR_LIR_TASK_RAISE_CANCEL:
        return rbc_lir_emit(c, rbc_lir_deadline_guard(c, i) ? XR_RBC_TEST_RAISE_DEADLINE : XR_RBC_TASK_RAISE_CANCEL, 0, 0, 0, 0);
    case XR_LIR_TASK_CHECK_CANCELLED:
        return rbc_lir_emit(c, XR_RBC_TASK_CHECK_CANCELLED, 0, 0, 0, 0);
    case XR_LIR_REPLACED_ERROR_LEAVE:
        return rbc_lir_emit(c, XR_RBC_REPLACED_ERROR_LEAVE, 0, 0, 0, 0);
    case XR_LIR_TASK_IS_MAIN:
        return rbc_lir_emit(c, XR_RBC_TASK_IS_MAIN, result, 0, 0, 0);
    case XR_LIR_CONTEXT_CAPTURE:
        return rbc_lir_emit(c, XR_RBC_CONTEXT_CAPTURE, result, 0, 0, 0);
    case XR_LIR_THREAD_DONE: case XR_LIR_THREAD_JOIN:
        return rbc_lir_thread(c, i, result);
    case XR_LIR_TASK_CANCEL:
        return rbc_lir_emit(c, XR_RBC_TASK_CANCEL, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_TASK_RELEASE:
        return rbc_lir_emit(c, XR_RBC_TASK_RELEASE, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_TASK_UNWIND_RELEASE:
        return rbc_lir_emit(c, XR_RBC_TASK_UNWIND_RELEASE, c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_TASK_TIMEOUT_UNIT:
        return rbc_lir_emit(c, XR_RBC_TASK_TIMEOUT_UNIT, result, c->slots[i->operands[0]], c->slots[i->operands[1]], 0);
    case XR_LIR_TASK_AWAIT_DISCARD_GUARD:
        return rbc_lir_emit(c, XR_RBC_TASK_AWAIT_DISCARD_GUARD, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_TASK_GUARDED_I64:
        return rbc_lir_emit(c, XR_RBC_TASK_GUARDED_I64, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_TASK_TRACK:
        return rbc_lir_emit(c, XR_RBC_TASK_TRACK, c->slots[i->operands[0]], (uint32_t)i->bits, 0, 0);
    case XR_LIR_TASK_AWAIT_RAISE:
        return rbc_lir_emit(c, i->bits == XR_LIR_AWAIT_BORROWED ? XR_RBC_TASK_AWAIT_RAISE_BORROWED : XR_RBC_TASK_AWAIT_RAISE,
            c->slots[i->operands[0]], 0, 0, 0);
    case XR_LIR_TASK_WAIT_RESULT:
        return rbc_lir_await_mark(c, i) &&
            rbc_lir_emit(c, XR_RBC_TASK_AWAIT, 0, c->slots[i->operands[0]], XR_RBC_AWAIT_COMPLETION, 0) &&
            rbc_lir_edge(c, i->edges[0], 1) && rbc_lir_await_landing(c, i);
    case XR_LIR_TASK_AWAIT:
        return rbc_lir_await_mark(c, i) && rbc_lir_task_await(c, i) && rbc_lir_await_landing(c, i);
    case XR_LIR_ARRAY_HELD_GET: case XR_LIR_ARRAY_HELD_SET:
    case XR_LIR_ARRAY_HELD_PUSH: case XR_LIR_ARRAY_HELD_LEN:
        return rbc_lir_held_emit(c, i, result);
    case XR_LIR_MODULE_BEGIN: case XR_LIR_MODULE_READY:
    case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_PUBLISH:
    case XR_LIR_STATE_INITIALIZE: case XR_LIR_STATE_REFERENCE:
    case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE:
        return rbc_lir_state_instruction(c, i);
    case XR_LIR_CONST:
        if (c->immediates[i->result].pooled)
            return rbc_lir_emit(c, XR_RBC_LOADK, result, 0, 0,
                c->immediates[i->result].constant);
        if (i->type >= XR_LIR_I8 && i->type < XR_LIR_I64) {
            uint8_t width = (uint8_t)(8u << (unsigned)(i->type - XR_LIR_I8));
            return rbc_lir_constant(c, result, xr_integer_convert_bits(i->bits, width, true, 64, true));
        }
        return rbc_lir_constant(c, result, i->bits);
    case XR_LIR_PRINT: {
        /* A line of scalars: the pool holds its count, then one register
         * and kind per operand. A String operand prints as typed code. */
        uint32_t shape, entry;
        if (!rbc_lir_pool(c, i->operand_count, &shape)) return false;
        for (uint32_t a = 0; a < i->operand_count; ++a) {
            uint32_t slot = c->slots[i->operands[a]];
            XrRbcPrintKind kind = rbc_lir_print_kind(rbc_lir_value_type(c, i->operands[a]));
            if (kind >= XR_RBC_PRINT_STRING || slot >= XR_RBC_REGISTER_COUNT_MAX)
                return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "print operand has no scalar register");
            if (!rbc_lir_pool(c, xr_rbc_print_descriptor(kind, slot), &entry)) return false;
        }
        return rbc_lir_emit(c, XR_RBC_PRINT, 0, 0, 0, shape);
    }
    case XR_LIR_FUNCTION_WEAKEN:
        return rbc_lir_emit(c, XR_RBC_MOV, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_SHL: case XR_LIR_SHR:
        return rbc_lir_shift(c, i, result);
    case XR_LIR_INTCAST: {
        /* Widen a signed source from its own sign bit before taking the
         * low bits of a wider unsigned destination. A full slot needs no mask. */
        XrLirType source = rbc_lir_value_type(c, i->operands[0]);
        uint32_t input = c->slots[i->operands[0]];
        unsigned width = rbc_lir_lane_width(i->type);
        if (source >= XR_LIR_I8 && source <= XR_LIR_I32 &&
            (!width || width > rbc_lir_lane_width(source))) {
            if (!rbc_lir_normalize(c, source, result, input)) return false;
            if (!width || i->type <= XR_LIR_I64) return true;
            input = result;
        }
        return rbc_lir_normalize(c, i->type, result, input);
    }
    case XR_LIR_RUNE_IS_LETTER:
        return rbc_lir_emit(c, XR_RBC_RUNE_IS_LETTER, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_RUNE_IS_NUMBER:
        return rbc_lir_emit(c, XR_RBC_RUNE_IS_NUMBER, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_RUNE_IS_ALPHANUMERIC:
        return rbc_lir_emit(c, XR_RBC_RUNE_IS_ALPHANUMERIC, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_RUNE_IS_WHITESPACE:
        return rbc_lir_emit(c, XR_RBC_RUNE_IS_WHITESPACE, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_RUNE_FROM_I64:
        return rbc_lir_emit(c, XR_RBC_RUNE_FROM_I64, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_RUNE_ORDINAL:
        return rbc_lir_emit(c, XR_RBC_MOV, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_FCAST:
        return rbc_lir_emit(c, i->type == XR_LIR_F32 ? XR_RBC_F64_TO_F32 : XR_RBC_F32_TO_F64,
            result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_ITOF: {
        XrLirType source = rbc_lir_value_type(c, i->operands[0]);
        uint32_t input = c->slots[i->operands[0]];
        if (rbc_lir_lane_width(source)) {
            if (!rbc_lir_normalize(c, source, result, input)) return false;
            input = result;
        }
        /* Only U64 can exceed the positive range of a signed register. */
        XrRbcOp op = i->type == XR_LIR_F32 ?
            (source == XR_LIR_U64 ? XR_RBC_U64_TO_F32 : XR_RBC_I64_TO_F32) :
            (source == XR_LIR_U64 ? XR_RBC_U64_TO_F64 : XR_RBC_ITOF);
        return rbc_lir_emit(c, op, result, input, 0, 0);
    }
    case XR_LIR_FTOI:
        return rbc_lir_emit(c, XR_RBC_FTOI, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_CELL_NEW:
        c->cell_kinds[c->cell_count] = XR_RBC_BITS;
        return rbc_lir_emit(c, XR_RBC_MOV, result, c->slots[i->operands[0]], 0, 0) &&
            rbc_lir_emit(c, XR_RBC_CELL_NEW, result, 0, 0, c->cell_count++);
    case XR_LIR_CELL_READ:
        return rbc_lir_emit(c, XR_RBC_CELL_READ, result, c->slots[i->operands[0]], 0, 0);
    case XR_LIR_CELL_WRITE:
        return rbc_lir_emit(c, XR_RBC_CELL_WRITE, c->slots[i->operands[0]],
            c->slots[i->operands[1]], 0, 0);
    case XR_LIR_FCMP: {
        if (rbc_lir_immediate_operand(c, i) == 1)
            return rbc_lir_emit(c, XR_RBC_FLEK, result, c->slots[i->operands[0]],
                c->immediates[i->operands[1]].constant, 0);
        XrRbcOp op;
        if (rbc_lir_value_type(c, i->operands[0]) == XR_LIR_F32) {
            /* Reverse the already evaluated values for > and >=. Negating <=
             * or < instead would make unordered comparisons true. */
            bool reverse = i->predicate == XR_LIR_GT || i->predicate == XR_LIR_GE;
            switch (i->predicate) {
                case XR_LIR_EQ: op = XR_RBC_F32_EQ; break;
                case XR_LIR_NE: op = XR_RBC_F32_NE; break;
                case XR_LIR_LT: case XR_LIR_GT: op = XR_RBC_F32_LT; break;
                case XR_LIR_LE: case XR_LIR_GE: op = XR_RBC_F32_LE; break;
                default: return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"invalid floating predicate");
            }
            return rbc_lir_emit(c, op, result, c->slots[i->operands[reverse ? 1 : 0]],
                c->slots[i->operands[reverse ? 0 : 1]], 0);
        }
        switch (i->predicate) {
            case XR_LIR_EQ: op=XR_RBC_FEQ;break;
            case XR_LIR_NE: op=XR_RBC_FNE;break;
            case XR_LIR_LT: op=XR_RBC_FLT;break;
            case XR_LIR_LE: op=XR_RBC_FLE;break;
            case XR_LIR_GT: op=XR_RBC_FGT;break;
            case XR_LIR_GE: op=XR_RBC_FGE;break;
            default:return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"invalid floating predicate");
        }
        return rbc_lir_emit(c,op,result,c->slots[i->operands[0]],c->slots[i->operands[1]],0);
    }
    case XR_LIR_FUNCTION_REF: case XR_LIR_CALL_INDIRECT: return rbc_lir_callable_emit(c, i);
    case XR_LIR_GUARDED_I64_CALL: case XR_LIR_GUARDED_UNIT_CALL:
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "guarded callback needs typed access storage");
    case XR_LIR_FUNCTION_SCOPE_ENTER: case XR_LIR_FUNCTION_SCOPE_LEAVE: case XR_LIR_FUNCTION_BIND:
        return rbc_lir_callable_scope_emit(c, i);
    case XR_LIR_ICMP: return rbc_lir_comparison(c, i);
    case XR_LIR_BR: return rbc_lir_edge(c, i->edges[0],1);
    case XR_LIR_CONDBR: return rbc_lir_conditional(c, i);
    /* Outside a recovered function a failure in this interpreter raises where
     * it happens, so the status a failure edge reads is always clear and its
     * landing never runs. A recovered failure point's status is read at its
     * landing, which the failure edge emits. */
    case XR_LIR_FAIL_STATUS:
        /* A dispatch block takes the mark its INVOKE left. */
        if (c->view.recovered && c->recovery_mark == SIZE_MAX &&
            c->dispatch_marks[c->diagnostic->block] != SIZE_MAX) {
            c->recovery_mark = c->dispatch_marks[c->diagnostic->block];
            c->dispatch_marks[c->diagnostic->block] = SIZE_MAX;
        }
        if (c->view.recovered && c->recovery_mark == SIZE_MAX)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure status has no marked failure point");
        return true;
    case XR_LIR_FAIL_BR:
        if (!c->view.recovered) return rbc_lir_edge(c, i->edges[0], 1);
        return rbc_lir_failure_branch(c, i);
    case XR_LIR_FAIL_RETURN:
        if (!c->view.recovered)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure landing is reachable in the interpreter");
        return rbc_lir_emit(c, XR_RBC_FAIL_RETURN, 0, 0, 0, 0);
    /* The verified exit was normal or a business error's propagation, which
     * the cleanup body's failure replaces. */
    case XR_LIR_FAIL_DOUBLE:
        if (!c->view.recovered)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure landing is reachable in the interpreter");
        return rbc_lir_emit(c, XR_RBC_MOV, c->slots[i->result], c->slots[i->operands[1]], 0, 0);
    case XR_LIR_RECOVERY_SET:
        return rbc_lir_emit(c, XR_RBC_RECOVERY_SET, 0, 0, 0, i->bits);
    case XR_LIR_UNWIND_BEGIN:
        if (c->unwind_skip != SIZE_MAX)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure landing nests its unwind");
        c->unwind_skip = c->code_count + 1;
        return rbc_lir_emit(c, XR_RBC_UNWIND_BEGIN, 0, 0, 0, 0) && rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0);
    case XR_LIR_UNWIND_END: {
        size_t skip = c->unwind_skip;
        c->unwind_skip = SIZE_MAX;
        if (skip == SIZE_MAX)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure landing ends an unwind it did not begin");
        if (!rbc_lir_emit(c, XR_RBC_UNWIND_END, 0, 0, 0, 0)) return false;
        if (!xr_rbc_jump(&c->code[skip], skip, c->code_count, c->code_count + 1))
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure landing exceeds jump encoding");
        return true;
    }
    case XR_LIR_PANIC_TAKE:
        if (i->result) return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "caught PanicInfo has no typed home");
        return rbc_lir_emit(c, XR_RBC_PANIC_DISCARD, 0, 0, 0, 0);
    case XR_LIR_ARITHMETIC_PANIC:
        if (!c->current_source_id || !xr_rbc_arithmetic_panic_code(i->bits))
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "arithmetic panic lacks a verified fault and source");
        return rbc_lir_emit(c, XR_RBC_ARITHMETIC_PANIC, 0, 0, 0, (int64_t)i->bits);
    case XR_LIR_RET:
        {
            XrLirClosureTarget target = {0};
            if (xr_lir_closure_target_view(c->input, c->function, &target) == XR_LIR_OK && target.callable)
                return rbc_lir_aggregate_append(c, (XrRbcAggregateAccess){.operation=XR_RBC_FUNCTION_RETURN,
                    .source=i->operand_count ? c->slots[i->operands[0]] : 0, .count=i->operand_count,
                    .slot=rbc_lir_callable_ordinal(c, target.callable) + 1});
        }
        if (rbc_lir_aggregate_type(c->input, c->view.result))
            return rbc_lir_aggregate_append(c, (XrRbcAggregateAccess){.operation=XR_RBC_AGGREGATE_RETURN,
                .source=c->aggregate_home[i->operands[0]]});
        return rbc_lir_emit(c, i->operand_count ? XR_RBC_RET : XR_RBC_RET0,
            i->operand_count ? c->slots[i->operands[0]] : 0, 0, 0, 0);
    case XR_LIR_CALL: {
        if (rbc_lir_aggregate_call(c->input, i)) return rbc_lir_aggregate_call_emit(c, i);
        uint32_t mapped = c->functions[i->callee - 1];
        if (rbc_lir_package(mapped))
            return rbc_lir_emit(c, XR_RBC_MOV, result, c->slots[i->operands[0]], 0, 0) &&
                rbc_lir_emit(c, XR_RBC_PACKAGE_CALL_I64, result, 0, 0, mapped - RBC_LIR_PACKAGE_BASE);
        if (rbc_lir_native(mapped)) {
            XrRbcNativeKind kind = (XrRbcNativeKind)(mapped - RBC_LIR_NATIVE_BASE);
            const XrRbcProgram *program = c->literals->program;
            uint32_t target = 0;
            while (target < program->module.native_count && program->natives[target] != kind)
                ++target;
            if (target == program->module.native_count)
                return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "native call is absent from the executable directory");
            uint32_t inputs = xr_rbc_native_shape(kind).window_inputs;
            if (inputs != i->operand_count + 1u || inputs >= c->register_count)
                return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "registered native call window differs from the signature");
            uint32_t destination = c->register_count - inputs - 1u;
            for (uint32_t a = 0; a < i->operand_count; ++a)
                if (!rbc_lir_emit(c, XR_RBC_MOV, destination + a + 1, c->slots[i->operands[a]], 0, 0))
                    return false;
            if (!rbc_lir_constant(c, destination + inputs, i->source.path_length ? c->source_id : 0) ||
                !rbc_lir_emit(c, XR_RBC_CALLN, destination, 0, 0, target)) return false;
            return !i->result || rbc_lir_emit(c, XR_RBC_MOV, result, destination, 0, 0);
        }
        uint32_t window = rbc_lir_window_arguments(i->operand_count);
        uint32_t destination = c->register_count - window - 1;
        for (uint32_t n = 0; n < i->operand_count; ++n) {
            uint32_t value = i->operands[n], source = c->slots[value];
            if (source == UINT32_MAX && c->spill_home[value] != UINT32_MAX) {
                if (c->argument_scratch == UINT32_MAX)
                    return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "spilled call argument has no reload register");
                source = c->argument_scratch;
                if (!rbc_lir_emit(c, XR_RBC_RELOAD, source, 0, 0, c->spill_home[value])) return false;
            }
            if (!(n < window ? rbc_lir_emit(c, XR_RBC_MOV, destination + n + 1, source, 0, 0) :
                    rbc_lir_emit(c, XR_RBC_SPILL_ARG, source, 0, 0, n - window))) return false;
        }
        if (!rbc_lir_emit(c, XR_RBC_CALL, destination, 0, 0, mapped - 1)) return false;
        return !i->result || rbc_lir_array_move(c,
            rbc_lir_register_kind(c,i->result,i->type), result, destination);
    }
    default: {
        uint32_t selected = rbc_lir_immediate_operand(c, i);
        if (selected < i->operand_count) {
            XrRbcOp immediate;
            switch (i->op) {
            case XR_LIR_ADD: immediate = XR_RBC_ADDI; break;
            case XR_LIR_SUB: immediate = XR_RBC_SUBI; break;
            case XR_LIR_MUL: immediate = XR_RBC_MULI; break;
            case XR_LIR_REM: immediate = XR_RBC_REMI; break;
            default: return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "invalid immediate arithmetic");
            }
            return rbc_lir_emit(c, immediate,
                result, c->slots[i->operands[1u - selected]], 0,
                c->immediates[i->operands[selected]].value) &&
                rbc_lir_normalize(c, i->type, result, result);
        }
        XrRbcOp op;
        switch (i->op) {
        case XR_LIR_ADD: op = XR_RBC_ADD; break;
        case XR_LIR_SUB: op = XR_RBC_SUB; break;
        case XR_LIR_MUL: op = XR_RBC_MUL; break;
        case XR_LIR_BIT_AND: op = XR_RBC_AND; break;
        case XR_LIR_BIT_OR: op = XR_RBC_OR; break;
        case XR_LIR_BIT_XOR: op = XR_RBC_XOR; break;
        case XR_LIR_DIV: op = XR_RBC_DIV; break;
        case XR_LIR_REM: op = XR_RBC_REM; break;
        case XR_LIR_NEG: op = XR_RBC_NEG; break;
        case XR_LIR_FNEG: op = i->type == XR_LIR_F32 ? XR_RBC_F32_NEG : XR_RBC_FNEG; break;
        case XR_LIR_FADD: op = i->type == XR_LIR_F32 ? XR_RBC_F32_ADD : XR_RBC_FADD; break;
        case XR_LIR_FSUB: op = i->type == XR_LIR_F32 ? XR_RBC_F32_SUB : XR_RBC_FSUB; break;
        case XR_LIR_FMUL: op = i->type == XR_LIR_F32 ? XR_RBC_F32_MUL : XR_RBC_FMUL; break;
        case XR_LIR_FDIV: op = i->type == XR_LIR_F32 ? XR_RBC_F32_DIV : XR_RBC_FDIV; break;
        default: return rbc_lir_fail(c, XR_RBC_COMPILE_UNSUPPORTED, "unsupported operation");
        }
        bool wraps = i->op == XR_LIR_ADD || i->op == XR_LIR_SUB || i->op == XR_LIR_MUL ||
            i->op == XR_LIR_NEG;
        return rbc_lir_emit(c, op, result, c->slots[i->operands[0]],
            i->operand_count == 2 ? c->slots[i->operands[1]] : 0, 0) &&
            (!wraps || rbc_lir_normalize(c, i->type, result, result));
    }
    }
}

typedef struct RbcLirTemporaryUse { uint32_t strings, arrays[XR_RBC_ARRAY_FAMILY_COUNT], references, maps, bits; } RbcLirTemporaryUse;

static uint32_t rbc_lir_stage_slot(RbcLirCompiler *c, uint32_t value, RbcLirTemporaryUse *use) {
    XrLirType type=rbc_lir_value_type(c,value);
    uint32_t arrays=(uint32_t)rbc_lir_array_temporaries(c,XR_RBC_ARRAY_FAMILY_COUNT);
    uint32_t *used = &use->bits, offset = c->temporary_strings + arrays + c->temporary_maps + c->temporary_refs;
    uint32_t capacity = c->temporary_bits;
    if (type == XR_LIR_STRING) {
        used = &use->strings; offset = 0; capacity = c->temporary_strings;
    } else if (type == XR_LIR_ARRAY) {
        uint32_t family=xr_rbc_array_family(rbc_lir_register_kind(c,value,type));
        if (family >= XR_RBC_ARRAY_FAMILY_COUNT) {
            rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"inline Array cannot stage through a legacy spill register");
            return UINT32_MAX;
        }
        used=&use->arrays[family];offset=c->temporary_strings+(uint32_t)rbc_lir_array_temporaries(c,family);
        capacity=c->temporary_arrays[family];
    } else if (type == XR_LIR_MAP_STRING_I64) {
        used=&use->maps; offset=c->temporary_strings+arrays; capacity=c->temporary_maps;
    } else if (type == XR_LIR_STATE_REF) {
        used = &use->references; offset = c->temporary_strings+arrays+c->temporary_maps; capacity = c->temporary_refs;
    }
    if (type == XR_LIR_STATE || *used >= capacity) {
        rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "spill exceeds its typed temporary registers");
        return UINT32_MAX;
    }
    return c->slot_count + offset + (*used)++;
}

/* A cleanup body runs with cancellation masked, as native code runs it: the
 * call raises the execution's mask, which the runtime's waits and scopes
 * read, and sets it back once the body returns. */
static bool rbc_lir_cleanup_call(const RbcLirCompiler *c, const XrLirInstructionView *i) {
    return i->op == XR_LIR_CALL && c->input->functions[i->callee - 1].cleanup_owner != 0;
}
static bool rbc_lir_spilled_instruction(RbcLirCompiler *c,const XrLirInstructionView *i) {
    bool handled = false;
    /* A recovered frame resumes at the assertion's status landing. Other
     * frames return the pending failure directly to the execution root. */
    if (i->op == XR_LIR_PANIC_ERROR && i->edge_count && c->view.recovered)
        return rbc_lir_await_mark(c, i) && rbc_lir_value_instruction(c, i, &handled) &&
            rbc_lir_await_landing(c, i);
    if (!rbc_lir_value_instruction(c,i,&handled)) return false;
    if (handled) return true;
    if (rbc_lir_callable_scope_point(i)) return rbc_lir_callable_scope_emit(c, i);
    if (xr_lir_range_point(c->input, i)) return rbc_lir_range_emit(c, i);
    if (xr_lir_display_point(c->input, i)) return rbc_lir_display_emit(c, i);
    if (rbc_lir_aggregate_point(i)) return rbc_lir_aggregate_emit(c, i);
    if (rbc_lir_aggregate_state(c->input, c->function, i)) return rbc_lir_aggregate_state_emit(c, i);
    if (rbc_lir_map_point(c,i) || rbc_lir_set_point(c,i) || rbc_lir_array_point(c,i))
        return rbc_lir_fail(c,XR_RBC_COMPILE_UNSUPPORTED,"selected container operation has no fixed execution plan");
    if (i->op == XR_LIR_CONST &&
        (c->immediates[i->result].known || c->immediates[i->result].pooled) &&
        !c->immediates[i->result].materialize) return true;
    /* FAIL_STATUS is emitted inside FAIL_BR's failure arm. Its operand
     * there, and FAIL_RETURN's pending status, need no ordinary staging. */
    if (!c->spill_count || rbc_lir_owned_spawn(c, i) || i->op == XR_LIR_FAIL_STATUS ||
        i->op == XR_LIR_FAIL_BR || i->op == XR_LIR_FAIL_RETURN) return rbc_lir_instruction(c,i);
    uint32_t staged[XR_RBC_REGISTER_COUNT_MAX],count=0;
    RbcLirTemporaryUse use = {0};
    uint32_t immediate = rbc_lir_immediate_operand(c, i);
    bool direct = rbc_lir_direct_scalar_call(c, i);
    for(uint32_t a=0;!direct && a<i->operand_count;++a) {
        if (a == immediate) continue;
        uint32_t value=i->operands[a];
        if(c->spill_home[value]==UINT32_MAX || c->slots[value]!=UINT32_MAX)continue;
        uint32_t slot=rbc_lir_stage_slot(c,value,&use);
        if(slot==UINT32_MAX)return false;
        if(count==XR_RBC_REGISTER_COUNT_MAX)
            return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"spill operands exceed typed temporary registers");
        if(!rbc_lir_emit(c,XR_RBC_RELOAD,slot,0,0,c->spill_home[value]))return false;
        c->slots[value]=slot;staged[count++]=value;
    }
    bool result=i->result && c->spill_home[i->result]!=UINT32_MAX;
    if(result) {
        c->slots[i->result]=rbc_lir_stage_slot(c,i->result,&use);
        if(c->slots[i->result]==UINT32_MAX)return false;
    }
    if (direct && i->operand_count) {
        c->argument_scratch = rbc_lir_stage_slot(c, i->operands[0], &use);
        if (c->argument_scratch == UINT32_MAX) return false;
    }
    bool valid=rbc_lir_instruction(c,i);
    c->argument_scratch = UINT32_MAX;
    if(valid && result)
        valid=rbc_lir_emit(c,XR_RBC_SPILL,c->slots[i->result],0,0,c->spill_home[i->result]);
    for(uint32_t n=0;n<count;++n) {
        uint32_t value=staged[n];
        if(valid && i->op!=XR_LIR_RET && i->op!=XR_LIR_STRING_DROP && i->op!=XR_LIR_CONDBR)
            valid=rbc_lir_emit(c,XR_RBC_SPILL,c->slots[value],0,0,c->spill_home[value]);
        c->slots[value]=UINT32_MAX;
    }
    if(result)c->slots[i->result]=UINT32_MAX;
    return valid;
}
static size_t rbc_lir_jump_target(const RbcLirCompiler *c, size_t pc) {
    uint32_t bits = c->code[pc] >> 8;
    int32_t offset = bits <= XR_RBC_JUMP_MAX ? (int32_t) bits : (int32_t) bits - 16777216;
    size_t target = pc + 1 + (size_t) offset;
    XR_DCHECK(target < c->code_count, "emitted jumps stay inside their function");
    return target;
}

static bool rbc_lir_thread_jumps(RbcLirCompiler *c) {
    size_t first = 0;
    while (first < c->code_count) {
        if (xr_rbc_word_op(c->code[first]) == XR_RBC_JMP &&
            xr_rbc_word_op(c->code[rbc_lir_jump_target(c, first)]) == XR_RBC_JMP)
            break;
        ++first;
    }
    if (first == c->code_count)
        return true;
    if (c->code_count > SIZE_MAX / (sizeof(size_t) + sizeof(uint8_t)))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "jump workspace exceeds address space");
    size_t *targets = xr_malloc(c->code_count * (sizeof(*targets) + sizeof(uint8_t)));
    if (!targets)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate jump workspace");
    uint8_t *states = (uint8_t *) (targets + c->code_count);
    memset(states, 0, c->code_count);
    // Resolve each functional-graph path once. A pure jump cycle keeps a
    // representative self-loop, and instruction/source positions stay fixed.
    for (size_t pc = 0; pc < c->code_count; ++pc) {
        if (xr_rbc_word_op(c->code[pc]) != XR_RBC_JMP || states[pc])
            continue;
        size_t cursor = pc;
        while (xr_rbc_word_op(c->code[cursor]) == XR_RBC_JMP && !states[cursor]) {
            states[cursor] = 1;
            cursor = rbc_lir_jump_target(c, cursor);
        }
        size_t target = states[cursor] == 2 ? targets[cursor] : cursor;
        cursor = pc;
        while (xr_rbc_word_op(c->code[cursor]) == XR_RBC_JMP && states[cursor] == 1) {
            size_t next = rbc_lir_jump_target(c, cursor);
            targets[cursor] = target;
            states[cursor] = 2;
            cursor = next;
        }
    }
    for (size_t pc = 0; pc < c->code_count; ++pc) {
        if (xr_rbc_word_op(c->code[pc]) != XR_RBC_JMP)
            continue;
        /* These displacements name landing entries, not dispatch hops. */
        if (pc && (xr_rbc_word_op(c->code[pc - 1]) == XR_RBC_RECOVERY_MARK ||
            xr_rbc_word_op(c->code[pc - 1]) == XR_RBC_UNWIND_BEGIN)) continue;
        uint32_t word;
        // A chain may span more than one encodable displacement. Keep the
        // original hop whenever the direct edge cannot fit its signed field.
        if (xr_rbc_jump(&word, pc, targets[pc], c->code_count))
            c->code[pc] = word;
    }
    xr_free(targets);
    return true;
}

static bool rbc_lir_paired_jump(uint32_t op) {
    return xr_rbc_op_is_branch(op);
}

/* The words control can reach next from pc: a jump's target; otherwise the
 * fallthrough unless the word leaves the function, and for a comparison also
 * the skip successor after its paired jump. Returns the successor count. */
static size_t rbc_lir_successors(const RbcLirCompiler *c, size_t pc, size_t out[2]) {
    uint32_t word = c->code[pc], op = xr_rbc_word_op(word);
    if (op == XR_RBC_JMP) {
        out[0] = rbc_lir_jump_target(c, pc);
        return 1;
    }
    XrRbcValueOperation leaving = (op == XR_RBC_VALUE_ACCESS || op == XR_RBC_OWNER_RETURN) && c->value_code &&
        (word >> 16) < c->value_code->access_count ? c->value_code->accesses[word >> 16].operation : XR_RBC_VALUE_EDGE;
    /* A value word that leaves the activation, as runtime admission counts it. */
    if (xr_rbc_op_is_exit(op) || leaving == XR_RBC_VALUE_RETURN || leaving == XR_RBC_VALUE_RETURN_ERROR ||
        leaving == XR_RBC_VALUE_PANIC_ERROR || leaving == XR_RBC_VALUE_UNCAUGHT_ERROR ||
        leaving == XR_RBC_VALUE_HOST_DIRECTORY_FAIL || leaving == XR_RBC_VALUE_MANAGED_FAILURE ||
        leaving == XR_RBC_VALUE_FAIL_RETURN ||
        xr_rbc_aggregate_return_word(c->aggregate_accesses, c->aggregate_access_count, word)) return 0;
    XR_DCHECK(pc + 1 < c->code_count, "emitted fallthrough stays inside its function");
    out[0] = pc + 1;
    if (!rbc_lir_paired_jump(op)) return 1;
    XR_DCHECK(pc + 2 < c->code_count && xr_rbc_word_op(c->code[pc + 1]) == XR_RBC_JMP,
        "comparisons retain their paired jump and skip successor");
    out[1] = pc + 2;
    return 2;
}

static bool rbc_lir_compact_jumps(RbcLirCompiler *c) {
    enum { REACHABLE = 1, PAIRED = 2, RETAIN = 4 };
    size_t count = c->code_count;
    if (!count)
        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "function has no emitted instructions");
    size_t jump = 0;
    while (jump < count && xr_rbc_word_op(c->code[jump]) != XR_RBC_JMP) ++jump;
    if (jump == count) return true;
    if (count > SIZE_MAX / (sizeof(size_t) + sizeof(uint8_t)))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "control-flow workspace exceeds address space");
    size_t *positions = xr_malloc(count * (sizeof(*positions) + sizeof(uint8_t)));
    if (!positions)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate control-flow workspace");
    uint8_t *flags = (uint8_t *)(positions + count);
    memset(flags, 0, count);
    // Use the relocation array as a work queue until reachability is complete.
    size_t first = 0, pending = 1;
    positions[0] = 0;
    flags[0] = REACHABLE;
    while (first < pending) {
        size_t pc = positions[first++], successors[2];
        size_t successors_count = rbc_lir_successors(c, pc, successors);
        if (successors_count == 2) flags[pc + 1] |= PAIRED;
        for (size_t n = 0; n < successors_count; ++n) {
            size_t target = successors[n];
            if (!(flags[target] & REACHABLE)) {
                flags[target] |= REACHABLE;
                positions[pending++] = target;
            }
        }
    }
    size_t next = count, retained = 0;
    for (size_t pc = count; pc-- > 0;) {
        if (!(flags[pc] & REACHABLE)) continue;
        // A paired jump is part of the preceding comparison's encoding even
        // when its taken target coincides with the skip successor.
        if (!(flags[pc] & PAIRED) && xr_rbc_word_op(c->code[pc]) == XR_RBC_JMP &&
            rbc_lir_jump_target(c, pc) == next) continue;
        flags[pc] |= RETAIN;
        next = pc;
        ++retained;
    }
    XR_DCHECK(retained, "reachable exit or jump cycle survives compaction");
    size_t output = retained;
    for (size_t pc = count; pc-- > 0;) {
        if (flags[pc] & RETAIN) --output;
        positions[pc] = output;
    }
    for (size_t pc = 0; pc < count; ++pc) {
        if (!(flags[pc] & RETAIN)) continue;
        uint32_t word = c->code[pc];
        if (xr_rbc_word_op(word) == XR_RBC_JMP) {
            size_t target = rbc_lir_jump_target(c, pc);
            bool fits = xr_rbc_jump(&word, positions[pc], positions[target], retained);
            XR_DCHECK(fits, "compaction cannot increase a jump displacement");
            if (!fits) {
                xr_free(positions);
                return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "compacted branch exceeds jump encoding");
            }
        }
        c->code[positions[pc]] = word;
        c->source_ids[positions[pc]] = c->source_ids[pc];
    }
    c->code_count = retained;
    xr_free(positions);
    return true;
}
static bool rbc_lir_cells_compact(RbcLirCompiler *c) {
    uint32_t count=0;
    for (size_t pc=0;pc<c->code_count;++pc) {
        uint32_t word=c->code[pc];
        if (xr_rbc_word_op(word)!=XR_RBC_CELL_NEW) continue;
        uint32_t previous=word>>16;
        if (previous>=c->cell_count || c->cell_kinds[previous]!=XR_RBC_BITS || count>UINT16_MAX)
            return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"scalar Cell lost its reserved constructor ordinal");
        // The encoded NEW is the sole scalar ordinal use. All actual handles
        // flow from that instruction; no capture or access metadata embeds it.
        c->code[pc]=(word&UINT32_C(65535))|(count<<16);
        c->cell_kinds[count++]=XR_RBC_BITS;
    }
    c->cell_count=count;
    return true;
}
#include "xrbc_lir_replicas.inc.c"
/* The kept read at an instruction: its ordinal + 1 when the result lives in
 * a plain register and the loop is entered through an edge. */
static uint32_t rbc_lir_memo_read(const RbcLirCompiler *c, XrLirBlock block, uint32_t ordinal,
    const XrLirInstructionView *i) {
    uint32_t read = xr_lir_loop_read(&c->loop_reads, block.id, ordinal);
    if (!read || rbc_lir_memo_pair(c, read - 1) == UINT32_MAX || !c->value_code || !i->result ||
        i->result > c->value_code->value_count ||
        c->loop_reads.header[c->loop_reads.loop[read - 1]] == c->view.entry) return 0;
    XrRbcValueLocation at = c->value_code->locations[i->result];
    return at.kind == XR_RBC_VALUE_REGISTER && at.index < c->register_count ? read : 0;
}
/* Opens a MAP_MEMO word before a kept read, or before the cached literal key
 * that immediately precedes it, since a kept result needs neither; close
 * says the instruction is the read itself. */
static bool rbc_lir_memo_open(RbcLirCompiler *c, XrLirBlock block, uint32_t n, const XrLirBlockView *bv,
    const XrLirInstructionView *i, bool *close) {
    if (!c->loop_reads.count) return true;
    uint32_t read = rbc_lir_memo_read(c, block, n, i);
    const XrLirInstructionView *at = i;
    XrLirInstructionView next;
    *close = read != 0;
    if (!read && i->op == XR_LIR_STRING_LITERAL && n + 1 < bv->instruction_count && c->homes &&
        i->result && i->result <= c->homes->value_count && c->homes->values[i->result].literal_borrow &&
        xr_lir_instruction_view(c->input, block, n + 1, &next) == XR_LIR_OK &&
        next.operand_count == 2 && next.operands[1] == i->result) {
        read = rbc_lir_memo_read(c, block, n + 1, &next);
        at = &next;
    }
    if (c->memo_open) {
        if (!*close) return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "kept Map read lost its literal key");
        return true;
    }
    if (!read) return true;
    c->memo_open = c->code_count + 1;
    return rbc_lir_emit(c, XR_RBC_MAP_MEMO, rbc_lir_memo_pair(c, read - 1), c->value_code->locations[at->result].index,
        0, 0);
}
/* Closes the open MAP_MEMO after its read: the skipped words must be exactly
 * an optional literal check and one read word, otherwise the word becomes a
 * no-op and the read simply runs every time. */
static bool rbc_lir_memo_close(RbcLirCompiler *c) {
    size_t at = c->memo_open - 1, span = c->code_count - at;
    c->memo_open = 0;
    uint32_t word = c->code[at], flag = (word >> 8) & 255u, result = (word >> 16) & 255u;
    uint32_t read = xr_rbc_word_op(c->code[c->code_count - 1]), literal = span == 3 ? xr_rbc_word_op(c->code[at + 1]) : 0;
    bool exact = (span == 2 || (span == 3 && (literal == XR_RBC_STRING_LITERAL_MAP_READ ||
        literal == XR_RBC_STRING_LITERAL_BORROW))) &&
        (read == XR_RBC_OWNER_MAP_INDEX || read == XR_RBC_MAP_READ || read == XR_RBC_VALUE_ACCESS);
    if (!exact) {
        c->code[at] = (uint32_t)XR_RBC_MOV | flag << 8 | flag << 16;
        return true;
    }
    c->code[at] = word | (uint32_t)span << 24;
    return rbc_lir_emit(c, XR_RBC_MAP_MEMO_KEEP, flag, result, 0, 0);
}
/* Keep the literal check and Map read adjacent under one recovery mark.
 * The literal is borrowed and both exits forward it solely for release. */
static bool rbc_lir_mark_literal_read(RbcLirCompiler *c, XrLirBlock block, uint32_t n,
    const XrLirBlockView *bv, const XrLirInstructionView *i) {
    if (i->op != XR_LIR_STRING_LITERAL || !c->homes || !c->homes->values[i->result].literal_borrow ||
        bv->instruction_count - n != 4) return false;
    XrLirInstructionView read, status;
    XrLirIntrinsic intrinsic;
    return xr_lir_instruction_view(c->input, block, n + 1, &read) == XR_LIR_OK &&
        read.op == XR_LIR_CALL_INTRINSIC && read.operand_count == 2 && read.operands[1] == i->result &&
        xr_lir_intrinsic_view(c->input, read.intrinsic, &intrinsic) == XR_LIR_OK &&
        xr_lir_map_intrinsic_valid(c->input, &intrinsic) && xr_lir_map_reads_key(intrinsic.operation) &&
        xr_lir_instruction_view(c->input, block, n + 2, &status) == XR_LIR_OK && status.op == XR_LIR_FAIL_STATUS;
}

static bool rbc_lir_function(RbcLirCompiler *c, XrRbcFunction *out) {
    if(!rbc_lir_output_values(c->input,c->function,&c->view,&c->output,c->diagnostic)) {
        c->status=c->diagnostic->status;return false;
    }
    size_t values=(size_t)c->view.value_count+1;
    if(!values || values>SIZE_MAX/sizeof(*c->slots))
        return rbc_lir_fail(c,XR_RBC_COMPILE_LIMIT,"SSA home table exceeds address space");
    c->slots=xr_malloc(values*sizeof(*c->slots));
    c->spill_home=xr_malloc(values*sizeof(*c->spill_home));
    c->failure_only=xr_calloc(values,sizeof(*c->failure_only));
    if(!c->slots || !c->spill_home || !c->failure_only)
        return rbc_lir_fail(c,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot allocate SSA home tables");
    for(uint32_t v=0;v<=c->view.value_count;++v)c->spill_home[v]=UINT32_MAX;
    rbc_lir_failure_values(c);
    c->scalar_parameter_count = c->view.parameter_count;
    c->typed_values = rbc_lir_value_needed(c);
    XrLirClosureTarget target = {0};
    xr_lir_closure_target_view(c->input, c->function, &target);
    if (target.capture_count) {
        if (sizeof(*c->captures) > SIZE_MAX / target.capture_count)
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "capture descriptors exceed address space");
        c->captures = xr_malloc((size_t)target.capture_count * sizeof(*c->captures));
        if (!c->captures) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot own capture descriptors");
        for (uint32_t p = 0; p < target.capture_count; ++p)
            if (!c->homes && (rbc_lir_captured_cell(c->input,c->view.parameter_types[p]) ||
                    c->view.parameter_types[p] == XR_LIR_ATOMIC_I64 || xr_lir_json_scalar_type(c->input,c->view.parameter_types[p])))
                return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"owned capture has no common receiving home");
        for (uint32_t p = 0; p < target.capture_count; ++p)
            c->captures[p] = c->view.parameter_types[p] == XR_LIR_I64_CELL ?
                (XrRbcCallableValue){XR_RBC_CALLABLE_BINDING, XR_POD_I64} :
                rbc_lir_captured_cell(c->input,c->view.parameter_types[p]) ?
                (XrRbcCallableValue){XR_RBC_CALLABLE_CELL,
                    c->homes->values[c->view.parameters[p]].type} :
                rbc_lir_callable_type(c->input, c->view.parameter_types[p]) ?
                (XrRbcCallableValue){XR_RBC_CALLABLE_FUNCTION,
                    c->literals->program->physical_callables[c->view.parameter_types[p] - XR_LIR_TYPE_COUNT]} :
                c->view.parameter_types[p] == XR_LIR_STRING ?
                (XrRbcCallableValue){XR_RBC_CALLABLE_REFERENCE, XR_RBC_STRING} :
                c->view.parameter_types[p] == XR_LIR_MAP_STRING_I64 ?
                (XrRbcCallableValue){XR_RBC_CALLABLE_REFERENCE, XR_RBC_MAP_STRING_I64} :
                c->view.parameter_types[p] == XR_LIR_ATOMIC_I64 || xr_lir_json_scalar_type(c->input, c->view.parameter_types[p]) ?
                (XrRbcCallableValue){XR_RBC_CALLABLE_HOME, c->homes->values[c->view.parameters[p]].type} :
                (XrRbcCallableValue){XR_RBC_CALLABLE_SCALAR, lir_pod_scalar(c->view.parameter_types[p])};
    }
    c->argument_scratch = UINT32_MAX;
    if (!rbc_lir_aggregate_homes(c) || !rbc_lir_spill_parameters(c) || !rbc_lir_callable_scope_homes(c) ||
        !rbc_lir_immediates(c) || !rbc_lir_layout(c) || !rbc_lir_kinds(c) || !rbc_lir_value_code_prepare(c)) return false;
    size_t count = (size_t) c->view.block_count + 1;
    if (count > SIZE_MAX / sizeof(*c->blocks))
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "block table exceeds address space");
    c->blocks = xr_malloc(count * sizeof(*c->blocks));
    if (!c->blocks)
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate block offsets");
    if (c->view.recovered) {
        c->dispatch_marks = xr_malloc(count * sizeof(*c->dispatch_marks));
        if (!c->dispatch_marks)
            return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate dispatch marks");
        for (size_t b = 0; b < count; ++b) c->dispatch_marks[b] = SIZE_MAX;
    }
    XrLirBlock first;
    xr_lir_block_at(c->input, c->function, 0, &first);
    c->recovery_mark = c->unwind_skip = SIZE_MAX;
    if (c->view.recovered && !rbc_lir_emit(c, XR_RBC_RECOVERY_BASE, 0, 0, 0, 0)) return false;
    if (first.id != c->view.entry && !rbc_lir_jump(c, c->view.entry)) return false;
    for (uint32_t b = 0; b < c->view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView bv;
        xr_lir_block_at(c->input, c->function, b, &block);
        xr_lir_block_view(c->input, block, &bv);
        c->blocks[block.id] = c->code_count;
        if (rbc_lir_failure_landing(c, block, &bv)) {
            /* The location table still numbers the landing's instructions. */
            for (uint32_t n = 0; n < bv.instruction_count; ++n) {
                XrLirInstructionView i;
                xr_lir_instruction_view(c->input, block, n, &i);
                if (i.source.path_length) ++c->source_id;
            }
            continue;
        }
        bool marked_read = false;
        for (uint32_t n = 0; n < bv.instruction_count; ++n) {
            XrLirInstructionView i;
            xr_lir_instruction_view(c->input, block, n, &i);
            c->current_source_id = i.source.path_length ? ++c->source_id : 0;
            if (i.op == XR_LIR_ICMP && c->output.uses[i.result] == 1 &&
                n + 1 < bv.instruction_count) {
                XrLirInstructionView branch;
                xr_lir_instruction_view(c->input, block, n + 1, &branch);
                if (branch.op == XR_LIR_CONDBR && branch.operands[0] == i.result) {
                    c->current_source_id = branch.source.path_length ? ++c->source_id : 0;
                    branch.operands = i.operands;
                    branch.operand_count = i.operand_count;
                    branch.predicate = i.predicate;
                    i = branch;
                    ++n;
                }
            }
            c->diagnostic->block = block.id;
            c->diagnostic->instruction = n + 1;
            rbc_lir_error(c->diagnostic, XR_RBC_COMPILE_OK, "", i.source);
            bool close = false, cleanup = rbc_lir_cleanup_call(c, &i);
            if (c->view.recovered && n + 1 < bv.instruction_count) {
                XrLirInstructionView status;
                xr_lir_instruction_view(c->input, block, n + 1, &status);
                if (marked_read) marked_read = false;
                else if (status.op == XR_LIR_FAIL_STATUS ||
                    (marked_read = rbc_lir_mark_literal_read(c, block, n, &bv, &i))) {
                    if (c->recovery_mark != SIZE_MAX)
                        return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "failure point lost its status check");
                    c->recovery_mark = c->code_count + 1;
                    c->recovery_masked = cleanup;
                    if (!rbc_lir_emit(c, XR_RBC_RECOVERY_MARK, 0, 0, 0, 0) || !rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0))
                        return false;
                }
            }
            /* An endpoint read or send in a task scope lands at the join,
             * which takes the pending failure as the body's. */
            uint32_t group = c->view.recovered && xr_lir_scope_channel_point(&i) ?
                xr_lir_internal_block_group(c->input, c->function.id, block.id - 1) : 0;
            if (group) {
                if (c->recovery_mark != SIZE_MAX)
                    return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "task scope operation inside a marked failure point");
                void *storage = c->scope_failures;
                if (!rbc_lir_grow(c, &storage, &c->scope_failure_capacity,
                        c->scope_failure_count + 1, sizeof(*c->scope_failures))) return false;
                c->scope_failures = storage;
                c->scope_failures[c->scope_failure_count++] = (RbcLirPatch){c->code_count + 1, group};
                if (!rbc_lir_emit(c, XR_RBC_RECOVERY_MARK, 0, 0, 0, 0) || !rbc_lir_emit(c, XR_RBC_JMP, 0, 0, 0, 0))
                    return false;
            }
            if (!rbc_lir_memo_open(c, block, n, &bv, &i, &close) ||
                (cleanup && !rbc_lir_emit(c, XR_RBC_TASK_MASK_CLEANUP, 0, 0, 0, 0)) ||
                !rbc_lir_spilled_instruction(c, &i) ||
                (cleanup && !rbc_lir_emit(c, XR_RBC_TASK_RESTORE_CLEANUP, 0, 0, 0, 0)) ||
                (close && !rbc_lir_memo_close(c))) return false;
        }
    }
    if (c->homes && c->value_code && c->value_code->literals) {
        uint32_t *literals = (uint32_t *)c->value_code->literals;
        for (uint32_t v = 1; v <= c->homes->value_count; ++v) {
            const XrLirValueHome *home = &c->homes->values[v];
            if (home->literal_borrow && home->stationary_owner)
                literals[v] = literals[home->stationary_owner];
        }
    }
    for (size_t i = 0; i < c->patch_count; ++i) {
        RbcLirPatch patch = c->patches[i];
        if (!xr_rbc_jump(&c->code[patch.pc], patch.pc, c->blocks[patch.block], c->code_count))
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "branch exceeds jump encoding");
    }
    for (size_t i = 0; i < c->scope_failure_count; ++i) {
        RbcLirPatch failure = c->scope_failures[i];
        if (!c->scope_joins || c->scope_joins[failure.block] == SIZE_MAX)
            return rbc_lir_fail(c, XR_RBC_COMPILE_INVALID, "task scope operation without its join");
        if (!xr_rbc_jump(&c->code[failure.pc], failure.pc, c->scope_joins[failure.block], c->code_count))
            return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "failure point exceeds jump encoding");
    }
    /* Recovery marks and unwind guards are paired branches. Their
     * displacement and source move with them during compaction. */
    if ((!c->invoke_edges && (!rbc_lir_thread_jumps(c) || !rbc_lir_compact_jumps(c))) ||
        !rbc_lir_cells_compact(c) || !rbc_lir_assign_replicas(c)) return false;
    uint32_t failure_slots = c->guarded_sleep ? XR_RBC_SLEEP_FAILURE_SLOTS : 0;
    if (c->spill_count > XR_RBC_SPILL_COUNT_MAX - failure_slots)
        return rbc_lir_fail(c, XR_RBC_COMPILE_LIMIT, "sleep failure storage exceeds the spill bank");
    XrLirArrayShape array_result={0};
    if(c->view.result==XR_LIR_ARRAY && xr_lir_array_result_view(c->input,c->function,&array_result)!=XR_LIR_OK)
        return rbc_lir_fail(c,XR_RBC_COMPILE_INVALID,"cannot read owned Array result shape");
    /* Exact inline Array results live in the typed home image. They have no
     * legacy result bank, and only typed CALL and RETURN consume their homes. */
    char *task_name = NULL;
    if (c->view.task_name_length) {
        task_name = xr_malloc(c->view.task_name_length);
        if (!task_name) return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot copy source worker name");
        memcpy(task_name, c->view.name + c->view.task_name_offset, c->view.task_name_length);
    }
    const char *shown = NULL;
    size_t shown_length = 0;
    bool internal = false;
    xr_lir_function_display_name(&c->view, &shown, &shown_length, &internal);
    size_t name_length = shown_length + (internal ? 2u : 0u);
    char *name = name_length && name_length <= UINT32_MAX ? xr_malloc(name_length) : NULL;
    if (name_length && !name) {
        xr_free(task_name);
        return rbc_lir_fail(c, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot copy function name");
    }
    if (name) {
        if (internal) name[0] = '<';
        memcpy(name + internal, shown, shown_length);
        if (internal) name[name_length - 1] = '>';
    }
    *out = (XrRbcFunction) {.task_name=task_name, .task_name_length=c->view.task_name_length,
        .name=name, .name_length=name ? (uint32_t)name_length : 0, .code=c->code, .code_count=c->code_count,
        .constants=c->constants, .constant_count=c->constant_count,
        .register_count=c->register_count, .parameter_count=c->scalar_parameter_count,
        .source_ids=c->source_ids, .source_id_count=c->code_count, .cell_count=c->cell_count,
        .register_kinds=c->register_kinds, .register_kind_count=c->register_count,
        .cell_kinds=c->cell_kinds, .cell_kind_count=c->cell_count,
        .state_accesses=c->state_accesses, .state_access_count=c->state_access_count,
        .reference_spill_kinds=c->reference_spill_kinds,.reference_spill_kind_count=c->reference_spill_count,
        .result_kind=c->view.result == XR_LIR_SET_I64 ? XR_RBC_SET_I64 : c->view.result == XR_LIR_MAP_STRING_I64 ? XR_RBC_MAP_STRING_I64 : c->view.result == XR_LIR_STRING ? XR_RBC_STRING : c->view.result==XR_LIR_ARRAY ?
            xr_rbc_array_kind_at(rbc_lir_array_family(array_result.element)) :
            rbc_lir_callable_type(c->input, c->view.result) ? XR_RBC_FUNCTION : XR_RBC_BITS,
        .spill_count=c->spill_count + failure_slots,.reference_spill_count=c->reference_spill_count,
        .spill_parameter_count=c->spill_parameter_count,
        .aggregate_values=c->aggregate_values, .aggregate_value_count=c->aggregate_value_count,
        .aggregate_size=c->aggregate_size, .aggregate_accesses=c->aggregate_accesses,
        .aggregate_access_count=c->aggregate_access_count, .aggregate_operands=c->aggregate_operands,
        .aggregate_operand_count=c->aggregate_operand_count,
        .aggregate_parameters=c->aggregate_parameters, .aggregate_parameter_count=c->aggregate_parameter_count,
        .aggregate_arguments=c->aggregate_arguments, .aggregate_argument_count=c->aggregate_argument_count,
        .register_callables=c->register_callables,
        .register_callable_count=c->register_callables ? c->register_count : 0,
        .captures=c->captures, .capture_count=target.capture_count, .state_capture=target.state_capture, .scoped_class_ref=target.scoped_class_ref,
        .environments=c->environments, .environment_count=(uint32_t)c->environment_count,
        .environment_size=c->environment_size,
        .cleanup_only=c->view.cleanup_owner!=0, .unit_result=c->view.result==XR_LIR_UNIT, .bool_result=c->view.result==XR_LIR_I1,
        .recovered=c->view.recovered,
        .generator_element=c->view.generator == XR_LIR_RUNE ? XRT_VALUE_RUNE :
            c->view.generator == XR_LIR_I64 ? XRT_VALUE_I64 : XRT_VALUE_UNIT,
        .aggregate_result_type=rbc_lir_aggregate_type(c->input, c->view.result) ?
            rbc_lir_aggregate_ordinal(c, c->view.result) + 1 : 0};
    if (target.callable)
        out->callable = rbc_lir_callable_ordinal(c, target.callable) + 1;
    return true;
}

#include "xrbc_lir_value_homes.inc.c"

static void rbc_value_homes_clear(XrLirValueHomes **homes, size_t count) {
    if (!homes) return;
    for (size_t f = 0; f < count; ++f) xr_lir_value_homes_destroy(homes[f]);
    xr_free(homes);
}

static void rbc_code_clear(XrRbcModule module, XrtLocationOwner *locations) {
    for (size_t f = 0; f < module.function_count; ++f) {
        xr_free((void *) module.functions[f].code);
        xr_free((void *) module.functions[f].constants);
        xr_free((void *) module.functions[f].source_ids);
        xr_free((void *) module.functions[f].task_name);
        xr_free((void *) module.functions[f].name);
        xr_free((void *) module.functions[f].register_kinds);
        xr_free((void *) module.functions[f].register_callables);
        xr_free((void *) module.functions[f].captures);
        xr_free((void *) module.functions[f].environments);
        xr_free((void *) module.functions[f].cell_kinds);
        xr_free((void *) module.functions[f].state_accesses);
        xr_free((void *) module.functions[f].reference_spill_kinds);
        xr_free((void *) module.functions[f].aggregate_values);
        xr_free((void *) module.functions[f].aggregate_accesses);
        xr_free((void *) module.functions[f].aggregate_operands);
        xr_free((void *) module.functions[f].aggregate_parameters);
        xr_free((void *) module.functions[f].aggregate_arguments);
    }
    xr_free((void *) module.functions);
    for (size_t i = 0; i < module.literal_count; ++i)
        xr_free((void *)module.literals[i].bytes);
    xr_free((void *)module.literals);
    for (size_t i = 0; i < module.map_literal_count; ++i) {
        xr_free((void *)module.map_literals[i].path);
        xr_free((void *)module.map_literals[i].items);
    }
    xr_free((void *)module.map_literals);
    xr_free((void *)module.aggregate_types);
    xr_free((void *)module.callable_results);
    for (size_t f = 0; f < module.function_scope_count; ++f)
        xr_free((void *)module.function_scopes[f].parents);
    xr_free((void *)module.function_scopes);
    for (size_t f = 0; f < module.function_callable_parameter_count; ++f)
        xr_free((void *)module.function_callable_parameters[f].rows);
    xr_free((void *)module.function_callable_parameters);
    for (size_t n = 0; n < module.callable_type_count; ++n)
        xr_free((void *)module.callable_types[n].parameters);
    xr_free((void *)module.callable_types);
    xrt_locations_release(locations);
}

static void rbc_code_retire(XrRbcCodeOwner *owner) {
    XrRbcCodeImage *image = (XrRbcCodeImage *)owner;
    rbc_lir_value_codes_free(image->value_codes,image->module.function_count);
    xr_lir_state_projection_destroy(image->state_projection);
    xr_lir_value_image_destroy(image->value_image);
    rbc_value_homes_clear(image->value_homes, image->module.function_count);
    rbc_code_clear(image->module, image->locations);
    xr_free(image->callable_entries);
    xr_free(image->type_callables);
    xr_free(image->uncaught_error_roots);
    xr_free(image->deadline_roots);
    xr_rbc_package_i64_bindings_free(owner->package_i64);
    xr_free(image);
}
static bool rbc_lir_seal(XrRbcProgram *program, bool startup, const XrLirFunction *actions,
    const uint32_t *action_entries, uint32_t action_count, XrLirTestDeadlines deadlines) {
    XrRbcCodeImage *image = xr_calloc(1, sizeof(*image));
    if (!image) return false;
    bool has_error_roots = startup;
    for (uint32_t i = 0; i < action_count && !has_error_roots; ++i)
        has_error_roots = actions[i].module->functions[actions[i].id - 1].test_error_boundary;
    if (has_error_roots) {
        size_t count = program->module.function_count;
        image->uncaught_error_roots = xr_calloc(count, sizeof(*image->uncaught_error_roots));
        if (!image->uncaught_error_roots) {
            xr_free(image);
            return false;
        }
        image->uncaught_error_roots[0] = startup;
        for (uint32_t i = 0; i < action_count; ++i) {
            XR_DCHECK(action_entries[i] < count, "physical action was resolved during compilation");
            image->uncaught_error_roots[action_entries[i]] =
                actions[i].module->functions[actions[i].id - 1].test_error_boundary;
        }
    }
    if (deadlines.count) {
        size_t count = program->module.function_count;
        image->deadline_roots = xr_calloc(count, sizeof(*image->deadline_roots));
        if (!image->deadline_roots) {
            xr_free(image->uncaught_error_roots);
            xr_free(image);
            return false;
        }
        for (uint32_t i = 0; i < deadlines.count; ++i) {
            uint32_t entry = action_entries[deadlines.items[i].action - 1];
            XR_DCHECK(entry < count, "the deadline belongs to a resolved test action");
            image->deadline_roots[entry] = true;
        }
    }
    atomic_init(&image->code.references, 1);
    image->module = program->module;
    image->locations = program->locations;
    image->value_homes = program->value_homes;
    program->value_homes = NULL;
    image->value_codes = program->value_codes;
    program->value_codes = NULL;
    image->value_image = program->value_image;
    program->value_image = NULL;
    image->state_projection = program->state_projection;
    program->state_projection = NULL;
    image->callable_entries=program->callable_entries;
    program->callable_entries=NULL;
    image->type_callables=program->type_callables;
    program->type_callables=NULL;
    if (image->module.native_count) {
        memcpy(image->natives, program->module.natives, image->module.native_count * sizeof(*image->natives));
        image->module.natives = image->natives;
        program->module.natives = image->natives;
    }
    image->code.functions = image->module.functions;
    image->code.function_count = image->module.function_count;
    image->code.uncaught_error_roots = image->uncaught_error_roots;
    image->code.deadline_roots = image->deadline_roots;
    image->code.value_homes = image->value_homes;
    image->code.value_codes = image->value_codes;
    image->code.values = image->value_image ? xr_lir_value_image_view(image->value_image) : NULL;
    image->code.module=&image->module;
    image->code.locations=image->locations;
    image->code.package_i64 = program->package_i64;
    program->package_i64 = NULL;
    image->code.entries=image->callable_entries;
    image->code.entry_count=program->callable_entry_count;
    image->code.type_callables=image->type_callables;
    for (size_t n=0;image->callable_entries && n<image->code.entry_count;++n)
        image->callable_entries[n].producer=&image->code;
    image->code.retire = rbc_code_retire;
    image->module.borrowed_value_codes=(const XrRbcValueCode *const *)image->value_codes;
    image->module.borrowed_value_code_count=image->value_codes ? image->module.function_count : 0;
    image->module.borrowed_value_image=image->code.values;
    image->module.borrowed_callable_entries=image->callable_entries;
    image->module.borrowed_type_callables=image->type_callables;
    image->module.code_lease = (XrRbcCodeLease){&image->code, xr_rbc_code_owner_retain, xr_rbc_code_owner_release};
    program->module.code_lease = image->module.code_lease;
    program->module.borrowed_value_codes=image->module.borrowed_value_codes;
    program->module.borrowed_value_code_count=image->module.borrowed_value_code_count;
    program->module.borrowed_value_image=image->module.borrowed_value_image;
    program->module.borrowed_callable_entries=image->module.borrowed_callable_entries;
    program->module.borrowed_type_callables=image->module.borrowed_type_callables;
    program->image = image;
    return true;
}
XR_FUNC void xr_rbc_program_destroy(XrRbcProgram *program) {
    if (!program) return;
    if (program->image) xr_rbc_code_owner_release(&program->image->code);
    else {
        rbc_lir_value_codes_free(program->value_codes,program->module.function_count);
        xr_lir_state_projection_destroy(program->state_projection);
        xr_lir_value_image_destroy(program->value_image);
        rbc_value_homes_clear(program->value_homes, program->module.function_count);
        rbc_code_clear(program->module, program->locations);
        xr_rbc_package_i64_bindings_free(program->package_i64);
        xr_free(program->callable_entries);
        xr_free(program->type_callables);
    }
    xr_free(program->physical_aggregates);
    xr_free(program->physical_callables);
    xr_free(program->parameters);
    xr_free(program);
}

// Use the same retained function/block/instruction order as code emission.
// Unknown source does not occupy an ID; equal locations remain distinct sites.
static XrRbcCompileStatus rbc_lir_locations(const XrLirModule *input, const uint32_t *ids,
    uint32_t count, XrRbcProgram *p, XrRbcCompileDiagnostic *d) {
    XrtSourceLocation *locations = NULL;
    size_t capacity = 0, used = 0;
    XrRbcCompileStatus status = XR_RBC_COMPILE_OK;
    for (uint32_t f = 0; f < count; ++f) {
        XrLirFunction function = {input, ids[f]};
        XrLirFunctionView view;
        xr_lir_function_view(input, function, &view);
        d->function = ids[f];
        for (uint32_t b = 0; b < view.block_count; ++b) {
            XrLirBlock block;
            XrLirBlockView bv;
            xr_lir_block_at(input, function, b, &block);
            xr_lir_block_view(input, block, &bv);
            for (uint32_t n = 0; n < bv.instruction_count; ++n) {
                XrLirInstructionView instruction;
                xr_lir_instruction_view(input, block, n, &instruction);
                XrLirSource source = instruction.source;
                if (!source.path_length) continue;
                d->block = block.id;
                d->instruction = n + 1;
                if (used == UINT32_MAX || used >= SIZE_MAX / sizeof(*locations)) {
                    status = rbc_lir_error(d, XR_RBC_COMPILE_LIMIT,
                        "source location table exceeds address space", source);
                    goto done;
                }
                if (used == capacity) {
                    size_t maximum = SIZE_MAX / sizeof(*locations);
                    size_t next = capacity ? (capacity > maximum / 2 ? maximum : capacity * 2) : 8;
                    if (next > maximum) next = maximum;
                    XrtSourceLocation *grown = xr_realloc(locations, next * sizeof(*locations));
                    if (!grown) {
                        status = rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY,
                            "cannot collect source locations", source);
                        goto done;
                    }
                    locations = grown;
                    capacity = next;
                }
                locations[used++] = (XrtSourceLocation) {source.path, source.path_length,
                    source.line, source.column, source.end_line, source.end_column};
            }
        }
    }
    XrtLocationStatus created = xrt_locations_create(locations, used, &p->locations);
    if (created != XRT_LOCATION_OK) {
        status = created == XRT_LOCATION_OUT_OF_MEMORY ? XR_RBC_COMPILE_OUT_OF_MEMORY :
            created == XRT_LOCATION_LIMIT ? XR_RBC_COMPILE_LIMIT : XR_RBC_COMPILE_INVALID;
        rbc_lir_error(d, status, "cannot own source locations", (XrLirSource) {0});
    }
done:
    xr_free(locations);
    return status;
}

/* A direct call's word depends on its callee's description, so calls are
 * selected once every function has one. Every code word is an instruction
 * and only the operation byte changes. */
static void rbc_lir_select_calls(XrRbcProgram *p) {
    if (!p->value_codes) return;
    const XrtValueImage *image = p->value_image ? xr_lir_value_image_view(p->value_image) : NULL;
    for (size_t f = 0; f < p->module.function_count; ++f) {
        const XrRbcValueCode *code = p->value_codes[f];
        XrRbcFunction *function = &((XrRbcFunction *)p->module.functions)[f];
        uint32_t *words = (uint32_t *)function->code;
        for (size_t pc = 0; code && pc < function->code_count; ++pc) {
            uint32_t index = words[pc] >> 16;
            if ((words[pc] & 65535u) != XR_RBC_VALUE_ACCESS || index >= code->access_count ||
                code->accesses[index].operation != XR_RBC_VALUE_CALL ||
                code->accesses[index].index >= p->module.function_count) continue;
            const XrRbcValueCode *callee = p->value_codes[code->accesses[index].index];
            words[pc] = (words[pc] & ~255u) | (uint32_t)rbc_value_access_opcode(image, code, index, callee);
        }
    }
}
/* The operands an owner read word resolves on every execution: a local
 * owner's payload offset and slot, a formal ordinal, or a borrowed literal's
 * module literal index. */
static bool rbc_lir_owner_operand(const XrRbcValueCode *code, uint32_t value, XrRbcOwnerOperand *out) {
    const XrLirValueHome *home = &code->homes->values[value];
    if (home->parameter) {
        *out = (XrRbcOwnerOperand){UINT32_MAX, home->parameter - 1};
        return true;
    }
    uint32_t literal = rbc_value_literal_index(code, value);
    if (literal) {
        *out = (XrRbcOwnerOperand){XR_RBC_OWNER_LITERAL, literal - 1};
        return true;
    }
    size_t offset = home->offset, slot = home->first_owner;
    if (offset >= XR_RBC_OWNER_LITERAL || slot >= UINT32_MAX) return false;
    *out = (XrRbcOwnerOperand){(uint32_t)offset, (uint32_t)slot};
    return true;
}
static bool rbc_lir_owner_operands(XrRbcValueCode *code, const XrRbcFunction *function) {
    XrRbcOwnerPlan *plans = NULL;
    for (size_t pc = 0; pc < function->code_count; ++pc) {
        uint32_t word = function->code[pc], op = xr_rbc_word_op(word), index = word >> 16;
        if (op != XR_RBC_OWNER_ARRAY_GET && op != XR_RBC_OWNER_ARRAY_LEN && op != XR_RBC_OWNER_MAP_INDEX &&
            op != XR_RBC_OWNER_STRING_EQUAL && op != XR_RBC_OWNER_STRING_LENGTH && op != XR_RBC_OWNER_STRING_APPEND &&
            op != XR_RBC_OWNER_ARRAY_HOLD && op != XR_RBC_STRING_LITERAL_BORROW) continue;
        if (index >= code->access_count) return false;
        if (!plans) {
            plans = xr_calloc(code->access_count, sizeof(*plans));
            if (!plans) return false;
            code->owner_plans = plans;
        }
        XrRbcValueAccess access = code->accesses[index];
        const uint32_t *args = rbc_value_arguments(code, access);
        uint32_t values[XR_RBC_OWNER_OPERANDS] = {0};
        if (op == XR_RBC_OWNER_ARRAY_GET || op == XR_RBC_OWNER_ARRAY_LEN) values[0] = args[0];
        else if (op == XR_RBC_OWNER_MAP_INDEX) { values[0] = args[0]; values[1] = args[1]; }
        else if (op == XR_RBC_OWNER_ARRAY_HOLD || op == XR_RBC_STRING_LITERAL_BORROW) values[0] = access.result;
        else { values[0] = access.source; values[1] = op == XR_RBC_OWNER_STRING_LENGTH ? 0 : access.other; }
        for (uint32_t n = 0; n < XR_RBC_OWNER_OPERANDS; ++n)
            if (values[n] && !rbc_lir_owner_operand(code, values[n], &plans[index].operands[n])) return false;
        plans[index].result = UINT32_MAX;
        if (op == XR_RBC_OWNER_MAP_INDEX && code->locations[access.result].kind == XR_RBC_VALUE_REGISTER)
            plans[index].result = code->locations[access.result].index;
    }
    return true;
}
/* Resolves each selected owner call whose scalar arguments and formals all
 * live in registers: the register pairs to copy, the caller values and slots
 * of its owner formals, and the slots a landing argument moves between. */
static bool rbc_lir_call_plans(XrRbcProgram *p, size_t f) {
    XrRbcValueCode *code = p->value_codes[f];
    const XrRbcFunction *function = &p->module.functions[f];
    size_t rows = 0;
    for (size_t pc = 0; pc < function->code_count; ++pc) {
        uint32_t word = function->code[pc];
        if (xr_rbc_word_op(word) == XR_RBC_OWNER_CALL && (word >> 16) < code->access_count)
            rows += code->accesses[word >> 16].count;
    }
    if (!rows) return true;
    XrRbcCallPlan *plans = xr_calloc(code->access_count, sizeof(*plans));
    XrRbcCallFormal *formals = xr_calloc(rows, sizeof(*formals));
    if (!plans || !formals) { xr_free(plans); xr_free(formals); return false; }
    code->call_plans = plans;
    code->call_formals = formals;
    size_t used = 0;
    for (size_t pc = 0; pc < function->code_count; ++pc) {
        uint32_t word = function->code[pc], index = word >> 16;
        if (xr_rbc_word_op(word) != XR_RBC_OWNER_CALL || index >= code->access_count) continue;
        XrRbcValueAccess access = code->accesses[index];
        const XrRbcValueCode *callee = access.index < p->module.function_count ? p->value_codes[access.index] : NULL;
        const XrRbcFunction *target = access.index < p->module.function_count ? &p->module.functions[access.index] : NULL;
        if (!callee || !target || target->callable || access.count > XR_RBC_CALL_PLAN_FORMALS ||
            callee->parameter_count != access.count || used + access.count > rows) continue;
        const uint32_t *arguments = rbc_value_arguments(code, access);
        uint32_t landing = callee->homes ? callee->homes->landing_parameter : 0;
        XrRbcCallFormal *row = formals + used;
        bool planned = true;
        for (uint32_t n = 0; n < access.count && planned; ++n) {
            if (rbc_value_scalar_formal(callee, n)) {
                XrRbcValueLocation from = code->locations[arguments[n]], to = callee->locations[callee->parameters[n]];
                planned = from.kind == XR_RBC_VALUE_REGISTER && to.kind == XR_RBC_VALUE_REGISTER &&
                    to.index != UINT32_MAX;
                row[n] = (XrRbcCallFormal){from.index, to.index, SIZE_MAX};
                continue;
            }
            uint32_t actual = n + 1 == landing ? access.result : arguments[n];
            row[n] = (XrRbcCallFormal){actual, UINT32_MAX, code->homes->values[actual].first_owner};
        }
        if (!planned) continue;
        plans[index] = (XrRbcCallPlan){callee, row, SIZE_MAX, SIZE_MAX};
        if (landing) {
            plans[index].landing_from = code->homes->values[arguments[landing - 1]].first_owner;
            plans[index].landing_to = code->homes->values[access.result].first_owner;
        }
        used += access.count;
    }
    return true;
}
static XrRbcCompileStatus rbc_lir_build(const XrLirModule *input, const uint32_t *ids,
    const uint32_t *mapping, XrRbcProgram *p, const XrLirValueLayouts *layouts, XrLirTestDeadlines deadlines,
    XrRbcCompileDiagnostic *d) {
    uint32_t source_id = 0;
    size_t literals = xr_lir_literal_count(input);
    RbcLirLiteralPool pool = {.program = p, .layouts=layouts};
    if (p->value_homes || p->module.callable_type_count) {
        p->value_codes = xr_calloc(p->module.function_count,sizeof(*p->value_codes));
        if (!p->value_codes) return rbc_lir_error(d,XR_RBC_COMPILE_OUT_OF_MEMORY,
            "cannot own typed function directory",(XrLirSource){0});
    }
    if (literals > SIZE_MAX / sizeof(*pool.mapping))
        return rbc_lir_error(d, XR_RBC_COMPILE_LIMIT, "literal mapping exceeds address space",
            (XrLirSource) {0});
    if (literals) {
        pool.mapping = xr_calloc(literals, sizeof(*pool.mapping));
        if (!pool.mapping)
            return rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate literal mapping",
                (XrLirSource) {0});
    }
    for (size_t f = 0; f < p->module.function_count; ++f) {
        RbcLirCompiler c = {.input = input, .function = {input, ids[f]},
            .functions = mapping, .diagnostic = d, .source_id = source_id, .literals = &pool,
            .homes=p->value_homes ? p->value_homes[f] : NULL,
            .deadline_root=xr_lir_test_deadlines_include(deadlines, ids[f])};
        xr_lir_function_view(input, c.function, &c.view);
        d->function = ids[f];
        bool success = rbc_lir_function(&c, &((XrRbcFunction *) p->module.functions)[f]);
        source_id = c.source_id;
        xr_free(c.blocks);
        xr_free(c.dispatch_marks);
        xr_free(c.failure_arguments);
        xr_free(c.scope_joins);
        xr_free(c.scope_failures);
        xr_free(c.patches);
        rbc_lir_output_free(&c.output);
        xr_free(c.slots);xr_free(c.spill_home);xr_free(c.edge_spill);xr_free(c.failure_only);
        xr_free(c.aggregate_home);
        xr_free(c.scope_home);
        xr_free(c.aggregate_scratch);
        xr_free(c.immediates);
        xr_free(c.value_edges);
        xr_lir_loop_reads_free(&c.loop_reads);
        if (!success) {
            rbc_lir_value_code_free(c.value_code);
            xr_free(c.code);
            xr_free(c.constants);
            xr_free(c.source_ids);
            xr_free(c.register_kinds);
            xr_free(c.register_callables);
            xr_free(c.captures);
            xr_free(c.environments);
            xr_free(c.cell_kinds);
            xr_free(c.state_accesses);
            xr_free(c.reference_spill_kinds);
            xr_free(c.aggregate_values);xr_free(c.aggregate_accesses);xr_free(c.aggregate_operands);
            xr_free(c.aggregate_parameters);xr_free(c.aggregate_arguments);
            xr_free(pool.mapping);
            return c.status;
        }
        /* A spawn that hands over only Task owners and scalars needs typed
         * code even when no value of the module needs a physical home. */
        if (c.value_code && !p->value_codes) {
            p->value_codes = xr_calloc(p->module.function_count,sizeof(*p->value_codes));
            if (!p->value_codes) {
                rbc_lir_value_code_free(c.value_code);
                xr_free(pool.mapping);
                return rbc_lir_error(d,XR_RBC_COMPILE_OUT_OF_MEMORY,"cannot own typed function directory",(XrLirSource){0});
            }
        }
        if (c.value_code) p->value_codes[f] = c.value_code;
        if (!f) {
            p->parameter_count = c.view.parameter_count - (p->module.state_spec ? 1u : 0u);
            if (p->parameter_count) {
                p->parameters = xr_malloc((size_t)p->parameter_count * sizeof(*p->parameters));
                if (!p->parameters) {
                    xr_free(pool.mapping);
                    return rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY,
                        "cannot own entry parameter types", (XrLirSource){0});
                }
                memcpy(p->parameters, c.view.parameter_types,
                    p->parameter_count * sizeof(*p->parameters));
            }
        }
    }
    xr_free(pool.mapping);
    for (size_t f = 0; p->value_codes && f < p->module.function_count; ++f) {
        XrRbcValueCode *code = p->value_codes[f];
        for (uint32_t n = 0; code && n < code->parameter_count && n < 64u; ++n)
            if (rbc_value_plain_scalar(code, code->parameters[n])) code->scalar_formals |= UINT64_C(1) << n;
    }
    rbc_lir_select_calls(p);
    for (size_t f = 0; p->value_codes && f < p->module.function_count; ++f)
        if (p->value_codes[f] && (!rbc_lir_owner_operands(p->value_codes[f], &p->module.functions[f]) ||
                !rbc_lir_call_plans(p, f)))
            return rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot resolve owner word operands",
                (XrLirSource){0});
    return XR_RBC_COMPILE_OK;
}

static XrRbcCompileStatus rbc_lir_aggregate_types(const XrLirModule *input,
    XrRbcProgram *program, XrRbcCompileDiagnostic *diagnostic) {
    uint32_t count = xr_lir_constructed_type_count(input);
    if (!count) return XR_RBC_COMPILE_OK;
    uint32_t aggregates = 0;
    for (uint32_t n = 0; n < count; ++n)
        aggregates += rbc_lir_aggregate_type(input, XR_LIR_TYPE_COUNT + n);
    if (aggregates != count) {
        if (sizeof(*program->physical_aggregates) > SIZE_MAX / count)
            return rbc_lir_error(diagnostic, XR_RBC_COMPILE_LIMIT,
                "physical type mapping exceeds address space", (XrLirSource){0});
        program->physical_aggregates = xr_malloc((size_t)count * sizeof(*program->physical_aggregates));
        if (!program->physical_aggregates)
            return rbc_lir_error(diagnostic, XR_RBC_COMPILE_OUT_OF_MEMORY,
                "cannot receive physical type mapping", (XrLirSource){0});
        uint32_t index = 0;
        for (uint32_t n = 0; n < count; ++n)
            program->physical_aggregates[n] = rbc_lir_aggregate_type(input, XR_LIR_TYPE_COUNT + n) ? index++ : UINT32_MAX;
    }
    if (!aggregates) return XR_RBC_COMPILE_OK;
    if (sizeof(XrPodType) > SIZE_MAX / aggregates)
        return rbc_lir_error(diagnostic, XR_RBC_COMPILE_LIMIT,
            "physical type projection exceeds address space", (XrLirSource){0});
    XrPodType *types = xr_malloc((size_t)aggregates * sizeof(*types));
    if (!types)
        return rbc_lir_error(diagnostic, XR_RBC_COMPILE_OUT_OF_MEMORY,
            "cannot receive physical aggregate types", (XrLirSource){0});
    program->module.aggregate_types = types;
    program->module.aggregate_type_count = aggregates;
    for (uint32_t n = 0; n < count; ++n) {
        uint32_t ordinal = program->physical_aggregates ? program->physical_aggregates[n] : n;
        if (ordinal == UINT32_MAX) continue;
        if (xr_lir_pod_type(input, XR_LIR_TYPE_COUNT + n, &types[ordinal]) != XR_LIR_OK)
            return rbc_lir_error(diagnostic, XR_RBC_COMPILE_UNSUPPORTED,
                "physical aggregate type has no bytecode projection", (XrLirSource){0});
        if (program->physical_aggregates && types[ordinal].kind == XR_POD_NULLABLE &&
            types[ordinal].element >= XR_POD_SCALAR_COUNT) {
            uint32_t child = types[ordinal].element - XR_POD_SCALAR_COUNT;
            if (child >= count || program->physical_aggregates[child] == UINT32_MAX)
                return rbc_lir_error(diagnostic, XR_RBC_COMPILE_INVALID,
                    "aggregate dependency is not an inline value", (XrLirSource){0});
            types[ordinal].element = XR_POD_SCALAR_COUNT + program->physical_aggregates[child];
        }
        if (!xr_rbc_aggregate_type_valid(&program->module, ordinal))
            return rbc_lir_error(diagnostic, XR_RBC_COMPILE_INVALID,
                "physical aggregate descriptor differs from its owned layout", (XrLirSource){0});
        XrRbcAggregateLayout layout;
        if (!xr_rbc_aggregate_layout(types[ordinal], &layout))
            return rbc_lir_error(diagnostic, XR_RBC_COMPILE_UNSUPPORTED,
                "physical aggregate layout has no bytecode projection", (XrLirSource){0});
    }
    return XR_RBC_COMPILE_OK;
}

#include "xrbc_lir_callable_types.inc.c"

typedef struct RbcLirCompileSelection {
    const XrLirFunction *actions;
    uint32_t action_count, *action_entries;
    const XrRbcLirPackageI64Provider *provider;
    XrLirTestDeadlines deadlines;
} RbcLirCompileSelection;

static XrRbcCompileStatus rbc_compile_module(const XrLirModule *input, XrLirFunction entry,
    RbcLirCompileSelection selection,
    XrRbcProgram **output, XrRbcCompileDiagnostic *d) {
    const XrLirFunction *actions = selection.actions;
    uint32_t action_count = selection.action_count, *action_entries = selection.action_entries;
    RbcValuePreparation preparation = {0};
    *d = (XrRbcCompileDiagnostic) {0};
    XrLirFunctionView root;
    if (!output || *output || entry.module != input ||
        xr_lir_function_view(input, entry, &root) != XR_LIR_OK || root.cleanup_owner ||
        input->functions[entry.id - 1].task_parameter_errors ||
        input->functions[entry.id - 1].test_error_boundary || input->functions[entry.id - 1].test_deadline_guarded)
        return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "invalid module, root or output",
            (XrLirSource) {0});
    bool verify = selection.deadlines.count != 0;
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    verify = true;
#endif
    if (verify) {
        XrLirDiagnostic invalid;
        XrLirStatus verified = xr_lir_verify(input, &invalid);
        if (verified != XR_LIR_OK) {
            d->function = invalid.function;
            d->block = invalid.block;
            d->instruction = invalid.instruction;
            return rbc_lir_error(d, verified == XR_LIR_OUT_OF_MEMORY ?
                XR_RBC_COMPILE_OUT_OF_MEMORY : XR_RBC_COMPILE_INVALID, invalid.message, invalid.source);
        }
    }
    for (uint32_t i = 0; i < selection.deadlines.count; ++i)
        if (!xr_lir_test_deadline_root_guarded(input, selection.deadlines.items[i].function))
            return rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED, "deadline requires a guarded test-only root", (XrLirSource){0});
    XrLirFunction startup;
    uint32_t startup_modules;
    if (xr_lir_startup_entry(input, &startup, &startup_modules) != XR_LIR_OK)
        return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "invalid startup entry", (XrLirSource){0});
    if (root.error)
        return rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
            "execution entry cannot return a typed error", (XrLirSource) {0});
    if (!lir_module_has_builtin_abi(input))
        return rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
            "constructed physical types have no bytecode implementation", (XrLirSource) {0});
    for (uint32_t i = 0; i < root.parameter_count; ++i)
        if (root.parameter_types[i] == XR_LIR_U32)
            return rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
                "execution entry cannot receive a raw U32 argument", (XrLirSource) {0});
        else if (root.parameter_types[i] >= XR_LIR_TYPE_COUNT ||
            root.parameter_types[i] == XR_LIR_I64_CELL || root.parameter_types[i] == XR_LIR_I64_REF || root.parameter_types[i] == XR_LIR_STRING_CELL ||
            root.parameter_types[i] == XR_LIR_SET_I64 || root.parameter_types[i] == XR_LIR_SET_I64_CELL || root.parameter_types[i] == XR_LIR_SET_I64_REF ||
            root.parameter_types[i] == XR_LIR_MAP_STRING_I64 || root.parameter_types[i] == XR_LIR_MAP_STRING_I64_CELL || root.parameter_types[i] == XR_LIR_MAP_STRING_I64_REF || root.parameter_types[i] == XR_LIR_STRING || root.parameter_types[i]==XR_LIR_ARRAY ||
            root.parameter_types[i]==XR_LIR_ARRAY_CELL || root.parameter_types[i]==XR_LIR_ARRAY_REF ||
            root.parameter_types[i]==XR_LIR_STRING_REF)
            return rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
                "execution entry cannot borrow a cell argument or String value", (XrLirSource) {0});
    size_t all = xr_lir_function_count(input);
    if (all > SIZE_MAX / sizeof(uint32_t))
        return rbc_lir_error(d, XR_RBC_COMPILE_LIMIT, "function table exceeds address space",
            (XrLirSource) {0});
    if (action_count && (root.result != XR_LIR_UNIT || action_count > all))
        return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "invalid test session initializer or roles",
            (XrLirSource){0});
    for (uint32_t i = 0; i < action_count; ++i) {
        XrLirFunctionView action;
        if (actions[i].id == entry.id || xr_lir_function_view(input, actions[i], &action) != XR_LIR_OK ||
            action.kind != XR_LIR_FUNCTION_DEFINITION || action.cleanup_owner ||
            action.initializer_module || action.error || action.result != XR_LIR_UNIT ||
            (action.parameter_count &&
                (action.parameter_count != 1 || action.parameter_types[0] != XR_LIR_STATE)))
            return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "invalid test session action",
                (XrLirSource){0});
    }
    XrLirArrayShape root_array = {0};
    bool inline_array_result = root.result == XR_LIR_ARRAY &&
        xr_lir_array_result_view(input, entry, &root_array) == XR_LIR_OK &&
        xr_lir_inline_array_ordinal(input, root_array.element);
    const XrLirRecordField *json_fields = NULL;
    const XrLirSumVariant *json_variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    bool json_result = xr_lir_json_scalar_type(input, root.result) &&
        xr_lir_sum_variants(input, root.result, &json_fields, &field_count, &json_variants, &variant_count) &&
        variant_count == XR_XIR_JSON_ARM_COUNT;
    if (inline_array_result || (!json_result && rbc_lir_inline_type(input,root.result) &&
        xr_lir_boxed_type(input,root.result)) ||
        rbc_lir_slice_type(input,root.result))
        return rbc_lir_error(d,XR_RBC_COMPILE_UNSUPPORTED,"inline value results require an internal typed caller",(XrLirSource){0});
    uint32_t *ids = xr_malloc(all * sizeof(*ids));
    uint32_t *mapping = xr_calloc(all, sizeof(*mapping));
    XrRbcProgram *p = xr_calloc(1, sizeof(*p));
    XrRbcCompileStatus status = XR_RBC_COMPILE_OUT_OF_MEMORY;
    if (!ids || !mapping || !p) {
        rbc_lir_error(d, status, "cannot allocate compilation state", (XrLirSource) {0});
        goto done;
    }
    uint32_t count = 1;
    ids[0] = entry.id;
    mapping[entry.id - 1] = 1;
    for (uint32_t i = 0; i < action_count; ++i) {
        uint32_t id = actions[i].id;
        if (!mapping[id - 1]) {
            mapping[id - 1] = count + 1;
            ids[count++] = id;
        }
        action_entries[i] = mapping[id - 1] - 1;
    }
    status = rbc_lir_bind_package(input, selection.provider, mapping, p, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    if (!rbc_lir_closure(input, ids, mapping, &count, d)) {
        status = d->status;
        goto done;
    }
    p->module.root_roams = rbc_lir_root_roams(input, ids, count);
    bool boxed = false;
    for (uint32_t f = 0; f < count; ++f) {
        XrLirFunction function = {input,ids[f]}; XrLirFunctionView view;
        xr_lir_function_view(input,function,&view);
        p->module.recovers |= view.recovered;
        boxed |= view.result == XR_LIR_VIEW_FRAME || view.result == XR_LIR_VIEW_CELL || view.result == XR_LIR_SLICE_I64;
        for (uint32_t parameter = 0; parameter < view.parameter_count; ++parameter)
            boxed |= view.parameter_types[parameter] == XR_LIR_VIEW_FRAME || view.parameter_types[parameter] == XR_LIR_VIEW_CELL ||
                view.parameter_types[parameter] == XR_LIR_SLICE_I64;
        for (size_t index = 1; index <= view.value_count; ++index) {
            XrLirType type; xr_lir_value_type(input,(XrLirValue){input,function.id,(uint32_t)index},&type);
            boxed |= type == XR_LIR_VIEW_FRAME || type == XR_LIR_VIEW_CELL || type == XR_LIR_SLICE_I64;
        }
    }
    if (boxed) {
        status = rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
            "retired View execution plans are not available", (XrLirSource){0});
        goto done;
    }
    status = rbc_lir_prepare_values(input, entry, ids, count, p, &preparation, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    status = rbc_lir_map_literals(input, p, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    status = rbc_lir_aggregate_types(input, p, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    status = rbc_lir_callable_types(input, ids, count, p, preparation.layouts, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    if (root.parameter_count && root.parameter_types[root.parameter_count - 1] == XR_LIR_STATE &&
        !p->module.state_spec) {
        status = rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED,
            "only the designated entry receives module state", (XrLirSource){0});
        goto done;
    }
    status = rbc_lir_callable_parameters(input, ids, count, p, preparation.layouts, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    for (uint32_t f = 0; p->module.callable_type_count && f < count; ++f) {
        XrLirFunctionView view;
        xr_lir_function_view(input, (XrLirFunction){input, ids[f]}, &view);
        if (!rbc_lir_callable_type(input, view.result)) continue;
        if (!p->module.callable_results) {
            p->module.callable_results = xr_calloc(count, sizeof(*p->module.callable_results));
            if (!p->module.callable_results) {
                d->function=ids[f]; d->block=d->instruction=0;
                status = rbc_lir_error(d,XR_RBC_COMPILE_OUT_OF_MEMORY,
                    "cannot own callable result directory",(XrLirSource){0});
                goto done;
            }
            p->module.callable_result_count = count;
        }
        ((uint32_t *)p->module.callable_results)[f] = p->physical_callables[view.result - XR_LIR_TYPE_COUNT] + 1;
    }
    status = rbc_lir_locations(input, ids, count, p, d);
    if (status != XR_RBC_COMPILE_OK) goto done;
    bool has_native = false, track_live_values = false;
    for (size_t i = 0; i < all; ++i) {
        if (!rbc_lir_native(mapping[i])) continue;
        has_native = true;
        if (xr_rbc_native_tracks_values((XrRbcNativeKind)(mapping[i] - RBC_LIR_NATIVE_BASE))) {
            track_live_values = true;
            break;
        }
    }
    if (has_native) {
        for (uint32_t index = 0; index < XR_RBC_NATIVE_COUNT; ++index) {
            XrRbcNativeKind kind = (XrRbcNativeKind)index;
            if (xr_rbc_native_shape(kind).window_inputs &&
                (track_live_values || !xr_rbc_native_tracks_values(kind)))
                p->natives[p->module.native_count++] = kind;
        }
        p->module.natives = p->natives;
    }
    status = XR_RBC_COMPILE_OUT_OF_MEMORY;
    XrRbcFunction *functions = xr_calloc(count, sizeof(*functions));
    if (!functions) {
        rbc_lir_error(d, status, "cannot allocate executable functions", (XrLirSource) {0});
        goto done;
    }
    p->module.functions = functions;
    p->module.function_count = count;
    status=rbc_lir_callable_entries(input,ids,mapping,p,preparation.layouts,d);
    if (status!=XR_RBC_COMPILE_OK) goto done;
    status = rbc_lir_value_homes(input, ids, p, &preparation, d);
    if (status == XR_RBC_COMPILE_OK)
        status = rbc_lir_build(input, ids, mapping, p, preparation.layouts, selection.deadlines, d);
    if (status == XR_RBC_COMPILE_OK) {
        if (!rbc_lir_seal(p, startup.id == entry.id, actions, action_entries, action_count, selection.deadlines)) {
            status = rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY,
                "cannot own the immutable code image", (XrLirSource){0});
            goto done;
        }
        XrRbcStatus admitted = xr_rbc_module_admit(&p->module, p->locations);
        if (admitted != XR_RBC_OK) {
            status = admitted == XR_RBC_OUT_OF_MEMORY ? XR_RBC_COMPILE_OUT_OF_MEMORY :
                XR_RBC_COMPILE_UNSUPPORTED;
            rbc_lir_error(d, status, "register program does not satisfy runtime admission",
                (XrLirSource) {0});
            goto done;
        }
        *output = p;
        p = NULL;
        *d = (XrRbcCompileDiagnostic) {0};
    }
done:
    rbc_value_preparation_clear(&preparation);
    xr_rbc_program_destroy(p);
    xr_free(mapping);
    xr_free(ids);
    return status;
}

/* Instruction failures carry their own source. A refusal of a whole function
 * (its layout, signature or register budget) or of the module has none, so it
 * is reported at the first located instruction of the refused function, or of
 * the entry when no function was selected yet. Status and message are kept. */
static XrRbcCompileStatus rbc_compile(const XrLirModule *input, XrLirFunction entry,
    RbcLirCompileSelection selection,
    XrRbcProgram **output, XrRbcCompileDiagnostic *diagnostic) {
    XrRbcCompileDiagnostic local = {0};
    XrRbcCompileDiagnostic *d = diagnostic ? diagnostic : &local;
    XrRbcCompileStatus status =
        rbc_compile_module(input, entry, selection, output, d);
    if (status == XR_RBC_COMPILE_OK || d->line || !input || entry.module != input) return status;
    XrLirFunction refused = d->function ? (XrLirFunction){input, d->function} : entry;
    XrLirFunctionView view;
    if (xr_lir_function_view(input, refused, &view) != XR_LIR_OK) {
        refused = entry;
        if (xr_lir_function_view(input, refused, &view) != XR_LIR_OK) return status;
    }
    XrRbcCompileDiagnostic located = *d;
    XrLirSource source = rbc_lir_value_source(input, refused, &view, 0, &located);
    if (!source.path_length || !source.line) return status;
    d->function = refused.id;
    d->block = located.block;
    d->instruction = located.instruction;
    d->line = source.line;
    d->column = source.column;
    size_t length = source.path_length < sizeof(d->path) ? source.path_length : sizeof(d->path) - 1;
    memcpy(d->path, source.path, length);
    d->path[length] = 0;
    return status;
}

XR_FUNC XrRbcCompileStatus xr_rbc_compile(const XrLirModule *input, XrLirFunction entry,
    XrRbcProgram **output, XrRbcCompileDiagnostic *diagnostic) {
    return rbc_compile(input, entry, (RbcLirCompileSelection){0}, output, diagnostic);
}

XR_FUNC XrRbcCompileStatus xr_rbc_compile_with_package_i64(const XrLirModule *input, XrLirFunction entry,
    const XrRbcLirPackageI64Provider *provider, XrRbcProgram **output, XrRbcCompileDiagnostic *diagnostic) {
    return rbc_compile(input, entry, (RbcLirCompileSelection){.provider = provider}, output, diagnostic);
}

struct XrRbcTestSession {
    XrtTestSession *owner;
    XrRbcProgram *program;
    XrRbcExecution *pending;
    XrtMetadataCloser close_metadata;
    uint32_t *entries;
    uint32_t count;
    uint32_t *deadline_milliseconds;
};

static XrRbcCompileStatus rbc_test_session_compile(const XrLirModule *input,
    XrLirFunction initializer, const XrLirFunction *actions, uint32_t count, XrtMetadataCloser close_metadata,
    XrLirTestDeadlines deadlines, XrRbcTestSession **output, XrRbcCompileDiagnostic *diagnostic) {
    XrRbcCompileDiagnostic local = {0};
    XrRbcCompileDiagnostic *d = diagnostic ? diagnostic : &local;
    *d = (XrRbcCompileDiagnostic){0};
    if (!output || *output || !close_metadata || !actions || !count || deadlines.count > count ||
        count > xr_lir_function_count(input) ||
        sizeof(uint32_t) > SIZE_MAX / count)
        return rbc_lir_error(d, XR_RBC_COMPILE_INVALID, "invalid test session output or roles",
            (XrLirSource){0});
    XrRbcTestSession *session = xr_calloc(1, sizeof(*session));
    if (!session)
        return rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate test session", (XrLirSource){0});
    session->close_metadata = close_metadata;
    session->entries = xr_malloc((size_t)count * sizeof(*session->entries));
    if (deadlines.count)
        session->deadline_milliseconds = xr_calloc(count, sizeof(*session->deadline_milliseconds));
    RbcLirCompileSelection selection = {.actions=actions, .action_count=count, .action_entries=session->entries,
        .deadlines=deadlines};
    XrRbcCompileStatus status = session->entries && (!deadlines.count || session->deadline_milliseconds)
        ? rbc_compile(input, initializer, selection, &session->program, d)
        : rbc_lir_error(d, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate test session roles", (XrLirSource){0});
    if (status == XR_RBC_COMPILE_OK && xr_rbc_program_receives_text_result(session->program))
        status = rbc_lir_error(d, XR_RBC_COMPILE_UNSUPPORTED, "test session requires synchronous actions without host text receiving",
            (XrLirSource){0});
    if (status == XR_RBC_COMPILE_OK) {
        const XrRbcModule *module = &session->program->module;
        XrRbcCodeLease code = module->code_lease;
        XrtManagedStatus created = xrt_test_session_create(module->state_spec,
            (XrtManagedLease){code.owner, code.retain, code.release},
            xr_rbc_module_tracks_live_values(module), &session->owner);
        if (created != XRT_MANAGED_OK)
            status = rbc_lir_error(d, created == XRT_MANAGED_OOM ? XR_RBC_COMPILE_OUT_OF_MEMORY : XR_RBC_COMPILE_INVALID,
                "cannot create test session State", (XrLirSource){0});
    }
    if (status != XR_RBC_COMPILE_OK) {
        xr_rbc_test_session_free(&session);
        return status;
    }
    session->count = count;
    for (uint32_t i = 0; i < deadlines.count; ++i)
        session->deadline_milliseconds[deadlines.items[i].action - 1] = deadlines.items[i].milliseconds;
    *output = session;
    return XR_RBC_COMPILE_OK;
}

XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile_with_metadata_close(const XrLirModule *input,
    XrLirFunction initializer, const XrLirFunction *actions, uint32_t count, XrtMetadataCloser close_metadata,
    XrRbcTestSession **output, XrRbcCompileDiagnostic *diagnostic) {
    return rbc_test_session_compile(input, initializer, actions, count, close_metadata,
        (XrLirTestDeadlines){0}, output, diagnostic);
}

XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile(const XrLirModule *input, XrLirFunction initializer,
    const XrLirFunction *actions, uint32_t count, XrRbcTestSession **output, XrRbcCompileDiagnostic *diagnostic) {
    return xr_rbc_test_session_compile_with_metadata_close(input, initializer, actions, count,
        xr_os_io_file_metadata_close, output, diagnostic);
}

XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile_with_deadline(const XrLirTestPlan *plan, uint32_t ordinal,
    const XrLirFunction *actions, uint32_t count, uint32_t milliseconds, XrRbcTestSession **output,
    XrRbcCompileDiagnostic *diagnostic) {
    XrRbcCompileDiagnostic local = {0};
    if (!diagnostic) diagnostic = &local;
    *diagnostic = (XrRbcCompileDiagnostic){0};
    XrLirTestDeadline deadline;
    const char *error = xr_lir_test_plan_select_deadline(plan, ordinal, actions, count, milliseconds, &deadline);
    if (error) return rbc_lir_error(diagnostic, XR_RBC_COMPILE_INVALID, error, (XrLirSource){0});
    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    return rbc_test_session_compile(initializer.module, initializer, actions, count, xr_os_io_file_metadata_close,
        (XrLirTestDeadlines){&deadline, 1}, output, diagnostic);
}

XR_FUNC XrRbcCompileStatus xr_rbc_test_session_compile_plan(const XrLirTestPlan *plan,
    const XrLirFunction *actions, uint32_t count, XrRbcTestSession **output, XrRbcCompileDiagnostic *diagnostic) {
    XrRbcCompileDiagnostic local = {0};
    if (!diagnostic) diagnostic = &local;
    *diagnostic = (XrRbcCompileDiagnostic){0};
    XrLirFunction initializer = xr_lir_test_plan_initializer(plan);
    uint32_t timed = xr_lir_test_plan_deadline_count(plan);
    if (!plan || timed > count)
        return rbc_lir_error(diagnostic, XR_RBC_COMPILE_INVALID, "invalid test role plan", (XrLirSource){0});
    if (!timed)
        return xr_rbc_test_session_compile(initializer.module, initializer, actions, count, output, diagnostic);
    XrLirTestDeadline *items = xr_calloc(timed, sizeof(*items));
    if (!items)
        return rbc_lir_error(diagnostic, XR_RBC_COMPILE_OUT_OF_MEMORY, "cannot allocate test deadlines", (XrLirSource){0});
    const char *error = xr_lir_test_plan_select_deadlines(plan, actions, count, items, timed);
    XrRbcCompileStatus status = error
        ? rbc_lir_error(diagnostic, XR_RBC_COMPILE_INVALID, error, (XrLirSource){0})
        : rbc_test_session_compile(initializer.module, initializer, actions, count, xr_os_io_file_metadata_close,
            (XrLirTestDeadlines){items, timed}, output, diagnostic);
    xr_free(items);
    return status;
}

typedef struct RbcTestAction {
    XrRbcTestSession *session;
    XrRbcStatus status;
    uint32_t action;
    XrRbcOutcome **output;
    const XrtTestRetirementHook *hook;
    const XrtHostExecutionControl *control;
    XrRbcTestActionStage stage;
} RbcTestAction;

static XrtExecutionStatus rbc_test_step(void *context, XrtModuleLayout *layout, XrtModuleState *state, bool initialize) {
    RbcTestAction *action = context;
    XrRbcTestSession *session = action->session;
    const XrRbcProgram *program = session->program;
    action->stage = initialize ? XR_RBC_TEST_ACTION_INITIALIZATION : XR_RBC_TEST_ACTION_PREPARE;
    XrOsIoStatus closed = xr_rbc_test_action_free(&session->pending, session->close_metadata);
    if (closed != XR_OS_IO_OK) {
        action->status = xr_rbc_test_close_failure(closed, program->locations, action->output);
        return XRT_EXECUTION_FAILURE;
    }
    uint32_t entry = initialize ? 0 : session->entries[action->action];
    action->status = xr_rbc_module_prepare_test_action(&program->module, entry,
        program->locations, layout, state, xrt_test_session_monitoring_billing(session->owner), &session->pending);
    if (action->status != XR_RBC_OK) return XRT_EXECUTION_FAILURE;
    if (!initialize) action->stage = XR_RBC_TEST_ACTION_INVOKE;
    XrtTestActionBudget budget = {0};
    if (!initialize && session->deadline_milliseconds)
        budget.milliseconds = session->deadline_milliseconds[action->action];
    XrRbcOutcome *outcome = xr_rbc_execution_run_test_action(session->pending,
        initialize ? NULL : action->hook, session->close_metadata, initialize ? NULL : action->control, budget);
    action->status = xr_rbc_outcome_status(outcome);
    /* The bound action already tried closing its own handles. Keep a failed
     * drain in this owner for the next request, before any guest dispatch. */
    if (xr_rbc_execution_root_retired(session->pending))
        xr_rbc_test_action_free(&session->pending, session->close_metadata);
    if (!initialize || action->status != XR_RBC_OK)
        *action->output = outcome;
    else
        xr_rbc_outcome_free(&outcome);
    return action->status == XR_RBC_OK ? XRT_EXECUTION_COMPLETED : XRT_EXECUTION_FAILURE;
}

static XrRbcStatus rbc_test_session_run(XrRbcTestSession *session, uint32_t action,
    const XrtTestRetirementHook *hook, const XrtHostExecutionControl *control,
    XrRbcOutcome **output, XrRbcTestActionStage *stage) {
    if (stage) *stage = XR_RBC_TEST_ACTION_REJECTED;
    if (!session || action >= session->count || !output || *output ||
        (control && !control->current)) return XR_RBC_INVALID;
    RbcTestAction request = {session, XR_RBC_INVALID, action, output, hook, control, XR_RBC_TEST_ACTION_REJECTED};
    xrt_test_session_run(session->owner, rbc_test_step, &request);
    if (stage) *stage = request.stage;
    return request.status;
}

XR_FUNC XrRbcStatus xr_rbc_test_session_run(XrRbcTestSession *session, uint32_t action, XrRbcOutcome **output) {
    return rbc_test_session_run(session, action, NULL, NULL, output, NULL);
}

XR_FUNC XrRbcStatus xr_rbc_test_session_run_with_retirement_hook(XrRbcTestSession *session, uint32_t action,
    const XrtTestRetirementHook *hook, XrRbcOutcome **output) {
    return rbc_test_session_run(session, action, hook, NULL, output, NULL);
}

XR_FUNC XrRbcStatus xr_rbc_test_session_run_detailed(XrRbcTestSession *session, uint32_t action,
    XrRbcOutcome **output, XrRbcTestActionStage *stage) {
    return xr_rbc_test_session_run_controlled(session, action, NULL, output, stage);
}

XR_FUNC XrRbcStatus xr_rbc_test_session_run_controlled(XrRbcTestSession *session, uint32_t action,
    const XrtHostExecutionControl *control, XrRbcOutcome **output, XrRbcTestActionStage *stage) {
    return rbc_test_session_run(session, action, NULL, control, output, stage);
}

XR_FUNC XrOsIoStatus xr_rbc_test_session_free(XrRbcTestSession **owner) {
    if (!owner || !*owner) return XR_OS_IO_OK;
    XrRbcTestSession *session = *owner;
    if (xrt_test_session_active(session->owner)) return XR_OS_IO_BAD_ARGUMENT;
    XrOsIoStatus status = xr_rbc_test_action_free(&session->pending, session->close_metadata);
    if (status == XR_OS_IO_OK) status = xrt_test_session_free(&session->owner);
    if (status != XR_OS_IO_OK) return status;
    *owner = NULL;
    xr_rbc_program_destroy(session->program);
    xr_free(session->entries);
    xr_free(session->deadline_milliseconds);
    xr_free(session);
    return XR_OS_IO_OK;
}

XR_FUNC XrRbcStatus xr_rbc_program_prepare(const XrRbcProgram *p, const uint64_t *arguments,
    size_t count, XrRbcExecution **output) {
    if (!output || *output || !p || count != p->parameter_count || (count && !arguments))
        return XR_RBC_INVALID;
    for (size_t i = 0; i < count; ++i) {
        XrLirType type = p->parameters[i];
        uint64_t bits = arguments[i];
        if ((type == XR_LIR_I1 && bits > 1) || (type == XR_LIR_U8 && bits > UINT8_MAX) ||
            (type == XR_LIR_U16 && bits > UINT16_MAX) ||
            (type == XR_LIR_F32 && !lir_f32_bits_valid(bits)) ||
            (type == XR_LIR_RUNE && !xr_text_rune_is_scalar(bits)))
            return XR_RBC_INVALID;
    }
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrRbcStatus status = xr_rbc_module_admit(&p->module, p->locations);
    if (status != XR_RBC_OK) return status;
#endif
    return xr_rbc_module_prepare_admitted(&p->module, 0, arguments, count, p->locations, output);
}

XR_FUNC bool xr_rbc_program_receives_text_result(const XrRbcProgram *program) {
    if (!program) return false;
    /* Compilation may already have published the value code into the borrowed
     * module view; preparation moves it again, so both owners are accepted. */
    const XrRbcValueCode *const *codes = program->value_codes ?
        (const XrRbcValueCode *const *)program->value_codes : program->module.borrowed_value_codes;
    const size_t count = program->value_codes ? program->module.function_count :
        program->module.borrowed_value_code_count;
    if (!codes) return false;
    for (size_t f = 0; f < count; ++f) {
        const XrRbcValueCode *code = codes[f];
        if (!code || !code->accesses) continue;
        for (size_t a = 0; a < code->access_count; ++a)
            if (code->accesses[a].operation == XR_RBC_VALUE_HOST_TEXT_RESULT) return true;
    }
    return false;
}
XR_FUNC const XrRbcModule *xr_rbc_program_view(const XrRbcProgram *program) {
    return program ? &program->module : NULL;
}

XR_FUNC XrtLocationOwner *xr_rbc_program_locations(const XrRbcProgram *program) {
    return program ? program->locations : NULL;
}
