/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_fixed_view_cases.h - Readonly loans of inline fixed arrays
 */
#ifndef LIR_FIXED_VIEW_CASES_H
#define LIR_FIXED_VIEW_CASES_H
#include "lir/xlir_value_homes.h"
#include "lir_module_fixture.h"
static XrLirType fixed_view_row(XrLirModule *m, const char *name) {
    const XrLirRecordField fields[] = {{"id",2,XR_LIR_I64,0,0}, {"title",5,XR_LIR_STRING,0,0},
        {"views",5,XR_LIR_I64,0,0}};
    XrLirType row = 0;
    OK(xr_lir_record_type(m, &(XrLirRecordIdentity){.module="rows", .module_length=4,
        .name=name, .name_length=3}, fields, 3, &row));
    return row;
}
static void fixed_view_catalog(void) {
    XrLirModule *m = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &m));
    const XrLirType elements[] = {XR_LIR_I64, XR_LIR_U8, XR_LIR_U32, XR_LIR_U64,
        fixed_view_row(m, "Row"), fixed_view_row(m, "Log")};
    enum { count = sizeof(elements) / sizeof(*elements) };
    XrLirType refs[count], slices[count];
    for (unsigned i = 0; i < count; ++i) {
        XrLirType fixed;
        OK(xr_lir_fixed_array_type(m, elements[i], 2, &fixed));
        OK(xr_lir_value_ref_type(m, fixed, &refs[i]));
        OK(xr_lir_slice_type(m, elements[i], &slices[i]));
    }
    OK(xr_lir_slice_library_catalog_install(m, 0));
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_internal_copy(m, &copy, NULL));
    xr_lir_module_destroy(m);
    OK(xr_lir_verify(copy, NULL));
    for (unsigned i = 0; i < count; ++i) {
        XrLirType element = elements[i];
        uint32_t id, state;
        OK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_NEW, element, refs[i], &id));
        XrLirIntrinsic sig;
        OK(xr_lir_intrinsic_view(copy, id, &sig));
        CHECK(sig.result == slices[i] && sig.parameter_count == 3 && sig.parameters[0] == refs[i] &&
            sig.parameters[1] == XR_LIR_I64 && sig.parameters[2] == XR_LIR_I64);
        sig.result = slices[(i + 1) % count];
        CHECK(!xr_lir_internal_slice_intrinsic_valid(copy, &sig));
        OK(xr_lir_slice_fixed_state(copy, element, &state));
        XrLirSliceIntrinsic role;
        OK(xr_lir_slice_intrinsic_view(copy, state, &role));
        CHECK(role.state_fixed && role.binding_type == XR_LIR_STATE_REF && !role.state_string &&
            role.element == element && role.operation == XR_LIR_SLICE_OP_NEW);
        if (element == XR_LIR_I64 || element == XR_LIR_U8) {
            OK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_NEW, element, XR_LIR_STATE_REF, &id));
            CHECK(id != state);
        } else CHECK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_NEW, element, XR_LIR_STATE_REF, &id) ==
            XR_LIR_UNSUPPORTED);
        OK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_REBORROW, element, 0, &id));
        OK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_BIND, element, 0, &id));
        OK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_LEN, element, 0, &id));
        OK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_GET, element, 0, &id));
        OK(xr_lir_intrinsic_view(copy, id, &sig));
        CHECK(sig.result == element && sig.parameter_count == 2 && sig.parameters[0] == slices[i]);
        sig.result = elements[(i + 1) % count];
        CHECK(!xr_lir_internal_slice_intrinsic_valid(copy, &sig));
        if (element < XR_LIR_TYPE_COUNT) continue;
        CHECK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_COPY, element, 0, &id) == XR_LIR_UNSUPPORTED);
        CHECK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_MUT_NEW, element, refs[i], &id) == XR_LIR_UNSUPPORTED);
        CHECK(xr_lir_slice_operation(copy, XR_LIR_SLICE_OP_NEW, element, XR_LIR_ARRAY, &id) == XR_LIR_UNSUPPORTED);
    }
    xr_lir_module_destroy(copy);
    m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    CHECK(xr_lir_mutable_window_type(m, fixed_view_row(m, "Row"), &slices[0]) == XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(m);
}
static void fixed_view_homes(SliceStateReadFixture *c, XrLirType fixed, XrLirType slice, uint32_t item) {
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing) == XRT_MANAGED_OK);
    XrLirValueLayoutKey roots[] = {{fixed,0,0},{slice,0,0},{XR_LIR_I64,0,0},{XR_LIR_I1,0,0},{XR_LIR_UNIT,0,0}};
    XrLirValueLayouts *set = NULL;
    CHECK(xr_lir_value_layouts_create(c->module, roots, sizeof(roots) / sizeof(*roots), billing, &set) ==
        XR_LIR_VALUE_LAYOUT_OK);
    const XrLirOwnershipTypeFact *facts = NULL;
    uint32_t count = 0;
    CHECK(xr_lir_value_layouts_ownership(set, &facts, &count) == XR_LIR_VALUE_LAYOUT_OK);
    XrLirOwnershipPlan *plan = NULL;
    OK(lir_ownership_plan(&(XrLirOwnershipRequest){c->module,facts,count}, &plan, NULL));
    XrLirValueHomes *homes = NULL;
    CHECK(xr_lir_value_homes_create(&(XrLirValueHomesRequest){c->module,c->root,set,plan}, &homes) ==
        XR_LIR_VALUE_LAYOUT_OK);
    CHECK(homes->bindings && homes->values[c->view.id].view_workspace && !homes->values[c->view.id].owner_count);
    const XrLirHomeBinding *binding = &homes->bindings[c->reference.id];
    CHECK(binding->inline_value);
    if (item) {
        CHECK(binding->kind == XR_LIR_HOME_BINDING_PARAMETER && binding->parameter == 1);
        CHECK(homes->values[item].owner_count == 1 && !homes->values[item].borrow_source);
    } else CHECK(binding->kind == XR_LIR_HOME_BINDING_LOCAL && binding->offset != SIZE_MAX &&
        binding->first_owner == SIZE_MAX);
    xr_lir_value_homes_destroy(homes);
    xr_lir_ownership_plan_destroy(plan);
    xr_lir_value_layouts_destroy(set);
    xrt_billing_owner_drop(billing);
}
static void fixed_view_local(void) {
    SliceStateReadFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirType fixed, ref, slice;
    OK(xr_lir_fixed_array_type(c.module, XR_LIR_I64, 1, &fixed));
    OK(xr_lir_value_ref_type(c.module, fixed, &ref));
    OK(xr_lir_slice_type(c.module, XR_LIR_I64, &slice));
    OK(xr_lir_slice_library_catalog_install(c.module, 0));
    XrLirFunctionSpec spec = {.name="local",.name_length=5,.result=XR_LIR_UNIT};
    OK(xr_lir_declare_function(c.module, &spec, &c.root));
    OK(xr_lir_define_function(c.module, c.root));
    OK(xr_lir_add_block(c.module, c.root, NULL, 0, &c.block));
    OK(xr_lir_set_entry(c.module, c.root, c.block));
    XrLirValue zero = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64});
    XrLirValue one = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=1});
    XrLirValue array = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_FIXED_ARRAY_NEW,.type=fixed,
        .operands=&one,.operand_count=1});
    XrLirValue cell = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=ref,
        .operands=&array,.operand_count=1});
    XrLirValue range[] = {cell,zero,one};
    uint32_t id;
    OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_NEW, XR_LIR_I64, ref, &id));
    c.view = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=slice,
        .intrinsic=id,.operands=range,.operand_count=3});
    OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_BIND, XR_LIR_I64, 0, &id));
    XrLirValue child = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=slice,
        .intrinsic=id,.operands=&c.view,.operand_count=1});
    OK(lir_view_end(c.block, c.view));
    OK(lir_view_end(c.block, child));
    slice_state_read_effect(&c, (XrLirInstruction){.op=XR_LIR_FIXED_ARRAY_UPDATE,.type=XR_LIR_UNIT,
        .operands=range,.operand_count=3});
    slice_state_read_effect(&c, (XrLirInstruction){.op=XR_LIR_VALUE_CELL_DROP,.type=XR_LIR_UNIT,
        .operands=&cell,.operand_count=1});
    OK(xr_lir_set_terminator(c.module, c.block, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT}));
    OK(xr_lir_module_finish(c.module, NULL));
    c.reference = cell;
    fixed_view_homes(&c, fixed, slice, 0);
    xr_lir_module_destroy(c.module);
}
static void fixed_view_formal(void) {
    SliceStateReadFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirType fixed, ref, slice, row = fixed_view_row(c.module, "Row");
    OK(xr_lir_fixed_array_type(c.module, row, 2, &fixed));
    OK(xr_lir_value_ref_type(c.module, fixed, &ref));
    OK(xr_lir_slice_type(c.module, row, &slice));
    OK(xr_lir_slice_library_catalog_install(c.module, 0));
    XrLirFunctionSpec spec = {.name="first",.name_length=5,.result=XR_LIR_UNIT,.parameters=&ref,.parameter_count=1};
    OK(xr_lir_declare_function(c.module, &spec, &c.root));
    OK(xr_lir_define_function(c.module, c.root));
    OK(xr_lir_function_parameter(c.module, c.root, 0, &c.reference));
    OK(xr_lir_add_block(c.module, c.root, NULL, 0, &c.block));
    OK(xr_lir_set_entry(c.module, c.root, c.block));
    XrLirValue zero = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64});
    XrLirValue limit = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=2});
    XrLirValue open = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I1});
    XrLirValue range[] = {c.reference,zero,limit};
    uint32_t id;
    OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_NEW, row, ref, &id));
    c.view = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=slice,
        .intrinsic=id,.operands=range,.operand_count=3});
    XrLirValue sub[] = {c.view,zero,limit,open};
    OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_REBORROW, row, 0, &id));
    XrLirValue child = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=slice,
        .intrinsic=id,.operands=sub,.operand_count=4});
    XrLirValue get[] = {child,zero};
    OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_GET, row, 0, &id));
    XrLirValue item = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=row,
        .intrinsic=id,.operands=get,.operand_count=2});
    OK(lir_view_end(c.block, child));
    OK(lir_view_end(c.block, c.view));
    slice_state_read_effect(&c, (XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&item,.operand_count=1});
    OK(xr_lir_set_terminator(c.module, c.block, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT}));
    OK(xr_lir_module_finish(c.module, NULL));
    fixed_view_homes(&c, fixed, slice, item.id);
    xr_lir_module_destroy(c.module);
}
typedef enum FixedViewSlot {
    FIXED_STATE_READ, FIXED_STATE_ARRAY, FIXED_DYNAMIC_SOURCE, FIXED_STATE_WRONG_ELEMENT, FIXED_STATE_ERASED
} FixedViewSlot;
static void fixed_view_state(FixedViewSlot mode) {
    SliceStateReadFixture c = {0};
    OK(xr_lir_module_create(NULL, &c.module));
    XrLirType fixed, ref, slice, parameter = XR_LIR_STATE;
    OK(xr_lir_fixed_array_type(c.module, XR_LIR_I64, 1, &fixed));
    OK(xr_lir_value_ref_type(c.module, fixed, &ref));
    OK(xr_lir_slice_type(c.module, XR_LIR_I64, &slice));
    OK(xr_lir_slice_library_catalog_install(c.module, 0));
    XrLirStateModule module = {0};
    XrLirStateSlot slots[] = {
        {.payload=fixed,.mutable=mode != FIXED_STATE_READ,.size=8,.alignment=8},
        {.payload=fixed,.mutable=true,.offset=8,.size=8,.alignment=8}};
    if (mode == FIXED_STATE_WRONG_ELEMENT)
        OK(xr_lir_fixed_array_type(c.module, XR_LIR_U64, 1, &slots[0].payload));
    if (mode == FIXED_DYNAMIC_SOURCE) {
        slots[0].payload = XR_LIR_ARRAY;
        slots[0].array_element = XR_LIR_I64;
    }
    OK(xr_lir_set_state_layout(c.module, &(XrLirStateLayout){.modules=&module,.module_count=1,.slots=slots,
        .slot_count=2,.payload_size=16,.payload_alignment=8}));
    XrLirFunctionSpec spec = {.name="state",.name_length=5,.result=XR_LIR_I64,.parameters=&parameter,.parameter_count=1};
    OK(xr_lir_declare_function(c.module, &spec, &c.root));
    OK(xr_lir_set_state_entry(c.module, c.root));
    OK(xr_lir_define_function(c.module, c.root));
    XrLirValue state;
    OK(xr_lir_function_parameter(c.module, c.root, 0, &state));
    OK(xr_lir_add_block(c.module, c.root, NULL, 0, &c.block));
    OK(xr_lir_set_entry(c.module, c.root, c.block));
    XrLirInstruction slot = {.op=XR_LIR_STATE_REFERENCE,.type=XR_LIR_STATE_REF,.operands=&state,.operand_count=1};
    c.reference = slice_state_read_value(&c, slot);
    XrLirValue zero = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64});
    XrLirValue one = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CONST,.type=XR_LIR_I64,.bits=1});
    XrLirValue range[] = {c.reference,zero,one};
    uint32_t id;
    if (mode == FIXED_STATE_ARRAY) {
        OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_NEW, XR_LIR_I64, XR_LIR_STATE_REF, &id));
    } else if (mode == FIXED_STATE_ERASED) {
        range[0] = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_VALUE_REF_STATE,.type=ref,
            .operands=&c.reference,.operand_count=1});
        OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_NEW, XR_LIR_I64, ref, &id));
    } else OK(xr_lir_slice_fixed_state(c.module, XR_LIR_I64, &id));
    XrLirInstruction create = {.op=XR_LIR_CALL_INTRINSIC,.type=slice,.intrinsic=id,.operands=range,.operand_count=3};
    if (mode != FIXED_STATE_READ) {
        CHECK(xr_lir_emit_value(c.module, c.block, &create, &c.view) == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(c.module);
        return;
    }
    c.view = slice_state_read_value(&c, create);
    OK(xr_lir_slice_operation(c.module, XR_LIR_SLICE_OP_LEN, XR_LIR_I64, 0, &id));
    XrLirValue length = slice_state_read_value(&c, (XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_I64,
        .intrinsic=id,.operands=&c.view,.operand_count=1});
    OK(lir_view_end(c.block, c.view));
    OK(xr_lir_set_terminator(c.module, c.block, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
        .operands=&length,.operand_count=1}));
    OK(xr_lir_module_finish(c.module, NULL));
    xr_lir_module_destroy(c.module);
}
static void fixed_view_cases(void) {
    fixed_view_catalog();
    fixed_view_local();
    fixed_view_formal();
    fixed_view_state(FIXED_STATE_READ);
    fixed_view_state(FIXED_STATE_ARRAY);
    fixed_view_state(FIXED_DYNAMIC_SOURCE);
    fixed_view_state(FIXED_STATE_WRONG_ELEMENT);
    fixed_view_state(FIXED_STATE_ERASED);
}
#endif // LIR_FIXED_VIEW_CASES_H
