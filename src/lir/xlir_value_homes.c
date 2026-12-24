/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_value_homes.c - Shared cold home placement from sealed physical facts
 */
#include "xlir_value_homes.h"
#include "xlir_internal.h"
#include "xlir_map.h"
#include "xlir_string.h"
#include "xlir_state.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include "xray_native_array_slice.h"
#include <stdlib.h>
#include <string.h>

typedef struct LirHomeVector { void *data; size_t count, capacity, stride; } LirHomeVector;
typedef struct LirHomeCompiler {
    const XrLirModule *input; XrLirFunction function; XrLirFunctionView view; XrLirValueLayoutStatus status;
} LirHomeCompiler;
typedef struct LirHomeBuilder {
    LirHomeCompiler compiler;
    const XrLirValueLayouts *layouts;
    XrLirValueHomes *homes;
    LirHomeVector owners, bytes, events, edges, transfers, calls, arguments, workspaces, value_rows, value_types;
    uint32_t landing_cell, landing_owner; /* a landing Map's Cell and adopted owner, zero for none */
    bool inline_cells; /* an inline value is lent from this activation */
    bool edits_fields; /* the backend edits the Array of a field where it is */
} LirHomeBuilder;

XR_FUNCDEF void xr_lir_value_homes_destroy(XrLirValueHomes *homes) {
    if (!homes) return;
    xr_free((void *)homes->values); xr_free((void *)homes->events);
    xr_free((void *)homes->bytes); xr_free((void *)homes->transfers);
    xr_free((void *)homes->edges); xr_free((void *)homes->calls);
    xr_free((void *)homes->arguments); xr_free((void *)homes->frame.owned_offsets);
    xr_free((void *)homes->bindings); xr_free((void *)homes->workspaces);
    xr_free((void *)homes->frame.value_homes); xr_free((void *)homes->value_home_types);
    xr_free(homes);
}

static bool lir_home_fail(LirHomeCompiler *compiler, XrLirValueLayoutStatus status, const char *message) {
    (void)message;
    if (compiler->status == XR_LIR_VALUE_LAYOUT_OK) compiler->status = status;
    return false;
}
static bool lir_home_grow(LirHomeCompiler *compiler, void **data, size_t *capacity, size_t count, size_t stride) {
    if (count <= *capacity) return true;
    if (count > SIZE_MAX / stride) return lir_home_fail(compiler, XR_LIR_VALUE_LAYOUT_OVERFLOW, "home vector extent overflows");
    size_t next = *capacity ? *capacity : 16;
    while (next < count && next <= SIZE_MAX / 2) next *= 2;
    if (next < count || next > SIZE_MAX / stride) next = count;
    void *grown = xr_realloc(*data, next * stride);
    if (!grown) return lir_home_fail(compiler, XR_LIR_VALUE_LAYOUT_OOM, "home vector allocation failed");
    *data = grown; *capacity = next;
    return true;
}

static bool lir_home_append(LirHomeBuilder *b, LirHomeVector *vector, const void *row) {
    if (vector->count == SIZE_MAX) return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_OVERFLOW, "raw home vector count overflows");
    if (!lir_home_grow(&b->compiler, &vector->data, &vector->capacity, vector->count + 1, vector->stride)) return false;
    memcpy((unsigned char *)vector->data + vector->count++ * vector->stride, row, vector->stride);
    return true;
}
static bool lir_home_key(const XrLirModule *module, XrLirFunction function,
    uint32_t value, XrLirType type, XrLirValueLayoutKey *key) {
    bool plain = (type >= XR_LIR_UNIT && type <= XR_LIR_F64) || type == XR_LIR_RUNE;
    if (type >= XR_LIR_TYPE_COUNT) {
        XrLirTypeView shape;
        if (xr_lir_type_view(module, type, &shape) != XR_LIR_OK) return false;
        plain = shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_NULLABLE ||
            shape.kind == XR_LIR_TYPE_FIXED_ARRAY || shape.kind == XR_LIR_TYPE_TUPLE ||
            shape.kind == XR_LIR_TYPE_CALLABLE || shape.kind == XR_LIR_TYPE_SLICE || shape.kind == XR_LIR_TYPE_CLASS ||
            shape.kind == XR_LIR_TYPE_SUM || shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP ||
            shape.kind == XR_LIR_TYPE_RECORD_MAP ||
            xr_lir_cell_value_type(module,type,NULL);
    }
    if (!plain && !xr_lir_channel_endpoint(module, type) && !xr_lir_failure_snapshot(type) && !xr_lir_atomic_handle(type) &&
        !xr_lir_iterator_handle(type) && type != XR_LIR_STRING && type != XR_LIR_ARRAY && !xr_lir_map_element(type) &&
        type != XR_LIR_SET_I64) return false;
    *key = (XrLirValueLayoutKey){type, 0, 0};
    if (type == XR_LIR_ARRAY) {
        XrLirArrayShape shape = {0};
        XrLirStatus status = value ? xr_lir_array_shape_view(module,
            (XrLirValue){module, function.id, value}, &shape) : xr_lir_array_result_view(module, function, &shape);
        if (status != XR_LIR_OK) return false;
        key->array_element = shape.element;
    }
    return true;
}
static bool lir_home_spec(LirHomeBuilder *b, XrLirValueLayoutKey key,
    XrtValuePlanSpec *spec, uint32_t *ordinal) {
    const XrtValuePlan *plan = NULL;
    uint32_t id = 0;
    if (xr_lir_value_layouts_lookup(b->layouts, key, &plan, &id) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan, spec) != XRT_MANAGED_OK)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "value lost its common receiving layout");
    *ordinal = id - 1;
    return true;
}
static bool lir_home_reserve(LirHomeBuilder *b, const XrtValuePlanSpec *spec, size_t *offset, size_t *first) {
    size_t size = b->homes->frame.payload_size;
    if (size > SIZE_MAX - (spec->alignment - 1)) return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_OVERFLOW, "activation home alignment overflows");
    size = (size + spec->alignment - 1) & ~(spec->alignment - 1);
    if (spec->size > SIZE_MAX - size) return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_OVERFLOW, "activation home extent overflows");
    *offset = size; *first = b->owners.count;
    for (size_t i = 0; i < spec->owned_count; ++i) {
        size_t leaf = size + spec->owned_offsets[i];
        if (!lir_home_append(b, &b->owners, &leaf)) return false;
    }
    b->homes->frame.payload_size = size + spec->size;
    if (spec->alignment > b->homes->frame.payload_alignment) b->homes->frame.payload_alignment = spec->alignment;
    return true;
}
/* The value home retires every owner through its plan. Do not reserve fixed
 * slots even for an aggregate that also has statically placed owners. */
static bool lir_home_reserve_value(LirHomeBuilder *b, uint32_t type, size_t *offset, uint32_t *row) {
    const XrtValuePlan *plan = NULL; XrLirValueLayoutKey key; XrtValuePlanSpec spec;
    if (!type || xr_lir_value_layouts_at(b->layouts, type - 1, &key, &plan) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan, &spec) != XRT_MANAGED_OK || !spec.dynamic_owners)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "value home lost its dynamic receiving plan");
    spec.owned_count = 0;
    size_t first = 0;
    if (!lir_home_reserve(b, &spec, offset, &first)) return false;
    XrtManagedValueHome home = {*offset, spec.size, plan};
    if (b->value_rows.count >= UINT32_MAX || !lir_home_append(b, &b->value_rows, &home) ||
        !lir_home_append(b, &b->value_types, &type)) return false;
    *row = (uint32_t)b->value_rows.count;
    return true;
}
static bool lir_home_byte_spans(LirHomeBuilder *b, XrLirValueHome *home, const XrtValuePlanSpec *spec) {
    size_t start = 0;
    home->first_bytes = b->bytes.count;
    for (size_t i = 0; i <= spec->owned_count; ++i) {
        size_t end = i == spec->owned_count ? spec->size : spec->owned_offsets[i];
        if (end > start && !lir_home_append(b, &b->bytes, &(XrLirHomeBytes){start, end - start})) return false;
        if (i < spec->owned_count) start = end + sizeof(XrtManagedHeader *);
    }
    home->byte_count = b->bytes.count - home->first_bytes;
    return true;
}
/* Every value replaces in place except a dynamic-owner value home: the
 * register VM stages a selected edge into it in a second row of its plan. */
static bool lir_home_staging_row(LirHomeBuilder *b, XrLirValueHome *home) {
    if (!home->value_home || home->temporary_value_home) return true;
    return lir_home_reserve_value(b, home->type, &home->temporary_offset, &home->temporary_value_home);
}
/* Transitional: the operations that still publish a result through a frame
 * slot pair need a distinct true-empty staging temporary beside the owner.
 * Borrowed formals never reserve it. */
static bool lir_home_temporary(LirHomeBuilder *b, XrLirValueHome *home) {
    if (home->temporary_offset != SIZE_MAX) return true;
    if (home->value_home)
        return lir_home_reserve_value(b, home->type, &home->temporary_offset, &home->temporary_value_home);
    const XrtValuePlan *plan = NULL; XrLirValueLayoutKey key; XrtValuePlanSpec spec;
    if (xr_lir_value_layouts_at(b->layouts, home->type - 1, &key, &plan) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan, &spec) != XRT_MANAGED_OK)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "owned temporary lost its receiving layout");
    return lir_home_reserve(b, &spec, &home->temporary_offset, &home->temporary_first_owner);
}
static bool lir_home_slice(LirHomeBuilder *b, XrLirValueHome *home, uint32_t value) {
    if (home->parameter) {
        XrLirSliceFunctionFact fact;
        if (xr_lir_slice_function_fact(b->compiler.input, b->compiler.function.id, &fact) != XR_LIR_OK ||
            !fact.available || home->parameter > fact.parameter_count)
            return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_UNSUPPORTED, "Slice formal has no checked caller loan");
        home->view_storage = XR_LIR_SLICE_STORAGE_BORROWED_FORMAL;
        home->view_parameter = home->parameter - 1;
        return true;
    }
    if (b->workspaces.count >= UINT32_MAX)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_OVERFLOW, "Slice workspace ordinal overflows");
    size_t leaf = offsetof(XrtArraySliceBundle, hold);
    XrtValuePlanSpec spec = {.size=sizeof(XrtArraySliceBundle),.alignment=_Alignof(XrtArraySliceBundle),
        .owned_offsets=&leaf,.owned_count=1};
    XrLirHomeWorkspace workspace = {.kind=XR_LIR_HOME_WORKSPACE_VIEW_HOLD,.type=home->type,.value=value};
    if (!lir_home_reserve(b, &spec, &workspace.offset, &workspace.first_owner) ||
        !lir_home_reserve(b, &spec, &workspace.temporary_offset, &workspace.temporary_first_owner)) return false;
    if (!lir_home_append(b, &b->workspaces, &workspace)) return false;
    home->view_workspace = (uint32_t)b->workspaces.count;
    home->view_storage = XR_LIR_SLICE_STORAGE_LOCAL_KEEPER;
    home->offset = workspace.offset + offsetof(XrtArraySliceBundle, value);
    home->temporary_offset = workspace.temporary_offset + offsetof(XrtArraySliceBundle, value);
    home->first_owner = home->temporary_first_owner = SIZE_MAX;
    return true;
}
static bool lir_home_state_binding(LirHomeCompiler *c, uint32_t value, XrLirType type) {
    XrLirStateReference reference;
    return type == XR_LIR_STATE_REF && xr_lir_state_reference_view(c->input,
        (XrLirValue){c->input,c->function.id,value},&reference) == XR_LIR_OK &&
        (reference.payload == XR_LIR_MAP_STRING_I64 || xr_lir_json_map_element(c->input,reference.payload) ||
         reference.payload == XR_LIR_SET_I64 || (reference.payload == XR_LIR_ARRAY &&
            (reference.array_element == XR_LIR_I64 || reference.array_element == XR_LIR_U8)));
}
static bool lir_home_binding_type(LirHomeCompiler *c, uint32_t value, XrLirType type) {
    return type == XR_LIR_I64_REF || type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF ||
        xr_lir_value_ref_payload(c->input, type) ||
        xr_lir_map_local_cell(c->input, type) || type == XR_LIR_MAP_STRING_I64_REF ||
        type == XR_LIR_SET_I64_CELL || type == XR_LIR_SET_I64_REF ||
        xr_lir_string_binding(c->input,(XrLirValue){c->input,c->function.id,value}) || lir_home_state_binding(c,value,type);
}
static bool lir_home_binding_spec(LirHomeBuilder *b, uint32_t type, XrtValuePlanSpec *spec) {
    const XrtValuePlan *plan = NULL; XrLirValueLayoutKey key;
    if (!type || xr_lir_value_layouts_at(b->layouts,type - 1,&key,&plan) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan,spec) != XRT_MANAGED_OK || spec->size != sizeof(XrtManagedHeader *) ||
        spec->owned_count != 1 || !spec->owned_offsets || spec->owned_offsets[0] ||
        (spec->kind != XRT_VALUE_STRING && spec->kind != XRT_VALUE_SET_I64 && spec->kind != XRT_VALUE_CLASS &&
         !xrt_value_kind_is_scalar_array(spec->kind) && !xrt_value_kind_is_task_array(spec->kind) && spec->kind != XRT_VALUE_MAP_STRING_I64 &&
         spec->kind != XRT_VALUE_MAP_STRING_JSON_SCALAR && spec->kind != XRT_VALUE_MAP_STRING_RECORD &&
         spec->kind != XRT_VALUE_MAP_STRING_STRING && spec->kind != XRT_VALUE_MAP_STRING_BOOL &&
         spec->kind != XRT_VALUE_MAP_STRING_F64 &&
         !(spec->kind == XRT_VALUE_ARRAY_INLINE && key.type == XR_LIR_ARRAY &&
            xr_lir_inline_array_push_element(b->compiler.input, key.array_element))))
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding lost its exact Header payload plan");
    return true;
}
/* An inline value fills its binding. Its owners retire through fixed slots, or
 * through the plan where a tag selects them. */
