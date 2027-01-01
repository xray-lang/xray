/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_state.c - Owned layouts and nonforgeable reference shapes
 */
#include "lir/xlir_internal.h"
#include "lir/xlir_rebuild_internal.h"
#include "lir/xlir_inline.h"
#include "lir/xlir_sccp.h"
#include "lir/xlir_verify.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XR_LIR_OK)
_Static_assert(XR_LIR_STATE == 17 && XR_LIR_STATE_REF == 18,
    "Capability types preserve the preceding scalar ABI ordinals");

typedef struct StateFixture {
    XrLirModule *module;
    XrLirFunction function;
    XrLirBlock entry;
    XrLirValue state, reference;
    XrLirType map;
} StateFixture;

static StateFixture state_fixture(bool mutable, bool json_payload, bool json_catalog) {
    StateFixture f = {0};
    OK(xr_lir_module_create(NULL, &f.module));
    XrLirType map = XR_LIR_TYPE_INVALID;
    if (json_catalog) {
        XrLirType scalar;
        OK(xr_lir_internal_json_scalar_type(f.module,&scalar));
        OK(xr_lir_map_type(f.module,XR_LIR_STRING,scalar,XR_LIR_TYPE_INVALID,&map));
        f.map = map;
        OK(xr_lir_map_catalog_install(f.module,false,false,false,false,false));
    }
    XrLirStateModule modules[] = {{0, 0}, {0, 1}};
    uint32_t dependencies[] = {0};
    XrLirStateSlot slot = {.module=1, .payload=json_payload ? map : XR_LIR_I64,
        .mutable=mutable, .released=!json_payload, .size=8, .alignment=8};
    XrLirStateKeeper keeper = {0, 1};
    uint32_t kept = 0;
    XrLirStateLayout layout = {.modules=modules, .module_count=2, .dependencies=dependencies,
        .dependency_count=1, .slots=&slot, .slot_count=1, .payload_size=8, .payload_alignment=8};
    if (!json_payload) {
        layout.keepers = &keeper; layout.keeper_count = 1;
        layout.kept_slots = &kept; layout.kept_slot_count = 1;
    }
    OK(xr_lir_set_state_layout(f.module, &layout));
    keeper.slot_count = kept = UINT32_MAX;
    memset(modules, 0xff, sizeof(modules)); dependencies[0] = UINT32_MAX;
    memset(&slot, 0xff, sizeof(slot));
    XrLirType parameter = XR_LIR_STATE;
    XrLirFunctionSpec spec = {.name="root", .name_length=4, .parameters=&parameter,
        .parameter_count=1, .result=XR_LIR_I64};
    OK(xr_lir_declare_function(f.module, &spec, &f.function));
    OK(xr_lir_set_state_entry(f.module, f.function));
    OK(xr_lir_define_function(f.module, f.function));
    OK(xr_lir_function_parameter(f.module, f.function, 0, &f.state));
    OK(xr_lir_add_block(f.module, f.function, NULL, 0, &f.entry));
    OK(xr_lir_set_entry(f.module, f.function, f.entry));
    XrLirInstruction instruction = {.op=XR_LIR_STATE_REFERENCE, .type=XR_LIR_STATE_REF,
        .operands=&f.state, .operand_count=1};
    OK(xr_lir_emit_value(f.module, f.entry, &instruction, &f.reference));
    return f;
}

static void state_finish(StateFixture *f) {
    XrLirValue value;
    XrLirInstruction read = {.op=XR_LIR_STATE_READ, .type=XR_LIR_I64,
        .operands=&f->reference, .operand_count=1};
    OK(xr_lir_emit_value(f->module, f->entry, &read, &value));
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&value, .operand_count=1};
    OK(xr_lir_set_terminator(f->module, f->entry, &ret));
    OK(xr_lir_module_finish(f->module, NULL));
}

