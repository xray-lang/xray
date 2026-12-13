/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir.c - Owned scalar SSA construction and immutable queries
 *
 * KEY CONCEPT:
 *   Vectors own their elements and refer to each other by stable indices.
 *   A failed build can only be destroyed, never published for execution.
 */
#include "xlir_internal.h"
#include "xray_native_array_slice.h"
#include "xlir_verify.h"
#include "../base/xchecks.h"
#include "../base/xmalloc.h"
#include "../base/xplatform.h"
#include "../base/xhash.h"
#include <string.h>

static void lir_status_diagnostic(XrLirDiagnostic *diagnostic, XrLirStatus status) {
    memset(diagnostic, 0, sizeof(*diagnostic));
    diagnostic->status = status;
    const char *message = "LIR construction failed";
    if (status == XR_LIR_OUT_OF_MEMORY)
        message = "LIR allocation failed";
    else if (status == XR_LIR_INVALID_ARGUMENT)
        message = "invalid LIR construction argument";
    else if (status == XR_LIR_INVALID_STATE)
        message = "LIR module or block is not writable";
    else if (status == XR_LIR_UNSUPPORTED)
        message = "LIR construction is unsupported";
    else if (status == XR_LIR_OK)
        message = "";
    snprintf(diagnostic->message, sizeof(diagnostic->message), "%s", message);
}

static XrLirStatus lir_fail(XrLirModule *m, XrLirStatus status) {
    if (m && !m->finished && m->failure == XR_LIR_OK) {
        m->failure = status;
        lir_status_diagnostic(&m->failure_diagnostic, status);
    }
    return status;
}

/* Failed instructions transfer their already copied path without allocating.
 * Published-instruction diagnostics instead borrow storage owned by the graph. */
static XrLirStatus lir_failure_details(XrLirModule *m, XrLirStatus status,
                                       const XrLirDiagnostic *diagnostic,
                                       XrLirInstructionData *pending) {
    lir_fail(m, status);
    if (diagnostic && diagnostic->message[0])
        m->failure_diagnostic = *diagnostic;
    m->failure_diagnostic.status = m->failure;
    if (pending && pending->view.source.path) {
        m->failure_path = (char *) pending->view.source.path;
        m->failure_diagnostic.source = pending->view.source;
        pending->view.source.path = NULL;
    }
    return m->failure;
}

static XrLirStatus lir_writable(XrLirModule *m) {
    if (!m)
        return XR_LIR_INVALID_ARGUMENT;
    if (m->finished)
        return XR_LIR_INVALID_STATE;
    return m->failure;
}

static void *lir_allocate(XrLirModule *m, size_t count, size_t size) {
    if (!count)
        return NULL;
    if (!size || count > SIZE_MAX / size) {
        lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        return NULL;
    }
    void *memory = xr_malloc(count * size);
    if (!memory)
        lir_fail(m, XR_LIR_OUT_OF_MEMORY);
    return memory;
}

/* Growth copies only initialized elements and publishes after allocation. */
static void *lir_reserve(XrLirModule *m, void *old, uint32_t used, uint32_t *capacity,
                         size_t size) {
    if (used < *capacity)
        return old;
    if (used == UINT32_MAX) {
        lir_fail(m, XR_LIR_UNSUPPORTED);
        return NULL;
    }
    uint32_t next = *capacity < 4 ? 4 : (*capacity > UINT32_MAX / 2 ? UINT32_MAX : *capacity * 2);
    void *memory = lir_allocate(m, next, size);
    if (!memory)
        return NULL;
    if (used)
        memcpy(memory, old, (size_t) used * size);
    xr_free(old);
    *capacity = next;
    return memory;
}

static void *lir_copy(XrLirModule *m, const void *source, size_t count, size_t size) {
    void *memory = lir_allocate(m, count, size);
    if (memory)
        memcpy(memory, source, count * size);
    return memory;
}

static bool lir_types_valid(const XrLirModule *m, const XrLirType *types, uint32_t count) {
    if (count && !types)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        if (types[i] == XR_LIR_TASK_GROUP || !xr_lir_internal_type_valid(m, types[i], false))
            return false;
    return true;
}

static XrLirFunctionData *lir_function(XrLirModule *m, XrLirFunction handle) {
    if (!m || handle.module != m || !handle.id || handle.id > m->function_count)
        return NULL;
    return &m->functions[handle.id - 1];
}

static XrLirFunctionData *lir_block_function(XrLirModule *m, XrLirBlock handle) {
    XrLirFunctionData *f = lir_function(m, (XrLirFunction) {handle.module, handle.function});
    if (!f || !handle.id || handle.id > f->block_count)
        return NULL;
    return f;
}

enum {LIR_LIBRARY_ARRAY=2, LIR_LIBRARY_DISPLAY=4, LIR_LIBRARY_STRING=8,
    LIR_LIBRARY_RANGE=16, LIR_LIBRARY_MAP=32, LIR_LIBRARY_SLICE=64, LIR_LIBRARY_STRICT_UTF8=128,
    LIR_LIBRARY_LOSSY_UTF8=256};
static XrLirStatus lir_library_catalog(XrLirModule *, uint32_t);
#include "xlir_types.inc.c"
#include "xlir_error_metadata.inc.c"
#include "xlir_state.inc.c"
#include "xlir_array.inc.c"
#include "xlir_slice.inc.c"
#include "xlir_display.inc.c"
#include "xlir_callable_target.inc.c"
#include "xlir_string.inc.c"
#include "xlir_range.inc.c"
#include "xlir_map.inc.c"
#include "xlir_map_literal.inc.c"
#include "xlir_library.inc.c"

static void lir_instruction_free(XrLirInstructionData *instruction) {
    xr_free((void *) instruction->view.operands);
    for (uint32_t i = 0; i < 2; ++i)
        xr_free((void *) instruction->view.edges[i].arguments);
    xr_free((void *) instruction->view.source.path);
}

static void lir_function_free(XrLirFunctionData *f) {
    for (uint32_t b = 0; b < f->block_count; ++b) {
        XrLirBlockData *block = &f->blocks[b];
        for (uint32_t i = 0; i < block->instruction_count; ++i)
            lir_instruction_free(&block->instructions[i]);
        xr_free(block->parameters);
        xr_free(block->instructions);
        if (block->cleanup) {
            xr_free(block->cleanup->captures);
            xr_free(block->cleanup);
        }
    }
    xr_free(f->blocks);
    xr_free(f->values);
    xr_free(f->name);
    xr_free(f->parameters);
    xr_free(f->parameter_types);
    xr_free(f->task_parameter_errors);
    xr_free(f->callable_parameters);
    xr_free(f->consumed_parameters);
    xr_lir_internal_block_multiplicity_free(f->block_multiplicity);
}