static bool lir_home_inline_binding(LirHomeBuilder *b, XrLirHomeBinding *row) {
    const XrtValuePlan *plan = NULL; XrLirValueLayoutKey key; XrtValuePlanSpec spec;
    if (xr_lir_value_layouts_at(b->layouts, row->type - 1, &key, &plan) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan, &spec) != XRT_MANAGED_OK)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "inline binding lost its payload plan");
    uint32_t home = 0; size_t first = SIZE_MAX;
    b->inline_cells = true;
    if (spec.dynamic_owners ? !lir_home_reserve_value(b, row->type, &row->offset, &home) :
        !lir_home_reserve(b, &spec, &row->offset, &first)) return false;
    row->first_owner = spec.owned_count && !spec.dynamic_owners ? first : SIZE_MAX;
    return true;
}
static bool lir_home_bindings(LirHomeBuilder *b) {
    LirHomeCompiler *c = &b->compiler; bool needed = false;
    for (uint32_t v = 1; v <= c->view.value_count && !needed; ++v) {
        XrLirType type; xr_lir_value_type(c->input,(XrLirValue){c->input,c->function.id,v},&type);
        needed = lir_home_binding_type(c,v,type);
    }
    if (!needed) return true;
    size_t count = (size_t)c->view.value_count + 1;
    if (count > SIZE_MAX / sizeof(XrLirHomeBinding))
        return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_OVERFLOW,"binding directory overflows");
    XrLirHomeBinding *bindings = xr_malloc(count * sizeof(*bindings));
    if (!bindings) return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_OOM,"cannot own binding directory");
    b->homes->bindings = bindings;
    for (size_t v = 0; v < count; ++v)
        bindings[v] = (XrLirHomeBinding){.offset=SIZE_MAX,.first_owner=SIZE_MAX};
    for (uint32_t p = 0; p < c->view.parameter_count; ++p)
        if (lir_home_binding_type(c,c->view.parameters[p],c->view.parameter_types[p])) {
            XrLirHomeBinding *binding = &bindings[c->view.parameters[p]];
            binding->kind = XR_LIR_HOME_BINDING_PARAMETER; binding->parameter = p + 1;
        }
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        XrLirType type; xr_lir_value_type(c->input,(XrLirValue){c->input,c->function.id,v},&type);
        if (!lir_home_binding_type(c,v,type)) continue;
        XrLirValueLayoutKey key = {XR_LIR_MAP_STRING_I64,0,0};
        XrLirType record_map = xr_lir_local_map_binding_payload(c->input, type);
        XrLirType stored = xr_lir_value_ref_payload(c->input, type);
        if (type == XR_LIR_I64_REF) {
            key = (XrLirValueLayoutKey){XR_LIR_I64,0,0};
        } else if (xr_lir_string_binding(c->input,(XrLirValue){c->input,c->function.id,v})) {
            key = (XrLirValueLayoutKey){XR_LIR_STRING,0,0};
            if (type == XR_LIR_STATE_REF) {
                bindings[v].kind = XR_LIR_HOME_BINDING_STATE_BORROW;
                bindings[v].source = v;
            }
        } else if (type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF) {
            XrLirArrayShape shape;
            if (xr_lir_array_shape_view(c->input,(XrLirValue){c->input,c->function.id,v},&shape) != XR_LIR_OK)
                return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding lost its exact Array element");
            key = (XrLirValueLayoutKey){XR_LIR_ARRAY,shape.element,0};
        } else if (type == XR_LIR_MAP_JSON_CELL) {
            const XrLirFunctionData *function = &c->input->functions[c->function.id - 1];
            const XrLirInstructionView *definition = xr_lir_internal_value_definition(function, v);
            if (!definition || definition->op != XR_LIR_CELL_NEW || definition->operand_count != 1)
                return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "JSON Map binding has no local constructor");
            key = (XrLirValueLayoutKey){function->values[definition->operands[0] - 1].type,0,0};
        } else if (stored) {
            key = (XrLirValueLayoutKey){stored,0,0};
        } else if (record_map) {
            key = (XrLirValueLayoutKey){record_map,0,0};
        } else if (type == XR_LIR_SET_I64_CELL || type == XR_LIR_SET_I64_REF) {
            key = (XrLirValueLayoutKey){XR_LIR_SET_I64,0,0};
        } else if (lir_home_state_binding(c,v,type)) {
            XrLirStateReference reference;
            if (xr_lir_state_reference_view(c->input,(XrLirValue){c->input,c->function.id,v},&reference) != XR_LIR_OK)
                return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_ARGUMENT,"State binding lost its exact payload");
            key = (XrLirValueLayoutKey){reference.payload,reference.array_element,0};
            bindings[v].kind = XR_LIR_HOME_BINDING_STATE_BORROW;
            bindings[v].source = v;
        }
        XrtValuePlanSpec spec; uint32_t ordinal;
        if (!lir_home_spec(b,key,&spec,&ordinal)) return false;
        bindings[v].type = ordinal + 1;
        bindings[v].inline_value = xr_lir_inline_ref_payload(c->input, type) != XR_LIR_TYPE_INVALID;
        if (type != XR_LIR_I64_REF && !bindings[v].inline_value && !lir_home_binding_spec(b,bindings[v].type,&spec)) return false;
    }
    return true;
}
/* VALUE is what the binding of ROW holds. A scalar has no row of its own. */
static bool lir_home_binding_value(const LirHomeBuilder *b, const XrLirHomeBinding *row, uint32_t value) {
    uint32_t type = value ? b->homes->values[value].type : 0;
    return value && (type == row->type || (row->inline_value && !type));
}
static bool lir_home_binding_fact(LirHomeBuilder *b, XrLirOwnershipFact fact) {
    if (fact.kind < XR_LIR_OWNERSHIP_BINDING_NEW || fact.kind > XR_LIR_OWNERSHIP_BINDING_WRITE) return true;
    if (!b->homes->bindings || !fact.value || fact.value > b->homes->value_count)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding event has no receiving row");
    XrLirHomeBinding *bindings = (XrLirHomeBinding *)b->homes->bindings, *row = &bindings[fact.value];
    if (!row->type || fact.target_value > b->homes->value_count)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding event lost its payload identity");
    if (fact.kind == XR_LIR_OWNERSHIP_BINDING_NEW) {
        if (row->kind || !lir_home_binding_value(b, row, fact.target_value))
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding constructor lost its initializer");
        /* The landing Map Cell is bound to the caller's landing itself. */
        if (fact.value == b->landing_cell) {
            if (fact.target_value != b->landing_owner)
                return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"landing Cell lost its adopted owner");
            row->kind = XR_LIR_HOME_BINDING_LANDING; row->source = b->landing_owner;
            return true;
        }
        row->kind = XR_LIR_HOME_BINDING_LOCAL;
        if (b->homes->values[fact.value].field_owner) return true;
        if (b->homes->values[fact.value].stationary_owner) {
            const XrLirValueHome *slot = &b->homes->values[fact.target_value];
            if (slot->first_owner == SIZE_MAX || slot->offset == SIZE_MAX)
                return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"carried binding lost its owner's slot");
            row->offset = slot->offset; row->first_owner = slot->first_owner;
            return true;
        }
        if (row->inline_value) return lir_home_inline_binding(b, row);
        XrtValuePlanSpec spec;
        if (!lir_home_binding_spec(b,row->type,&spec) || !lir_home_reserve(b,&spec,&row->offset,&row->first_owner)) return false;
    } else if (fact.kind == XR_LIR_OWNERSHIP_BINDING_BORROW) {
        if (row->kind || !fact.target_value)
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding borrow lost its actual source");
        XrLirType type;
        xr_lir_value_type(b->compiler.input,(XrLirValue){b->compiler.input,b->compiler.function.id,fact.target_value},&type);
        if (type == XR_LIR_STATE_REF) row->kind = XR_LIR_HOME_BINDING_STATE_BORROW;
        else if (xr_lir_cell_value_type(b->compiler.input,type,NULL) &&
            b->homes->values[fact.target_value].cell_payload_type == row->type)
            row->kind = XR_LIR_HOME_BINDING_CELL_PAYLOAD_BORROW;
        else if ((type == XR_LIR_ARRAY_CELL || type == XR_LIR_MAP_STRING_I64_CELL || type == XR_LIR_STRING_CELL ||
                type == XR_LIR_SET_I64_CELL) &&
            bindings[fact.target_value].type == row->type)
            row->kind = XR_LIR_HOME_BINDING_CELL_BORROW;
        else return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_UNSUPPORTED,"binding source is not an activation or State binding");
        row->source = fact.target_value;
    } else if (fact.kind == XR_LIR_OWNERSHIP_BINDING_RELEASE) {
        if (row->parameter || fact.target_value)
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"incoming binding borrow cannot be retired");
    } else if (!lir_home_binding_value(b, row, fact.target_value))
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding read or replacement lost its snapshot");
    return true;
}
/* A borrowed formal has no owning slot. The destination retains it
 * synchronously after checking its own write authority. */
static bool lir_home_binding_input(LirHomeBuilder *b, XrLirOwnershipFact fact) {
    bool string = fact.kind == XR_LIR_OWNERSHIP_STRING_OPERATION;
    bool borrowed_copy = (fact.kind == XR_LIR_OWNERSHIP_BINDING_NEW || fact.kind == XR_LIR_OWNERSHIP_BINDING_WRITE) &&
        fact.target_value && fact.target_value <= b->homes->value_count && b->homes->values[fact.target_value].parameter;
    if (!string && !borrowed_copy) return true;
    if (!fact.value || fact.value > b->homes->value_count || !b->homes->bindings || !b->homes->bindings[fact.value].type)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding update has no actual binding payload");
    uint32_t type = b->homes->bindings[fact.value].type;
    if (string) {
        if (fact.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
            (fact.string_operation != XR_LIR_STRING_OP_APPEND_CELL && fact.string_operation != XR_LIR_STRING_OP_APPEND_STATE &&
             fact.string_operation != XR_LIR_STRING_OP_APPEND_REF) || !fact.target_value ||
            fact.target_value > b->homes->value_count || b->homes->values[fact.target_value].type != type)
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"String append lost its borrowed binding or suffix");
        return true;
    }
    if (b->homes->bindings[fact.value].inline_value) return true;
    XrtValuePlanSpec spec;
    if (!lir_home_binding_spec(b,type,&spec)) return false;
    if (spec.kind != XRT_VALUE_STRING && spec.kind != XRT_VALUE_MAP_STRING_I64 &&
        spec.kind != XRT_VALUE_MAP_STRING_STRING && spec.kind != XRT_VALUE_MAP_STRING_BOOL &&
        spec.kind != XRT_VALUE_MAP_STRING_F64 &&
        spec.kind != XRT_VALUE_SET_I64 && !xrt_value_kind_is_array(spec.kind)) return true;
    const XrLirValueHome *input = &b->homes->values[fact.target_value];
    if (input->type != type || input->offset != SIZE_MAX || input->first_owner != SIZE_MAX ||
        fact.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"borrowed binding copy lost its incoming formal");
    return true;
}
/* The payload of a Cell and the environment of a heap constructor have rows of
 * their own in the receiving image. */
static bool lir_home_identity_rows(LirHomeBuilder *b, XrLirValueHome *home, XrLirType type,
    const XrLirInstructionView *definition) {
    XrLirCellType cell;
    if (xr_lir_cell_value_type(b->compiler.input, type, &cell)) {
        XrtValuePlanSpec payload;
        uint32_t ordinal;
        if (!lir_home_spec(b, (XrLirValueLayoutKey){cell.payload, 0, 0}, &payload, &ordinal)) return false;
        home->cell_payload_type = ordinal + 1;
        return true;
    }
    if (!definition || definition->op != XR_LIR_FUNCTION_REF || definition->bits != XR_LIR_CLOSURE_OWNED) return true;
    XrLirClosureTarget target;
    const XrtValuePlan *plan = NULL;
    if (xr_lir_closure_target_view(b->compiler.input,
            (XrLirFunction){b->compiler.input, definition->callee}, &target) != XR_LIR_OK ||
        xr_lir_value_layouts_lookup(b->layouts, (XrLirValueLayoutKey){target.callable, 0, definition->callee},
            &plan, &home->environment_type) != XR_LIR_VALUE_LAYOUT_OK)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT,
            "heap closure constructor lost its environment layout");
    return true;
}
static bool lir_home_borrows_literal_key(const XrLirModule *module, const XrLirInstructionView *view) {
    if (view->op != XR_LIR_CALL_INTRINSIC) return false;
    XrLirIntrinsic intrinsic;
    return xr_lir_intrinsic_view(module, view->intrinsic, &intrinsic) == XR_LIR_OK &&
        xr_lir_map_intrinsic_valid(module, &intrinsic) && xr_lir_map_borrows_key(intrinsic.operation);
}