static XrLirStatus state_keep(StateFixture *f, XrLirOp op, uint32_t bits) {
    XrLirValue keeper;
    XrLirInstruction instruction = {.op=op, .type=op == XR_LIR_STATE_KEEP ? XR_LIR_KEEPER : XR_LIR_UNIT,
        .operands=&f->state, .operand_count=1, .bits=bits};
    if (op != XR_LIR_STATE_KEEP) return xr_lir_emit_effect(f->module, f->entry, &instruction);
    XrLirStatus status = xr_lir_emit_value(f->module, f->entry, &instruction, &keeper);
    if (status != XR_LIR_OK) return status;
    XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=&keeper, .operand_count=1};
    return xr_lir_emit_effect(f->module, f->entry, &drop);
}

static void state_ownership(void) {
    StateFixture f = state_fixture(true,false,false);
    OK(state_keep(&f, XR_LIR_STATE_KEEP, 0));
    OK(state_keep(&f, XR_LIR_STATE_RELEASE, 0));
    state_finish(&f);
    XrLirModule *copies[3] = {0};
    OK(xr_lir_internal_copy(f.module, &copies[0], NULL));
    OK(xr_lir_inline(f.module, &copies[1]));
    OK(xr_lir_sccp(f.module, &copies[2]));
    xr_lir_module_destroy(f.module);
    for (uint32_t i = 0; i < 3; ++i) {
        XrLirStateLayout layout; XrLirFunction entry; XrLirStateReference shape;
        OK(xr_lir_state_layout_view(copies[i], &layout));
        CHECK(layout.module_count == 2 && layout.dependencies[0] == 0 && layout.slot_count == 1);
        CHECK(layout.slots[0].payload == XR_LIR_I64 && layout.slots[0].mutable && layout.slots[0].released);
        CHECK(layout.keeper_count == 1 && layout.keepers[0].slot_count == 1 &&
            layout.kept_slot_count == 1 && !layout.kept_slots[0]);
        OK(xr_lir_state_entry(copies[i], &entry));
        CHECK(entry.module == copies[i] && entry.id == 1);
        OK(xr_lir_state_reference_view(copies[i], (XrLirValue){copies[i], 1, 2}, &shape));
        CHECK(shape.payload == XR_LIR_I64 && shape.mutable);
        OK(xr_lir_verify(copies[i], NULL));
        xr_lir_module_destroy(copies[i]);
    }
}

/* A move reads an owned value out of the slot and leaves it empty behind it. */
static void state_given(void) {
    StateFixture f = state_fixture(true,false,false);
    XrLirValue value;
    XrLirInstruction read = {.op=XR_LIR_STATE_READ, .type=XR_LIR_I64, .operands=&f.reference, .operand_count=1,
        .bits=XR_LIR_STATE_GIVEN};
    OK(xr_lir_emit_value(f.module, f.entry, &read, &value));
    XrLirInstruction give = {.op=XR_LIR_STATE_RELEASE, .type=XR_LIR_UNIT, .operands=&f.state, .operand_count=1,
        .bits=XR_LIR_STATE_GIVEN};
    OK(xr_lir_emit_effect(f.module, f.entry, &give));
    state_finish(&f);
    xr_lir_module_destroy(f.module);
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        /* A second bit beside it, no such slot, a slot that stays, and a WRITE. */
        f = state_fixture(true,false,false);
        XrLirValue operands[] = {f.reference, {0}};
        OK(xr_lir_emit_value(f.module, f.entry, &(XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_I64}, &operands[1]));
        if (scenario == 2) ((XrLirStateSlot *)f.module->state_layout.slots)->released = false;
        XrLirInstruction wrong = scenario == 0 ? read : scenario == 3 ?
            (XrLirInstruction){.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT, .operand_count=2, .bits=XR_LIR_STATE_GIVEN} : give;
        wrong.operands = scenario == 1 || scenario == 2 ? &f.state : operands;
        wrong.bits |= scenario < 2;
        CHECK((scenario ? xr_lir_emit_effect(f.module, f.entry, &wrong) :
            xr_lir_emit_value(f.module, f.entry, &wrong, &value)) == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(f.module);
    }
}