XR_FUNC void xr_lir_module_destroy(XrLirModule *m) {
    if (!m)
        return;
    xr_lir_callable_facts_destroy(m->callable_facts);
    xr_lir_slice_facts_destroy(m->slice_facts);
    for (uint32_t i = 0; i < m->function_count; ++i)
        lir_function_free(&m->functions[i]);
    for (uint32_t i = 0; i < m->intrinsic_count; ++i)
        xr_free((void *) m->intrinsics[i].parameters);
    for (uint32_t i = 0; m->array_intrinsics && i < m->intrinsic_count; ++i)
        xr_free((void *) m->array_intrinsics[i].parameter_elements);
    xr_free(m->array_intrinsics);
    for (uint32_t i = 0; i < m->literal_count; ++i) xr_free(m->literals[i].bytes);
    xr_free(m->literals);
    for(uint32_t n=0;n<m->map_literal_count;++n) {
        xr_free((void *)m->map_literals[n].path);xr_free((void *)m->map_literals[n].items);
    }
    xr_free(m->map_literals);
    xr_free(m->function_names);
    xr_free(m->functions);
    xr_free(m->intrinsics);
    for (uint32_t i = 0; i < m->type_count; ++i) {
        xr_free((void *)m->types[i].callable.parameters);
        xr_free((void *)m->types[i].record.module);
        xr_free((void *)m->types[i].record.name);
        xr_free((void *)m->types[i].record.arguments);
        xr_free(m->types[i].record_names);
        if (m->types[i].fields) {
            uint32_t field_count = m->types[i].shape.count;
            if (m->types[i].shape.kind == XR_LIR_TYPE_SUM) {
                field_count = 0;
                for (uint32_t v = 0; v < m->types[i].variant_count; ++v)
                    field_count += m->types[i].variants[v].field_count;
            }
            for (uint32_t f = 0; f < field_count; ++f) xr_free((void *)m->types[i].fields[f].name);
            xr_free((void *)m->types[i].fields);
        }
        for (uint32_t v = 0; v < m->types[i].variant_count; ++v)
            xr_free((void *)m->types[i].variants[v].name);
        xr_free((void *)m->types[i].variants);
    }
    xr_free(m->types);
    xr_free(m->type_index);
    xr_free(m->failure_path);
    lir_state_layout_free(&m->state_layout);
    xr_free(m);
}

static XrLirStatus lir_registry_copy(XrLirModule *m, const XrLirRegistry *registry) {
    if (!registry || !registry->count)
        return XR_LIR_OK;
    if (!registry->entries)
        return XR_LIR_INVALID_ARGUMENT;
    m->intrinsics = lir_allocate(m, registry->count, sizeof(*m->intrinsics));
    if (!m->intrinsics)
        return m->failure;
    memset(m->intrinsics, 0, (size_t) registry->count * sizeof(*m->intrinsics));
    m->intrinsic_count = registry->count;
    for (uint32_t i = 0; i < registry->count; ++i) {
        XrLirIntrinsic entry = registry->entries[i];
        if (!entry.id || !entry.scalar_sync ||
            !lir_types_valid(m, entry.parameters, entry.parameter_count) ||
            !xr_lir_internal_type_valid(m, entry.result, true) || entry.result == XR_LIR_I64_REF)
            return XR_LIR_UNSUPPORTED;
        if (entry.operation && !xr_lir_internal_slice_intrinsic_valid(m, &entry) &&
            !xr_lir_display_intrinsic_valid(&entry) && !xr_lir_string_intrinsic_valid(&entry) &&
            !xr_lir_range_intrinsic_valid(&entry) && !xr_lir_map_intrinsic_valid(m, &entry))
            return XR_LIR_UNSUPPORTED;
        if (!entry.operation && (xr_lir_internal_slice_type(m, entry.result) || entry.result == XR_LIR_MAP_STRING_I64_REF || entry.result == XR_LIR_STRING_REF || entry.result == XR_LIR_STATE || entry.result == XR_LIR_STATE_REF ||
            entry.result == XR_LIR_VIEW_FRAME || entry.result == XR_LIR_VIEW_CELL || entry.result == XR_LIR_SLICE_I64))
            return XR_LIR_UNSUPPORTED;
        for (uint32_t p = 0; p < entry.parameter_count; ++p)
            if (entry.parameters[p] == XR_LIR_I64_REF || (!entry.operation && (xr_lir_internal_slice_type(m, entry.parameters[p]) || entry.parameters[p] == XR_LIR_MAP_STRING_I64_REF || entry.parameters[p] == XR_LIR_STRING_REF || entry.parameters[p] == XR_LIR_STATE || entry.parameters[p] == XR_LIR_STATE_REF ||
                entry.parameters[p] == XR_LIR_VIEW_FRAME || entry.parameters[p] == XR_LIR_VIEW_CELL ||
                entry.parameters[p] == XR_LIR_SLICE_I64)))
                return XR_LIR_UNSUPPORTED;
        for (uint32_t j = 0; j < i; ++j)
            if (m->intrinsics[j].id == entry.id)
                return XR_LIR_INVALID_ARGUMENT;
        XrLirType *parameters =
            lir_copy(m, entry.parameters, entry.parameter_count, sizeof(*parameters));
        if (entry.parameter_count && !parameters)
            return m->failure;
        entry.parameters = parameters;
        m->intrinsics[i] = entry;
    }
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_registry(XrLirModule *m, const XrLirRegistry *registry) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (m->intrinsic_count || m->function_count) return lir_fail(m, XR_LIR_INVALID_STATE);
    status = lir_registry_copy(m, registry);
    return status == XR_LIR_OK ? status : lir_fail(m, status);
}