/* Managed owners and their last use stay in their defining block. Only
 * synchronous uses can borrow the execution's literal. A Map write retains
 * a new key itself before publication, just as when the caller owns a
 * separate reference, and a failing assertion retains its message. */
static bool lir_home_static_borrows(LirHomeCompiler *c, XrLirValueHome *values, size_t count) {
    enum { BORROW = 1, RELEASE = 2, OTHER = 4, LITERAL = 8, MODULE_ARRAY = 16 };
    uint8_t *uses = xr_calloc(count, sizeof(*uses));
    if (!uses) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OOM, "cannot classify static borrows");
    for (uint32_t block = 0; block < c->view.block_count; ++block) {
        XrLirBlock id; XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, block, &id); xr_lir_block_view(c->input, id, &view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView v;
            if (xr_lir_instruction_view(c->input, id, n, &v) != XR_LIR_OK) {
                xr_free(uses);
                return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "static borrow producer disappeared");
            }
            if (v.op == XR_LIR_STRING_LITERAL && v.result && v.result < count) uses[v.result] = LITERAL;
            uint32_t slot = xr_lir_internal_module_array_slot(c->input, c->function.id, &v);
            if (slot && v.result && v.result < count) {
                values[v.result].module_array_slot = slot;
                uses[v.result] = MODULE_ARRAY;
            }
        }
    }
    for (uint32_t block = 0; block < c->view.block_count; ++block) {
        XrLirBlock id; XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, block, &id); xr_lir_block_view(c->input, id, &view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView v;
            if (xr_lir_instruction_view(c->input, id, n, &v) != XR_LIR_OK) {
                xr_free(uses);
                return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "static borrow use disappeared");
            }
            for (uint32_t a = 0; a < v.operand_count; ++a) {
                uint32_t operand = v.operands[a];
                if (uses[operand] & MODULE_ARRAY) {
                    const XrLirArrayIntrinsic *array = v.op == XR_LIR_CALL_INTRINSIC ?
                        xr_lir_internal_array_intrinsic(c->input, v.intrinsic) : NULL;
                    if (v.op == XR_LIR_ARRAY_DROP) uses[operand] |= RELEASE;
                    else if (!a && array && (array->operation == XR_LIR_ARRAY_OP_GET ||
                        array->operation == XR_LIR_ARRAY_OP_LEN || array->operation == XR_LIR_ARRAY_OP_CAPACITY))
                        uses[operand] |= BORROW;
                    else uses[operand] |= OTHER;
                    continue;
                }
                /* A verified stationary String chain can forward a
                 * borrowed literal solely to retire it on either arm.
                 * Any actual read of a later parameter needs an owner. */
                uint32_t origin = values[operand].stationary_owner;
                if (origin && origin != operand && (uses[origin] & LITERAL)) {
                    uses[origin] |= v.op == XR_LIR_STRING_DROP ? RELEASE : OTHER;
                    continue;
                }
                if (!(uses[operand] & LITERAL)) continue;
                if (v.op == XR_LIR_STRING_DROP) uses[operand] |= RELEASE;
                else if (v.op == XR_LIR_PRINT) uses[operand] |= BORROW;
                else if (a == 1 && (xr_lir_string_role(c->input, &v) == XR_LIR_STRING_OP_APPEND_OWNED ||
                    v.op == XR_LIR_STRING_HELD_APPEND || v.op == XR_LIR_ASSERT_CONDITION ||
                    lir_home_borrows_literal_key(c->input, &v)))
                    uses[operand] |= BORROW;
                else uses[operand] |= OTHER;
            }
            for (uint32_t e = 0; e < v.edge_count; ++e) {
                const XrLirEdgeView *edge = &v.edges[e];
                const XrLirBlockData *target = &c->input->functions[c->function.id - 1].blocks[edge->target - 1];
                uint32_t offset = xr_lir_edge_parameter_offset(&v, e);
                for (uint32_t a = 0; a < edge->argument_count; ++a) {
                    uint32_t operand = edge->arguments[a], origin = values[operand].stationary_owner;
                    if (origin && (uses[origin] & LITERAL)) {
                        if (values[target->parameters[offset + a]].stationary_owner != origin) uses[origin] |= OTHER;
                    } else uses[operand] |= OTHER;
                }
            }
        }
    }
    for (size_t v = 1; v < count; ++v) {
        uint32_t producer = values[v].stationary_owner;
        values[v].literal_borrow = uses[producer ? producer : v] == (LITERAL | BORROW | RELEASE);
        if (uses[v] != (MODULE_ARRAY | BORROW | RELEASE)) values[v].module_array_slot = 0;
    }
    xr_free(uses);
    return true;
}

typedef struct LirHomeChain {
    uint32_t parent, producer;
    uint32_t binding_input, binding_output, handoff_source;
    /* The owner that a carried Cell gives back, and whether a carried Cell
     * takes this value over. */
    uint32_t carried;
    uint8_t rank;
    bool rejected, lent;
} LirHomeChain;

static uint32_t lir_home_chain_root(LirHomeChain *chains, uint32_t value) {
    while (chains[value].parent != value) {
        chains[value].parent = chains[chains[value].parent].parent;
        value = chains[value].parent;
    }
    return value;
}

static void lir_home_chain_join(LirHomeChain *chains, uint32_t source, uint32_t target, bool move) {
    uint32_t to = lir_home_chain_root(chains, target);
    if (!move || !chains[source].parent) { chains[to].rejected = true; return; }
    uint32_t from = lir_home_chain_root(chains, source);
    if (to == from) return;
    if (chains[to].rank < chains[from].rank) { uint32_t swap = to; to = from; from = swap; }
    LirHomeChain *root = &chains[to], *part = &chains[from];
    root->rejected |= part->rejected;
    if (!root->producer) root->producer = part->producer;
    if (root->rank == part->rank) ++root->rank;
    part->parent = to;
}

/* Pair the producer's existing last-use handoffs around a private Cell.
 * The Cell keeps its distinct physical slot through mutation. Its source home
 * is empty by the time the adjacent read and release return ownership. */
static bool lir_home_chain_bindings(LirHomeCompiler *c, const XrLirOwnershipPlan *plan,
    XrLirOwnershipFunction function, LirHomeChain *chains) {
    for (uint32_t n = 0; n < function.fact_count; ++n) {
        XrLirOwnershipFact fact;
        if (xr_lir_ownership_fact_at(plan, function.fact_offset + n, &fact) != XR_LIR_OK)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary binding fact disappeared");
        if (!xr_lir_identity_free_cell(fact.type, fact.array_element) ||
            fact.forwarding_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE)
            continue;
        bool create = fact.kind == XR_LIR_OWNERSHIP_BINDING_NEW;
        if ((!create && fact.kind != XR_LIR_OWNERSHIP_BINDING_READ) ||
            !fact.value || fact.value > c->view.value_count ||
            !fact.target_value || fact.target_value > c->view.value_count)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary binding lost its handoff");
        LirHomeChain *cell = &chains[fact.value];
        uint32_t *endpoint = create ? &cell->binding_input : &cell->binding_output;
        if (*endpoint)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary binding has conflicting handoffs");
        *endpoint = fact.target_value;
    }
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        const LirHomeChain *cell = &chains[v];
        if (!cell->binding_input || !cell->binding_output) continue;
        LirHomeChain *output = &chains[cell->binding_output];
        if (output->handoff_source)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary value has multiple handoff sources");
        output->handoff_source = cell->binding_input;
    }
    return true;
}

static bool lir_home_chain_producer(const XrLirFunctionData *f, uint32_t id);
static bool lir_home_endpoint_chain_start(const XrLirModule *module, const XrLirFunctionData *f, uint32_t id);
static bool lir_home_container_chain_start(const XrLirModule *module, const XrLirFunctionData *f, uint32_t id);
static bool lir_home_chain_type(const LirHomeBuilder *builder, const XrLirValueData *value);

/* A Cell that takes over an owner and gives it back in the same block is one
 * more name for that owner's slot: the edits between go through the Cell to
 * that slot, and neither handoff moves anything. */
static void lir_home_chain_carried(const LirHomeBuilder *builder, LirHomeChain *chains) {
    const LirHomeCompiler *c = &builder->compiler;
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t n = 1; n < block->instruction_count; ++n) {
            const XrLirInstructionView *before = &block->instructions[n - 1].view, *v = &block->instructions[n].view;
            if (before->op == XR_LIR_CELL_NEW && xr_lir_home_release(v->op) && v->operands[0] == before->operands[0] &&
                xr_lir_home_carrier_type(c->input, before->type)) {
                uint32_t source = before->operands[0];
                const XrLirValueData *value = &f->values[source - 1];
                if (value->block != b + 1 || !lir_home_chain_type(builder, value) ||
                    (!value->parameter && !lir_home_chain_producer(f, source) &&
                        !lir_home_container_chain_start(c->input, f, source) &&
                        !lir_home_endpoint_chain_start(c->input, f, source) &&
                        !chains[source].handoff_source)) continue;
                chains[before->result].binding_input = source;
                continue;
            }
            bool taken = v->op == XR_LIR_CELL_TAKE;
            if (!taken && (before->op != XR_LIR_CELL_READ || !xr_lir_home_carrier_release(v->op) ||
                    v->operands[0] != before->operands[0])) continue;
            LirHomeChain *cell = &chains[v->operands[0]];
            uint32_t source = cell->binding_input, output = taken ? v->result : before->result;
            if (!source || f->values[v->operands[0] - 1].block != b + 1 ||
                f->values[output - 1].type != f->values[source - 1].type ||
                f->values[output - 1].array_element != f->values[source - 1].array_element) continue;
            cell->carried = output;
            chains[source].lent = true;
            chains[output].handoff_source = source;
        }
    }
}

/* Hold and unhold move their operand's owner into a new SSA name without
 * replacing it. Like a Cell round trip, the result continues the operand's
 * chain instead of starting an independent definition, so a whole held
 * chain can keep its owner in one slot. */
static bool lir_home_hold_op(XrLirOp op) {
    return op == XR_LIR_ARRAY_HOLD || op == XR_LIR_ARRAY_UNHOLD || op == XR_LIR_STRING_HOLD || op == XR_LIR_STRING_UNHOLD;
}
static bool lir_home_chain_holds(LirHomeCompiler *c, const XrLirFunctionData *f, LirHomeChain *chains,
    const bool *split) {
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        for (uint32_t n = 0; n < block->instruction_count; ++n) {
            const XrLirInstructionView *i = &block->instructions[n].view;
            if (!lir_home_hold_op(i->op)) continue;
            if (!i->result || i->operand_count != 1)
                return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "held Array transfer lost its owner");
            if (split && split[i->result]) continue;
            if (chains[i->result].handoff_source)
                return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "held Array transfer has conflicting handoffs");
            chains[i->result].handoff_source = i->operands[0];
        }
    }
    return true;
}

static bool lir_home_chain_transfers(LirHomeCompiler *c, const XrLirOwnershipPlan *plan,
    XrLirOwnershipFunction function, LirHomeChain *chains) {
    for (uint32_t n = 0; n < function.fact_count; ++n) {
        XrLirOwnershipFact fact;
        if (xr_lir_ownership_fact_at(plan, function.fact_offset + n, &fact) != XR_LIR_OK)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary home fact disappeared");
        switch (fact.kind) {
        case XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER:
            if (chains[fact.target_value].parent)
                lir_home_chain_join(chains, fact.value, fact.target_value, fact.transfer_mode == XR_LIR_OWNERSHIP_TRANSFER_MOVE);
            break;
        /* An owned append writes its result beside the consumed owner, so
         * the two cannot share one slot. A return or consuming call only
         * moves the owner out of whatever slot its chain occupies. */
        case XR_LIR_OWNERSHIP_APPEND_TRANSFER:
            if (chains[fact.value].parent)
                chains[lir_home_chain_root(chains, fact.value)].rejected = true;
            break;
        default: break;
        }
    }
    return true;
}

/* Operand a of v ends that owner here: a release, a return, an owned
 * append's consumed source, a hold or unhold handoff, or a consumed call
 * argument. */
static bool lir_home_retires(const XrLirModule *module, const XrLirFunctionData *f,
    const XrLirInstructionView *v, uint32_t a) {
    switch (v->op) {
    case XR_LIR_HELD_DROP:
    case XR_LIR_ARRAY_DROP: case XR_LIR_STRING_DROP: case XR_LIR_MAP_DROP: case XR_LIR_VALUE_DROP:
    case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD: case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD:
    case XR_LIR_RET:
        return a == 0;
    case XR_LIR_CALL: case XR_LIR_INVOKE: case XR_LIR_CALL_INDIRECT: case XR_LIR_INVOKE_INDIRECT:
    case XR_LIR_GO: case XR_LIR_SCOPED_GO:
    case XR_LIR_CHANNEL_SEND: case XR_LIR_CHANNEL_TRY_SEND: case XR_LIR_CHANNEL_SEND_TIMEOUT:
        return xr_lir_internal_call_consumes(module, f, v, a);
    default:
        return a == 0 && xr_lir_string_role(module, v) == XR_LIR_STRING_OP_APPEND_OWNED;
    }
}
/* A chain may have several producers when its owners never overlap: in each
 * block, a new member is defined only after the previous one ended, so all
 * of them can occupy the one slot in turn. A second member live at once,
 * including two block parameters of one chain, keeps the chain moving. */