static void state_rejections(void) {
    for (unsigned scenario = 0; scenario < 6; ++scenario) {
        StateFixture f = state_fixture(scenario != 1,false,false);
        XrLirInstruction instruction = {.op=XR_LIR_STATE_READ, .type=XR_LIR_STRING,
            .operands=&f.reference, .operand_count=1};
        XrLirValue out = {0}, operands[] = {f.reference, f.state};
        if (scenario == 1) {
            OK(xr_lir_emit_value(f.module, f.entry, &(XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_I64}, &operands[1]));
            instruction = (XrLirInstruction){.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT,
                .operands=operands, .operand_count=2};
        }
        if (scenario == 2) instruction = (XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_STATE};
        if (scenario == 3) instruction = (XrLirInstruction){.op=XR_LIR_STATE_WRITE, .type=XR_LIR_UNIT,
            .operands=operands, .operand_count=2};
        if (scenario == 4) instruction = (XrLirInstruction){.op=XR_LIR_CONST, .type=XR_LIR_STATE_REF};
        if (scenario == 5) instruction.bits = UINT64_MAX;
        XrLirStatus status = instruction.type == XR_LIR_UNIT ?
            xr_lir_emit_effect(f.module, f.entry, &instruction) :
            xr_lir_emit_value(f.module, f.entry, &instruction, &out);
        CHECK(status == XR_LIR_VERIFY_ERROR && !out.id);
        CHECK(xr_lir_module_finish(f.module, NULL) == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(f.module);
    }
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        /* No such slot or keeper, or a slot that stays until the program ends. */
        StateFixture f = state_fixture(true,false,false);
        XrLirStateSlot *slot = (XrLirStateSlot *)f.module->state_layout.slots;
        if (scenario == 2) slot->released = false;
        if (scenario == 3) ((uint32_t *)f.module->state_layout.kept_slots)[0] = 1;
        const XrLirOp op = scenario == 1 || scenario == 2 ? XR_LIR_STATE_RELEASE : XR_LIR_STATE_KEEP;
        const XrLirStatus status = state_keep(&f, op, scenario < 2);
        CHECK(scenario == 3 ? status == XR_LIR_OK : status == XR_LIR_VERIFY_ERROR);
        if (scenario == 3) {
            XrLirInstruction zero = {.op=XR_LIR_CONST, .type=XR_LIR_I64}, ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT,
                .operand_count=1};
            XrLirValue value;
            OK(xr_lir_emit_value(f.module, f.entry, &zero, &value));
            ret.operands = &value;
            OK(xr_lir_set_terminator(f.module, f.entry, &ret));
        }
        CHECK(xr_lir_module_finish(f.module, NULL) == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(f.module);
    }
    StateFixture f = state_fixture(true,false,false);
    state_finish(&f);
    f.module->functions[0].values[1].state_reference.payload = XR_LIR_STRING;
    CHECK(xr_lir_verify(f.module, NULL) == XR_LIR_VERIFY_ERROR);
    xr_lir_module_destroy(f.module);
}

/* A Map is changed through a reference to its slot, which exists only for a
 * mutable slot of that Map type. */
static void state_json_map_rejections(void) {
    for (unsigned scenario = 0; scenario < 2; ++scenario) {
        bool json_payload = scenario == 0;
        StateFixture f = state_fixture(!json_payload,json_payload,true);
        XrLirType reference;
        XrLirValue borrowed = {0};
        OK(xr_lir_value_ref_type(f.module,f.map,&reference));
        XrLirInstruction borrow = {.op=XR_LIR_VALUE_REF_STATE,.type=reference,
            .operands=&f.reference,.operand_count=1};
        CHECK(xr_lir_emit_value(f.module,f.entry,&borrow,&borrowed) == XR_LIR_VERIFY_ERROR && !borrowed.id);
        xr_lir_module_destroy(f.module);
    }
}

