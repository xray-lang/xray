/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_field_homes_cases.h - An edited field value needs no home of its own
 */
#include "lir_module_fixture.h"
enum FieldHomesMode {
    FIELD_HOMES_ARRAY,          /* one push to the Array of a field */
    FIELD_HOMES_ARRAY_CALL,     /* another call runs while the field is empty */
    FIELD_HOMES_ARRAY_UNUSED,   /* the field is read and the value dropped */
    FIELD_HOMES_INTEGER,        /* one call borrows the integer of a field */
    FIELD_HOMES_INTEGER_KEPT,   /* and the function returns what it was before */
    FIELD_HOMES_INTEGER_SUSPENDS, /* and that call may suspend */
    FIELD_HOMES_COUNT
};
static XrLirValue field_homes_value(CArrayFixture *c, XrLirBlock block, XrLirOp op, XrLirType type,
    uint32_t field, XrLirValue object) {
    XrLirValue result = {0};
    OK(xr_lir_emit_value(c->module, block, &(XrLirInstruction){.op=op,.type=type,.operands=&object,.operand_count=1,
        .bits=field}, &result));
    return result;
}
static void field_homes_write(CArrayFixture *c, XrLirBlock block, uint32_t field, XrLirValue object, XrLirValue value) {
    const XrLirValue operands[] = {object, value};
    OK(xr_lir_emit_effect(c->module, block, &(XrLirInstruction){.op=XR_LIR_CLASS_WRITE,.type=XR_LIR_UNIT,
        .operands=operands,.operand_count=2,.bits=field}));
}
static void field_homes_call(CArrayFixture *c, XrLirBlock block, XrLirFunction callee, XrLirValue argument) {
    OK(xr_lir_emit_effect(c->module, block, &(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_UNIT,.callee=callee,
        .operands=&argument,.operand_count=1}));
}
static void field_homes_case(enum FieldHomesMode mode) {
    CArrayFixture c = {.element=XR_LIR_I64};
    OK(lir_array_module(&c.module));
    const XrLirRecordIdentity identity = {.module="fixture",.module_length=7,.name="Holder",.name_length=6};
    const XrLirRecordField fields[] = {
        {.name="items",.name_length=5,.type=XR_LIR_ARRAY,.array_element=XR_LIR_I64,.flags=XR_LIR_RECORD_MUTABLE},
        {.name="count",.name_length=5,.type=XR_LIR_I64,.flags=XR_LIR_RECORD_MUTABLE}};
    XrLirType holder = 0, borrowed = XR_LIR_I64_REF;
    OK(xr_lir_internal_named_class_type(c.module, &identity, fields, 2, 0, &holder));
    XrLirFunction step = {0}, edit = {0};
    OK(xr_lir_declare_function(c.module, &(XrLirFunctionSpec){.name="step",.name_length=4,.parameters=&borrowed,
        .parameter_count=1,.result=XR_LIR_UNIT,.may_suspend=mode == FIELD_HOMES_INTEGER_SUSPENDS}, &step));
    OK(xr_lir_define_function(c.module, step));
    XrLirBlock body = {0};
    OK(xr_lir_add_block(c.module, step, NULL, 0, &body)); OK(xr_lir_set_entry(c.module, step, body));
    ca_return(&c, body, (XrLirValue){0});
    const XrLirType parameters[] = {holder, XR_LIR_I64};
    OK(xr_lir_declare_function(c.module, &(XrLirFunctionSpec){.name="edit",.name_length=4,.parameters=parameters,
        .parameter_count=2,.result=XR_LIR_I64,.may_suspend=mode == FIELD_HOMES_INTEGER_SUSPENDS}, &edit));
    OK(xr_lir_define_function(c.module, edit));
    OK(xr_lir_add_block(c.module, edit, NULL, 0, &body)); OK(xr_lir_set_entry(c.module, edit, body));
    XrLirValue object = {0}, item = {0}, first = {0}, cell = {0}, back = {0};
    OK(xr_lir_function_parameter(c.module, edit, 0, &object)); OK(xr_lir_function_parameter(c.module, edit, 1, &item));
    if (mode == FIELD_HOMES_ARRAY || mode == FIELD_HOMES_ARRAY_CALL) {
        first = field_homes_value(&c, body, XR_LIR_CLASS_TAKE, XR_LIR_ARRAY, 0, object);
        cell = ca_value(&c, body, XR_LIR_CELL_NEW, XR_LIR_ARRAY_CELL, &first, 1);
        ca_effect(&c, body, XR_LIR_ARRAY_DROP, first);
        uint32_t push = 0;
        OK(xr_lir_array_operation(c.module, XR_LIR_I64, XR_LIR_ARRAY_OP_PUSH, &push));
        const XrLirValue operands[] = {cell, item};
        OK(xr_lir_emit_effect(c.module, body, &(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,.type=XR_LIR_UNIT,
            .intrinsic=push,.operands=operands,.operand_count=2}));
        if (mode == FIELD_HOMES_ARRAY_CALL)
            field_homes_call(&c, body, step, ca_value(&c, body, XR_LIR_CELL_NEW, XR_LIR_I64_CELL, &item, 1));
        back = ca_value(&c, body, XR_LIR_CELL_READ, XR_LIR_ARRAY, &cell, 1);
        ca_effect(&c, body, XR_LIR_ARRAY_CELL_DROP, cell);
        field_homes_write(&c, body, 0, object, back);
        ca_effect(&c, body, XR_LIR_ARRAY_DROP, back);
    } else if (mode == FIELD_HOMES_ARRAY_UNUSED) {
        first = field_homes_value(&c, body, XR_LIR_CLASS_FIELD, XR_LIR_ARRAY, 0, object);
        ca_effect(&c, body, XR_LIR_ARRAY_DROP, first);
    } else {
        first = field_homes_value(&c, body, XR_LIR_CLASS_FIELD, XR_LIR_I64, 1, object);
        cell = ca_value(&c, body, XR_LIR_CELL_NEW, XR_LIR_I64_CELL, &first, 1);
        field_homes_call(&c, body, step, cell);
        back = ca_value(&c, body, XR_LIR_CELL_READ, XR_LIR_I64, &cell, 1);
        field_homes_write(&c, body, 1, object, back);
    }
    ca_return(&c, body, mode == FIELD_HOMES_INTEGER_KEPT ? first : item);
    OK(xr_lir_module_finish(c.module, NULL));
    XrtBillingOwner *billing = NULL; MANAGED(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    const XrLirValueLayoutKey roots[] = {{holder,0,0},{XR_LIR_ARRAY,XR_LIR_I64,0},{XR_LIR_I64,0,0},{XR_LIR_UNIT,0,0}};
    XrLirValueLayouts *set = NULL; HOME(xr_lir_value_layouts_create(c.module, roots, 4, billing, &set));
    const XrLirOwnershipTypeFact *types = NULL; uint32_t type_count = 0;
    HOME(xr_lir_value_layouts_ownership(set, &types, &type_count));
    XrLirOwnershipPlan *plan = NULL;
    OK(lir_ownership_plan(&(XrLirOwnershipRequest){c.module, types, type_count}, &plan, NULL));
    const XrLirValueHomesRequest request = {c.module, edit, set, plan};
    XrLirValueHomes *copied = NULL, *edited = NULL;
    HOME(xr_lir_value_homes_create(&request, &copied));
    HOME(xr_lir_value_homes_create_in_place(&request, &edited));
    const bool stays = mode == FIELD_HOMES_ARRAY || mode == FIELD_HOMES_ARRAY_UNUSED || mode == FIELD_HOMES_INTEGER;
    const bool array = mode <= FIELD_HOMES_ARRAY_UNUSED;
    /* A call that can wait borrows the integer for longer than one turn, so it lies in the Frame. */
    const bool lent = mode == FIELD_HOMES_INTEGER_SUSPENDS;
    CHECK(copied->owned_frame_needed == array && edited->owned_frame_needed == ((array && !stays) || lent));
    const XrLirHomeBinding *place = edited->bindings && cell.id ? &edited->bindings[cell.id] : NULL;
    CHECK((place && place->inline_value) == lent);
    if (lent) CHECK(place->kind == XR_LIR_HOME_BINDING_LOCAL && place->offset != SIZE_MAX && place->first_owner == SIZE_MAX);
    const XrLirValue values[] = {first, cell, back};
    for (size_t v = 0; v < 3; ++v) {
        if (!values[v].id) continue;
        const XrLirValueHome *home = &edited->values[values[v].id];
        CHECK(!copied->values[values[v].id].field_owner && home->field_owner == (stays ? first.id : 0));
        if (stays) CHECK(!home->owner_count && !home->stationary_owner && home->first_owner == SIZE_MAX);
    }
    CHECK(!edited->values[object.id].field_owner && !edited->values[item.id].field_owner);
    xr_lir_value_homes_destroy(copied); xr_lir_value_homes_destroy(edited); CHECK(!live);
    xr_lir_ownership_plan_destroy(plan); xr_lir_value_layouts_destroy(set); xr_lir_module_destroy(c.module);
    CHECK(xrt_billing_owner_stats(billing).blocks == 1); xrt_billing_owner_drop(billing);
}
static void field_homes(void) {
    for (unsigned mode = 0; mode < FIELD_HOMES_COUNT; ++mode) field_homes_case((enum FieldHomesMode)mode);
}