static bool lir_home_chain_disjoint(LirHomeCompiler *c, const XrLirFunctionData *f, LirHomeChain *chains) {
    uint32_t *live_in_block = xr_calloc((size_t)f->value_count + 1, sizeof(*live_in_block));
    if (!live_in_block) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OOM, "cannot check disjoint owner chains");
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        uint32_t stamp = b + 1;
        for (uint32_t p = 0; p < block->parameter_count; ++p) {
            uint32_t value = block->parameters[p];
            if (!chains[value].parent) continue;
            uint32_t root = lir_home_chain_root(chains, value);
            chains[root].rejected |= live_in_block[root] == stamp;
            live_in_block[root] = stamp;
        }
        for (uint32_t n = 0; n < block->instruction_count; ++n) {
            const XrLirInstructionView *v = &block->instructions[n].view;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t value = v->operands[a];
                /* A carried Cell keeps the owner it took over in the slot. */
                if (chains[value].parent && !chains[value].lent && lir_home_retires(c->input, f, v, a))
                    live_in_block[lir_home_chain_root(chains, value)] = 0;
                if (chains[value].carried && chains[value].carried == v->result)
                    live_in_block[lir_home_chain_root(chains, v->result)] = 0;
            }
            if (!v->result || !chains[v->result].parent) continue;
            uint32_t root = lir_home_chain_root(chains, v->result);
            chains[root].rejected |= live_in_block[root] == stamp;
            live_in_block[root] = stamp;
        }
    }
    xr_free(live_in_block);
    return true;
}

/* A MOVE carries a whole value including its non-owner bytes. Fixed
 * aggregates can share their exact layout as a unit. Dynamic sums,
 * workspace loans and borrowed results have a different transport. */
static bool lir_home_chain_type(const LirHomeBuilder *builder, const XrLirValueData *value) {
    const XrLirModule *module = builder->compiler.input;
    XrLirType type = value->type;
    if (xr_lir_identity_free_owner(type, value->array_element) || xr_lir_channel_endpoint(module, type) ||
        xr_lir_iterator_handle(type) || xr_lir_map_value_type(module, type)) return true;
    if (type == XR_LIR_ARRAY) return xr_lir_internal_array_element(module, value->array_element);
    XrLirTypeView shape;
    if (type < XR_LIR_TYPE_COUNT || xr_lir_type_view(module, type, &shape) != XR_LIR_OK ||
        (shape.kind != XR_LIR_TYPE_NULLABLE && shape.kind != XR_LIR_TYPE_RECORD &&
            shape.kind != XR_LIR_TYPE_TUPLE && shape.kind != XR_LIR_TYPE_CLASS)) return false;
    const XrtValuePlan *plan = NULL;
    XrtValuePlanSpec spec;
    uint32_t ordinal;
    return xr_lir_value_layouts_lookup(builder->layouts, (XrLirValueLayoutKey){type, 0, 0}, &plan, &ordinal) ==
        XR_LIR_VALUE_LAYOUT_OK && xrt_value_plan_view(plan, &spec) == XRT_MANAGED_OK &&
        spec.owned_count && !spec.dynamic_owners;
}

/* A String chain starts at an instruction that creates its own owner. String
 * values have no identity or finalizer, so like the fixed container payloads
 * below their one live owner can share a physical slot along a MOVE chain:
 * failure drain releases it from that slot, and no observer can tell when the
 * final release happens relative to other cleanup. The producing and dropping
 * instructions keep their sites, including a failure at a retain. */
static bool lir_home_chain_producer(const XrLirFunctionData *f, uint32_t id) {
    const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
    if (!definition || definition->type != XR_LIR_STRING) return false;
    switch (definition->op) {
    case XR_LIR_STRING_LITERAL: case XR_LIR_STRING_RETAIN: case XR_LIR_STRING_I64:
    case XR_LIR_STRING_F64: case XR_LIR_STRING_RUNE: case XR_LIR_STRING_CONCAT: case XR_LIR_STRING_SLICE:
    case XR_LIR_STRING_REPLACE:
    /* A held segment split from its owner chain starts at hold or unhold. */
    case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD:
    case XR_LIR_OWNER_EMPTY: case XR_LIR_CLASS_TAKE:
        return true;
    /* Reading a String Cell or module String copies the binding's owner
     * into this value's own home. */
    case XR_LIR_CELL_READ: case XR_LIR_CELL_TAKE: case XR_LIR_STATE_READ: {
        if (definition->operand_count != 1) return false;
        XrLirType binding = f->values[definition->operands[0] - 1].type;
        return binding == XR_LIR_STRING_CELL || binding == XR_LIR_STATE_REF;
    }
    default:
        return false;
    }
}

/* An endpoint chain starts where an instruction stores its own retained
 * reference in the value's home: a retain or a record field read. */
static bool lir_home_endpoint_chain_start(const XrLirModule *module, const XrLirFunctionData *f, uint32_t id) {
    const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
    return definition && xr_lir_channel_endpoint(module, definition->type) &&
        (definition->op == XR_LIR_VALUE_RETAIN || definition->op == XR_LIR_RECORD_FIELD ||
            definition->op == XR_LIR_OWNER_EMPTY);
}

static bool lir_home_container_chain_start(const XrLirModule *module, const XrLirFunctionData *f, uint32_t id) {
    const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, id);
    if (!definition) return false;
    /* Only complete owning results start chains. A SUM_GET borrow,
     * binding or caller parameter never supplies a home of its own. */
    switch (definition->op) {
    case XR_LIR_CALL: case XR_LIR_VALUE_RETAIN: case XR_LIR_RECORD_FIELD:
    case XR_LIR_RECORD_NEW: case XR_LIR_ARRAY_REF_READ: case XR_LIR_MAP_REF_READ:
    case XR_LIR_CLASS_FIELD: case XR_LIR_CLASS_TAKE: case XR_LIR_NULLABLE_NONE: case XR_LIR_NULLABLE_SOME:
    case XR_LIR_NULLABLE_UNWRAP: case XR_LIR_GENERATOR_NEW: case XR_LIR_STRING_RUNES:
    case XR_LIR_OWNER_EMPTY:
        return !xr_lir_channel_endpoint(module, definition->type);
    case XR_LIR_CELL_READ: case XR_LIR_CELL_TAKE:
        /* A read produces an independent snapshot, unless the verified
         * last-use handoff already attached it to the input chain. */
        return definition->type == XR_LIR_ARRAY || xr_lir_map_value_type(module, definition->type);
    default: break;
    }
    if (definition->type == XR_LIR_ARRAY) {
        /* A held segment split from its owner chain starts at hold or unhold. */
        if (definition->op == XR_LIR_ARRAY_RETAIN || definition->op == XR_LIR_ARRAY_HOLD ||
            definition->op == XR_LIR_ARRAY_UNHOLD || definition->op == XR_LIR_PARAMETER_ADOPT) return true;
    }
    if (definition->op == XR_LIR_CALL_INTRINSIC) {
        const XrLirArrayIntrinsic *shape = xr_lir_internal_array_intrinsic(module, definition->intrinsic);
        if (shape) return shape->operation == XR_LIR_ARRAY_OP_NEW || shape->operation == XR_LIR_ARRAY_OP_REPEAT ||
            shape->operation == XR_LIR_ARRAY_OP_WITH_CAPACITY || shape->operation == XR_LIR_ARRAY_OP_GET;
        XrLirIntrinsic entry;
        return xr_lir_intrinsic_view(module, definition->intrinsic, &entry) == XR_LIR_OK &&
            xr_lir_map_intrinsic_valid(module, &entry) &&
            (xr_lir_map_is_snapshot(entry.operation) || entry.operation == XR_LIR_MAP_OP_NEW ||
                entry.operation == XR_LIR_MAP_OP_GET || entry.operation == XR_LIR_MAP_OP_INDEX);
    }
    return definition->op == XR_LIR_MAP_LITERAL_NEW || definition->op == XR_LIR_MAP_RETAIN;
}


/* Every sealed MOVE chain has at most one live member at a time.
 * A certified binding round trip continues that same owner, even if the
 * mutation replaces its backing. COPY edges and overlapping owners do not
 * share homes. Explicit releases and checked operations keep their sites.
 * Failure drain sees the producer's full set of owner slots exactly once.
 * A split hold or unhold result starts its own chain instead of continuing
 * its operand's. */
static bool lir_home_chain_build(LirHomeBuilder *builder, const XrLirOwnershipPlan *plan,
    XrLirOwnershipFunction function, LirHomeChain *chains, const bool *split) {
    LirHomeCompiler *c = &builder->compiler;
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    if (!lir_home_chain_bindings(c, plan, function, chains) || !lir_home_chain_holds(c, f, chains, split))
        return false;
    lir_home_chain_carried(builder, chains);
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        const XrLirValueData *value = &f->values[v - 1];
        if (!lir_home_chain_type(builder, value) || !value->block) continue;
        chains[v].parent = v;
        if (!value->parameter && !chains[v].handoff_source) {
            chains[v].producer = v;
            chains[v].rejected = !lir_home_chain_producer(f, v) &&
                !lir_home_container_chain_start(c->input, f, v) && !lir_home_endpoint_chain_start(c->input, f, v);
        }
    }
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        uint32_t source = chains[v].handoff_source;
        if (!source) continue;
        if (!chains[source].parent || !chains[v].parent)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary handoff lost its value homes");
        lir_home_chain_join(chains, source, v, true);
    }
    if (!lir_home_chain_transfers(c, plan, function, chains)) return false;
    return lir_home_chain_disjoint(c, f, chains);
}

/* An owner chain that cannot stay in one slot as a whole, for example one
 * that is returned or starts at a String unwrapped from a Nullable, still
 * keeps each held segment stationary: its hold and unhold then move the
 * owner once per segment instead of at every loop edge. */
static bool lir_home_hold_splits(const XrLirFunctionData *f, LirHomeChain *chains, size_t count, bool **output) {
    bool *split = NULL;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            if (!lir_home_hold_op(i->op) || !chains[i->result].parent ||
                !chains[lir_home_chain_root(chains, i->result)].rejected) continue;
            if (!split && !(split = xr_calloc(count, sizeof(*split)))) return false;
            split[i->result] = true;
        }
    *output = split;
    return true;
}

static bool lir_home_stationary_owners(LirHomeBuilder *builder, const XrLirOwnershipPlan *plan,
    XrLirValueHome *values, size_t count) {
    LirHomeCompiler *c = &builder->compiler;
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    bool needed = false;
    for (uint32_t v = 0; v < f->value_count && !needed; ++v)
        needed = xr_lir_home_carrier_type(c->input, f->values[v].type) ||
            (lir_home_chain_type(builder, &f->values[v]) && ((f->values[v].parameter && f->values[v].block) ||
                f->values[v].held));
    if (!needed) return true;
    XrLirOwnershipFunction function;
    if (xr_lir_ownership_function_at(plan, c->function.id, &function) != XR_LIR_OK)
        return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary homes lost their ownership inventory");
    LirHomeChain *chains = xr_calloc(count, sizeof(*chains));
    if (!chains) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OOM, "cannot classify owner forwarding chains");
    bool *split = NULL;
    bool built = lir_home_chain_build(builder, plan, function, chains, NULL);
    if (built && !lir_home_hold_splits(f, chains, count, &split)) {
        xr_free(chains);
        return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OOM, "cannot split held owner chains");
    }
    if (built && split) {
        memset(chains, 0, count * sizeof(*chains));
        built = lir_home_chain_build(builder, plan, function, chains, split);
    }
    xr_free(split);
    if (!built) { xr_free(chains); return false; }
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        uint32_t member = chains[v].carried ? chains[v].carried : v;
        if (!chains[member].parent) continue;
        const LirHomeChain *root = &chains[lir_home_chain_root(chains, member)];
        if (root->rank && root->producer && !root->rejected)
            values[v].stationary_owner = root->producer;
    }
    xr_free(chains);
    return true;
}

/* The only operations a landing chain member may appear in, always as the
 * owner operand: a hold or unhold continues the chain, held reads, updates
 * and appends keep it, and a return ends it. */
static bool lir_landing_use(XrLirType type, XrLirOp op, uint32_t operand) {
    if (op == XR_LIR_RET) return operand == 0;
    if (op == XR_LIR_HELD_DROP) return operand == 0 && (type == XR_LIR_STRING || type == XR_LIR_ARRAY);
    switch (type == XR_LIR_STRING ? op : XR_LIR_OP_INVALID) {
    case XR_LIR_STRING_HOLD: case XR_LIR_STRING_UNHOLD: case XR_LIR_STRING_HELD_APPEND: case XR_LIR_STRING_HELD_LEN:
        return operand == 0;
    default: break;
    }
    switch (type == XR_LIR_ARRAY ? op : XR_LIR_OP_INVALID) {
    case XR_LIR_ARRAY_HOLD: case XR_LIR_ARRAY_UNHOLD:
    case XR_LIR_ARRAY_HELD_GET: case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH: case XR_LIR_ARRAY_HELD_LEN:
        return operand == 0;
    default:
        return false;
    }
}
static const XrLirBlockData *lir_landing_target(const XrLirFunctionData *f, const XrLirEdgeView *edge) {
    return edge->target && edge->target <= f->block_count ? &f->blocks[edge->target - 1] : NULL;
}
/* Failure edges deliver a status before the explicit owners. All incoming
 * arguments of a landing member must name the same chain, including the
 * owners that the failure arm will discard. */