static XrLirFunction class_ref_test_function(XrLirModule *m, const char *name, XrLirType parameter,
    XrLirBlock *entry) {
    XrLirFunction function;
    XrLirFunctionSpec spec = {.name=name, .name_length=strlen(name), .parameters=parameter ? &parameter : NULL,
        .parameter_count=parameter != 0, .result=XR_LIR_UNIT};
    OK(xr_lir_declare_function(m, &spec, &function));
    OK(xr_lir_define_function(m, function));
    OK(xr_lir_add_block(m, function, NULL, 0, entry));
    OK(xr_lir_set_entry(m, function, *entry));
    return function;
}

static void state_class_ref(void) {
    enum { VALID, IMMUTABLE, WRONG_CLASS, DROP_BORROW };
    for (unsigned scenario = VALID; scenario <= DROP_BORROW; ++scenario) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        const XrLirRecordField field = {"value", 5, XR_LIR_I64, 0, 0};
        XrLirRecordIdentity identity = {.module="state", .module_length=5, .name="Holder", .name_length=6};
        XrLirType holder, expected, reference;
        OK(xr_lir_internal_named_class_type(m, &identity, &field, 1, XR_LIR_TYPE_INVALID, &holder));
        expected = holder;
        if (scenario == WRONG_CLASS) {
            identity.name = "Other";
            identity.name_length = 5;
            OK(xr_lir_internal_named_class_type(m, &identity, &field, 1, XR_LIR_TYPE_INVALID, &expected));
        }
        OK(xr_lir_value_ref_type(m, expected, &reference));
        const XrLirStateModule module = {0};
        const XrLirStateSlot slot = {.payload=holder, .mutable=scenario != IMMUTABLE,
            .size=sizeof(void *), .alignment=_Alignof(void *)};
        const XrLirStateLayout layout = {.modules=&module, .module_count=1, .slots=&slot, .slot_count=1,
            .payload_size=sizeof(void *), .payload_alignment=_Alignof(void *)};
        OK(xr_lir_set_state_layout(m, &layout));
        XrLirBlock caller, callee;
        XrLirFunction root = class_ref_test_function(m, "root", XR_LIR_STATE, &caller);
        OK(xr_lir_set_state_entry(m, root));
        XrLirFunction target = class_ref_test_function(m, "target", reference, &callee);
        const XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
        if (scenario == DROP_BORROW) {
            XrLirValue incoming;
            OK(xr_lir_function_parameter(m, target, 0, &incoming));
            OK(xr_lir_emit_effect(m, callee, &(XrLirInstruction){.op=XR_LIR_VALUE_CELL_DROP,
                .type=XR_LIR_UNIT, .operands=&incoming, .operand_count=1}));
        }
        OK(xr_lir_set_terminator(m, callee, &ret));
        XrLirValue state, original, borrowed = {0};
        OK(xr_lir_function_parameter(m, root, 0, &state));
        const XrLirInstruction get = {.op=XR_LIR_STATE_REFERENCE, .type=XR_LIR_STATE_REF,
            .operands=&state, .operand_count=1};
        OK(xr_lir_emit_value(m, caller, &get, &original));
        const XrLirInstruction borrow = {.op=XR_LIR_VALUE_REF_STATE, .type=reference,
            .operands=&original, .operand_count=1};
        if (scenario == IMMUTABLE || scenario == WRONG_CLASS) {
            CHECK(xr_lir_emit_value(m, caller, &borrow, &borrowed) == XR_LIR_VERIFY_ERROR && !borrowed.id);
        } else {
            OK(xr_lir_emit_value(m, caller, &borrow, &borrowed));
            const XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_UNIT, .callee=target,
                .operands=&borrowed, .operand_count=1};
            OK(xr_lir_emit_effect(m, caller, &call));
            OK(xr_lir_set_terminator(m, caller, &ret));
            XrLirDiagnostic failure = {0};
            XrLirStatus status = xr_lir_module_finish(m, &failure);
            if (scenario == VALID) CHECK(status == XR_LIR_OK);
            else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(failure.message,
                "incoming Managed Cell borrow cannot be released"));
        }
        xr_lir_module_destroy(m);
    }
}