XR_FUNC XrLirStatus xr_lir_module_create(const XrLirRegistry *registry, XrLirModule **output) {
    if (!output || *output)
        return XR_LIR_INVALID_ARGUMENT;
    XrLirModule *m = xr_malloc(sizeof(*m));
    if (!m)
        return XR_LIR_OUT_OF_MEMORY;
    memset(m, 0, sizeof(*m));
    XrLirStatus status = lir_registry_copy(m, registry);
    if (status != XR_LIR_OK) {
        xr_lir_module_destroy(m);
        return status;
    }
    *output = m;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_add_literal(XrLirModule *m, const void *bytes, size_t length,
    XrLirLiteral *output) {
    if (!output || output->module || output->id || (length && !bytes) || length == SIZE_MAX)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    void *table = lir_reserve(m, m->literals, m->literal_count, &m->literal_capacity, sizeof(*m->literals));
    if (!table) return m->failure;
    m->literals = table;
    uint8_t *copy = lir_allocate(m, length + 1, 1);
    if (!copy) return m->failure;
    if (length) memcpy(copy, bytes, length);
    copy[length] = 0;
    m->literals[m->literal_count++] = (XrLirLiteralData){copy, length};
    *output = (XrLirLiteral){m, m->literal_count};
    return XR_LIR_OK;
}
XR_FUNC uint32_t xr_lir_literal_count(const XrLirModule *m) {
    return xr_lir_module_is_readable(m) ? m->literal_count : 0;
}
XR_FUNC XrLirStatus xr_lir_literal_at(const XrLirModule *m, uint32_t ordinal, XrLirLiteral *output) {
    if (output) *output = (XrLirLiteral){0};
    if (!output || !xr_lir_module_is_readable(m) || ordinal >= m->literal_count)
        return XR_LIR_INVALID_ARGUMENT;
    *output = (XrLirLiteral){m, ordinal + 1};return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_literal_view(const XrLirModule *m, XrLirLiteral literal,
    const uint8_t **bytes, size_t *length) {
    if (!bytes || !length || !xr_lir_module_is_readable(m) || literal.module != m ||
        !literal.id || literal.id > m->literal_count) return XR_LIR_INVALID_ARGUMENT;
    *bytes = m->literals[literal.id - 1].bytes;
    *length = m->literals[literal.id - 1].length;return XR_LIR_OK;
}

XR_FUNC bool xr_lir_math_lerp_external_signature(const char *name, size_t length,
    const XrLirType *parameters, uint32_t count, XrLirType result) {
    static const char symbol[] = "xray_stdlib_math_lerp";
    return name && length == sizeof(symbol) - 1 && !memcmp(name, symbol, sizeof(symbol) - 1) &&
        parameters && count == 3 && result == XR_LIR_F64 &&
        parameters[0] == XR_LIR_F64 && parameters[1] == XR_LIR_F64 && parameters[2] == XR_LIR_F64;
}

XR_FUNC XrLirMathExternal xr_lir_math_external(XrLirExternKind kind) {
    switch (kind) {
#define XR_MATH_LIR_SHAPE(tag, name, arity) \
    case XR_LIR_EXTERN_MATH_##tag: return (XrLirMathExternal){"xrt_f64_" #name, arity, XR_LIR_F64, XR_LIR_F64};
    XR_MATH_HOST_OPERATIONS(XR_MATH_LIR_SHAPE)
#undef XR_MATH_LIR_SHAPE
    case XR_LIR_EXTERN_MATH_RANDOM:
        return (XrLirMathExternal){"xrt_math_random", 0, XR_LIR_TYPE_INVALID, XR_LIR_F64};
    case XR_LIR_EXTERN_MATH_RANDOM_INT:
        return (XrLirMathExternal){"xrt_math_random_int", 2, XR_LIR_I64, XR_LIR_I64};
    default: return (XrLirMathExternal){0};
    }
}

XR_FUNC bool xr_lir_math_external_signature(XrLirMathExternal shape, const char *name, size_t length,
    const XrLirType *parameters, uint32_t count, XrLirType result) {
    if (!shape.name || !name || length != strlen(shape.name) || memcmp(name, shape.name, length) ||
        count != shape.parameter_count || result != shape.result_type || (count && !parameters))
        return false;
    for (uint32_t p = 0; p < count; ++p)
        if (parameters[p] != shape.parameter_type) return false;
    return true;
}

XR_FUNC XrLirHostExternal xr_lir_host_external(XrLirExternKind kind) {
    switch (kind) {
    case XR_LIR_EXTERN_CLOCK_REALTIME: return (XrLirHostExternal){"xrt_clock_realtime_nanos", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_CLOCK_CPU: return (XrLirHostExternal){"xrt_clock_process_cpu_nanos", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_CLOCK_MONOTONIC: return (XrLirHostExternal){"xrt_clock_monotonic_nanos", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_UTC_OFFSET_AT: return (XrLirHostExternal){"xrt_clock_utc_offset_at", XR_LIR_I64, 1};
    case XR_LIR_EXTERN_OS_CPU_COUNT: return (XrLirHostExternal){"xrt_os_cpu_count", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_OS_TOTAL_MEMORY: return (XrLirHostExternal){"xrt_os_total_memory", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_OS_FREE_MEMORY: return (XrLirHostExternal){"xrt_os_free_memory", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_OS_GETPID: return (XrLirHostExternal){"xrt_os_getpid", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_OS_PPID: return (XrLirHostExternal){"xrt_os_ppid", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_OS_UPTIME: return (XrLirHostExternal){"xrt_os_uptime", XR_LIR_F64, 0};
    case XR_LIR_EXTERN_RUNTIME_FINALIZER_COUNT: return (XrLirHostExternal){"xrt_runtime_finalizer_count", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_RUNTIME_LIVE_BYTES: return (XrLirHostExternal){"xrt_runtime_live_bytes", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS: return (XrLirHostExternal){"xrt_runtime_live_objects", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_RUNTIME_SHARED_BYTES: return (XrLirHostExternal){"xrt_runtime_shared_bytes", XR_LIR_I64, 0};
    case XR_LIR_EXTERN_SYS_THREAD_YIELD: return (XrLirHostExternal){"xrt_sys_thread_yield", XR_LIR_UNIT, 0};
    default: return (XrLirHostExternal){0};
    }
}

XR_FUNC bool xr_lir_host_external_signature(XrLirHostExternal shape, const char *name, size_t length,
    const XrLirType *parameters, uint32_t count, XrLirType result) {
    return shape.name && name && length == strlen(shape.name) && !memcmp(name, shape.name, length) &&
        count == shape.parameter_count && result == shape.result && (!count || (parameters && parameters[0] == XR_LIR_I64));
}

XR_FUNC bool xr_lir_internal_invoke_result_type(const XrLirModule *m, XrLirType type) {
    if (type == XR_LIR_RUNE || type == XR_LIR_STRING || type == XR_LIR_ARRAY || xr_lir_map_value_type(m, type) ||
        xr_lir_json_scalar_type(m, type) || xr_lir_invoke_owned_sum_type(m, type) ||
        (xr_lir_class_payload(m, type, NULL) && !xr_lir_class_storage(m, type))) return true;
    XrLirTypeView result = {0};
    if (xr_lir_type_view(m, type, &result) == XR_LIR_OK &&
        result.kind == XR_LIR_TYPE_RECORD && xr_lir_inline_aggregate_type(m, type)) return true;
    if (result.kind == XR_LIR_TYPE_TUPLE) {
        const XrLirRecordField *fields = NULL;
        uint32_t count = 0;
        if (xr_lir_aggregate_fields(m, type, &fields, &count) != XR_LIR_OK || !count) return false;
        for (uint32_t i = 0; i < count; ++i) {
            XrLirType element = fields[i].array_element;
            if (element) {
                if (fields[i].type != XR_LIR_ARRAY || !xr_lir_tuple_scalar_array_element(element)) return false;
            } else if (fields[i].type == XR_LIR_UNIT || lir_pod_scalar(fields[i].type) >= XR_POD_SCALAR_COUNT) {
                return false;
            }
        }
        return true;
    }
    /* A packed Nullable return needs a supported physical type at every level. */
    while (lir_pod_scalar(type) >= XR_POD_SCALAR_COUNT) {
        XrLirTypeView shape = {0};
        XrLirTypeLayout layout = {0};
        if (xr_lir_type_view(m, type, &shape) != XR_LIR_OK || shape.kind != XR_LIR_TYPE_NULLABLE ||
            shape.element >= type || xr_lir_type_layout(m, type, &layout) != XR_LIR_OK ||
            !layout.size)
            return false;
        if (layout.managed) return xr_lir_invoke_managed_nullable(m, type, shape.element) ||
            xr_lir_invoke_nominal_payload_type(m, shape.element);
        type = shape.element;
    }
    return true;
}

static bool lir_function_spec_valid(const XrLirModule *m, const XrLirFunctionSpec *spec) {
    if (!spec || !spec->name || !spec->name_length || spec->name_length == SIZE_MAX ||
        ((spec->package_main_only || spec->package_pinned || spec->package_blocks) &&
            (spec->kind != XR_LIR_FUNCTION_EXTERNAL || spec->extern_kind != XR_LIR_EXTERN_PACKAGE_C_I64)) ||
        (spec->package_main_only && spec->package_pinned) ||
        spec->task_name_offset > spec->name_length ||
        spec->task_name_length > spec->name_length - spec->task_name_offset ||
        memchr(spec->name, 0, spec->name_length) ||
        !lir_types_valid(m, spec->parameters, spec->parameter_count) ||
        !xr_lir_internal_type_valid(m, spec->result, true) || spec->result == XR_LIR_TASK_GROUP || spec->result == XR_LIR_I64_CELL || spec->result == XR_LIR_I64_REF ||
        spec->result == XR_LIR_STRING_REF || spec->result == XR_LIR_STRING_CELL || spec->result == XR_LIR_STATE ||
        spec->result == XR_LIR_STATE_REF || spec->result == XR_LIR_ARRAY_CELL ||
        spec->result == XR_LIR_ARRAY_REF || spec->result == XR_LIR_VIEW_FRAME ||
        xr_lir_class_ref_payload(m, spec->result) ||
        spec->result == XR_LIR_VIEW_CELL || xr_lir_map_local_cell(m, spec->result) ||
        spec->result == XR_LIR_MAP_STRING_I64_REF || spec->result==XR_LIR_SET_I64_CELL || spec->result==XR_LIR_SET_I64_REF)
        return false;
    XrLirRecordIdentity error = {0};
    if (spec->error && (spec->kind != XR_LIR_FUNCTION_DEFINITION || !xr_lir_internal_invoke_result_type(m, spec->result) ||
        !xr_lir_error_sum_identity(m,spec->error,&error))) return false;
    if (spec->initializer_module && (!spec->error || spec->result != XR_LIR_UNIT ||
        spec->parameter_count > 1 || (spec->parameter_count && spec->parameters[0] != XR_LIR_STATE)))
        return false;
    if (spec->cleanup_owner && (spec->cleanup_owner > m->function_count ||
        spec->kind != XR_LIR_FUNCTION_DEFINITION || spec->result != XR_LIR_UNIT ||
        spec->error || spec->initializer_module || spec->callable_parameter_count)) return false;
    if (!xr_lir_internal_callable_parameters_valid(m, spec->parameters, spec->parameter_count,
        spec->callable_parameters, spec->callable_parameter_count, true)) return false;
    if (!xr_lir_internal_task_parameters_valid(m, spec->parameters, spec->task_parameter_errors,
        spec->parameter_count, spec->kind == XR_LIR_FUNCTION_DEFINITION && !spec->error &&
            !spec->initializer_module && !spec->cleanup_owner && !spec->generator)) return false;
    if (spec->consumed_parameter_count && (!spec->consumed_parameters || spec->kind != XR_LIR_FUNCTION_DEFINITION ||
        spec->error || spec->initializer_module || spec->cleanup_owner)) return false;
    for (uint32_t i = 0; i < spec->consumed_parameter_count; ++i) {
        uint32_t p = spec->consumed_parameters[i];
        if (p >= spec->parameter_count || (i && p <= spec->consumed_parameters[i - 1]) ||
            !xr_lir_consumable_type(spec->parameters[p])) return false;
    }
    for (uint32_t p = 0; p < spec->parameter_count; ++p)
        if (spec->parameters[p] == XR_LIR_VIEW_FRAME || spec->parameters[p] == XR_LIR_STATE_REF ||
            spec->parameters[p] == XR_LIR_MAP_JSON_CELL ||
            (xr_lir_class_ref_payload(m, spec->parameters[p]) &&
                (spec->kind != XR_LIR_FUNCTION_DEFINITION || spec->error || spec->generator ||
                 spec->cleanup_owner || spec->initializer_module)) ||
            xr_lir_local_map_binding_payload(m, spec->parameters[p]) || (spec->parameters[p] == XR_LIR_STATE &&
            (spec->kind != XR_LIR_FUNCTION_DEFINITION || p != spec->parameter_count - 1))) return false;
    if (spec->kind == XR_LIR_FUNCTION_DEFINITION)
        return spec->extern_kind == XR_LIR_EXTERN_NONE;
    if (spec->kind != XR_LIR_FUNCTION_EXTERNAL) return false;
    if (spec->extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION)
        return xr_lir_assertion_entry_signature(spec->parameters, spec->parameter_count, spec->result);
    if (spec->extern_kind == XR_LIR_EXTERN_PACKAGE_C_I64)
        return spec->parameter_count == 1 && spec->parameters[0] == XR_LIR_I64 && spec->result == XR_LIR_I64;
    if (spec->extern_kind == XR_LIR_EXTERN_STDLIB_MATH_LERP)
        return xr_lir_math_lerp_external_signature(spec->name, spec->name_length,
            spec->parameters, spec->parameter_count, spec->result);
    XrLirMathExternal math = xr_lir_math_external(spec->extern_kind);
    if (math.name) return xr_lir_math_external_signature(math, spec->name, spec->name_length,
        spec->parameters, spec->parameter_count, spec->result);
    XrLirHostExternal host = xr_lir_host_external(spec->extern_kind);
    if (host.name) return xr_lir_host_external_signature(host, spec->name, spec->name_length,
        spec->parameters, spec->parameter_count, spec->result);
    return false;
}

static bool lir_signature_copy(XrLirModule *m, const XrLirFunctionSpec *spec,
                               XrLirFunctionData *f) {
    f->name = lir_allocate(m, spec->name_length + 1, 1);
    if (!f->name)
        return false;
    memcpy(f->name, spec->name, spec->name_length);
    f->name[spec->name_length] = 0;
    f->name_length = spec->name_length;
    f->task_name_offset = spec->task_name_offset;
    f->task_name_length = spec->task_name_length;
    f->parameter_count = spec->parameter_count;
    f->result = spec->result;
    f->error = spec->error;
    f->initializer_module = spec->initializer_module;
    f->cleanup_owner = spec->cleanup_owner;
    f->kind = spec->kind;
    f->extern_kind = spec->extern_kind;
    f->package_main_only = spec->package_main_only;
    f->package_pinned = spec->package_pinned;
    f->package_blocks = spec->package_blocks;
    f->generator = spec->generator;
    if (spec->consumed_parameter_count) {
        f->consumed_parameters = lir_copy(m, spec->consumed_parameters, spec->consumed_parameter_count,
            sizeof(*f->consumed_parameters));
        if (!f->consumed_parameters) return false;
        f->consumed_parameter_count = spec->consumed_parameter_count;
    }
    if (!f->parameter_count)
        return true;
    f->parameter_types =
        lir_copy(m, spec->parameters, f->parameter_count, sizeof(*f->parameter_types));
    if (spec->task_parameter_errors) {
        f->task_parameter_errors = lir_copy(m, spec->task_parameter_errors, f->parameter_count,
            sizeof(*f->task_parameter_errors));
        if (!f->task_parameter_errors) return false;
    }
    f->parameters = lir_allocate(m, f->parameter_count, sizeof(*f->parameters));
    f->values = lir_allocate(m, f->parameter_count, sizeof(*f->values));
    if (!f->parameter_types || !f->parameters || !f->values)
        return false;
    f->value_count = f->value_capacity = f->parameter_count;
    for (uint32_t i = 0; i < f->parameter_count; ++i) {
        f->parameters[i] = i + 1;
        f->values[i] = (XrLirValueData) {.type=f->parameter_types[i], .instruction=i, .parameter=true};
        XrLirCallableType callable;
        f->callable_parameter_count += f->parameter_types[i] >= XR_LIR_TYPE_COUNT &&
            xr_lir_callable_type_view(m, f->parameter_types[i], &callable) == XR_LIR_OK;
    }
    if (f->callable_parameter_count) {
        f->callable_parameters = lir_allocate(m, f->callable_parameter_count, sizeof(*f->callable_parameters));
        if (!f->callable_parameters) return false;
        if (spec->callable_parameters) memcpy(f->callable_parameters, spec->callable_parameters,
            (size_t)f->callable_parameter_count * sizeof(*f->callable_parameters));
        else {
            uint32_t next = 0;
            for (uint32_t p = 0; p < f->parameter_count; ++p) {
                XrLirCallableType callable;
                if (f->parameter_types[p] < XR_LIR_TYPE_COUNT ||
                    xr_lir_callable_type_view(m, f->parameter_types[p], &callable) != XR_LIR_OK) continue;
                f->callable_parameters[next++] = (XrLirFunctionCallableParameter){.parameter=p,
                    .contract={.type=f->parameter_types[p], .mode=XR_PARAM_READ}};
            }
        }
    }
    return true;
}

/* Only construction needs the name index. A nonzero slot is a function ID,
 * so growing the function vector never invalidates a probe. The table grows
 * at half occupancy and has no deletions. */
static size_t lir_function_name_slot(const XrLirModule *m, const uint32_t *ids, size_t capacity,
                                     const char *name, size_t length) {
    size_t slot = xr_hash_bytes(name, length) & (capacity - 1);
    while (ids[slot]) {
        const XrLirFunctionData *f = &m->functions[ids[slot] - 1];
        if (f->name_length == length && !memcmp(f->name, name, length)) break;
        slot = (slot + 1) & (capacity - 1);
    }
    return slot;
}

typedef struct LirNameInsertion {
    size_t slot, capacity;
    uint32_t *replacement;
} LirNameInsertion;

static XrLirStatus lir_function_name_prepare(XrLirModule *m, const XrLirFunctionSpec *spec,
                                             LirNameInsertion *pending) {
    if (!m->function_names) {
        for (uint32_t i = 0; i < m->function_count; ++i)
            if (m->functions[i].name_length == spec->name_length &&
                !memcmp(m->functions[i].name, spec->name, spec->name_length))
                return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        if (m->function_count < 16) return XR_LIR_OK;
    } else {
        pending->slot = lir_function_name_slot(m, m->function_names, m->function_name_capacity,
            spec->name, spec->name_length);
        if (m->function_names[pending->slot]) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        if (m->function_count < m->function_name_capacity / 2) return XR_LIR_OK;
    }
    /* Construction stops at the first failure and never deletes a name.
     * Growth therefore occurs at exactly 16, then at half of each new
     * power-of-two capacity, preserving the mask used for probing. */
    uint64_t next = (uint64_t)m->function_count * 4;
    if (next > SIZE_MAX / sizeof(*m->function_names)) return lir_fail(m, XR_LIR_UNSUPPORTED);
    size_t capacity = (size_t)next;
    uint32_t *ids = lir_allocate(m, capacity, sizeof(*ids));
    if (!ids) return m->failure;
    memset(ids, 0, capacity * sizeof(*ids));
    for (uint32_t i = 0; i < m->function_count; ++i) {
        const XrLirFunctionData *f = &m->functions[i];
        ids[lir_function_name_slot(m, ids, capacity, f->name, f->name_length)] = i + 1;
    }
    pending->replacement = ids;
    pending->capacity = capacity;
    pending->slot = lir_function_name_slot(m, ids, capacity, spec->name, spec->name_length);
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_declare_function(XrLirModule *m, const XrLirFunctionSpec *spec,
                                            XrLirFunction *output) {
    if (output)
        *output = (XrLirFunction) {0};
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    if (!output || !lir_function_spec_valid(m, spec))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    LirNameInsertion pending = {0};
    status = lir_function_name_prepare(m, spec, &pending);
    if (status != XR_LIR_OK) return status;
    XrLirFunctionData function = {0};
    void *grown = NULL;
    if (lir_signature_copy(m, spec, &function))
        grown = lir_reserve(m, m->functions, m->function_count, &m->function_capacity,
                            sizeof(*m->functions));
    if (!grown) {
        xr_free(pending.replacement);
        lir_function_free(&function);
        return m->failure;
    }
    if (pending.replacement) {
        xr_free(m->function_names);
        m->function_names = pending.replacement;
        m->function_name_capacity = pending.capacity;
    }
    m->functions = grown;
    m->functions[m->function_count++] = function;
    if (m->function_names) m->function_names[pending.slot] = m->function_count;
    *output = (XrLirFunction) {m, m->function_count};
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_define_function(XrLirModule *m, XrLirFunction handle) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_function(m, handle);
    if (!f || f->kind != XR_LIR_FUNCTION_DEFINITION || f->defined)
        return lir_fail(m, XR_LIR_INVALID_STATE);
    f->defined = true;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_function_parameter(XrLirModule *m, XrLirFunction handle,
                                              uint32_t ordinal, XrLirValue *output) {
    if (output)
        *output = (XrLirValue) {0};
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_function(m, handle);
    if (!output || !f || ordinal >= f->parameter_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    *output = (XrLirValue) {m, handle.id, f->parameters[ordinal]};
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_add_block(XrLirModule *m, XrLirFunction handle, const XrLirType *types,
                                     uint32_t count, XrLirBlock *output) {
    if (output)
        *output = (XrLirBlock) {0};
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_function(m, handle);
    if (!output || !f || !f->defined || !lir_types_valid(m, types, count))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    for (uint32_t i = 0; i < count; ++i)
        if (types[i] == XR_LIR_I64_REF) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    if (count > UINT32_MAX - f->value_count)
        return lir_fail(m, XR_LIR_UNSUPPORTED);
    uint32_t *parameters = lir_allocate(m, count, sizeof(*parameters));
    if (count && !parameters)
        return m->failure;
    for (uint32_t i = 0; i < count; ++i) {
        void *grown =
            lir_reserve(m, f->values, f->value_count, &f->value_capacity, sizeof(*f->values));
        if (!grown) {
            xr_free(parameters);
            return m->failure;
        }
        f->values = grown;
        f->values[f->value_count] = (XrLirValueData) {.type=types[i], .block=f->block_count + 1,
            .instruction=i, .parameter=true};
        parameters[i] = ++f->value_count;
    }
    void *grown = lir_reserve(m, f->blocks, f->block_count, &f->block_capacity, sizeof(*f->blocks));
    if (!grown) {
        xr_free(parameters);
        return m->failure;
    }
    f->blocks = grown;
    f->blocks[f->block_count++] =
        (XrLirBlockData) {.parameters = parameters, .parameter_count = count};
    *output = (XrLirBlock) {m, handle.id, f->block_count};
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_block_parameter(XrLirModule *m, XrLirBlock handle, uint32_t ordinal,
                                           XrLirValue *output) {
    if (output)
        *output = (XrLirValue) {0};
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_block_function(m, handle);
    if (!output || !f || ordinal >= f->blocks[handle.id - 1].parameter_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    *output = (XrLirValue) {m, handle.function, f->blocks[handle.id - 1].parameters[ordinal]};
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_startup_entry(XrLirModule *m, XrLirFunction handle, uint32_t module_count) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_function(m, handle);
    if (!f || m->startup_entry || !module_count || f->kind != XR_LIR_FUNCTION_DEFINITION ||
        f->error || f->parameter_count != (uint32_t)m->state_layout_set ||
        (m->state_layout_set && (f->parameter_types[0] != XR_LIR_STATE ||
            m->state_entry != handle.id || m->state_layout.module_count != module_count)))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    m->startup_entry = handle.id;
    m->startup_module_count = module_count;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_set_entry(XrLirModule *m, XrLirFunction handle, XrLirBlock block) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_function(m, handle);
    if (!f || block.module != m || block.function != handle.id || !block.id ||
        block.id > f->block_count || f->entry || f->blocks[block.id - 1].parameter_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    f->entry = block.id;
    return XR_LIR_OK;
}

static bool lir_value_handle_valid(const XrLirModule *m, uint32_t function, XrLirValue v) {
    return v.module == m && v.function == function && v.id &&
           v.id <= m->functions[function - 1].value_count;
}

static uint32_t *lir_copy_values(XrLirModule *m, uint32_t function, const XrLirValue *values,
                                 uint32_t count) {
    if (!count)
        return NULL;
    if (!values) {
        lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        return NULL;
    }
    for (uint32_t i = 0; i < count; ++i)
        if (!lir_value_handle_valid(m, function, values[i])) {
            lir_fail(m, XR_LIR_INVALID_ARGUMENT);
            return NULL;
        }
    uint32_t *ids = lir_allocate(m, count, sizeof(*ids));
    if (!ids)
        return NULL;
    for (uint32_t i = 0; i < count; ++i)
        ids[i] = values[i].id;
    return ids;
}

XR_FUNC XrLirStatus xr_lir_internal_cleanup_block(XrLirModule *m, XrLirBlock handle, uint32_t frontier,
    uint32_t registration, const XrLirValue *captures, uint32_t count) {
    XrLirFunctionData *f = lir_block_function(m, handle);
    if (!f || m->finished || f->blocks[handle.id - 1].cleanup || (!frontier && !registration) ||
        (!registration && count) || frontier > m->function_count || registration > m->function_count)
        return XR_LIR_INVALID_ARGUMENT;
    XrLirFunctionData *registered = registration ? &m->functions[registration - 1] : NULL;
    if ((frontier && m->functions[frontier - 1].cleanup_owner != handle.function) ||
        (registered && (registered->cleanup_owner != handle.function || registered->cleanup_registration ||
            registered->parameter_count != count || registration == frontier))) return XR_LIR_INVALID_ARGUMENT;
    uint32_t *values = lir_copy_values(m, handle.function, captures, count);
    if (count && !values) return m->failure;
    XrLirCleanupBlock *cleanup = lir_allocate(m, 1, sizeof(*cleanup));
    if (!cleanup) { xr_free(values); return m->failure; }
    *cleanup = (XrLirCleanupBlock){frontier, registration, values, count};
    f->blocks[handle.id - 1].cleanup = cleanup;
    f->has_cleanups = true;
    if (registered) registered->cleanup_registration = handle.id;
    return XR_LIR_OK;
}

static bool lir_source_copy(XrLirModule *m, XrLirSource source, XrLirSource *output) {
    if (!source.path && !source.path_length && !source.line && !source.column && !source.end_line &&
        !source.end_column)
        return true;
    if (!source.path || !source.path_length || source.path_length == SIZE_MAX ||
        memchr(source.path, 0, source.path_length) || !source.line || !source.column ||
        source.end_line < source.line || !source.end_column ||
        (source.end_line == source.line && source.end_column < source.column)) {
        lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        return false;
    }
    char *path = lir_allocate(m, source.path_length + 1, 1);
    if (!path)
        return false;
    memcpy(path, source.path, source.path_length);
    path[source.path_length] = 0;
    source.path = path;
    *output = source;
    return true;
}

static bool lir_instruction_copy(XrLirModule *m, uint32_t function, const XrLirInstruction *input,
                                 XrLirInstructionData *output) {
    XrLirInstructionView *v = &output->view;
    v->op = input->op;
    v->type = input->type;
    v->predicate = input->predicate;
    v->bits = input->bits;
    v->intrinsic = input->intrinsic;
    v->operand_count = input->operand_count;
    v->edge_count = input->edge_count;
    if (input->edge_count > 2) {
        lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        return false;
    }
    if (input->op == XR_LIR_GO || input->op == XR_LIR_SCOPED_GO || input->op == XR_LIR_CALL || input->op == XR_LIR_INVOKE ||
        input->op == XR_LIR_FUNCTION_REF || input->op == XR_LIR_GENERATOR_NEW ||
        input->op == XR_LIR_CHECKED_DIRECT_CALL || xr_lir_checked_sync_call(input->op) ||
        xr_lir_guarded_call(input->op) || input->op == XR_LIR_GUARDED_CLASS_SLOT_READ || input->op == XR_LIR_GUARDED_CLASS_SLOT_WRITE || input->op == XR_LIR_CLASS_I64_REF_CALL) {
        if (!lir_function(m, input->callee)) {
            lir_fail(m, XR_LIR_INVALID_ARGUMENT);
            return false;
        }
        v->callee = input->callee.id;
    } else if (input->callee.module || input->callee.id) {
        lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        return false;
    }
    v->operands = lir_copy_values(m, function, input->operands, input->operand_count);
    if (input->operand_count && !v->operands)
        return false;
    for (uint32_t e = 0; e < input->edge_count; ++e) {
        XrLirBlock target = input->edges[e].target;
        if (target.module != m || target.function != function || !target.id ||
            target.id > m->functions[function - 1].block_count) {
            lir_fail(m, XR_LIR_INVALID_ARGUMENT);
            return false;
        }
        v->edges[e].target = target.id;
        v->edges[e].argument_count = input->edges[e].argument_count;
        v->edges[e].arguments =
            lir_copy_values(m, function, input->edges[e].arguments, input->edges[e].argument_count);
        if (input->edges[e].argument_count && !v->edges[e].arguments)
            return false;
    }
    return true;
}

static XrLirStatus lir_emit(XrLirModule *m, XrLirBlock handle, const XrLirInstruction *input,
                            unsigned category, XrLirValue *output) {
    if (output)
        *output = (XrLirValue) {0};
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK)
        return status;
    XrLirFunctionData *f = lir_block_function(m, handle);
    if (!f || !input)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    if (input->op == XR_LIR_CELL_NEW && handle.id != f->entry && input->type != XR_LIR_I64_CELL && input->type != XR_LIR_ARRAY_CELL &&
        input->type != XR_LIR_STRING_CELL && !xr_lir_map_local_cell(m, input->type) && input->type != XR_LIR_SET_I64_CELL)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirBlockData *block = &f->blocks[handle.id - 1];
    XrLirInstructionData instruction = {0};
    XrLirDiagnostic diagnostic = {0};
    if (!lir_source_copy(m, input->source, &instruction.view.source)) {
        status = m->failure;
        goto failed;
    }
    if (block->terminated) {
        status = XR_LIR_INVALID_STATE;
        goto failed;
    }
    bool terminal = xr_lir_internal_terminal(input->op);
    if ((category == 0 && !output) || terminal != (category == 2) ||
        (!terminal && (input->type == XR_LIR_UNIT) != (category == 1))) {
        status = XR_LIR_INVALID_ARGUMENT;
        goto failed;
    }
    if (!lir_instruction_copy(m, handle.function, input, &instruction)) {
        status = m->failure;
        goto failed;
    }
    status = xr_lir_internal_instruction_check(m, handle.function, &instruction.view, &diagnostic);
    if (status != XR_LIR_OK)
        goto failed;
    if (category == 0) {
        void *grown =
            lir_reserve(m, f->values, f->value_count, &f->value_capacity, sizeof(*f->values));
        if (!grown) {
            status = m->failure;
            goto failed;
        }
        f->values = grown;
    }
    void *grown = lir_reserve(m, block->instructions, block->instruction_count,
                              &block->instruction_capacity, sizeof(*block->instructions));
    if (!grown) {
        status = m->failure;
        goto failed;
    }
    block->instructions = grown;
    if (category == 0) {
        f->values[f->value_count] =
            (XrLirValueData) {.type=input->type, .block=handle.id, .instruction=block->instruction_count};
        instruction.view.result = ++f->value_count;
        f->values[f->value_count - 1].array_element =
            xr_lir_internal_array_result(m, f, &instruction.view);
        f->values[f->value_count - 1].held = input->op == XR_LIR_ARRAY_HOLD || input->op == XR_LIR_STRING_HOLD;
        uint32_t state_slot = (uint32_t)input->bits;
        if (input->op == XR_LIR_STATE_CONSTRUCT || input->op == XR_LIR_STATE_REFERENCE) {
            const XrLirStateSlot *slot = &m->state_layout.slots[state_slot];
            f->values[f->value_count - 1].state_reference =
                (XrLirStateReference){slot->payload, slot->mutable, slot->array_element};
        }
        *output = (XrLirValue) {m, handle.function, f->value_count};
    }
    block->instructions[block->instruction_count++] = instruction;
    if (input->op == XR_LIR_CLASS_I64_REF_CALL) m->functions[input->callee.id - 1].field_ref_target = true;
    if (input->op == XR_LIR_FUNCTION_SCOPE_ENTER) ++f->scope_count;
    block->terminated = terminal;
    XR_DCHECK(block->instruction_count <= block->instruction_capacity, "instruction capacity");
    return XR_LIR_OK;
failed:
    diagnostic.function = handle.function;
    diagnostic.block = handle.id;
    diagnostic.instruction = block->instruction_count + 1;
    status = lir_failure_details(m, status, &diagnostic, &instruction);
    m->failure_diagnostic.function = handle.function;
    m->failure_diagnostic.block = handle.id;
    m->failure_diagnostic.instruction = block->instruction_count + 1;
    lir_instruction_free(&instruction);
    return status;
}

XR_FUNC XrLirStatus xr_lir_emit_value(XrLirModule *m, XrLirBlock block,
                                      const XrLirInstruction *instruction, XrLirValue *output) {
    return lir_emit(m, block, instruction, 0, output);
}
XR_FUNC XrLirStatus xr_lir_emit_effect(XrLirModule *m, XrLirBlock block,
                                       const XrLirInstruction *instruction) {
    return lir_emit(m, block, instruction, 1, NULL);
}
XR_FUNC XrLirStatus xr_lir_internal_slice_cleanup_insert(XrLirModule *m, XrLirBlock handle,
    uint32_t ordinal, XrLirValue target, const XrLirSource *source) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    XrLirFunctionData *f = lir_block_function(m, handle);
    if (!f || !lir_value_handle_valid(m, handle.function, target)) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirBlockData *block = &f->blocks[handle.id - 1];
    uint32_t count = block->instruction_count; bool terminated = block->terminated;
    if (ordinal > count || (terminated && ordinal == count)) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirInstruction cleanup = {.op=XR_LIR_SLICE_CLEANUP,.type=XR_LIR_UNIT,.bits=target.id,
        .source=source ? *source : (XrLirSource){0}};
    block->terminated = false;
    status = xr_lir_emit_effect(m, handle, &cleanup);
    block = &f->blocks[handle.id - 1]; block->terminated = terminated;
    if (status != XR_LIR_OK) return status;
    XrLirInstructionData saved = block->instructions[count];
    memmove(block->instructions + ordinal + 1, block->instructions + ordinal,
        (size_t)(count - ordinal) * sizeof(*block->instructions));
    block->instructions[ordinal] = saved;
    for (uint32_t n = 0; n < f->value_count; ++n)
        if (!f->values[n].parameter && f->values[n].block == handle.id && f->values[n].instruction >= ordinal)
            ++f->values[n].instruction;
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_internal_slice_cleanup_batch(XrLirModule *m, XrLirFunction function,
    const XrLirSliceCleanupInsertion *items, size_t count) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK || !count) return status;
    if (!items || function.module != m || !function.id || function.id > m->function_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirFunctionData *f = &m->functions[function.id - 1];
    if (!f->defined || f->kind != XR_LIR_FUNCTION_DEFINITION || !f->block_count)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    size_t block_extent = f->block_count;
    if (block_extent == SIZE_MAX) return lir_fail(m, XR_LIR_UNSUPPORTED);
    ++block_extent;
    size_t *starts = lir_allocate(m, block_extent, sizeof(*starts));
    size_t *cursor = lir_allocate(m, f->block_count, sizeof(*cursor));
    size_t *order = lir_allocate(m, count, sizeof(*order));
    if (!starts || !cursor || !order) { status = m->failure; goto done; }
    memset(starts, 0, block_extent * sizeof(*starts));
    for (size_t n = 0; n < count; ++n) {
        XrLirBlock handle = items[n].block;
        if (handle.module != m || handle.function != function.id || !handle.id || handle.id > f->block_count ||
            !lir_value_handle_valid(m, function.id, items[n].target)) { status = XR_LIR_INVALID_ARGUMENT; goto done; }
        XrLirBlockData *block = &f->blocks[handle.id - 1];
        if (items[n].ordinal > block->instruction_count || (block->terminated && items[n].ordinal == block->instruction_count)) {
            status = XR_LIR_INVALID_ARGUMENT; goto done;
        }
        ++starts[handle.id];
    }
    for (uint32_t b = 0; b < f->block_count; ++b) starts[b + 1] += starts[b];
    memcpy(cursor, starts, (size_t)f->block_count * sizeof(*cursor));
    for (size_t n = 0; n < count; ++n) order[cursor[items[n].block.id - 1]++] = n;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        size_t first = starts[b], added = starts[b + 1] - first;
        if (!added) continue;
        XrLirBlockData *block = &f->blocks[b]; uint32_t original = block->instruction_count;
        if (added > UINT32_MAX - original) { status = XR_LIR_UNSUPPORTED; goto done; }
        for (size_t n = first + 1; n < first + added; ++n)
            if (items[order[n]].ordinal < items[order[n - 1]].ordinal) { status = XR_LIR_INVALID_ARGUMENT; goto done; }
        uint32_t total = original + (uint32_t)added;
        XrLirInstructionData *merged = lir_allocate(m, total, sizeof(*merged));
        if (!merged) { status = m->failure; goto done; }
        bool terminated = block->terminated; block->terminated = false;
        for (size_t n = first; n < first + added; ++n) {
            const XrLirSliceCleanupInsertion *item = &items[order[n]];
            XrLirInstruction cleanup = {.op=item->formal ? XR_LIR_SLICE_FORMAL_CLEANUP : XR_LIR_SLICE_CLEANUP,
                .type=XR_LIR_UNIT,.bits=item->target.id,.source=item->source};
            status = xr_lir_emit_effect(m, item->block, &cleanup);
            if (status != XR_LIR_OK) break;
        }
        block = &f->blocks[b]; block->terminated = terminated;
        if (status != XR_LIR_OK) { xr_free(merged); goto done; }
        uint32_t input = 0, output = 0;
        for (size_t n = 0; n < added; ++n) {
            uint32_t position = items[order[first + n]].ordinal;
            while (input < position) merged[output++] = block->instructions[input++];
            merged[output++] = block->instructions[original + (uint32_t)n];
        }
        while (input < original) merged[output++] = block->instructions[input++];
        XR_DCHECK(output == total, "Every original instruction and cleanup is published once");
        xr_free(block->instructions); block->instructions = merged; block->instruction_capacity = total;
        for (uint32_t n = 0; n < total; ++n) {
            uint32_t result = merged[n].view.result;
            if (result) f->values[result - 1].instruction = n;
        }
    }
done:
    xr_free(starts); xr_free(cursor); xr_free(order);
    return status == XR_LIR_OK ? status : lir_fail(m, status);
}
XR_FUNC XrLirStatus xr_lir_set_terminator(XrLirModule *m, XrLirBlock block,
                                          const XrLirInstruction *instruction) {
    return lir_emit(m, block, instruction, 2, NULL);
}

XR_FUNC XrLirStatus xr_lir_module_finish(XrLirModule *m, XrLirDiagnostic *diagnostic) {
    XrLirStatus status = lir_writable(m);
    XrLirDiagnostic local = {0};
    XrLirDiagnostic *result = diagnostic ? diagnostic : &local;
    lir_status_diagnostic(result, status);
    if (status != XR_LIR_OK) {
        if (m && m->failure != XR_LIR_OK)
            *result = m->failure_diagnostic;
        return status;
    }
    xr_free(m->function_names);
    m->function_names = NULL;
    m->function_name_capacity = 0;
    for (uint32_t f = 0; f < m->function_count; ++f) {
        XrLirFunctionData *function = &m->functions[f];
        if (function->kind == XR_LIR_FUNCTION_EXTERNAL)
            continue;
        if (!function->defined || !function->entry) {
            xr_lir_internal_error(result, "function definition or entry is missing", f + 1, 0, 0,
                                  NULL);
            return lir_failure_details(m, XR_LIR_VERIFY_ERROR, result, NULL);
        }
        for (uint32_t b = 0; b < function->block_count; ++b)
            if (!function->blocks[b].terminated) {
                xr_lir_internal_error(result, "block has no terminator", f + 1, b + 1, 0, NULL);
                return lir_failure_details(m, XR_LIR_VERIFY_ERROR, result, NULL);
            }
    }
    status = xr_lir_internal_finish_verify(m, result);
    if (status != XR_LIR_OK)
        return lir_failure_details(m, status, result, NULL);
    m->finished = true;
    return XR_LIR_OK;
}

static bool lir_readable(const XrLirModule *m) {
    return m && m->finished && m->failure == XR_LIR_OK;
}
XR_FUNC bool xr_lir_module_is_readable(const XrLirModule *m) {
    return lir_readable(m);
}
XR_FUNC uint32_t xr_lir_intrinsic_count(const XrLirModule *m) {
    return lir_readable(m) ? m->intrinsic_count : 0;
}
XR_FUNC XrLirStatus xr_lir_intrinsic_at(const XrLirModule *m, uint32_t ordinal,
                                        XrLirIntrinsic *out) {
    if (out)
        *out = (XrLirIntrinsic) {0};
    if (!out || !lir_readable(m) || ordinal >= m->intrinsic_count)
        return XR_LIR_INVALID_ARGUMENT;
    *out = m->intrinsics[ordinal];
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_intrinsic_view(const XrLirModule *m, uint32_t id, XrLirIntrinsic *out) {
    if (out)
        *out = (XrLirIntrinsic) {0};
    if (!out || !lir_readable(m) || !id)
        return XR_LIR_INVALID_ARGUMENT;
    for (uint32_t i = 0; i < m->intrinsic_count; ++i)
        if (m->intrinsics[i].id == id)
            return xr_lir_intrinsic_at(m, i, out);
    return XR_LIR_INVALID_ARGUMENT;
}
XR_FUNC uint32_t xr_lir_function_count(const XrLirModule *m) {
    return lir_readable(m) ? m->function_count : 0;
}
XR_FUNC XrLirStatus xr_lir_function_at(const XrLirModule *m, uint32_t ordinal, XrLirFunction *out) {
    if (out)
        *out = (XrLirFunction) {0};
    if (!out || !lir_readable(m) || ordinal >= m->function_count)
        return XR_LIR_INVALID_ARGUMENT;
    *out = (XrLirFunction) {m, ordinal + 1};
    return XR_LIR_OK;
}
XR_FUNC bool xr_lir_instruction_needs_main(const XrLirModule *m, const XrLirInstructionView *i) {
    if ((i->op == XR_LIR_GO || i->op == XR_LIR_SCOPED_GO) && (i->bits & XR_LIR_GO_MAIN)) return true;
    /* The root satisfies a pinned callee only while it stays on its thread. */
    return i->callee && i->callee <= m->function_count &&
        (m->functions[i->callee - 1].package_main_only || m->functions[i->callee - 1].package_pinned);
}
XR_FUNC XrLirStatus xr_lir_function_view(const XrLirModule *m, XrLirFunction handle,
                                         XrLirFunctionView *out) {
    if (out)
        memset(out, 0, sizeof(*out));
    if (!out || !lir_readable(m) || handle.module != m || !handle.id ||
        handle.id > m->function_count)
        return XR_LIR_INVALID_ARGUMENT;
    const XrLirFunctionData *f = &m->functions[handle.id - 1];
    *out = (XrLirFunctionView) {f->name,        f->name_length,     f->parameter_types,
                                f->parameters,  f->parameter_count, f->block_count,
                                f->value_count, f->entry,           f->result,
                                f->kind,        f->extern_kind,
                                f->callable_parameters, f->callable_parameter_count, f->scope_count, f->error,
                                f->initializer_module, f->cleanup_owner,
                                f->consumed_parameters, f->consumed_parameter_count, f->task_name_offset,
                                f->task_name_length, f->package_main_only, f->package_pinned, f->package_blocks,
                                f->generator};
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_startup_entry(const XrLirModule *m, XrLirFunction *out, uint32_t *module_count) {
    if (out) *out = (XrLirFunction){0};
    if (module_count) *module_count = 0;
    if (!out || !module_count || !lir_readable(m)) return XR_LIR_INVALID_ARGUMENT;
    if (m->startup_entry) *out = (XrLirFunction){m, m->startup_entry};
    *module_count = m->startup_module_count;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_block_at(const XrLirModule *m, XrLirFunction handle, uint32_t ordinal,
                                    XrLirBlock *out) {
    if (out)
        *out = (XrLirBlock) {0};
    XrLirFunctionView view;
    if (!out || xr_lir_function_view(m, handle, &view) != XR_LIR_OK || ordinal >= view.block_count)
        return XR_LIR_INVALID_ARGUMENT;
    *out = (XrLirBlock) {m, handle.id, ordinal + 1};
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_block_view(const XrLirModule *m, XrLirBlock handle,
                                      XrLirBlockView *out) {
    if (out)
        memset(out, 0, sizeof(*out));
    if (!out || !lir_readable(m) || handle.module != m || !handle.function ||
        handle.function > m->function_count)
        return XR_LIR_INVALID_ARGUMENT;
    const XrLirFunctionData *f = &m->functions[handle.function - 1];
    if (!handle.id || handle.id > f->block_count)
        return XR_LIR_INVALID_ARGUMENT;
    const XrLirBlockData *b = &f->blocks[handle.id - 1];
    *out = (XrLirBlockView) {b->parameters, b->parameter_count, b->instruction_count};
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_block_may_repeat(const XrLirModule *m,XrLirBlock block,bool *output) {
    if (!output || !m || block.module!=m || !block.function || block.function>m->function_count)
        return XR_LIR_INVALID_ARGUMENT;
    if (!lir_readable(m)) return XR_LIR_INVALID_STATE;
    const XrLirFunctionData *f=&m->functions[block.function-1];
    if (!block.id || block.id>f->block_count) return XR_LIR_INVALID_ARGUMENT;
    if (!f->block_multiplicity || f->block_multiplicity_count!=f->block_count) return XR_LIR_INVALID_STATE;
    *output=f->block_multiplicity[block.id-1]!=0;return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_instruction_view(const XrLirModule *m, XrLirBlock block,
                                            uint32_t ordinal, XrLirInstructionView *out) {
    if (out)
        memset(out, 0, sizeof(*out));
    XrLirBlockView view;
    if (!out || xr_lir_block_view(m, block, &view) != XR_LIR_OK ||
        ordinal >= view.instruction_count)
        return XR_LIR_INVALID_ARGUMENT;
    *out = m->functions[block.function - 1].blocks[block.id - 1].instructions[ordinal].view;
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_value_type(const XrLirModule *m, XrLirValue value, XrLirType *out) {
    if (out)
        *out = XR_LIR_TYPE_INVALID;
    if (!out || !lir_readable(m) || !value.function || value.function > m->function_count ||
        !lir_value_handle_valid(m, value.function, value))
        return XR_LIR_INVALID_ARGUMENT;
    *out = m->functions[value.function - 1].values[value.id - 1].type;
    return XR_LIR_OK;
}