static bool lir_landing_edges(const XrLirFunctionData *f, const XrLirInstructionView *i, const bool *members) {
    bool branch = i->op == XR_LIR_BR || i->op == XR_LIR_CONDBR || i->op == XR_LIR_FAIL_BR;
    for (uint32_t e = 0; e < i->edge_count; ++e) {
        const XrLirEdgeView *edge = &i->edges[e];
        const XrLirBlockData *target = lir_landing_target(f, edge);
        uint32_t offset = xr_lir_edge_parameter_offset(i, e);
        if (!target || offset > target->parameter_count || target->parameter_count - offset != edge->argument_count)
            return false;
        for (uint32_t p = 0; p < offset; ++p) if (members[target->parameters[p]]) return false;
        for (uint32_t a = 0; a < edge->argument_count; ++a) {
            bool member = members[edge->arguments[a]];
            if ((member && !branch) || members[target->parameters[offset + a]] != member) return false;
        }
    }
    return true;
}
static void lir_landing_forward(const XrLirFunctionData *f, bool *members, XrLirOp hold, XrLirOp unhold) {
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b)
            for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
                const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
                if ((i->op == hold || i->op == unhold) && i->operand_count == 1 &&
                    members[i->operands[0]] && i->result && !members[i->result])
                    changed = members[i->result] = true;
                for (uint32_t e = 0; e < i->edge_count; ++e) {
                    const XrLirBlockData *target = lir_landing_target(f, &i->edges[e]);
                    uint32_t offset = xr_lir_edge_parameter_offset(i, e);
                    for (uint32_t a = 0; target && a < i->edges[e].argument_count; ++a) {
                        if (!members[i->edges[e].arguments[a]] || a + offset >= target->parameter_count) continue;
                        uint32_t parameter = target->parameters[a + offset];
                        if (!members[parameter]) changed = members[parameter] = true;
                    }
                }
            }
    }
}

/* Grows the chain from the adopted owner through holds, unholds and edges,
 * then proves every use stays on it, every edge into a member carries a
 * member and every exit returns one. */
static bool lir_landing_chain(const XrLirFunctionData *f, uint32_t formal, XrLirType type, bool *members) {
    XrLirOp hold = type == XR_LIR_STRING ? XR_LIR_STRING_HOLD : XR_LIR_ARRAY_HOLD;
    XrLirOp unhold = type == XR_LIR_STRING ? XR_LIR_STRING_UNHOLD : XR_LIR_ARRAY_UNHOLD;
    uint32_t adopted = 0, formal_uses = 0;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            for (uint32_t a = 0; a < i->operand_count; ++a)
                if (i->operands[a] == formal) {
                    ++formal_uses;
                    if (i->op == XR_LIR_PARAMETER_ADOPT && i->type == type && i->result) adopted = i->result;
                }
            for (uint32_t e = 0; e < i->edge_count; ++e)
                for (uint32_t a = 0; a < i->edges[e].argument_count; ++a)
                    formal_uses += i->edges[e].arguments[a] == formal;
        }
    if (formal_uses != 1 || !adopted) return false;
    memset(members, 0, ((size_t)f->value_count + 1) * sizeof(*members));
    members[adopted] = true;
    lir_landing_forward(f, members, hold, unhold);
    bool returns = false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            if (xr_lir_function_exit(i->op) && i->op != XR_LIR_FAIL_RETURN) {
                if (i->op != XR_LIR_RET || i->operand_count != 1 || !members[i->operands[0]]) return false;
                returns = true;
            }
            for (uint32_t a = 0; a < i->operand_count; ++a)
                if (members[i->operands[a]] && !lir_landing_use(type, i->op, a)) return false;
            if (!lir_landing_edges(f, i, members)) return false;
        }
    return returns;
}
static bool lir_landing_map_change(const XrLirModule *module, const XrLirInstructionView *i) {
    XrLirIntrinsic entry;
    return i->op == XR_LIR_CALL_INTRINSIC && xr_lir_intrinsic_view(module, i->intrinsic, &entry) == XR_LIR_OK &&
        xr_lir_map_intrinsic_valid(module, &entry) && (entry.operation == XR_LIR_MAP_OP_SET ||
            entry.operation == XR_LIR_MAP_OP_REMOVE || entry.operation == XR_LIR_MAP_OP_CLEAR);
}
/* The two ways to have the content of a Cell: the Cell keeps an owner of its
 * own, or gives up the one it has. */
static bool lir_landing_map_read(const XrLirInstructionView *i, uint32_t cell) {
    return (i->op == XR_LIR_CELL_READ || i->op == XR_LIR_CELL_TAKE) && i->operand_count == 1 && i->operands[0] == cell;
}
/* A consumed Map's chain: the adopted owner initializes one Cell and is then
 * released; the Cell is only changed by Map operations, read and released;
 * each read feeds only a return via explicit success parameters. Track
 * those parameters separately from the input owners retired on either
 * exit of Cell construction. No mutation may follow a read. */
static bool lir_landing_map(const XrLirModule *module, const XrLirFunctionData *f, uint32_t formal, bool *members) {
    uint32_t adopted = 0, cell = 0, formal_uses = 0, drops = 0;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            for (uint32_t a = 0; a < i->operand_count; ++a)
                if (i->operands[a] == formal) {
                    ++formal_uses;
                    if (i->op == XR_LIR_PARAMETER_ADOPT && i->type == XR_LIR_MAP_STRING_I64 && i->result)
                        adopted = i->result;
                }
            for (uint32_t e = 0; e < i->edge_count; ++e)
                for (uint32_t a = 0; a < i->edges[e].argument_count; ++a)
                    formal_uses += i->edges[e].arguments[a] == formal;
        }
    if (formal_uses != 1 || !adopted) return false;
    memset(members, 0, ((size_t)f->value_count + 1) * sizeof(*members));
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            if (i->op != XR_LIR_CELL_NEW || i->type != XR_LIR_MAP_STRING_I64_CELL || i->operand_count != 1 ||
                i->operands[0] != adopted || !i->result) continue;
            if (cell) return false;
            cell = i->result;
        }
    if (!cell) return false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            if (lir_landing_map_read(i, cell) && i->result)
                members[i->result] = true;
        }
    lir_landing_forward(f, members, XR_LIR_OP_INVALID, XR_LIR_OP_INVALID);
    bool returns = false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrLirBlockData *block = &f->blocks[b];
        uint32_t read = 0;
        for (uint32_t p = 0; p < block->parameter_count; ++p)
            if (members[block->parameters[p]]) {
                if (read) return false;
                read = block->parameters[p];
            }
        for (uint32_t n = 0; n < block->instruction_count; ++n) {
            const XrLirInstructionView *i = &block->instructions[n].view;
            if (xr_lir_function_exit(i->op) && !(i->op == XR_LIR_FAIL_RETURN && !read)) {
                if (!read || i->op != XR_LIR_RET || i->operand_count != 1 || i->operands[0] != read) return false;
                returns = true;
            }
            for (uint32_t a = 0; a < i->operand_count; ++a) {
                uint32_t value = i->operands[a];
                if (members[value] && i->op != XR_LIR_RET) return false;
                if (value == cell && (a || (i->op != XR_LIR_MAP_CELL_DROP &&
                    (read || (!lir_landing_map_read(i, cell) && !lir_landing_map_change(module, i)))))) return false;
            }
            if (lir_landing_map_read(i, cell)) read = i->result;
            if (!lir_landing_edges(f, i, members)) return false;
            for (uint32_t e = 0; e < i->edge_count; ++e) {
                bool sent = false;
                for (uint32_t a = 0; a < i->edges[e].argument_count; ++a) {
                    uint32_t arg = i->edges[e].arguments[a];
                    if (arg == cell || (members[arg] && arg != read)) return false;
                    sent |= arg == read;
                }
                if (sent != (read && !(i->op == XR_LIR_FAIL_BR && e == 1))) return false;
            }
        }
    }
    if (!returns) return false;
    members[adopted] = members[cell] = true;
    lir_landing_forward(f, members, XR_LIR_OP_INVALID, XR_LIR_OP_INVALID);
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *i = &f->blocks[b].instructions[n].view;
            if (!lir_landing_edges(f, i, members)) return false;
            for (uint32_t a = 0; a < i->operand_count; ++a) {
                uint32_t value = i->operands[a];
                if (!members[value] || value == cell || i->op == XR_LIR_RET) continue;
                if (a || (i->op != XR_LIR_MAP_DROP && !(i->op == XR_LIR_CELL_NEW && i->result == cell)))
                    return false;
                drops += i->op == XR_LIR_MAP_DROP;
            }
        }
    /* Verified linear ownership requires one release per path. */
    return drops != 0;
}
XR_FUNCDEF uint32_t xr_lir_landing_formal(const XrLirModule *module, uint32_t function, bool *members) {
    if (!module || !function || function > module->function_count) return 0;
    const XrLirFunctionData *f = &module->functions[function - 1];
    if (!f->defined || f->kind != XR_LIR_FUNCTION_DEFINITION || f->error ||
        (f->result != XR_LIR_ARRAY && f->result != XR_LIR_STRING && f->result != XR_LIR_MAP_STRING_I64) ||
        !f->consumed_parameter_count || f->closure.callable || f->test_error_boundary ||
        f->value_count == UINT32_MAX) return 0;
    bool *scratch = members ? members : xr_calloc((size_t)f->value_count + 1, sizeof(*scratch));
    if (!scratch) return 0;
    uint32_t landing = 0;
    for (uint32_t k = 0; k < f->consumed_parameter_count && !landing; ++k) {
        uint32_t p = f->consumed_parameters[k];
        if (p < f->parameter_count && f->parameter_types[p] == f->result &&
            (f->result != XR_LIR_ARRAY || xr_lir_identity_free_owner(f->result, f->array_result)) &&
            (f->result == XR_LIR_MAP_STRING_I64 ? lir_landing_map(module, f, f->parameters[p], scratch) :
                lir_landing_chain(f, f->parameters[p], f->result, scratch))) landing = p + 1;
    }
    if (!landing && members) memset(members, 0, ((size_t)f->value_count + 1) * sizeof(*members));
    if (!members) xr_free(scratch);
    return landing;
}

/* Every member of the landing chain names the landing formal and the adopted
 * owner, replacing any per-segment stationary chain it had. */
static bool lir_home_landing(LirHomeBuilder *b, XrLirValueHome *values, size_t count) {
    LirHomeCompiler *c = &b->compiler;
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    if (!f->consumed_parameter_count ||
        (f->result != XR_LIR_ARRAY && f->result != XR_LIR_STRING && f->result != XR_LIR_MAP_STRING_I64)) return true;
    bool *members = xr_calloc(count, sizeof(*members));
    if (!members) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OOM, "cannot classify the landing chain");
    uint32_t landing = xr_lir_landing_formal(c->input, c->function.id, members), adopted = 0;
    for (uint32_t v = 1; landing && v < count; ++v) {
        const XrLirInstructionView *definition = members[v] ? xr_lir_internal_value_definition(f, v) : NULL;
        if (definition && definition->op == XR_LIR_PARAMETER_ADOPT) adopted = v;
    }
    for (uint32_t v = 1; adopted && v < count; ++v) {
        if (!members[v]) continue;
        /* A Map Cell is a binding, not a value: its binding lands instead. */
        if (f->values[v - 1].type == XR_LIR_MAP_STRING_I64_CELL) {
            values[v].stationary_owner = 0;
            b->landing_cell = v;
            continue;
        }
        values[v].landing = true;
        values[v].stationary_owner = adopted;
    }
    if (b->landing_cell) b->landing_owner = adopted;
    xr_free(members);
    if (landing && !adopted) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "landing chain lost its adopted owner");
    b->homes->landing_parameter = landing;
    return true;
}
/* Whether V changes the Array that OWNER holds, and nothing else. */
static bool lir_home_array_edit(const XrLirModule *module, const XrLirInstructionView *v, uint32_t owner) {
    if (v->result || v->edge_count || !v->operand_count || v->operands[0] != owner) return false;
    for (uint32_t a = 1; a < v->operand_count; ++a) if (v->operands[a] == owner) return false;
    if (v->op == XR_LIR_ARRAY_HELD_SET || v->op == XR_LIR_ARRAY_HELD_PUSH || v->op == XR_LIR_ARRAY_CUT) return true;
    const XrLirArrayIntrinsic *shape = v->op == XR_LIR_CALL_INTRINSIC ?
        xr_lir_internal_array_intrinsic(module, v->intrinsic) : NULL;
    return shape && !xr_lir_task_handle(xr_lir_array_intrinsic_element(shape)) &&
        (shape->operation == XR_LIR_ARRAY_OP_SET || shape->operation == XR_LIR_ARRAY_OP_PUSH ||
            shape->operation == XR_LIR_ARRAY_OP_APPEND_BYTES || shape->operation == XR_LIR_ARRAY_OP_REPEAT_BYTES);
}
/* Follows the Array that the class take at N gets until the same field has it
 * back. Returns the position behind that, or zero if anything but the edits
 * runs in between. MARK names the take in the homes of the values passed. */