/* A Cell may be made in any block, such as the body of a loop, as long as
 * every path out of the function leaves it empty. */
static void class_cell_after_branch(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    const XrLirRecordField field = {"value", 5, XR_LIR_I64, 0, 0};
    XrLirRecordIdentity identity = {.module="state", .module_length=5, .name="Holder", .name_length=6};
    XrLirType holder, reference;
    OK(xr_lir_internal_named_class_type(m, &identity, &field, 1, XR_LIR_TYPE_INVALID, &holder));
    OK(xr_lir_value_ref_type(m, holder, &reference));
    XrLirBlock entry, body;
    XrLirFunction root = class_ref_test_function(m, "root", holder, &entry);
    OK(xr_lir_add_block(m, root, NULL, 0, &body));
    XrLirValue initial, binding;
    OK(xr_lir_function_parameter(m, root, 0, &initial));
    OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_BR, .type=XR_LIR_UNIT,
        .edges={{.target=body}}, .edge_count=1}));
    OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_CELL_NEW, .type=reference,
        .operands=&initial, .operand_count=1}, &binding));
    OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_VALUE_CELL_DROP,
        .type=XR_LIR_UNIT, .operands=&binding, .operand_count=1}));
    OK(xr_lir_set_terminator(m, body, &(XrLirInstruction){.op=XR_LIR_RET, .type=XR_LIR_UNIT}));
    XrLirDiagnostic failure = {0};
    CHECK(xr_lir_module_finish(m, &failure) == XR_LIR_OK);
    xr_lir_module_destroy(m);
}

/* The explicit ref mode and exact class must agree before an indirect signature exists. */
static void local_class_callable_signature(void) {
    enum { VALID, ORDINARY_CLASS, READ_REFERENCE, FOREIGN_ABI, REFERENCE_CAPTURE };
    for (unsigned scenario = VALID; scenario <= REFERENCE_CAPTURE; ++scenario) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordIdentity identity = {.module="state", .module_length=5, .name="Local", .name_length=5};
        XrLirType payload, reference, signature = XR_LIR_TYPE_INVALID;
        OK(xr_lir_internal_named_class_type(m, &identity, NULL, 0, XR_LIR_TYPE_INVALID, &payload));
        OK(xr_lir_value_ref_type(m, payload, &reference));
        XrLirCallableParameter argument = {.type=scenario == ORDINARY_CLASS ? payload : reference,
            .mode=scenario == READ_REFERENCE ? XR_PARAM_READ : XR_PARAM_REF};
        XrLirCallableType shape = {.parameters=&argument, .parameter_count=1, .result=XR_LIR_UNIT};
        if (scenario == FOREIGN_ABI) shape.flags = XR_LIR_CALLABLE_C_ABI;
        if (scenario == REFERENCE_CAPTURE) {
            shape.parameters = NULL;
            shape.parameter_count = 0;
        }
        XrLirStatus result = xr_lir_callable_type(m, &shape, &signature);
        if (scenario == VALID || scenario == REFERENCE_CAPTURE) CHECK(result == XR_LIR_OK);
        else CHECK(result == XR_LIR_INVALID_ARGUMENT && signature == XR_LIR_TYPE_INVALID);
        if (scenario == REFERENCE_CAPTURE) {
            XrLirBlock entry;
            XrLirFunction target = class_ref_test_function(m, "holder", reference, &entry);
            CHECK(xr_lir_set_closure_target(m, target, (XrLirClosureTarget){.callable=signature,
                .capture_count=1}) == XR_LIR_INVALID_ARGUMENT);
        }
        xr_lir_module_destroy(m);
    }
}

int main(void) {
    state_ownership(); state_given(); state_rejections();
    state_json_map_rejections();
    state_class_ref();
    class_cell_after_branch();
    local_class_callable_signature();
    puts("State layout ownership and capability rejection passed");
    return 0;
}