static uint32_t lir_home_array_field(const XrLirModule *module, const XrLirBlockData *block, uint32_t n,
    XrLirValueHome *mark) {
    const XrLirInstructionView *take = &block->instructions[n].view;
    uint32_t owner = take->result, cell = 0;
    for (uint32_t i = n + 1; i < block->instruction_count; ++i) {
        const XrLirInstructionView *v = &block->instructions[i].view;
        const uint32_t first = v->operand_count ? v->operands[0] : 0;
        if (v->op == XR_LIR_CLASS_WRITE) {
            const XrLirInstructionView *drop = i + 1 < block->instruction_count ? &block->instructions[i + 1].view : NULL;
            return !cell && first == take->operands[0] && v->bits == take->bits && v->operands[1] == owner &&
                drop && drop->op == XR_LIR_ARRAY_DROP && drop->operands[0] == owner ? i + 2 : 0;
        }
        if (cell ? first == cell : first == owner && v->type == XR_LIR_ARRAY_CELL) {
            if (v->op == XR_LIR_CELL_NEW) cell = v->result;
            else if (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_TAKE) owner = v->result;
            else if (v->op == XR_LIR_ARRAY_CELL_DROP) cell = 0;
            else if (!lir_home_array_edit(module, v, cell)) return 0;
        } else if (first == owner && (v->op == XR_LIR_ARRAY_HOLD || v->op == XR_LIR_ARRAY_UNHOLD)) owner = v->result;
        else if (!(cell && first == owner && v->op == XR_LIR_ARRAY_DROP) && !lir_home_array_edit(module, v, owner)) return 0;
        if (mark && v->result) mark[v->result].field_owner = take->result;
    }
    return 0;
}
/* The same for the integer that the read at N gets and one call borrows. The
 * object stays where it is while a call that cannot suspend runs. */
static uint32_t lir_home_integer_field(const XrLirModule *module, const XrLirBlockData *block, uint32_t n,
    XrLirValueHome *mark) {
    const XrLirInstructionView *read = &block->instructions[n].view;
    if (block->instruction_count - n < 5) return 0;
    const XrLirInstructionView *cell = &block->instructions[n + 1].view;
    if (cell->op != XR_LIR_CELL_NEW || cell->type != XR_LIR_I64_CELL || cell->operands[0] != read->result) return 0;
    uint32_t i = n + 2;
    while (i + 2 < block->instruction_count && block->instructions[i].view.op == XR_LIR_CONST) ++i;
    if (i + 2 >= block->instruction_count) return 0;
    const XrLirInstructionView *call = &block->instructions[i].view, *back = &block->instructions[i + 1].view,
        *write = &block->instructions[i + 2].view;
    if (call->op != XR_LIR_CALL || module->functions[call->callee - 1].may_suspend ||
        back->op != XR_LIR_CELL_READ || back->operands[0] != cell->result ||
        write->op != XR_LIR_CLASS_WRITE || write->operands[0] != read->operands[0] || write->bits != read->bits ||
        write->operands[1] != back->result) return 0;
    uint32_t lent = 0;
    for (uint32_t a = 0; a < call->operand_count; ++a) {
        if (call->operands[a] == read->result) return 0;
        lent += call->operands[a] == cell->result;
    }
    if (lent != 1) return 0;
    if (mark) mark[cell->result].field_owner = mark[back->result].field_owner = read->result;
    return i + 3;
}
/* The position behind an edit that starts at N and leaves the value in its
 * field, or zero. An Array that an edit returned and nobody uses is one. */
static uint32_t lir_home_field_edit(const XrLirModule *module, const XrLirBlockData *block, uint32_t n,
    XrLirValueHome *mark) {
    const XrLirInstructionView *v = &block->instructions[n].view;
    if (mark) mark[v->result].field_owner = v->result;
    if (v->op == XR_LIR_CLASS_TAKE && v->type == XR_LIR_ARRAY) return lir_home_array_field(module, block, n, mark);
    if (v->op != XR_LIR_CLASS_FIELD || n + 1 >= block->instruction_count) return 0;
    if (v->type == XR_LIR_I64) return lir_home_integer_field(module, block, n, mark);
    const XrLirInstructionView *drop = &block->instructions[n + 1].view;
    return drop->op == XR_LIR_ARRAY_DROP && drop->operands[0] == v->result ? n + 2 : 0;
}
/* Nothing ends an integer, so another instruction may still use one that an
 * edit passes. Then the edit works on a copy. */
static void lir_home_integer_use(const XrLirModule *module, const XrLirFunctionData *f, XrLirValueHome *values,
    uint32_t value, uint32_t block, uint32_t n) {
    const uint32_t owner = values[value].field_owner;
    const XrLirInstructionView *read = owner ? xr_lir_internal_value_definition(f, owner) : NULL;
    if (!read || read->op != XR_LIR_CLASS_FIELD || read->type != XR_LIR_I64) return;
    const XrLirValueData *start = &f->values[owner - 1];
    const XrLirBlockData *home = &f->blocks[start->block - 1];
    const uint32_t end = lir_home_field_edit(module, home, start->instruction, NULL);
    if (start->block == block && n > start->instruction && n < end) return;
    for (uint32_t i = start->instruction; i < end; ++i)
        if (home->instructions[i].view.result) values[home->instructions[i].view.result].field_owner = 0;
}
static void lir_home_field_edits(const LirHomeCompiler *c, XrLirValueHome *values) {
    const XrLirFunctionData *f = &c->input->functions[c->function.id - 1];
    bool integers = false;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const uint32_t end = lir_home_field_edit(c->input, &f->blocks[b], n, NULL);
            if (!end) continue;
            integers |= f->blocks[b].instructions[n].view.type == XR_LIR_I64;
            (void)lir_home_field_edit(c->input, &f->blocks[b], n, values);
            n = end - 1;
        }
    for (uint32_t b = 0; integers && b < f->block_count; ++b)
        for (uint32_t n = 0; n < f->blocks[b].instruction_count; ++n) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[n].view;
            for (uint32_t a = 0; a < v->operand_count; ++a)
                lir_home_integer_use(c->input, f, values, v->operands[a], b + 1, n);
            for (uint32_t e = 0; e < v->edge_count; ++e)
                for (uint32_t a = 0; a < v->edges[e].argument_count; ++a)
                    lir_home_integer_use(c->input, f, values, v->edges[e].arguments[a], b + 1, n);
        }
    for (uint32_t v = 1; v <= f->value_count; ++v) if (values[v].field_owner) values[v].stationary_owner = 0;
}
static bool lir_home_values(LirHomeBuilder *b, const XrLirOwnershipPlan *ownership) {
    LirHomeCompiler *c = &b->compiler;
    size_t count = (size_t)c->view.value_count + 1;
    if (count > SIZE_MAX / sizeof(XrLirValueHome)) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OVERFLOW, "activation home directory overflows");
    XrLirValueHome *values = xr_malloc(count * sizeof(*values));
    if (!values) return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_OOM, "cannot own activation home directory");
    b->homes->values = values;
    for (size_t v = 0; v < count; ++v) values[v] = (XrLirValueHome){.type=0,
        .offset=SIZE_MAX, .first_owner=SIZE_MAX, .temporary_offset=SIZE_MAX, .temporary_first_owner=SIZE_MAX,
        .view_parameter=UINT32_MAX};
    if (!lir_home_stationary_owners(b, ownership, values, count)) return false;
    if (!lir_home_landing(b, values, count) || !lir_home_static_borrows(c, values, count)) return false;
    if (b->edits_fields) lir_home_field_edits(c, values);
    for (size_t index = 1; index <= c->view.value_count; ++index) {
        uint32_t v = (uint32_t)index;
        XrLirType type; XrLirValueLayoutKey key;
        if (xr_lir_value_type(c->input, (XrLirValue){c->input, c->function.id, v}, &type) != XR_LIR_OK)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "activation value is unreadable");
        if (!lir_home_key(c->input, c->function, v, type, &key)) continue;
        XrtValuePlanSpec spec; uint32_t ordinal;
        if (!lir_home_spec(b, key, &spec, &ordinal)) return false;
        if (!spec.owned_count && !xrt_value_kind_has_fields(spec.kind) && spec.kind != XRT_VALUE_NULLABLE &&
            spec.kind != XRT_VALUE_FIXED_INT && spec.kind != XRT_VALUE_SUM &&
            !xrt_value_kind_is_window(spec.kind)) continue;
        XrLirValueHome *home = &values[v];
        home->type = ordinal + 1; home->size = spec.size; home->owner_count = spec.owned_count;
        if (home->module_array_slot || home->field_owner) {
            home->owner_count = 0;
            continue;
        }
        /* A SUM_GET of an owner field borrows it from the sum for one block:
         * no slot, row or span of its own, like a borrowed formal. */
        const XrLirInstructionView *definition =
            xr_lir_internal_value_definition(&c->input->functions[c->function.id - 1], v);
        if (definition && definition->op == XR_LIR_SUM_GET && xr_lir_block_owner_type(c->input, type)) {
            home->owner_count = 0;
            home->borrow_source = definition->operands[0];
            continue;
        }
        if (spec.dynamic_owners) {
            home->owner_count = 0;
            for (uint32_t p = 0; p < c->view.parameter_count; ++p)
                if (c->view.parameters[p] == v) home->parameter = p + 1;
            if (home->parameter || home->landing || home->stationary_owner || home->literal_borrow) {
                if (!home->parameter)
                    return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_UNSUPPORTED, "a value whose owners a sum tag selects cannot share another home");
                continue;
            }
            if (!lir_home_reserve_value(b, home->type, &home->offset, &home->value_home)) return false;
            continue;
        }
        if (!lir_home_identity_rows(b, home, type, definition)) return false;
        /* A C function is its entry alone. */
        bool borrowed = (spec.kind == XRT_VALUE_FUNCTION && (spec.signature.flags & XRT_VALUE_C_ABI)) ||
            ((spec.kind == XRT_VALUE_FUNCTION || spec.kind == XRT_VALUE_CELL) &&
                xr_lir_internal_unowned_value(&c->input->functions[c->function.id - 1], v));
        if (borrowed) { home->owner_count = 0; spec.owned_count = 0; spec.owned_offsets = NULL; }
        for (uint32_t p = 0; p < c->view.parameter_count; ++p)
            if (c->view.parameters[p] == v) home->parameter = p + 1;
        bool slice = xrt_value_kind_is_window(spec.kind);
        if (home->landing && (slice || spec.owned_count != 1 || spec.size != sizeof(XrtManagedHeader *) ||
            (!xrt_value_kind_is_array(spec.kind) && spec.kind != XRT_VALUE_STRING && spec.kind != XRT_VALUE_MAP_STRING_I64)))
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "landing chain lost its single owner Header");
        if (slice) { if (!lir_home_slice(b, home, v)) return false; }
        else if (!home->parameter && !home->landing && !home->literal_borrow &&
            (!home->stationary_owner || home->stationary_owner == v) &&
            !lir_home_reserve(b, &spec, &home->offset, &home->first_owner)) return false;
        if (borrowed) home->first_owner = SIZE_MAX;
        if (!lir_home_byte_spans(b, home, &spec)) return false;
    }
    for (uint32_t v = 1; v <= c->view.value_count; ++v) {
        XrLirValueHome *home = &values[v];
        if (home->landing) {
            if (home->type != values[home->stationary_owner].type || home->owner_count != 1)
                return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "landing chain lost its one Array type");
            continue;
        }
        /* A carried Cell has no value home. Its binding names the slot. */
        if (!home->stationary_owner || home->stationary_owner == v ||
            xr_lir_home_carrier_type(c->input, c->input->functions[c->function.id - 1].values[v - 1].type)) continue;
        const XrLirValueHome *owner = &values[home->stationary_owner];
        if (home->literal_borrow && owner->literal_borrow && home->type == owner->type && owner->owner_count == 1)
            continue;
        if (home->type != owner->type || !owner->owner_count || owner->owner_count != home->owner_count ||
            owner->size != home->size || owner->first_owner == SIZE_MAX || owner->offset == SIZE_MAX)
            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary value lost its producer layout");
        home->offset = owner->offset;
        home->first_owner = owner->first_owner;
    }
    for (uint32_t block = 0; block < c->view.block_count; ++block) {
        XrLirBlock id; XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, block, &id); xr_lir_block_view(c->input, id, &view);
        for (uint32_t p = 0; p < view.parameter_count; ++p) {
            XrLirValueHome *home = &values[view.parameters[p]];
            if (!lir_home_staging_row(b, home)) return false;
            if (home->type && !home->owner_count && !lir_home_temporary(b, home)) return false;
        }
    }
    for (uint32_t v = 1; b->homes->landing_parameter && v <= c->view.value_count; ++v)
        if (values[v].landing) values[v].parameter = b->homes->landing_parameter;
    XrLirValueLayoutKey key; XrtValuePlanSpec result;
    if (lir_home_key(c->input, c->function, 0, c->view.result, &key)) {
        uint32_t ordinal;
        if (!lir_home_spec(b, key, &result, &ordinal)) return false;
        b->homes->result_type = ordinal + 1;
        if (xrt_value_kind_is_window(result.kind)) {
            XrLirSliceFunctionFact fact;
            if (xr_lir_slice_function_fact(c->input,c->function.id,&fact) != XR_LIR_OK ||
                !fact.available || fact.result_parameter >= c->view.parameter_count)
                return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_ARGUMENT,"Slice result lost its unique borrowed origin");
            b->homes->view_result_parameter = fact.result_parameter;
        }
    }
    return true;
}
static int lir_home_edge_order(const void *left, const void *right) {
    const XrLirHomeEvent *a = *(const XrLirHomeEvent *const *)left;
    const XrLirHomeEvent *c = *(const XrLirHomeEvent *const *)right;
    if (a->block != c->block) return a->block < c->block ? -1 : 1;
    if (a->edge != c->edge) return a->edge < c->edge ? -1 : 1;
    return a->argument < c->argument ? -1 : a->argument != c->argument;
}
static bool lir_home_header_stage(LirHomeBuilder *b, const XrLirValueHome *source,
    const XrLirValueHome *target, XrLirHomeWorkspace workspace, XrLirHomeTransfer *transfer) {
    if (!source->parameter || source->view_storage) return true;
    const XrtValuePlan *plan = NULL; XrLirValueLayoutKey key; XrtValuePlanSpec spec;
    if (xr_lir_value_layouts_at(b->layouts,source->type - 1,&key,&plan) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan,&spec) != XRT_MANAGED_OK)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"borrowed Header edge lost its receiving plan");
    if (key.type != XR_LIR_SET_I64) return true;
    if (spec.kind != XRT_VALUE_SET_I64 || spec.size != sizeof(XrtManagedHeader *) ||
        spec.owned_count != 1 || spec.owned_offsets[0] != 0 || source->type != target->type ||
        source->owner_count != 1 || source->offset != SIZE_MAX || source->first_owner != SIZE_MAX ||
        target->parameter || target->owner_count != 1 || target->offset == SIZE_MAX ||
        target->first_owner == SIZE_MAX || transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY ||
        transfer->hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_NONE)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"borrowed Set edge lost its actual formal COPY");
    workspace.kind = XR_LIR_HOME_WORKSPACE_HEADER_BORROW_STAGE;
    workspace.type = target->type; workspace.value = transfer->source;
    workspace.temporary_offset = workspace.temporary_first_owner = SIZE_MAX;
    if (!lir_home_reserve(b,&spec,&workspace.offset,&workspace.first_owner)) return false;
    transfer->borrowed_owner_workspace = b->workspaces.count;
    return lir_home_append(b,&b->workspaces,&workspace);
}
static bool lir_home_slice_stage(LirHomeBuilder *b, const XrLirValueHome *source,
    const XrLirValueHome *target, XrLirHomeWorkspace workspace, XrLirHomeTransfer *transfer) {
    if (source->view_storage != XR_LIR_SLICE_STORAGE_BORROWED_FORMAL) return true;
    if (!source->parameter || source->view_workspace || source->owner_count ||
        source->offset != SIZE_MAX || source->first_owner != SIZE_MAX ||
        target->view_storage != XR_LIR_SLICE_STORAGE_LOCAL_KEEPER || !target->view_workspace ||
        transfer->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
        transfer->hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY)
        return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"Slice formal edge lost its borrowed COPY hold");
    size_t leaf = 0;
    XrtValuePlanSpec spec = {.size=sizeof(XrtManagedHeader *),.alignment=_Alignof(XrtManagedHeader *),
        .owned_offsets=&leaf,.owned_count=1};
    workspace.kind = XR_LIR_HOME_WORKSPACE_VIEW_BORROW_STAGE;
    workspace.type = target->type; workspace.value = transfer->source;
    workspace.temporary_offset = workspace.temporary_first_owner = SIZE_MAX;
    if (!lir_home_reserve(b,&spec,&workspace.offset,&workspace.first_owner)) return false;
    transfer->borrowed_owner_workspace = b->workspaces.count;
    return lir_home_append(b,&b->workspaces,&workspace);
}
static bool lir_home_positions(LirHomeBuilder *b, const XrLirHomeEvent *const *selected, size_t selected_count) {
    LirHomeCompiler *c = &b->compiler;
    const XrLirValueHome *values = b->homes->values;
    size_t position = 0;
    for (uint32_t block = 0; block < c->view.block_count; ++block) {
        XrLirBlock id; XrLirBlockView view;
        xr_lir_block_at(c->input, c->function, block, &id); xr_lir_block_view(c->input, id, &view);
        for (uint32_t n = 0; n < view.instruction_count; ++n) {
            XrLirInstructionView instruction; xr_lir_instruction_view(c->input, id, n, &instruction);
            if (instruction.op == XR_LIR_CALL) {
                XrLirHomeCall call = {.block=id.id,.instruction=n + 1,.callee=instruction.callee,
                    .result=instruction.result,.first=b->arguments.count,.count=instruction.operand_count,
                    .view_result_parameter=UINT32_MAX,
                    .landing_argument=xr_lir_landing_formal(c->input, instruction.callee, NULL)};
                if (call.landing_argument && (!instruction.result || !values[instruction.result].owner_count ||
                    values[instruction.result].first_owner == SIZE_MAX ||
                    values[instruction.operands[call.landing_argument - 1]].first_owner == SIZE_MAX))
                    return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_ARGUMENT,"landing call lost its caller owner slots");
                if (instruction.result && values[instruction.result].view_storage) {
                    XrLirSliceFunctionFact callee;
                    if (xr_lir_slice_function_fact(c->input,instruction.callee,&callee) != XR_LIR_OK ||
                        !callee.available || callee.result_parameter >= instruction.operand_count ||
                        values[instruction.result].view_storage != XR_LIR_SLICE_STORAGE_LOCAL_KEEPER)
                        return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_ARGUMENT,"Slice call lost its receiving landing");
                    call.view_result_workspace = values[instruction.result].view_workspace;
                    call.view_result_parameter = callee.result_parameter;
                    call.view_result_source_argument = instruction.operands[callee.result_parameter];
                    if (values[call.view_result_source_argument].type != values[instruction.result].type)
                        return lir_home_fail(c,XR_LIR_VALUE_LAYOUT_ARGUMENT,"Slice call lost its same-family input origin");
                }
                bool typed = instruction.result && values[instruction.result].type != 0;
                const XrLirFunctionData *target = &c->input->functions[instruction.callee - 1];
                for (uint32_t p = 0; p < instruction.operand_count; ++p) {
                    uint32_t value = instruction.operands[p];
                    typed |= target->parameter_types[p] == XR_LIR_I64_REF || values[value].type != 0 ||
                        (b->homes->bindings && b->homes->bindings[value].type != 0);
                }
                if (typed) {
                    for (uint32_t p = 0; p < instruction.operand_count; ++p)
                        if (!lir_home_append(b, &b->arguments, &instruction.operands[p])) return false;
                    if (!lir_home_append(b, &b->calls, &call)) return false;
                }
            }
            for (uint32_t e = 0; e < instruction.edge_count; ++e) {
                XrLirEdgeView edge = instruction.edges[e]; XrLirBlockView target;
                xr_lir_block_view(c->input, (XrLirBlock){c->input, c->function.id, edge.target}, &target);
                XrLirHomeEdge row = {.block=id.id,.edge=e + 1,.target_block=edge.target,.first=b->transfers.count};
                uint32_t offset = xr_lir_edge_parameter_offset(&instruction, e);
                for (uint32_t p = 0; p < edge.argument_count; ++p) {
                    const XrLirHomeEvent *event = position < selected_count ? selected[position] : NULL;
                    bool matched = event && event->block == id.id && event->edge == e + 1 && event->argument == p;
                    if (matched) {
                        if (event->source != edge.arguments[p] || event->target != target.parameters[p + offset] ||
                            event->target_block != edge.target || event->instruction != n + 1)
                            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "selected transfer lost its verified source or target");
                        ++position;
                    }
                    if (values[target.parameters[p + offset]].type == 0) continue;
                    const XrLirValueHome *receiver = &values[target.parameters[p + offset]];
                    if (values[edge.arguments[p]].type != receiver->type ||
                        (receiver->value_home && !receiver->temporary_value_home && !receiver->landing))
                        return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "selected edge lost its exact receiving homes");
                    if (values[target.parameters[p + offset]].owner_count && !matched)
                        return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "owned edge has no verified transfer event");
                    if (xr_lir_home_stationary_edge(b->homes, edge.arguments[p], target.parameters[p + offset])) {
                        if (!matched || event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE)
                            return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "stationary owner requires its original MOVE");
                        continue;
                    }
                    bool slice = values[target.parameters[p + offset]].view_storage != XR_LIR_SLICE_STORAGE_NONE;
                    if (slice && (!matched || !values[edge.arguments[p]].view_storage ||
                        event->view_storage != values[edge.arguments[p]].view_storage ||
                        event->transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_BORROW ||
                        event->hold_transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_COPY))
                        return lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "Slice edge lost its verified loan keeper copy");
                    XrLirHomeTransfer transfer = {.source=edge.arguments[p],.target=target.parameters[p + offset],
                        .transfer_mode=matched ? event->transfer_mode : XR_LIR_OWNERSHIP_TRANSFER_NONE,
                        .hold_transfer_mode=matched ? event->hold_transfer_mode : XR_LIR_OWNERSHIP_TRANSFER_NONE,
                        .source_workspace=slice ? values[edge.arguments[p]].view_workspace : 0,
                        .target_workspace=slice ? values[target.parameters[p + offset]].view_workspace : 0,
                        .borrowed_owner_workspace=SIZE_MAX,
                        .source_storage=slice ? values[edge.arguments[p]].view_storage : XR_LIR_SLICE_STORAGE_NONE};
                    if (!lir_home_header_stage(b,&values[transfer.source],&values[transfer.target],
                        (XrLirHomeWorkspace){.block=id.id,.instruction=n + 1},&transfer)) return false;
                    if (slice && !lir_home_slice_stage(b,&values[transfer.source],&values[transfer.target],
                        (XrLirHomeWorkspace){.block=id.id,.instruction=n + 1},&transfer)) return false;
                    if (!lir_home_append(b, &b->transfers, &transfer)) return false;
                    ++row.count;
                }
                if (row.count && !lir_home_append(b, &b->edges, &row)) return false;
            }
        }
    }
    return position == selected_count || lir_home_fail(c, XR_LIR_VALUE_LAYOUT_ARGUMENT, "selected transfer has no matching edge");
}
/* Loan and ordinary owner events are collected independently. Sort only
 * their existing positions once, then merge while projecting real LIR edges. */
static bool lir_home_edges(LirHomeBuilder *b) {
    size_t count = 0;
    const XrLirHomeEvent *events = b->events.data;
    for (size_t i = 0; i < b->events.count; ++i)
        count += events[i].kind == XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER;
    if (!count) return lir_home_positions(b, NULL, 0);
    if (count > SIZE_MAX / sizeof(XrLirHomeEvent *))
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_OVERFLOW, "edge event index overflows");
    const XrLirHomeEvent **selected = xr_malloc(count * sizeof(*selected));
    if (!selected) return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_OOM, "edge event index allocation failed");
    size_t next = 0;
    for (size_t i = 0; i < b->events.count; ++i)
        if (events[i].kind == XR_LIR_OWNERSHIP_SELECTED_EDGE_TRANSFER) selected[next++] = &events[i];
    qsort(selected, count, sizeof(*selected), lir_home_edge_order);
    bool result = lir_home_positions(b, selected, count);
    xr_free(selected);
    return result;
}
/* An empty owner, or one taken from a binding that some way emptied before,
 * leaves every value that an edge, a hold or an unhold fills from it perhaps
 * empty as well. */
static void lir_home_vacancies(LirHomeBuilder *b) {
    const XrLirFunctionData *f = &b->compiler.input->functions[b->compiler.function.id - 1];
    XrLirValueHome *homes = (XrLirValueHome *)b->homes->values;
    bool changed = false;
    for (uint32_t v = 1; v <= f->value_count; ++v) {
        const XrLirInstructionView *made = xr_lir_internal_value_definition(f, v);
        homes[v].vacant = made && (made->op == XR_LIR_OWNER_EMPTY ||
            (made->op == XR_LIR_CELL_TAKE && made->bits));
        changed |= homes[v].vacant;
    }
    while (changed) {
        changed = false;
        for (uint32_t block = 0; block < f->block_count; ++block)
            for (uint32_t n = 0; n < f->blocks[block].instruction_count; ++n) {
                const XrLirInstructionView *v = &f->blocks[block].instructions[n].view;
                if (lir_home_hold_op(v->op) && homes[v->operands[0]].vacant && !homes[v->result].vacant)
                    changed = homes[v->result].vacant = true;
                for (uint32_t e = 0; e < v->edge_count; ++e) {
                    const XrLirBlockData *target = &f->blocks[v->edges[e].target - 1];
                    uint32_t first = xr_lir_edge_parameter_offset(v, e);
                    for (uint32_t a = 0; a < v->edges[e].argument_count; ++a) {
                        XrLirValueHome *into = &homes[target->parameters[first + a]];
                        if (homes[v->edges[e].arguments[a]].vacant && !into->vacant)
                            changed = into->vacant = true;
                    }
                }
            }
    }
}
static bool lir_home_function(LirHomeBuilder *b, const XrLirOwnershipPlan *ownership) {
    XrLirOwnershipFunction function;
    if (xr_lir_ownership_function_at(ownership, b->compiler.function.id, &function) != XR_LIR_OK)
        return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "function has no verified ownership inventory");
    b->homes->unmodeled = function.unmodeled;
    if (!lir_home_values(b,ownership) || !lir_home_bindings(b)) return false;
    lir_home_vacancies(b);
    for (uint32_t i = 0; i < function.fact_count; ++i) {
        XrLirOwnershipFact fact;
        if (xr_lir_ownership_fact_at(ownership, function.fact_offset + i, &fact) != XR_LIR_OK)
            return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "ownership event disappeared during projection");
        if ((uint32_t)fact.view_cleanup>XR_LIR_SLICE_CLEANUP_UNCONSTRUCTED ||
            (fact.view_cleanup && (fact.kind!=XR_LIR_OWNERSHIP_VIEW_END ||
             fact.view_operation!=XR_LIR_SLICE_OP_CLEANUP)))
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"invalid physical Slice cleanup fact");
        if (!lir_home_binding_fact(b,fact) || !lir_home_binding_input(b,fact)) return false;
        if ((fact.forwarding_mode || fact.forwarding_drop) &&
            (fact.forwarding_mode!=XR_LIR_OWNERSHIP_TRANSFER_MOVE ||
             (fact.kind!=XR_LIR_OWNERSHIP_BINDING_NEW && fact.kind!=XR_LIR_OWNERSHIP_BINDING_READ) ||
             !xr_lir_identity_free_cell(fact.type,fact.array_element) ||
             !fact.instruction || fact.instruction==UINT32_MAX || fact.forwarding_drop!=fact.instruction+1))
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"invalid local binding forwarding preparation");
        /* Nothing is left to hand over inside one slot. */
        if (fact.forwarding_mode && (b->homes->values[fact.value].stationary_owner ||
                b->homes->values[fact.value].field_owner)) {
            fact.forwarding_mode = XR_LIR_OWNERSHIP_TRANSFER_NONE; fact.forwarding_drop = 0;
        }
        uint32_t view_workspace = 0;
        if (fact.kind == XR_LIR_OWNERSHIP_VIEW_VALUE || fact.kind == XR_LIR_OWNERSHIP_VIEW_END ||
            (fact.kind == XR_LIR_OWNERSHIP_RETURN_TRANSFER && fact.view_storage)) {
            if (!fact.value || fact.value > b->homes->value_count ||
                fact.view_storage != b->homes->values[fact.value].view_storage)
                return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "Slice event lost its actual storage");
            view_workspace = b->homes->values[fact.value].view_workspace;
            bool formal = fact.view_storage == XR_LIR_SLICE_STORAGE_BORROWED_FORMAL;
            if ((formal && view_workspace) || (!formal && !view_workspace) ||
                (fact.view_operation == XR_LIR_SLICE_OP_FORMAL_CLEANUP && !formal) ||
                (fact.view_operation == XR_LIR_SLICE_OP_CLEANUP && formal))
                return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "Slice cleanup confused a formal and a real keeper");
            if (fact.view_cleanup) {
                const XrLirHomeWorkspace *workspace=&((const XrLirHomeWorkspace *)b->workspaces.data)[view_workspace-1];
                if (formal || workspace->kind!=XR_LIR_HOME_WORKSPACE_VIEW_HOLD || workspace->value!=fact.value)
                    return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"cleanup proof lost its independent keeper");
            }
            if (fact.kind == XR_LIR_OWNERSHIP_VIEW_VALUE && view_workspace) {
                XrLirHomeWorkspace *workspace = &((XrLirHomeWorkspace *)b->workspaces.data)[view_workspace - 1];
                workspace->block = fact.block; workspace->instruction = fact.instruction;
            }
        }
        if (fact.kind == XR_LIR_OWNERSHIP_RESULT_OWNER || fact.kind == XR_LIR_OWNERSHIP_BLOCK_OWNER) {
            if (!fact.value || fact.value > b->homes->value_count)
                return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "owner event has no receiving value");
            XrLirValueHome *home = &((XrLirValueHome *)b->homes->values)[fact.value];
            if (home->owner_count && home->parameter && !home->landing)
                return lir_home_fail(&b->compiler, XR_LIR_VALUE_LAYOUT_ARGUMENT, "borrowed parameter cannot become an implicit owner");
            if (!home->landing && !home->literal_borrow && !lir_home_staging_row(b, home)) return false;
            /* Members of one stationary chain share its slot and never live
             * at once, so they also share the producer's staging temporary.
             * A landing member stages in the caller's landing instead. */
            XrLirValueHome *producer = home->stationary_owner && home->stationary_owner != fact.value ?
                &((XrLirValueHome *)b->homes->values)[home->stationary_owner] : NULL;
            if (home->owner_count && !home->landing && !home->literal_borrow && producer) {
                if (producer->type != home->type || !lir_home_temporary(b, producer)) return false;
                home->temporary_offset = producer->temporary_offset;
                home->temporary_first_owner = producer->temporary_first_owner;
            } else if ((home->owner_count || home->value_home) && !home->landing && !home->literal_borrow &&
                !lir_home_temporary(b, home))
                return false;
        }
        XrLirHomeEvent row = {.kind=(uint32_t)fact.kind,.block=fact.block,.instruction=fact.instruction,.source=fact.value,
            .argument=fact.argument,.edge=fact.edge,.target_block=fact.target_block,.target=fact.target_value,
            .operation=fact.set_operation ? (uint32_t)fact.set_operation :
                fact.string_operation ? (uint32_t)fact.string_operation :
                fact.kind == XR_LIR_OWNERSHIP_CELL_OPERATION ? (uint32_t)fact.cell_operation :
                fact.kind == XR_LIR_OWNERSHIP_MAP_OPERATION ? (uint32_t)fact.map_operation : (uint32_t)fact.array_operation,
            .transfer_mode=fact.transfer_mode,
            .view_operation=fact.view_operation,.view_workspace=view_workspace,.view_cleanup=fact.view_cleanup,
            .hold_transfer_mode=fact.hold_transfer_mode,
            .view_storage=fact.view_storage,.view_parameter=fact.view_parameter,
            .cell_operation=fact.cell_operation,
            .forwarding_mode=fact.forwarding_mode,.forwarding_drop=fact.forwarding_drop,
            .array_result=fact.array_result,.array_index=fact.array_index,.array_item=fact.array_item};
        if (fact.cell_operation) {
            if (!fact.value || fact.value > b->homes->value_count || !b->homes->values[fact.value].cell_payload_type)
                return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"Cell event lost its actual identity home");
            row.cell_type = b->homes->values[fact.value].type;
            row.cell_payload_type = b->homes->values[fact.value].cell_payload_type;
        }
        if (!lir_home_append(b, &b->events, &row)) return false;
    }
    for (uint32_t v = 1; b->homes->bindings && v <= b->homes->value_count; ++v) {
        const XrLirHomeBinding *row = &b->homes->bindings[v];
        if (row->type && row->kind == XR_LIR_HOME_BINDING_NONE)
            return lir_home_fail(&b->compiler,XR_LIR_VALUE_LAYOUT_ARGUMENT,"binding has no verified source event");
    }
    return lir_home_edges(b);
}

/* A row moves one nonnullable String, Array or Map Header owner between two
 * local slots and its staging slot. The move retires nothing and publishes
 * no bytes. */
static bool lir_home_direct_header_kind(XrtValueKind kind) {
    return kind >= XRT_VALUE_STRING && kind <= XRT_VALUE_MAP_STRING_I64;
}
static bool lir_home_direct_header_row(const LirHomeBuilder *b, XrLirHomeTransfer transfer,
    size_t slots[2], size_t offsets[2]) {
    const XrLirValueHomes *homes = b->homes;
    if (transfer.transfer_mode != XR_LIR_OWNERSHIP_TRANSFER_MOVE || transfer.hold_transfer_mode ||
        transfer.source_workspace || transfer.target_workspace || transfer.source_storage ||
        transfer.borrowed_owner_workspace != SIZE_MAX) return false;
    const XrLirValueHome *from = &homes->values[transfer.source], *to = &homes->values[transfer.target];
    if (!from->type || from->type != to->type || from->parameter || to->parameter ||
        from->borrow_source || to->borrow_source || from->view_workspace || to->view_workspace ||
        from->view_storage || to->view_storage || from->owner_count != 1 || to->owner_count != 1 ||
        from->byte_count || to->byte_count || from->size != sizeof(XrtManagedHeader *) || to->size != from->size)
        return false;
    XrLirValueLayoutKey key;
    const XrtValuePlan *plan = NULL;
    XrtValuePlanSpec spec;
    if (xr_lir_value_layouts_at(b->layouts, from->type - 1, &key, &plan) != XR_LIR_VALUE_LAYOUT_OK ||
        xrt_value_plan_view(plan, &spec) != XRT_MANAGED_OK || !lir_home_direct_header_kind(spec.kind) ||
        spec.owned_count != 1 || !spec.owned_offsets || spec.owned_offsets[0])
        return false;
    slots[0] = from->first_owner; slots[1] = to->first_owner;
    offsets[0] = from->offset; offsets[1] = to->offset;
    for (size_t n = 0; n < 2; ++n) {
        if (slots[n] >= homes->frame.slot_count || offsets[n] > homes->frame.payload_size ||
            sizeof(XrtManagedHeader *) > homes->frame.payload_size - offsets[n] ||
            offsets[n] % _Alignof(XrtManagedHeader *) || homes->frame.owned_offsets[slots[n]] != offsets[n]) return false;
    }
    return true;
}

/* The register VM moves a one-row edge directly when its source and
 * destination slots and offsets are distinct. */
static bool lir_home_direct_header_edge(const LirHomeBuilder *b, const XrLirHomeEdge *edge) {
    const XrLirValueHomes *homes = b->homes;
    if (edge->count != 1 || !homes->owned_frame_needed) return false;
    size_t slots[2], offsets[2];
    return lir_home_direct_header_row(b, homes->transfers[edge->first], slots, offsets) &&
        slots[0] != slots[1] && offsets[0] != offsets[1];
}

static XrLirValueLayoutStatus lir_value_homes(const XrLirValueHomesRequest *request, bool edits_fields,
    XrLirValueHomes **output) {
    if (!request || !request->module || request->function.module != request->module || !request->layouts ||
        !request->ownership || !output || *output ||
        xr_lir_ownership_function_count(request->ownership) != xr_lir_function_count(request->module))
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    LirHomeBuilder b = {.compiler={.input=request->module, .function=request->function}, .layouts=request->layouts,
        .edits_fields=edits_fields,
        .owners={.stride=sizeof(size_t)}, .bytes={.stride=sizeof(XrLirHomeBytes)},
        .events={.stride=sizeof(XrLirHomeEvent)}, .edges={.stride=sizeof(XrLirHomeEdge)},
        .transfers={.stride=sizeof(XrLirHomeTransfer)}, .calls={.stride=sizeof(XrLirHomeCall)},
        .arguments={.stride=sizeof(uint32_t)}, .workspaces={.stride=sizeof(XrLirHomeWorkspace)},
        .value_rows={.stride=sizeof(XrtManagedValueHome)}, .value_types={.stride=sizeof(uint32_t)}};
    if (xr_lir_function_view(request->module, request->function, &b.compiler.view) != XR_LIR_OK)
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    b.homes = xr_calloc(1, sizeof(*b.homes));
    if (!b.homes) return XR_LIR_VALUE_LAYOUT_OOM;
    b.homes->frame.payload_alignment = 1;
    b.homes->view_result_parameter = UINT32_MAX;
    b.homes->source_function = request->function.id;
    b.homes->value_count = b.compiler.view.value_count;
    bool success = lir_home_function(&b, request->ownership);
    b.homes->frame.slot_count = b.owners.count; b.homes->frame.owned_offsets = b.owners.data;
    b.homes->frame.value_homes = b.value_rows.data; b.homes->frame.value_home_count = b.value_rows.count;
    b.homes->frame.value_drop = b.value_rows.count ? xrt_value_home_drop : NULL;
    b.homes->value_home_types = b.value_types.data;
    b.homes->owned_frame_needed = b.owners.count != 0 || b.value_rows.count != 0 || b.inline_cells;
    b.homes->bytes = b.bytes.data; b.homes->byte_count = b.bytes.count;
    b.homes->events = b.events.data; b.homes->event_count = b.events.count;
    b.homes->edges = b.edges.data; b.homes->edge_count = b.edges.count;
    b.homes->transfers = b.transfers.data; b.homes->transfer_count = b.transfers.count;
    b.homes->calls = b.calls.data; b.homes->call_count = b.calls.count;
    b.homes->arguments = b.arguments.data; b.homes->argument_count = b.arguments.count;
    b.homes->workspaces = b.workspaces.data; b.homes->workspace_count = b.workspaces.count;
    if (!success) { xr_lir_value_homes_destroy(b.homes); return b.compiler.status; }
    XrLirHomeEdge *edges = b.edges.data;
    for (size_t n = 0; n < b.edges.count; ++n) {
        edges[n].direct_header_move = lir_home_direct_header_edge(&b, &edges[n]);
    }
    bool typed = b.homes->event_count || b.homes->unmodeled || b.homes->frame.payload_size ||
        b.homes->bindings || b.homes->call_count;
    for (size_t v = 1; !typed && v <= b.homes->value_count; ++v) typed = b.homes->values[v].type != 0;
    if (typed) *output = b.homes;
    else xr_lir_value_homes_destroy(b.homes);
    return XR_LIR_VALUE_LAYOUT_OK;
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_homes_create(const XrLirValueHomesRequest *request,
    XrLirValueHomes **output) {
    return lir_value_homes(request, false, output);
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_homes_create_in_place(const XrLirValueHomesRequest *request,
    XrLirValueHomes **output) {
    return lir_value_homes(request, true, output);
}
