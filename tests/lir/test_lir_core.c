/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_core.c - Scalar SSA construction, ownership and rejection tests
 */
#include "lir_test_programs.h"
#include "lir/xlir_internal.h"
#include "lir/xlir_verify.h"
#include "lir/xlir_rebuild.h"
#include "lir/xlir_inline.h"
#include "lir/xlir_sccp.h"
#include "lir/xlir_owner_elide.h"
#include "base/xmalloc.h"
#include "shared/xnative_declaration.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_values.h"
#include "vm/register/xrbc_lir.h"
#include "lir_slice_callable_fixture.h"
#include "lir_slice_callback_loan_fixture.h"

/* Build each error through the type interner. The type must be valid as an
 * ordinary error even when it cannot authorize a test call from startup. */
static void test_startup_error_contract(void) {
    enum { CANONICAL, NO_ROLE, OTHER_ROLE, OTHER_FIELD, MODES };
    for (unsigned mode = CANONICAL; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordIdentity identity = {.module="fixture", .module_length=7,
            .name="Report", .name_length=6, .exported=1,
            .role=mode == NO_ROLE ? XR_LIR_TYPE_ROLE_NONE : mode == OTHER_ROLE ? XR_LIR_TYPE_ROLE_TASK_LOCAL_KEY :
                XR_LIR_TYPE_ROLE_TEST_FAILURE};
        XrLirSumVariant variant = {.name="Failed", .name_length=6, .field_count=3};
        XrLirRecordField fields[] = {
            {.name="message", .name_length=7, .type=XR_LIR_STRING},
            {.name="line", .name_length=4, .type=XR_LIR_I64},
            {.name="column", .name_length=6, .type=mode == OTHER_FIELD ? XR_LIR_U64 : XR_LIR_I64}
        };
        XrLirType error = 0;
        OK(xr_lir_error_sum_type(m, &identity, fields, 3, &variant, 1, &error));
        XrLirFunction action = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="action", .name_length=6,
            .result=XR_LIR_UNIT, .error=error}, &action));
        OK(xr_lir_define_function(m, action));
        XrLirBlock body = test_block(m, action, NULL, 0);
        OK(xr_lir_set_entry(m, action, body));
        test_return(m, body, (XrLirValue){0});
        OK(xr_lir_verify(m, NULL));
        XrLirFunction root = test_function(m, "root", NULL, 0, XR_LIR_UNIT);
        OK(xr_lir_set_startup_entry(m, root, 1));
        XrLirBlock entry = test_block(m, root, NULL, 0);
        XrLirBlock normal = test_block(m, root, NULL, 0), failed = test_block(m, root, &error, 1);
        OK(xr_lir_set_entry(m, root, entry));
        XrLirStatus status = xr_lir_set_terminator(m, entry, &(XrLirInstruction){
            .op=XR_LIR_INVOKE, .type=XR_LIR_UNIT, .callee=action,
            .edges={{.target=normal}, {.target=failed}}, .edge_count=2});
        if (mode == CANONICAL) {
            OK(status);
            test_return(m, normal, (XrLirValue){0});
            XrLirValue received = {0};
            XrLirLiteral metadata = {0};
            OK(xr_lir_block_parameter(m, failed, 0, &received));
            OK(xr_lir_error_literal(m, error, &metadata));
            OK(xr_lir_set_terminator(m, failed, &(XrLirInstruction){.op=XR_LIR_UNCAUGHT_ERROR,
                .type=XR_LIR_UNIT, .operands=&received, .operand_count=1, .bits=metadata.id}));
            OK(xr_lir_module_finish(m, NULL));
        } else {
            if (status != XR_LIR_VERIFY_ERROR) fprintf(stderr, "test startup accepted %s.%s (%u)\n",
                identity.name, variant.name, mode);
            CHECK(status == XR_LIR_VERIFY_ERROR);
        }
        xr_lir_module_destroy(m);
    }
}

static XrLirType try_error_type(XrLirModule *m,const char *name) {
    XrLirRecordIdentity identity={.module="fixture",.module_length=7,.name=name,.name_length=(uint32_t)strlen(name)};
    XrLirRecordField field={.name="code",.name_length=4,.type=XR_LIR_I64};
    XrLirSumVariant variants[]={{.name="Missing",.name_length=7},
        {.name="Bad",.name_length=3,.field_count=1}};
    XrLirType type=XR_LIR_TYPE_INVALID;
    OK(xr_lir_error_sum_type(m,&identity,&field,1,variants,2,&type));
    return type;
}

/* A take moves an owner out of a mutable field and a write puts a value of the
 * field's own type back. A field without an owner is read, never taken. */
static void class_field_access_shape(void) {
    enum { ITEM, FIXED, CHILD, COUNT, FIELDS };
    static const struct {
        XrLirOp op;
        uint32_t field, value;
        bool valid;
    } cases[] = {
        {XR_LIR_CLASS_FIELD, ITEM, ITEM, true}, {XR_LIR_CLASS_FIELD, FIXED, ITEM, true},
        {XR_LIR_CLASS_FIELD, COUNT, COUNT, true}, {XR_LIR_CLASS_FIELD, FIELDS, ITEM, false},
        {XR_LIR_CLASS_TAKE, ITEM, ITEM, true}, {XR_LIR_CLASS_TAKE, CHILD, CHILD, true},
        {XR_LIR_CLASS_TAKE, FIXED, ITEM, false}, {XR_LIR_CLASS_TAKE, COUNT, COUNT, false},
        {XR_LIR_CLASS_TAKE, ITEM, CHILD, false}, {XR_LIR_CLASS_TAKE, FIELDS, ITEM, false},
        {XR_LIR_CLASS_WRITE, ITEM, ITEM, true}, {XR_LIR_CLASS_WRITE, CHILD, CHILD, true},
        {XR_LIR_CLASS_WRITE, COUNT, COUNT, true}, {XR_LIR_CLASS_WRITE, FIXED, ITEM, false},
        {XR_LIR_CLASS_WRITE, ITEM, CHILD, false}, {XR_LIR_CLASS_WRITE, FIELDS, ITEM, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        const XrLirRecordIdentity item = {.module="fixture",.module_length=7,.name="Item",.name_length=4};
        const XrLirRecordIdentity row = {.module="fixture",.module_length=7,.name="Holder",.name_length=6};
        XrLirType child = 0, optional = 0, holder = 0;
        OK(xr_lir_internal_named_class_type(m, &item, NULL, 0, 0, &child));
        OK(xr_lir_nullable_type(m, child, &optional));
        const XrLirRecordField fields[FIELDS] = {
            {.name="item",.name_length=4,.type=optional,.flags=XR_LIR_RECORD_MUTABLE},
            {.name="fixed",.name_length=5,.type=optional},
            {.name="child",.name_length=5,.type=child,.flags=XR_LIR_RECORD_MUTABLE},
            {.name="count",.name_length=5,.type=XR_LIR_I64,.flags=XR_LIR_RECORD_MUTABLE},
        };
        OK(xr_lir_internal_named_class_type(m, &row, fields, FIELDS, 0, &holder));
        const XrLirType type = fields[cases[i].value].type, parameters[] = {holder, type};
        XrLirFunction f = test_function(m, "access", parameters, 2, XR_LIR_I64);
        XrLirBlock block = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, block));
        XrLirValue operands[2] = {{0}}, result = {0};
        OK(xr_lir_function_parameter(m, f, 0, &operands[0]));
        OK(xr_lir_function_parameter(m, f, 1, &operands[1]));
        const bool write = cases[i].op == XR_LIR_CLASS_WRITE;
        const XrLirInstruction op = {.op=cases[i].op,.type=write ? XR_LIR_UNIT : type,
            .operands=operands,.operand_count=write ? 2 : 1,.bits=cases[i].field};
        XrLirStatus status = write ? xr_lir_emit_effect(m, block, &op) : xr_lir_emit_value(m, block, &op, &result);
        if (status == XR_LIR_OK && result.id && xr_lir_block_owner_type(m, type))
            status = xr_lir_emit_effect(m, block, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
                .type=XR_LIR_UNIT,.operands=&result,.operand_count=1});
        if (status == XR_LIR_OK) {
            test_return(m, block, test_constant(m, block, XR_LIR_I64, 1));
            status = xr_lir_verify(m, NULL);
        }
        if (status != (cases[i].valid ? XR_LIR_OK : XR_LIR_VERIFY_ERROR)) fprintf(stderr, "field access %zu\n", i);
        CHECK(status == (cases[i].valid ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        xr_lir_module_destroy(m);
    }
}

static void typed_error_cannot_be_erased(void) {
    XrLirModule *m=NULL;
    OK(xr_lir_module_create(NULL,&m));
    XrLirType error=try_error_type(m,"Error"),callable=0;
    OK(xr_lir_callable_type(m,&(XrLirCallableType){.result=XR_LIR_UNIT},&callable));
    XrLirFunction f={0};
    OK(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name="leaf",.name_length=4,
        .result=XR_LIR_UNIT,.error=error},&f));
    OK(xr_lir_define_function(m,f));
    CHECK(xr_lir_set_closure_target(m,f,(XrLirClosureTarget){.callable=callable})==XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(m);

    m=NULL;
    OK(xr_lir_module_create(NULL,&m));
    error=try_error_type(m,"Error");
    OK(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name="leaf",.name_length=4,
        .result=XR_LIR_UNIT,.error=error},&f));
    XrLirFunction caller=test_function(m,"caller",NULL,0,XR_LIR_UNIT);
    XrLirBlock body=test_block(m,caller,NULL,0);
    OK(xr_lir_set_entry(m,caller,body));
    CHECK(xr_lir_emit_effect(m,body,&(XrLirInstruction){.op=XR_LIR_CALL,.type=XR_LIR_UNIT,
        .callee=f})==XR_LIR_VERIFY_ERROR);
    xr_lir_module_destroy(m);

    m=NULL;
    OK(xr_lir_module_create(NULL,&m));
    XrLirRecordArgument parameter={.type=XR_LIR_I64};
    XrLirRecordIdentity generic={.name="Generic",.name_length=7,.arguments=&parameter,.argument_count=1};
    XrLirSumVariant variant={.name="Bad",.name_length=3};
    error=0;
    CHECK(xr_lir_error_sum_type(m,&generic,NULL,0,&variant,1,&error)==XR_LIR_INVALID_ARGUMENT && !error);
    xr_lir_module_destroy(m);
}

/* A boundary of any error takes a snapshot, never the typed value itself. The
 * snapshot knows its type, so a report of it names no metadata of its own. */
static void erased_error_boundary(void) {
    enum { VALID, TYPED_RETURN, UNNAMED_SNAPSHOT, SECOND_SNAPSHOT, TYPED_LANDING, NAMED_REPORT, MODES };
    for (unsigned mode = VALID; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType error = try_error_type(m, "Failure"), erased = XR_LIR_ERASED_ERROR;
        XrLirLiteral metadata = {0};
        OK(xr_lir_error_literal(m, error, &metadata));
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="leaf", .name_length=4,
            .result=XR_LIR_UNIT, .error=erased}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = test_block(m, leaf, NULL, 0);
        OK(xr_lir_set_entry(m, leaf, body));
        XrLirValue typed = {0}, snapshot = {0}, again = {0};
        OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=error}, &typed));
        XrLirInstruction take = {.op=XR_LIR_ERROR_SNAPSHOT, .type=erased, .operands=&typed, .operand_count=1,
            .bits=mode == UNNAMED_SNAPSHOT ? 0 : metadata.id};
        XrLirInstruction leave = {.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
            .operands=mode == TYPED_RETURN ? &typed : &snapshot, .operand_count=1};
        XrLirStatus status = xr_lir_emit_value(m, body, &take, &snapshot);
        if (mode == SECOND_SNAPSHOT) {
            OK(status);
            take.operands = &snapshot;
            status = xr_lir_emit_value(m, body, &take, &again);
        } else if (status == XR_LIR_OK) status = xr_lir_set_terminator(m, body, &leave);
        if (status == XR_LIR_OK) {
            XrLirFunction caller = test_function(m, "caller", NULL, 0, XR_LIR_UNIT);
            XrLirBlock entry = test_block(m, caller, NULL, 0), normal = test_block(m, caller, NULL, 0);
            XrLirBlock failed = test_block(m, caller, mode == TYPED_LANDING ? &error : &erased, 1);
            OK(xr_lir_set_entry(m, caller, entry));
            test_return(m, normal, (XrLirValue){0});
            status = xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_INVOKE, .type=XR_LIR_UNIT,
                .callee=leaf, .edges={{.target=normal}, {.target=failed}}, .edge_count=2});
            if (status == XR_LIR_OK) {
                XrLirValue received = {0};
                OK(xr_lir_block_parameter(m, failed, 0, &received));
                status = xr_lir_set_terminator(m, failed, &(XrLirInstruction){.op=XR_LIR_PANIC_ERROR,
                    .type=XR_LIR_UNIT, .operands=&received, .operand_count=1,
                    .bits=mode == NAMED_REPORT ? metadata.id : 0, .source={"test.xr", 7, 1, 1, 1, 5}});
            }
        }
        if (status != (mode == VALID ? XR_LIR_OK : XR_LIR_VERIFY_ERROR))
            fprintf(stderr, "erased error boundary mode %u: status %u\n", mode, (unsigned)status);
        CHECK(status == (mode == VALID ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        if (mode == VALID) OK(xr_lir_verify(m, NULL));
        xr_lir_module_destroy(m);
    }
}

static void task_observation_preserves_nominal_error(void) {
    const XrLirRecordField fields[] = {{.type=XR_LIR_I64}, {.type=XR_LIR_ERASED_ERROR}};
    const XrLirSumVariant arms[] = {{.field_count=1}, {.field_begin=1,.field_count=1},
        {.field_begin=2}};
    const XrLirSumVariant error_arm = {.name="Bad",.name_length=3};
    for (uint32_t bad_poll = 0; bad_poll < 2; ++bad_poll) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType actual_error = 0, wrong_error = 0;
        XrLirRecordIdentity identity = {.module="fixture",.module_length=7,.name="Actual",.name_length=6};
        OK(xr_lir_error_sum_type(m, &identity, NULL, 0, &error_arm, 1, &actual_error));
        identity.name = "Wrong";
        identity.name_length = 5;
        OK(xr_lir_error_sum_type(m, &identity, NULL, 0, &error_arm, 1, &wrong_error));
        XrLirType actual = 0, wrong = 0, optional = 0;
        OK(xr_lir_internal_task_result_type(m, actual_error, fields, 2, arms, &actual));
        OK(xr_lir_internal_task_result_type(m, wrong_error, fields, 2, arms, &wrong));
        CHECK(actual != wrong);
        OK(xr_lir_nullable_type(m, bad_poll ? wrong : actual, &optional));
        const XrLirType task_type = test_task_type(m, XR_LIR_I64, actual_error);
        XrLirFunction function = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="observe",.name_length=7,.result=XR_LIR_UNIT,
            .parameters=&task_type,.parameter_count=1}, &function));
        OK(xr_lir_define_function(m, function));
        XrLirBlock block = test_block(m, function, NULL, 0);
        OK(xr_lir_set_entry(m, function, block));
        XrLirValue task = {0}, observation = {0};
        OK(xr_lir_function_parameter(m, function, 0, &task));
        XrLirInstruction poll = {.op=XR_LIR_TASK_POLL,.type=optional,.bits=actual_error,.operands=&task,.operand_count=1};
        if (bad_poll) {
            CHECK(xr_lir_emit_value(m, block, &poll, &observation) == XR_LIR_VERIFY_ERROR);
        } else {
            XrLirValue result = {0}, projected = {0}, erased = {0}, exact = {0};
            OK(xr_lir_emit_value(m, block, &poll, &observation));
            OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_NULLABLE_UNWRAP,.type=actual,
                .operands=&observation,.operand_count=1}, &result));
            OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_SUM_GET,.type=XR_LIR_ERASED_ERROR,.bits=1,
                .operands=&result,.operand_count=1}, &projected));
            OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_VALUE_RETAIN,.type=XR_LIR_ERASED_ERROR,
                .operands=&projected,.operand_count=1}, &erased));
            XrLirInstruction convert = {.op=XR_LIR_TASK_ERROR_EXACT,.type=actual_error,.operands=&erased,.operand_count=1};
            OK(xr_lir_emit_value(m, block, &convert, &exact));
            exact = (XrLirValue){0};
            convert.type = wrong_error;
            CHECK(xr_lir_emit_value(m, block, &convert, &exact) == XR_LIR_VERIFY_ERROR);
        }
        xr_lir_module_destroy(m);
    }
}

static void invoke_rejects_forged_error(void) {
    for (unsigned mode=0;mode<3;++mode) {
        XrLirModule *m=NULL;
        OK(xr_lir_module_create(NULL,&m));
        XrLirType first=try_error_type(m,"First"),second=try_error_type(m,"Second");
        CHECK(first!=second && first==try_error_type(m,"First"));
        XrLirFunction f={0};
        XrLirBlock block={0};
        XrLirFunctionSpec spec={.name="probe",.name_length=5,.result=XR_LIR_UNIT,.error=first};
        OK(xr_lir_declare_function(m,&spec,&f));
        OK(xr_lir_define_function(m,f));
        OK(xr_lir_add_block(m,f,NULL,0,&block));
        OK(xr_lir_set_entry(m,f,block));
        XrLirValue value={0};
        XrLirInstruction create={.op=XR_LIR_SUM_NEW,.type=second,.bits=mode==2 ? 2u : 0u};
        if (mode==2) {
            CHECK(xr_lir_emit_value(m,block,&create,&value)==XR_LIR_VERIFY_ERROR && !value.id);
        } else {
            OK(xr_lir_emit_value(m,block,&create,&value));
            XrLirInstruction term={.op=mode==0 ? XR_LIR_RETURN_ERROR : XR_LIR_PANIC_ERROR,
                .type=XR_LIR_UNIT,.operands=&value,.operand_count=1};
            if (mode==1) {
                XrLirLiteral literal={0};
                OK(xr_lir_error_literal(m,first,&literal));
                term.bits=literal.id;
                term.source=(XrLirSource){"test.xr",7,1,1,1,5};
            }
            CHECK(xr_lir_set_terminator(m,block,&term)==XR_LIR_VERIFY_ERROR);
        }
        xr_lir_module_destroy(m);
    }
}

/* A checked call borrows each caller-owned String or class operand, so that
 * owner must move through both selected edges. Without it the caller could
 * retire the operand before the callee returns. */
/* SUM_NEW moves its owner operands into the payload; SUM_GET lends a field
 * that stays in its block while the sum is still owned. */
static void checked_call_union_shape(void) {
    XrLirModule *module = NULL;
    OK(xr_lir_module_create(NULL, &module));
    const XrLirRecordField owned[] = {{.type=XR_LIR_I64}, {.type=XR_LIR_STRING}, {.type=XR_LIR_RUNE},
        {.type=XR_LIR_I1}, {.type=XR_LIR_F64}};
    const XrLirRecordField scalar[] = {{.type=XR_LIR_I64}, {.type=XR_LIR_RUNE}};
    const XrLirRecordField duplicate[] = {{.type=XR_LIR_STRING}, {.type=XR_LIR_STRING}};
    const XrLirSumVariant pair[] = {{.field_count=1}, {.field_begin=1, .field_count=1}};
    const XrLirSumVariant all[] = {{.field_count=1}, {.field_begin=1, .field_count=1},
        {.field_begin=2, .field_count=1}, {.field_begin=3, .field_count=1}, {.field_begin=4, .field_count=1}};
    const XrLirSumVariant empty_arm[] = {{.field_count=1}, {.field_begin=1}};
    XrLirType owned_union = 0, scalar_union = 0, repeated = 0, missing = 0;
    OK(xr_lir_sum_type(module, owned, 5, all, 5, &owned_union));
    OK(xr_lir_sum_type(module, scalar, 2, pair, 2, &scalar_union));
    OK(xr_lir_sum_type(module, duplicate, 2, pair, 2, &repeated));
    OK(xr_lir_sum_type(module, owned, 1, empty_arm, 2, &missing));
    const struct { XrLirType type; bool owner; } rows[] = {{owned_union, true}, {scalar_union, false},
        {repeated, true}, {missing, false}};
    for (size_t i = 0; i < sizeof(rows) / sizeof(*rows); ++i) {
        CHECK(xr_lir_block_owner_type(module, rows[i].type) == rows[i].owner);
        CHECK(xr_lir_internal_invoke_result_type(module, rows[i].type));
    }
    xr_lir_module_destroy(module);
}

static void sum_payload_ownership(void) {
    enum { VALID, OPERAND_AFTER_MOVE, BORROW_AFTER_DROP, BORROW_RELEASED, BORROW_ON_EDGE, MOVE_TWICE, MODES };
    static const char *const expected[MODES] = {NULL, "Managed use follows release or precedes ownership",
        "borrowed sum field outlives its sum", "borrowed sum field cannot be released or transferred",
        "borrowed sum field cannot cross an edge", "sum payload moves one owner twice"};
    for (unsigned mode = 0; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordField fields[] = {{"text", 4, XR_LIR_STRING, 0, 0}, {"left", 4, XR_LIR_STRING, 0, 0},
            {"right", 5, XR_LIR_STRING, 0, 0}};
        XrLirSumVariant variants[] = {{.name="Text", .name_length=4, .field_begin=0, .field_count=1},
            {.name="Pair", .name_length=4, .field_begin=1, .field_count=2}};
        XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="Message", .name_length=7};
        XrLirType sum = 0;
        OK(xr_lir_error_sum_type(m, &identity, fields, 3, variants, 2, &sum));
        XrLirTypeLayout layout = {0};
        OK(xr_lir_type_layout(m, sum, &layout));
        CHECK(layout.managed && xr_lir_boxed_type(m, sum) && xr_lir_block_owner_type(m, sum));
        XrLirFunction run = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="run", .name_length=3, .result=XR_LIR_UNIT}, &run));
        OK(xr_lir_define_function(m, run));
        XrLirBlock entry = test_block(m, run, NULL, 0);
        OK(xr_lir_set_entry(m, run, entry));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(m, "text", 4, &literal));
        XrLirValue text = {0}, value = {0}, field = {0}, copy = {0};
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id}, &text));
        XrLirValue pair[2] = {text, text};
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=sum,
            .bits=mode == MOVE_TWICE ? 1u : 0u, .operands=mode == MOVE_TWICE ? pair : &text,
            .operand_count=mode == MOVE_TWICE ? 2u : 1u}, &value));
        if (mode == OPERAND_AFTER_MOVE)
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&text, .operand_count=1}));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_GET, .type=XR_LIR_STRING, .bits=0,
            .operands=&value, .operand_count=1}, &field));
        XrLirInstruction drop_sum = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=&value, .operand_count=1};
        XrLirInstruction retain = {.op=XR_LIR_STRING_RETAIN, .type=XR_LIR_STRING, .operands=&field, .operand_count=1};
        if (mode == BORROW_AFTER_DROP) OK(xr_lir_emit_effect(m, entry, &drop_sum));
        if (mode == BORROW_RELEASED)
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&field, .operand_count=1}));
        else if (mode == BORROW_ON_EDGE) {
            XrLirType string = XR_LIR_STRING;
            XrLirBlock next = test_block(m, run, &string, 1);
            OK(xr_lir_emit_effect(m, entry, &drop_sum));
            test_branch(m, entry, next, &field, 1);
            XrLirValue landed = {0};
            OK(xr_lir_block_parameter(m, next, 0, &landed));
            OK(xr_lir_emit_effect(m, next, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&landed, .operand_count=1}));
            test_return(m, next, (XrLirValue){0});
        } else {
            OK(xr_lir_emit_value(m, entry, &retain, &copy));
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&copy, .operand_count=1}));
        }
        if (mode != BORROW_ON_EDGE) {
            if (mode != BORROW_AFTER_DROP) OK(xr_lir_emit_effect(m, entry, &drop_sum));
            test_return(m, entry, (XrLirValue){0});
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (!expected[mode]) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[mode]));
        xr_lir_module_destroy(m);
    }
    puts("sum payload moves and block-local field borrows passed");
}
/* Decoding names no callee, so its edges say what they receive: the String on
 * one, the only variant of a fieldless error on the other. An owner the block
 * still holds has to leave on both. */
static void string_decode_shape(void) {
    enum { VALID, OTHER_ELEMENT, OTHER_RESULT, NO_RECEIVER, TWO_VARIANTS, ERROR_FIELD, OTHER_FAILURE,
        ONE_EDGE_OWNER, MODES };
    for (unsigned mode = 0; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        OK(xr_lir_slice_catalog_install(m));
        XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="Decode", .name_length=6};
        const XrLirSumVariant variants[] = {{.name="Invalid", .name_length=7}, {.name="Other", .name_length=5}};
        const XrLirRecordField field = {.name="at", .name_length=2, .type=XR_LIR_I64};
        const XrLirSumVariant carrying = {.name="Invalid", .name_length=7, .field_count=1};
        XrLirType error = 0, slice = 0;
        if (mode == ERROR_FIELD) OK(xr_lir_error_sum_type(m, &identity, &field, 1, &carrying, 1, &error));
        else OK(xr_lir_error_sum_type(m, &identity, NULL, 0, variants, mode == TWO_VARIANTS ? 2 : 1, &error));
        OK(xr_lir_slice_type(m, mode == OTHER_ELEMENT ? XR_LIR_I64 : XR_LIR_U8, &slice));
        XrLirFunction run = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="run", .name_length=3, .result=XR_LIR_I64,
            .parameters=&slice, .parameter_count=1}, &run));
        OK(xr_lir_define_function(m, run));
        XrLirType made[] = {mode == OTHER_RESULT ? XR_LIR_I64 : XR_LIR_STRING, XR_LIR_STRING};
        XrLirType failed[] = {mode == OTHER_FAILURE ? XR_LIR_STRING : error, XR_LIR_STRING};
        uint32_t failed_count = mode == NO_RECEIVER ? 0 : mode == ONE_EDGE_OWNER ? 1 : 2;
        XrLirBlock entry = test_block(m, run, NULL, 0), normal = test_block(m, run, made, 2),
            failure = test_block(m, run, failed, failed_count);
        OK(xr_lir_set_entry(m, run, entry));
        XrLirLiteral literal = {0};
        XrLirValue bytes = {0}, held = {0};
        OK(xr_lir_add_literal(m, "held", 4, &literal));
        OK(xr_lir_function_parameter(m, run, 0, &bytes));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id}, &held));
        XrLirInstruction decode = {.op=XR_LIR_STRING_DECODE, .type=made[0], .operands=&bytes, .operand_count=1,
            .edge_count=2, .edges={{normal, &held, 1}, {failure, &held, failed_count == 2 ? 1u : 0u}}};
        XrLirStatus status = xr_lir_set_terminator(m, entry, &decode);
        const XrLirBlock ends[] = {normal, failure};
        for (uint32_t b = 0; b < 2 && status == XR_LIR_OK; ++b) {
            const XrLirBlockData *block = &m->functions[run.id - 1].blocks[ends[b].id - 1];
            for (uint32_t p = 0; p < block->parameter_count; ++p) {
                XrLirValue owned = {0};
                OK(xr_lir_block_parameter(m, ends[b], p, &owned));
                if (m->functions[run.id - 1].values[owned.id - 1].type == XR_LIR_STRING)
                    OK(xr_lir_emit_effect(m, ends[b], &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                        .operands=&owned, .operand_count=1}));
            }
            test_return(m, ends[b], test_constant(m, ends[b], XR_LIR_I64, b));
        }
        XrLirSliceFunctionFact facts[] = {{0}, {.function=run.id, .parameter_count=1,
            .result_parameter=UINT32_MAX, .access={0, 1}, .available=true}};
        const XrLirSliceEffect access = {XR_LIR_SLICE_EFFECT_PARAMETER, 0};
        if (status == XR_LIR_OK)
            OK(xr_lir_internal_slice_effects_set(m, (XrLirSliceFactsView){.functions=facts, .function_count=1,
                .terms=&access, .term_count=1}));
        if (status == XR_LIR_OK) status = xr_lir_module_finish(m, NULL);
        CHECK(status == (mode == VALID ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        xr_lir_module_destroy(m);
    }
}

static uint32_t op_count(const XrLirModule *m, uint32_t ordinal, XrLirOp op) {
    XrLirFunction f;
    XrLirFunctionView view;
    OK(xr_lir_function_at(m, ordinal, &f));
    OK(xr_lir_function_view(m, f, &view));
    uint32_t total = 0;
    for (uint32_t b = 0; b < view.block_count; ++b) {
        XrLirBlock block;
        XrLirBlockView blocks;
        OK(xr_lir_block_at(m, f, b, &block));
        OK(xr_lir_block_view(m, block, &blocks));
        for (uint32_t n = 0; n < blocks.instruction_count; ++n) {
            XrLirInstructionView instruction;
            OK(xr_lir_instruction_view(m, block, n, &instruction));
            total += instruction.op == op;
        }
    }
    return total;
}
#include "lir_part_cases.h"
/* SUM_TAKE moves a String field out of a sum its block owns. The sum may
 * then only be released: no read, borrow, second take or edge. A String copy
 * of a borrowed field becomes a take only when the sum is just dropped. */
static void sum_field_take(void) {
    enum { VALID, READ_AFTER, BORROW_AFTER, TAKE_TWICE, EDGE_AFTER, NOT_STRING, ELIDED, KEPT, MODES };
    static const char *const expected[MODES] = {NULL, "a sum is used after a field take before its release",
        "borrowed sum field is read after a field take", "a sum is used after a field take before its release",
        "a sum cannot cross an edge after a field take", NULL, NULL, NULL};
    for (unsigned mode = 0; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordField fields[] = {{"text", 4, XR_LIR_STRING, 0, 0}, {"count", 5, XR_LIR_I64, 0, 0}};
        XrLirSumVariant variants[] = {{.name="Text", .name_length=4, .field_begin=0, .field_count=1},
            {.name="Count", .name_length=5, .field_begin=1, .field_count=1}};
        XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="Message", .name_length=7};
        XrLirType sum = 0;
        OK(xr_lir_error_sum_type(m, &identity, fields, 2, variants, 2, &sum));
        XrLirFunction run = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="run", .name_length=3, .result=XR_LIR_UNIT}, &run));
        OK(xr_lir_define_function(m, run));
        XrLirBlock entry = test_block(m, run, NULL, 0);
        OK(xr_lir_set_entry(m, run, entry));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(m, "text", 4, &literal));
        XrLirValue text = {0}, value = {0}, field = {0}, early = {0}, copy = {0}, tag = {0};
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id}, &text));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=sum, .bits=0,
            .operands=&text, .operand_count=1}, &value));
        XrLirInstruction drop_sum = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=&value, .operand_count=1};
        if (mode == ELIDED || mode == KEPT) {
            /* The lowered shape: borrow the field, copy it, drop the sum. */
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_GET, .type=XR_LIR_STRING, .bits=0,
                .operands=&value, .operand_count=1}, &field));
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_RETAIN, .type=XR_LIR_STRING,
                .operands=&field, .operand_count=1}, &copy));
            if (mode == KEPT)
                OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
                    .operands=&value, .operand_count=1}, &tag));
            OK(xr_lir_emit_effect(m, entry, &drop_sum));
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&copy, .operand_count=1}));
            test_return(m, entry, (XrLirValue){0});
            OK(xr_lir_module_finish(m, NULL));
            XrLirModule *elided = NULL;
            OK(xr_lir_owner_elide(m, &elided));
            CHECK(op_count(elided, 0, XR_LIR_SUM_TAKE) == (mode == ELIDED ? 1u : 0u));
            CHECK(op_count(elided, 0, XR_LIR_STRING_RETAIN) == (mode == ELIDED ? 0u : 1u));
            CHECK(op_count(elided, 0, XR_LIR_VALUE_DROP) == 1u);
            xr_lir_module_destroy(elided);
            xr_lir_module_destroy(m);
            continue;
        }
        if (mode == BORROW_AFTER)
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_GET, .type=XR_LIR_STRING, .bits=0,
                .operands=&value, .operand_count=1}, &early));
        XrLirStatus emitted = xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_TAKE,
            .type=mode == NOT_STRING ? XR_LIR_I64 : XR_LIR_STRING, .bits=mode == NOT_STRING ? 1u : 0u,
            .operands=&value, .operand_count=1}, &field);
        if (mode == NOT_STRING) {
            /* Only a String field can be taken; the check may fire on emission. */
            if (emitted == XR_LIR_OK) {
                OK(xr_lir_emit_effect(m, entry, &drop_sum));
                test_return(m, entry, (XrLirValue){0});
                CHECK(xr_lir_module_finish(m, NULL) != XR_LIR_OK);
            }
            xr_lir_module_destroy(m);
            continue;
        }
        OK(emitted);
        if (mode == READ_AFTER)
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
                .operands=&value, .operand_count=1}, &tag));
        if (mode == BORROW_AFTER)
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_RETAIN, .type=XR_LIR_STRING,
                .operands=&early, .operand_count=1}, &copy));
        if (mode == TAKE_TWICE)
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SUM_TAKE, .type=XR_LIR_STRING, .bits=0,
                .operands=&value, .operand_count=1}, &copy));
        OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&field, .operand_count=1}));
        if (mode == BORROW_AFTER || mode == TAKE_TWICE)
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&copy, .operand_count=1}));
        if (mode == EDGE_AFTER) {
            XrLirBlock next = test_block(m, run, &sum, 1);
            test_branch(m, entry, next, &value, 1);
            XrLirValue landed = {0};
            OK(xr_lir_block_parameter(m, next, 0, &landed));
            OK(xr_lir_emit_effect(m, next, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT,
                .operands=&landed, .operand_count=1}));
            test_return(m, next, (XrLirValue){0});
        } else {
            OK(xr_lir_emit_effect(m, entry, &drop_sum));
            test_return(m, entry, (XrLirValue){0});
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (!expected[mode]) CHECK(status == XR_LIR_OK);
        else {
            if (status != XR_LIR_VERIFY_ERROR || !strstr(diagnostic.message, expected[mode]))
                fprintf(stderr, "sum take mode %u: status %d, %s\n", mode, (int)status, diagnostic.message);
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[mode]));
        }
        xr_lir_module_destroy(m);
    }
    puts("sum field takes leave their sum only releasable");
}
static void invoke_forwards_local_owner_operands(void) {
    for (unsigned mode = 0; mode < 4; ++mode) {
        bool klass = mode >= 2, forwarded = (mode & 1u) == 0;
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType error = try_error_type(m, "Failure"), owner = XR_LIR_STRING;
        if (klass) {
            XrLirType row = 0;
            XrLirRecordField field = {"value", 5, XR_LIR_I64, 0, 0};
            XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="Box", .name_length=3};
            OK(xr_lir_record_type(m, &identity, &field, 1, &row));
            OK(xr_lir_internal_class_type(m, row, 0, &owner));
        }
        XrLirFunction leaf = {0}, caller = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="leaf", .name_length=4,
            .parameters=&owner, .parameter_count=1, .result=XR_LIR_UNIT, .error=error}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = test_block(m, leaf, NULL, 0);
        OK(xr_lir_set_entry(m, leaf, body));
        test_return(m, body, (XrLirValue){0});

        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="caller", .name_length=6,
            .result=XR_LIR_UNIT, .error=error}, &caller));
        OK(xr_lir_define_function(m, caller));
        XrLirBlock entry = test_block(m, caller, NULL, 0);
        OK(xr_lir_set_entry(m, caller, entry));
        XrLirValue value = {0};
        if (klass) {
            XrLirValue payload = test_constant(m, entry, XR_LIR_I64, 7);
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CLASS_NEW, .type=owner,
                .operands=&payload, .operand_count=1}, &value));
        } else {
            XrLirLiteral literal = {0};
            OK(xr_lir_add_literal(m, "owned", 5, &literal));
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL,
                .type=XR_LIR_STRING, .bits=literal.id}, &value));
        }
        XrLirType landed[] = {error, owner};
        uint32_t moved = forwarded ? 1u : 0u;
        XrLirBlock success = test_block(m, caller, &owner, moved);
        XrLirBlock failure = test_block(m, caller, landed, 1u + moved);
        XrLirBlock propagate = test_block(m, caller, &error, 1);
        XrLirInstruction invoke = {.op=XR_LIR_INVOKE, .type=XR_LIR_UNIT, .callee=leaf,
            .operands=&value, .operand_count=1,
            .edges={{success, forwarded ? &value : NULL, moved}, {failure, forwarded ? &value : NULL, moved}},
            .edge_count=2};
        if (!forwarded) {
            CHECK(xr_lir_set_terminator(m, entry, &invoke) == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m);
            continue;
        }
        OK(xr_lir_set_terminator(m, entry, &invoke));
        XrLirOp drop = klass ? XR_LIR_VALUE_DROP : XR_LIR_STRING_DROP;
        XrLirValue kept = {0}, failed = {0}, retired = {0}, raised = {0};
        OK(xr_lir_block_parameter(m, success, 0, &kept));
        OK(xr_lir_emit_effect(m, success, &(XrLirInstruction){.op=drop, .type=XR_LIR_UNIT,
            .operands=&kept, .operand_count=1}));
        test_return(m, success, (XrLirValue){0});
        OK(xr_lir_block_parameter(m, failure, 0, &failed));
        OK(xr_lir_block_parameter(m, failure, 1, &retired));
        OK(xr_lir_emit_effect(m, failure, &(XrLirInstruction){.op=drop, .type=XR_LIR_UNIT,
            .operands=&retired, .operand_count=1}));
        test_branch(m, failure, propagate, &failed, 1);
        OK(xr_lir_block_parameter(m, propagate, 0, &raised));
        OK(xr_lir_set_terminator(m, propagate, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
            .type=XR_LIR_UNIT, .operands=&raised, .operand_count=1}));
        OK(xr_lir_verify(m, NULL));
        OK(xr_lir_module_finish(m, NULL));
        xr_lir_module_destroy(m);
    }
}

/* An error edge enters a block of its own, whose first parameter is the
 * error. What follows is ordinary code: it may copy a cleanup, branch, pass
 * the error on or leave with another one. Only a second way into that block,
 * or into the block of the normal result, is rejected. */
static void invoke_error_landing_is_ordinary_code(void) {
    enum { PROPAGATE, REPLACED, CATCH, FOREIGN_CATCH, CLEANUP_COPIES, SHARED_LANDING, SHARED_NORMAL, CASE_COUNT };
    for (unsigned mode=PROPAGATE;mode<CASE_COUNT;++mode) {
        XrLirModule *module=NULL;
        OK(xr_lir_module_create(NULL,&module));
        XrLirType error=try_error_type(module,"Failure"),flag=XR_LIR_I1;
        XrLirFunction leaf={0},caller={0},cleanup=test_function(module,"cleanup",NULL,0,XR_LIR_UNIT);
        XrLirBlock body=test_block(module,cleanup,NULL,0);
        OK(xr_lir_set_entry(module,cleanup,body));
        test_return(module,body,(XrLirValue){0});
        XrLirFunctionSpec spec={.name="leaf",.name_length=4,.result=XR_LIR_UNIT,.error=error};
        OK(xr_lir_declare_function(module,&spec,&leaf));
        OK(xr_lir_define_function(module,leaf));
        body=test_block(module,leaf,NULL,0);
        OK(xr_lir_set_entry(module,leaf,body));
        XrLirValue payload=test_constant(module,body,XR_LIR_I64,23),value={0};
        XrLirInstruction create={.op=XR_LIR_SUM_NEW,.type=error,.bits=1,.operands=&payload,.operand_count=1};
        OK(xr_lir_emit_value(module,body,&create,&value));
        XrLirInstruction failed={.op=XR_LIR_RETURN_ERROR,.type=XR_LIR_UNIT,.operands=&value,.operand_count=1};
        OK(xr_lir_set_terminator(module,body,&failed));

        spec.name="caller";
        spec.name_length=6;
        spec.parameters=&flag;
        spec.parameter_count=1;
        OK(xr_lir_declare_function(module,&spec,&caller));
        OK(xr_lir_define_function(module,caller));
        XrLirBlock call=test_block(module,caller,NULL,0);
        XrLirBlock success=test_block(module,caller,NULL,0);
        XrLirBlock landing=test_block(module,caller,&error,1);
        OK(xr_lir_set_entry(module,caller,call));
        XrLirValue other={0},choice={0};
        OK(xr_lir_function_parameter(module,caller,0,&choice));
        XrLirInstruction another={.op=XR_LIR_SUM_NEW,.type=error};
        OK(xr_lir_emit_value(module,call,&another,&other));
        OK(xr_lir_set_terminator(module,call,&(XrLirInstruction){.op=XR_LIR_INVOKE,.type=XR_LIR_UNIT,.callee=leaf,
            .edges={{.target=success},{.target=landing}},.edge_count=2}));
        if (mode==SHARED_LANDING) test_branch(module,success,landing,&other,1);
        else test_return(module,success,(XrLirValue){0});
        OK(xr_lir_block_parameter(module,landing,0,&value));
        XrLirBlock handler={0};
        switch (mode) {
        case CATCH: case FOREIGN_CATCH:
            handler=test_block(module,caller,&error,1);
            test_branch(module,landing,handler,mode==CATCH ? &value : &other,1);
            OK(xr_lir_block_parameter(module,handler,0,&value));
            OK(xr_lir_set_terminator(module,handler,&failed));
            break;
        case CLEANUP_COPIES: {
            XrLirInstruction run={.op=XR_LIR_CALL,.type=XR_LIR_UNIT,.callee=cleanup};
            XrLirBlock arms[]={test_block(module,caller,NULL,0),test_block(module,caller,NULL,0)};
            OK(xr_lir_emit_effect(module,landing,&run));
            test_print(module,landing,test_constant(module,landing,XR_LIR_I64,42));
            OK(xr_lir_set_terminator(module,landing,&(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
                .operands=&choice,.operand_count=1,.edges={{.target=arms[0]},{.target=arms[1]}},.edge_count=2}));
            OK(xr_lir_emit_effect(module,arms[0],&run));
            for (unsigned arm=0;arm<2;++arm) OK(xr_lir_set_terminator(module,arms[arm],&failed));
            break;
        }
        case SHARED_NORMAL: test_branch(module,landing,success,NULL,0); break;
        case REPLACED: OK(xr_lir_emit_value(module,landing,&another,&value)); /* fall through */
        default: OK(xr_lir_set_terminator(module,landing,&failed)); break;
        }
        XrLirDiagnostic diagnostic={0};
        XrLirStatus result=xr_lir_module_finish(module,&diagnostic);
        bool shared=mode==SHARED_LANDING || mode==SHARED_NORMAL;
        if ((result==XR_LIR_OK)==shared) fprintf(stderr,"error landing %u: %s\n",mode,diagnostic.message);
        if (shared) CHECK(result==XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,"successors"));
        else CHECK(result==XR_LIR_OK);
        xr_lir_module_destroy(module);
    }
}

#include "lir_invoke_suspension_cases.h"

/* The declared suspension of a callee reaches every synchronous caller. */
static void synchronous_calls_are_proved_transitively(void) {
    enum { STRAIGHT_LINE, RECURSIVE, SUSPENDING, CASE_COUNT };
    for (unsigned mode = STRAIGHT_LINE; mode < CASE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirFunction owner = test_function(module, "owner", NULL, 0, XR_LIR_UNIT);
        XrLirFunction helper, leaf;
        XrLirFunctionSpec spec = {.name="helper", .name_length=6, .result=XR_LIR_UNIT,
            .may_suspend=mode == SUSPENDING};
        OK(xr_lir_declare_function(module, &spec, &helper));
        OK(xr_lir_define_function(module, helper));
        spec.name="leaf";
        spec.name_length=4;
        OK(xr_lir_declare_function(module, &spec, &leaf));
        OK(xr_lir_define_function(module, leaf));
        XrLirFunction callers[] = {owner, helper, leaf};
        XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_UNIT};
        for (unsigned f = 0; f < 3; ++f) {
            XrLirBlock body = test_block(module, callers[f], NULL, 0);
            OK(xr_lir_set_entry(module, callers[f], body));
            call.callee = f == 0 ? helper : f == 1 ? leaf : helper;
            if (f < 2 || mode == RECURSIVE) OK(xr_lir_emit_effect(module, body, &call));
            else if (mode == SUSPENDING) OK(xr_lir_emit_effect(module, body, &(XrLirInstruction){.op=XR_LIR_SLEEP,
                .bits=1, .type=XR_LIR_UNIT, .source={"test.xr", 7, 1, 1, 1, 2}}));
            test_return(module, body, (XrLirValue){0});
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode != SUSPENDING) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "synchronous function calls a suspending target"));
        xr_lir_module_destroy(module);
    }
}

/* One cleanup body reads its owner: a scalar projection and an effect. */
static void cleanup_copy(XrLirModule *m, XrLirBlock block, XrLirValue text) {
    XrLirValue length = {0};
    OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_STRING_LEN, .type=XR_LIR_I64,
        .operands=&text, .operand_count=1}, &length));
    test_print(m, block, length);
}

/* Every exit holds its own copies of the cleanups it leaves, in front of its
 * releases. A copy reads owners that are still live, and each exit releases
 * them once. */
static void cleanup_copies_use_live_owners(void) {
    enum { CLEAN, RETURN_HELD, EARLY_DROP, MISSING_DROP, DOUBLE_DROP, RETURN_DROPPED, CASE_COUNT };
    for (unsigned mode = CLEAN; mode < CASE_COUNT; ++mode) {
        bool returning = mode == RETURN_HELD || mode == RETURN_DROPPED;
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType flag = XR_LIR_I1, string = XR_LIR_STRING;
        XrLirFunction owner = test_function(module, "owner", &flag, 1, returning ? XR_LIR_STRING : XR_LIR_UNIT);
        XrLirBlock entry = test_block(module, owner, NULL, 0);
        XrLirBlock exits[] = {test_block(module, owner, &string, 1), test_block(module, owner, &string, 1)};
        OK(xr_lir_set_entry(module, owner, entry));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(module, "owner", 5, &literal));
        XrLirValue value = {0}, choice = {0};
        OK(xr_lir_emit_value(module, entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL,
            .type=string, .bits=literal.id}, &value));
        OK(xr_lir_function_parameter(module, owner, 0, &choice));
        OK(xr_lir_set_terminator(module, entry, &(XrLirInstruction){.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT,
            .operands=&choice, .operand_count=1, .edges={{exits[0], &value, 1}, {exits[1], &value, 1}}, .edge_count=2}));
        for (unsigned e = 0; e < 2; ++e) {
            OK(xr_lir_block_parameter(module, exits[e], 0, &value));
            XrLirInstruction drop = {.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT, .operands=&value, .operand_count=1};
            cleanup_copy(module, exits[e], value);
            if (e && mode == EARLY_DROP) OK(xr_lir_emit_effect(module, exits[e], &drop));
            cleanup_copy(module, exits[e], value);
            XrLirValue held = {0};
            if (mode == RETURN_HELD) OK(xr_lir_emit_value(module, exits[e], &(XrLirInstruction){
                .op=XR_LIR_STRING_RETAIN, .type=string, .operands=&value, .operand_count=1}, &held));
            if (!e || (mode != EARLY_DROP && mode != MISSING_DROP)) OK(xr_lir_emit_effect(module, exits[e], &drop));
            if (e && mode == DOUBLE_DROP) OK(xr_lir_emit_effect(module, exits[e], &drop));
            test_return(module, exits[e], mode == RETURN_DROPPED ? value : held);
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode == CLEAN || mode == RETURN_HELD) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "Managed"));
        xr_lir_module_destroy(module);
    }
}

/* A cancelled wait enters a landing with the status. The cleanup copy runs
 * there inside the unwind, the owners that the wait kept are released, and
 * the function leaves with that same status. */
static void cancelled_wait_runs_its_cleanup(bool sleep) {
    enum { EXACT, RELEASED_EARLY, OWNER_KEPT, FOREIGN_STATUS, CASE_COUNT };
    static const char *const expected[CASE_COUNT] = {[RELEASED_EARLY] = "Managed", [OWNER_KEPT] = "Managed",
        [FOREIGN_STATUS] = "failure status"};
    for (unsigned mode = EXACT; mode < CASE_COUNT; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType types[] = {XR_LIR_SENDER_STRING, XR_LIR_STRING}, string = XR_LIR_STRING;
        XrLirType landing_types[] = {XR_LIR_U8, XR_LIR_STRING};
        XrLirFunction f = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="wait", .name_length=4, .parameters=types,
            .parameter_count=2, .result=XR_LIR_UNIT, .may_suspend=true}, &f));
        OK(xr_lir_define_function(m, f));
        XrLirBlock entry = test_block(m, f, NULL, 0), normal = test_block(m, f, &string, 1);
        XrLirBlock landing = test_block(m, f, landing_types, 2);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(m, "kept", 4, &literal));
        XrLirValue args[2], text = {0}, sent = {0}, status = {0};
        OK(xr_lir_function_parameter(m, f, 0, &args[0]));
        OK(xr_lir_function_parameter(m, f, 1, &args[1]));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=string,
            .bits=literal.id}, &text));
        if (sleep) OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
        else {
            /* The send takes the message, also when it ends cancelled. */
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_RETAIN, .type=string,
                .operands=&args[1], .operand_count=1}, &sent));
            args[1] = sent;
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_CHANNEL_SEND, .type=XR_LIR_UNIT,
                .operands=args, .operand_count=2}));
        }
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_STATUS, .type=XR_LIR_U8}, &status));
        OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT,
            .operands=&status, .operand_count=1, .edges={{normal, &text, 1}, {landing, &text, 1}}, .edge_count=2}));

        XrLirInstruction drop = {.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT, .operands=&text, .operand_count=1};
        OK(xr_lir_block_parameter(m, normal, 0, &text));
        cleanup_copy(m, normal, text);
        if (mode == FOREIGN_STATUS) {
            XrLirValue forged[] = {test_constant(m, normal, XR_LIR_U8, 2), text};
            test_branch(m, normal, landing, forged, 2);
        } else {
            OK(xr_lir_emit_effect(m, normal, &drop));
            test_return(m, normal, (XrLirValue){0});
        }
        OK(xr_lir_block_parameter(m, landing, 0, &status));
        OK(xr_lir_block_parameter(m, landing, 1, &text));
        OK(xr_lir_emit_effect(m, landing, &(XrLirInstruction){.op=XR_LIR_UNWIND_BEGIN, .type=XR_LIR_UNIT}));
        if (mode == RELEASED_EARLY) OK(xr_lir_emit_effect(m, landing, &drop));
        cleanup_copy(m, landing, text);
        OK(xr_lir_emit_effect(m, landing, &(XrLirInstruction){.op=XR_LIR_UNWIND_END, .type=XR_LIR_UNIT}));
        if (mode != RELEASED_EARLY && mode != OWNER_KEPT) OK(xr_lir_emit_effect(m, landing, &drop));
        OK(xr_lir_set_terminator(m, landing, &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT,
            .operands=&status, .operand_count=1}));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
        if (mode == EXACT) CHECK(finished == XR_LIR_OK);
        else CHECK(finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[mode]));
        xr_lir_module_destroy(m);
    }
}

/* A fatal report names an error that a call really delivered: the first
 * parameter of its landing, or of a block that only received it from there. A
 * block that no error was delivered to can report one that it makes itself. */
static void fatal_report_names_the_delivered_error(void) {
    enum { DIRECT, PASSED_ON, MADE, REPLACED, REPLACED_ON_EDGE, SECOND_ENTRY, NOT_DELIVERED, CASE_COUNT };
    for (unsigned mode = DIRECT; mode < CASE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType error = try_error_type(module, "Failure");
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name = "leaf", .name_length = 4,
            .result = XR_LIR_UNIT, .error = error}, &leaf));
        OK(xr_lir_define_function(module, leaf));
        XrLirBlock body = test_block(module, leaf, NULL, 0);
        OK(xr_lir_set_entry(module, leaf, body));
        test_return(module, body, (XrLirValue){0});

        XrLirFunction caller = test_function(module, "caller", NULL, 0, XR_LIR_UNIT);
        XrLirBlock call = test_block(module, caller, NULL, 0), report = {0};
        OK(xr_lir_set_entry(module, caller, call));
        XrLirInstruction create = {.op = XR_LIR_SUM_NEW, .type = error};
        XrLirValue forged = {0}, received = {0};
        OK(xr_lir_emit_value(module, call, &create, &forged));
        if (mode == NOT_DELIVERED) {
            report = test_block(module, caller, &error, 1);
            test_branch(module, call, report, &forged, 1);
        } else {
            XrLirBlock normal = test_block(module, caller, NULL, 0), landing = test_block(module, caller, &error, 1);
            OK(xr_lir_set_terminator(module, call, &(XrLirInstruction){.op = XR_LIR_INVOKE,
                .type = XR_LIR_UNIT, .callee = leaf, .edges = {{.target = normal}, {.target = landing}}, .edge_count = 2}));
            report = mode == MADE ? normal : landing;
            OK(xr_lir_block_parameter(module, landing, 0, &received));
            if (mode == PASSED_ON || mode == REPLACED_ON_EDGE || mode == SECOND_ENTRY) {
                report = test_block(module, caller, &error, 1);
                test_branch(module, landing, report, mode == REPLACED_ON_EDGE ? &forged : &received, 1);
            }
            if (mode == SECOND_ENTRY) test_branch(module, normal, report, &forged, 1);
            else test_return(module, mode == MADE ? landing : normal, (XrLirValue){0});
        }
        if (mode != MADE) OK(xr_lir_block_parameter(module, report, 0, &received));
        if (mode == REPLACED || mode == MADE) OK(xr_lir_emit_value(module, report, &create, &received));
        XrLirLiteral metadata = {0};
        OK(xr_lir_error_literal(module, error, &metadata));
        OK(xr_lir_set_terminator(module, report, &(XrLirInstruction){.op = XR_LIR_PANIC_ERROR,
            .type = XR_LIR_UNIT, .operands = &received, .operand_count = 1, .bits = metadata.id,
            .source = {"report.xr", 9, 2, 5, 2, 10}}));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode <= MADE) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && diagnostic.function == caller.id && strstr(diagnostic.message, "error"));
        xr_lir_module_destroy(module);
    }
}

/* A received error is an ordinary value of its landing: code that the
 * landing dominates may read it, and nothing else. */
static void invoke_error_is_read_below_its_landing(void) {
    enum { UNUSED, READ_IN_SUCCESSOR, FORWARD_IN_SUCCESSOR, READ_AFTER_JOIN, CASE_COUNT };
    for (unsigned mode=UNUSED; mode<CASE_COUNT; ++mode) {
        XrLirModule *m=NULL;
        OK(xr_lir_module_create(NULL,&m));
        XrLirType error=try_error_type(m,"Failure"),optional=0;
        OK(xr_lir_nullable_type(m,XR_LIR_UNIT,&optional));
        XrLirFunction leaf={0};
        OK(xr_lir_declare_function(m,&(XrLirFunctionSpec){.name="leaf",.name_length=4,
            .result=XR_LIR_UNIT,.error=error},&leaf));
        OK(xr_lir_define_function(m,leaf));
        XrLirBlock body=test_block(m,leaf,NULL,0);
        OK(xr_lir_set_entry(m,leaf,body));
        XrLirValue original={0};
        OK(xr_lir_emit_value(m,body,&(XrLirInstruction){.op=XR_LIR_SUM_NEW,.type=error},&original));
        OK(xr_lir_set_terminator(m,body,&(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
            .type=XR_LIR_UNIT,.operands=&original,.operand_count=1}));

        XrLirFunction caller=test_function(m,"caller",NULL,0,XR_LIR_UNIT);
        XrLirBlock call=test_block(m,caller,NULL,0),success=test_block(m,caller,NULL,0);
        XrLirBlock failed=test_block(m,caller,&error,1),absent=test_block(m,caller,NULL,0);
        XrLirType types[]={optional,error};
        XrLirBlock join=test_block(m,caller,types,mode==FORWARD_IN_SUCCESSOR ? 2u : 1u);
        OK(xr_lir_set_entry(m,caller,call));
        OK(xr_lir_set_terminator(m,call,&(XrLirInstruction){.op=XR_LIR_INVOKE,.type=XR_LIR_UNIT,
            .callee=leaf,.edges={{.target=success},{.target=failed}},.edge_count=2}));
        XrLirInstruction nothing={.op=XR_LIR_NULLABLE_NONE,.type=optional};
        XrLirValue captured={0},none={0};
        if (mode==READ_AFTER_JOIN) {
            OK(xr_lir_emit_value(m,success,&nothing,&none));
            test_branch(m,success,join,&none,1);
        } else test_return(m,success,(XrLirValue){0});
        OK(xr_lir_block_parameter(m,failed,0,&captured));
        test_branch(m,failed,absent,NULL,0);
        OK(xr_lir_emit_value(m,absent,&nothing,&none));
        XrLirValue values[]={none,captured};
        test_branch(m,absent,join,values,mode==FORWARD_IN_SUCCESSOR ? 2u : 1u);
        if (mode==READ_IN_SUCCESSOR || mode==READ_AFTER_JOIN) {
            XrLirValue tag={0};
            OK(xr_lir_emit_value(m,join,&(XrLirInstruction){.op=XR_LIR_SUM_TAG,.type=XR_LIR_I64,
                .operands=&captured,.operand_count=1},&tag));
        }
        test_return(m,join,(XrLirValue){0});
        XrLirDiagnostic diagnostic={0};
        XrLirStatus status=xr_lir_module_finish(m,&diagnostic);
        if (mode!=READ_AFTER_JOIN) CHECK(status==XR_LIR_OK);
        else CHECK(status==XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,"dominate"));
        xr_lir_module_destroy(m);
    }
}

/* An error union is identified by its members, and SUM_WIDEN is the only way
 * into it: a member or smaller union enters. A landing widens the error it
 * received, or another one, before it leaves with the union. */
static void error_union_widening(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType first = try_error_type(m, "First"), second = try_error_type(m, "Second"), third = try_error_type(m, "Third");
    XrLirRecordIdentity elsewhere = {.module="other", .module_length=5, .name="First", .name_length=5};
    XrLirRecordField code = {.name="code", .name_length=4, .type=XR_LIR_I64};
    XrLirSumVariant variants[] = {{.name="Missing", .name_length=7}, {.name="Bad", .name_length=3, .field_count=1}};
    XrLirType twin = 0, pair = 0, again = 0, triple = 0, clash = 0;
    OK(xr_lir_error_sum_type(m, &elsewhere, &code, 1, variants, 2, &twin));
    XrLirType members[] = {first, second}, wider[] = {first, second, third}, clashing[] = {twin, second};
    OK(xr_lir_error_union_type(m, members, 2, &pair));
    OK(xr_lir_error_union_type(m, members, 2, &again));
    OK(xr_lir_error_union_type(m, wider, 3, &triple));
    OK(xr_lir_error_union_type(m, clashing, 2, &clash));
    CHECK(pair == again && pair != clash && xr_lir_error_union(m, pair) && !xr_lir_error_union(m, first));
    XrLirRecordIdentity identity = {0};
    CHECK(xr_lir_error_sum_identity(m, pair, &identity) && identity.name_length == 14 &&
        !memcmp(identity.name, "First | Second", 14));
    uint32_t variant = 0;
    CHECK(xr_lir_sum_widen_variant(m, second, triple, 0, &variant) && variant == 1);
    CHECK(xr_lir_sum_widen_variant(m, pair, triple, 1, &variant) && variant == 1);
    CHECK(!xr_lir_sum_widen_variant(m, third, pair, 0, &variant) && !xr_lir_sum_widen_variant(m, triple, pair, 2, &variant));
    xr_lir_module_destroy(m);

    enum { THROWN, NOT_MEMBER, FORWARDED, REPLACED, READ_FIRST, CATCH_WIDENED, CATCH_REPLACED, NOT_WIDENED, MODES };
    for (unsigned mode = THROWN; mode < MODES; ++mode) {
        m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        first = try_error_type(m, "First"); second = try_error_type(m, "Second"); third = try_error_type(m, "Third");
        XrLirType both[] = {first, second};
        OK(xr_lir_error_union_type(m, both, 2, &pair));
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="leaf", .name_length=4, .result=XR_LIR_UNIT,
            .error=mode == THROWN || mode == NOT_MEMBER ? pair : second}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = test_block(m, leaf, NULL, 0);
        OK(xr_lir_set_entry(m, leaf, body));
        XrLirValue thrown = {0}, widened = {0};
        OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=mode == NOT_MEMBER ? third : second},
            &thrown));
        if (mode == THROWN || mode == NOT_MEMBER) {
            XrLirStatus status = xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_SUM_WIDEN, .type=pair,
                .operands=&thrown, .operand_count=1}, &widened);
            if (mode == NOT_MEMBER) {
                CHECK(status == XR_LIR_VERIFY_ERROR && !widened.id);
                xr_lir_module_destroy(m);
                continue;
            }
            OK(status);
            OK(xr_lir_set_terminator(m, body, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
                .operands=&widened, .operand_count=1}));
            OK(xr_lir_module_finish(m, NULL));
            xr_lir_module_destroy(m);
            continue;
        }
        OK(xr_lir_set_terminator(m, body, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
            .operands=&thrown, .operand_count=1}));
        XrLirFunction caller = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="caller", .name_length=6, .result=XR_LIR_UNIT,
            .error=pair}, &caller));
        OK(xr_lir_define_function(m, caller));
        XrLirBlock call = test_block(m, caller, NULL, 0), success = test_block(m, caller, NULL, 0);
        XrLirBlock landing = test_block(m, caller, &second, 1);
        OK(xr_lir_set_entry(m, caller, call));
        XrLirValue foreign = {0};
        if (mode == CATCH_REPLACED)
            OK(xr_lir_emit_value(m, call, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=second}, &foreign));
        OK(xr_lir_set_terminator(m, call, &(XrLirInstruction){.op=XR_LIR_INVOKE, .type=XR_LIR_UNIT, .callee=leaf,
            .edges={{.target=success}, {.target=landing}}, .edge_count=2}));
        test_return(m, success, (XrLirValue){0});
        XrLirValue received = {0}, source = {0}, tag = {0};
        OK(xr_lir_block_parameter(m, landing, 0, &received));
        if (mode == NOT_WIDENED) {
            CHECK(xr_lir_set_terminator(m, landing, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
                .operands=&received, .operand_count=1}) == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m);
            continue;
        }
        source = mode == CATCH_REPLACED ? foreign : received;
        if (mode == REPLACED) OK(xr_lir_emit_value(m, landing, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=second}, &source));
        OK(xr_lir_emit_value(m, landing, &(XrLirInstruction){.op=XR_LIR_SUM_WIDEN, .type=pair, .operands=&source,
            .operand_count=1}, &widened));
        if (mode == READ_FIRST)
            OK(xr_lir_emit_value(m, landing, &(XrLirInstruction){.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
                .operands=&widened, .operand_count=1}, &tag));
        XrLirBlock outgoing = landing;
        if (mode == CATCH_WIDENED || mode == CATCH_REPLACED) {
            outgoing = test_block(m, caller, &pair, 1);
            test_branch(m, landing, outgoing, &widened, 1);
            OK(xr_lir_block_parameter(m, outgoing, 0, &widened));
        }
        OK(xr_lir_set_terminator(m, outgoing, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
            .operands=&widened, .operand_count=1}));
        OK(xr_lir_module_finish(m, NULL));
        xr_lir_module_destroy(m);
    }
    puts("error unions are identified by members and entered only by widening");
}

/* A try? landing discards a managed error by releasing it exactly once, in
 * the landing itself, before branching to the absent value. */
static void discarded_managed_error_is_released_once(void) {
    enum { RELEASED, KEPT, RELEASED_TWICE, RELEASED_WHEN_ABSENT, MODES };
    for (unsigned mode = RELEASED; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordField field = {"text", 4, XR_LIR_STRING, 0, 0};
        XrLirSumVariant variant = {.name="Text", .name_length=4, .field_begin=0, .field_count=1};
        XrLirRecordIdentity identity = {.module="fixture", .module_length=7, .name="Failure", .name_length=7};
        XrLirType error = 0, optional = 0;
        OK(xr_lir_error_sum_type(m, &identity, &field, 1, &variant, 1, &error));
        CHECK(xr_lir_block_owner_type(m, error));
        OK(xr_lir_nullable_type(m, XR_LIR_UNIT, &optional));
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="leaf", .name_length=4,
            .result=XR_LIR_UNIT, .error=error}, &leaf));
        OK(xr_lir_define_function(m, leaf));
        XrLirBlock body = test_block(m, leaf, NULL, 0);
        OK(xr_lir_set_entry(m, leaf, body));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(m, "text", 4, &literal));
        XrLirValue text = {0}, thrown = {0};
        OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id}, &text));
        OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=error,
            .operands=&text, .operand_count=1}, &thrown));
        OK(xr_lir_set_terminator(m, body, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
            .type=XR_LIR_UNIT, .operands=&thrown, .operand_count=1}));

        XrLirFunction caller = test_function(m, "caller", NULL, 0, XR_LIR_UNIT);
        XrLirBlock call = test_block(m, caller, NULL, 0), success = test_block(m, caller, NULL, 0);
        XrLirBlock failed = test_block(m, caller, &error, 1), absent = test_block(m, caller, NULL, 0);
        XrLirBlock join = test_block(m, caller, &optional, 1);
        OK(xr_lir_set_entry(m, caller, call));
        OK(xr_lir_set_terminator(m, call, &(XrLirInstruction){.op=XR_LIR_INVOKE, .type=XR_LIR_UNIT,
            .callee=leaf, .edges={{.target=success}, {.target=failed}}, .edge_count=2}));
        test_return(m, success, (XrLirValue){0});
        XrLirValue captured = {0}, none = {0};
        OK(xr_lir_block_parameter(m, failed, 0, &captured));
        XrLirInstruction release = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=&captured, .operand_count=1};
        if (mode == RELEASED || mode == RELEASED_TWICE) OK(xr_lir_emit_effect(m, failed, &release));
        if (mode == RELEASED_TWICE) xr_lir_emit_effect(m, failed, &release);
        test_branch(m, failed, absent, NULL, 0);
        if (mode == RELEASED_WHEN_ABSENT) xr_lir_emit_effect(m, absent, &release);
        OK(xr_lir_emit_value(m, absent, &(XrLirInstruction){.op=XR_LIR_NULLABLE_NONE, .type=optional}, &none));
        test_branch(m, absent, join, &none, 1);
        test_return(m, join, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (mode == RELEASED) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "Managed"));
        xr_lir_module_destroy(m);
    }
    puts("discarded managed errors are released once in their landing");
}

static void startup_error_requires_an_initialized_origin(void) {
    enum { VALID, NO_STARTUP, ORDINARY_CALLEE, CALLABLE_ROOT, WRONG_ARGUMENT,
           WRONG_ERROR, FAILED_READY, EARLY_READY, CALLEE_READY, NO_INITIALIZER_CALL, MODE_COUNT };
    for (unsigned mode=0;mode<MODE_COUNT;++mode) {
        XrLirModule *m=NULL;
        OK(xr_lir_module_create(NULL,&m));
        XrLirType error=try_error_type(m,"StartupError"),state_type=XR_LIR_STATE;
        bool stateful=mode==FAILED_READY || mode==WRONG_ARGUMENT || mode==EARLY_READY || mode==CALLEE_READY;
        if (stateful) {
            XrLirStateModule module={0};
            XrLirStateSlot slot={.payload=XR_LIR_I64,.size=8,.alignment=8};
            XrLirStateLayout layout={.modules=&module,.module_count=1,.slots=&slot,.slot_count=1,
                .payload_size=8,.payload_alignment=8};
            OK(xr_lir_set_state_layout(m,&layout));
        }
        XrLirFunction init={0};
        OK(xr_lir_declare_function(m,&(XrLirFunctionSpec){
            .name="init",.name_length=4,.result=XR_LIR_UNIT,.error=error,
            .parameters=stateful ? &state_type : NULL,.parameter_count=stateful,
            .initializer_module=mode!=ORDINARY_CALLEE},&init));
        OK(xr_lir_define_function(m,init));
        XrLirBlock callee=test_block(m,init,NULL,0);
        OK(xr_lir_set_entry(m,init,callee));
        if (mode==CALLEE_READY) {
            XrLirValue own_state={0};
            OK(xr_lir_function_parameter(m,init,0,&own_state));
            OK(xr_lir_emit_effect(m,callee,&(XrLirInstruction){.op=XR_LIR_MODULE_READY,.type=XR_LIR_UNIT,
                .operands=&own_state,.operand_count=1}));
        }
        XrLirValue thrown={0};
        XrLirInstruction make={.op=XR_LIR_SUM_NEW,.type=error};
        OK(xr_lir_emit_value(m,callee,&make,&thrown));
        OK(xr_lir_set_terminator(m,callee,&(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
            .type=XR_LIR_UNIT,.operands=&thrown,.operand_count=1}));

        XrLirFunction root=test_function(m,"root",stateful ? &state_type : NULL,stateful,XR_LIR_UNIT);
        if (stateful) OK(xr_lir_set_state_entry(m,root));
        if (mode!=NO_STARTUP) OK(xr_lir_set_startup_entry(m,root,1));
        XrLirBlock entry=test_block(m,root,NULL,0);
        OK(xr_lir_set_entry(m,root,entry));
        if (mode==CALLABLE_ROOT) {
            XrLirFunction ordinary=test_function(m,"ordinary",NULL,0,XR_LIR_UNIT);
            XrLirBlock body=test_block(m,ordinary,NULL,0);
            OK(xr_lir_set_entry(m,ordinary,body));
            CHECK(xr_lir_emit_effect(m,body,&(XrLirInstruction){.op=XR_LIR_CALL,
                .type=XR_LIR_UNIT,.callee=root})==XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m);
            continue;
        }
        if (mode==NO_INITIALIZER_CALL) {
            test_return(m,entry,(XrLirValue){0});
            XrLirDiagnostic diagnostic={0};
            CHECK(xr_lir_module_finish(m,&diagnostic)==XR_LIR_VERIFY_ERROR &&
                strstr(diagnostic.message,"startup requires one invoke per typed initializer"));
            xr_lir_module_destroy(m);
            continue;
        }
        XrLirBlock normal=test_block(m,root,NULL,0),failed=test_block(m,root,&error,1);
        XrLirValue state={0};
        XrLirInstruction publication={.op=XR_LIR_MODULE_BEGIN,.type=XR_LIR_UNIT,
            .operands=&state,.operand_count=1};
        if (stateful) {
            OK(xr_lir_function_parameter(m,root,0,&state));
            if (mode==EARLY_READY) {
                publication.op=XR_LIR_MODULE_READY;
                OK(xr_lir_emit_effect(m,entry,&publication));
                publication.op=XR_LIR_MODULE_BEGIN;
            }
            OK(xr_lir_emit_effect(m,entry,&publication));
        }
        XrLirValue argument=mode==WRONG_ARGUMENT ? test_constant(m,entry,XR_LIR_I64,0) : state;
        XrLirInstruction invoke={.op=XR_LIR_INVOKE,.type=XR_LIR_UNIT,.callee=init,
            .operands=stateful ? &argument : NULL,.operand_count=stateful,
            .edges={{.target=normal},{.target=failed}},.edge_count=2};
        XrLirStatus status=xr_lir_set_terminator(m,entry,&invoke);
        if (mode==NO_STARTUP || mode==ORDINARY_CALLEE || mode==WRONG_ARGUMENT) {
            CHECK(status==XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m);
            continue;
        }
        CHECK(status==XR_LIR_OK);
        if (stateful) {
            publication.op=XR_LIR_MODULE_READY;
            OK(xr_lir_emit_effect(m,normal,&publication));
            if (mode==FAILED_READY) OK(xr_lir_emit_effect(m,failed,&publication));
        }
        test_return(m,normal,(XrLirValue){0});
        XrLirValue received={0};
        OK(xr_lir_block_parameter(m,failed,0,&received));
        if (mode==WRONG_ERROR) OK(xr_lir_emit_value(m,failed,&make,&received));
        XrLirLiteral metadata={0};
        OK(xr_lir_error_literal(m,error,&metadata));
        OK(xr_lir_set_terminator(m,failed,&(XrLirInstruction){.op=XR_LIR_UNCAUGHT_ERROR,.type=XR_LIR_UNIT,
            .operands=&received,.operand_count=1,.bits=metadata.id}));
        XrLirDiagnostic diagnostic={0};
        status=xr_lir_module_finish(m,&diagnostic);
        if (mode==VALID) {
            CHECK(status==XR_LIR_OK);
            XrLirModule *copy=NULL;
            OK(xr_lir_rebuild(m,&copy));
            uint32_t count=0;
            XrLirFunction entry_role={0};
            OK(xr_lir_startup_entry(copy,&entry_role,&count));
            CHECK(entry_role.id==root.id && entry_role.module==copy && count==1);
            xr_lir_module_destroy(copy);
        } else {
            const char *why=mode==EARLY_READY || mode==CALLEE_READY ?
                "typed module publication is outside its startup invoke" : "dedicated normal and error successors";
            CHECK(status==XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,why));
        }
        xr_lir_module_destroy(m);
    }
}

static void slice_callback_loan_conditions(void) {
    const XrLirType elements[]={XR_LIR_I64,XR_LIR_U8};
    for (size_t family=0;family<2;++family) {
        for (unsigned shape=0;shape<SLICE_CALLBACK_LOAN_CASE_COUNT;++shape) {
            SliceCallbackLoanFixture c=slice_callback_loan_fixture(elements[family],(SliceCallbackLoanCase)shape);
            bool safe=shape==SLICE_CALLBACK_LOAN_DIRECT || shape==SLICE_CALLBACK_LOAN_INDIRECT ||
                shape==SLICE_CALLBACK_LOAN_EDGE || shape==SLICE_CALLBACK_LOAN_DERIVED;
            bool alias=shape==SLICE_CALLBACK_LOAN_ALIAS || shape==SLICE_CALLBACK_LOAN_INDIRECT_ALIAS;
            XrLirStatus expected=safe?XR_LIR_OK:alias?XR_LIR_VERIFY_ERROR:XR_LIR_UNSUPPORTED;
            XrLirDiagnostic diagnostic={0};XrLirStatus status=xr_lir_module_finish(c.module,&diagnostic);
            if (status!=expected) fprintf(stderr,"Slice callback loan family%zu case%u: status%u expected%u f%u b%u i%u %s\n",
                family,shape,(unsigned)status,(unsigned)expected,diagnostic.function,diagnostic.block,diagnostic.instruction,diagnostic.message);
            CHECK(status==expected);
            if (safe) {
                OK(xr_lir_verify(c.module,NULL));XrLirModule *copy=NULL;OK(xr_lir_rebuild(c.module,&copy));
                XrLirSliceFacts *facts=NULL;OK(xr_lir_slice_facts_create(c.module,&facts));xr_lir_module_destroy(c.module);
                XrLirSliceFactsView view={0};OK(xr_lir_slice_facts_view(facts,&view));
                CHECK(view.callback_loans_complete && view.callback_loan_count==2 &&
                    view.callback_loans[0].callback_parameter==1 && view.callback_loans[0].loan_parameter==0 &&
                    view.callback_loans[1].callback_parameter==0 && view.callback_loans[1].loan_parameter==1);
                xr_lir_slice_facts_destroy(facts);OK(xr_lir_verify(copy,NULL));xr_lir_module_destroy(copy);
            } else {
                CHECK(strstr(diagnostic.message,alias?"Array binding write":shape==SLICE_CALLBACK_LOAN_INDIRECT_SLICE?
                    "Slice use requires a closed readonly loan operation":"captured binding effect facts"));
                xr_lir_module_destroy(c.module);
            }
        }
        for (unsigned kind=0;kind<3;++kind) {
            XrLirModule *m=slice_callback_loan_ref_fixture(elements[family],kind);XrLirDiagnostic diagnostic={0};
            XrLirStatus expected=kind==1?XR_LIR_VERIFY_ERROR:XR_LIR_UNSUPPORTED;
            /* ArrayRef has no indirect call carrier; its existing availability
             * rejection precedes the conditional loan checker. */
            const char *message=kind==1?"Managed Cell handle cannot escape its activation":"captured binding effect facts";
            XrLirStatus status=xr_lir_module_finish(m,&diagnostic);
            if (status!=expected || !strstr(diagnostic.message,message))
                fprintf(stderr,"Slice callback reference family%zu kind%u status%u expected%u f%u b%u i%u %s\n",
                    family,kind,(unsigned)status,(unsigned)expected,diagnostic.function,diagnostic.block,diagnostic.instruction,diagnostic.message);
            CHECK(status==expected);CHECK(strstr(diagnostic.message,message));xr_lir_module_destroy(m);
        }
        XrLirModule *captured=slice_callback_loan_capture_fixture(elements[family]);XrLirDiagnostic diagnostic={0};
        CHECK(xr_lir_module_finish(captured,&diagnostic)==XR_LIR_UNSUPPORTED &&
            strstr(diagnostic.message,"captured binding effect facts"));xr_lir_module_destroy(captured);
        XrLirModule *selected=slice_callback_loan_multiroot_fixture(elements[family]);diagnostic=(XrLirDiagnostic){0};
        CHECK(xr_lir_module_finish(selected,&diagnostic)==XR_LIR_UNSUPPORTED &&
            strstr(diagnostic.message,"captured binding effect facts"));xr_lir_module_destroy(selected);
    }
}

static void slice_callable_captures(void) {
    for (unsigned shape=0;shape<SLICE_CALLABLE_CASE_COUNT;++shape) {
        XrLirModule *m=slice_callable_fixture((SliceCallableCase)shape);
        bool safe=shape==SLICE_CALLABLE_DIRECT || shape==SLICE_CALLABLE_INDIRECT ||
            shape==SLICE_CALLABLE_ALIAS || shape==SLICE_CALLABLE_INDIRECT_ARGUMENT;
        bool conflicting=shape==SLICE_CALLABLE_STATE_WRITE || shape==SLICE_CALLABLE_DIRECT_STATE_WRITE ||
            shape==SLICE_CALLABLE_INDIRECT_STATE_WRITE;
        XrLirStatus expected=safe?XR_LIR_OK:conflicting?XR_LIR_VERIFY_ERROR:XR_LIR_UNSUPPORTED;
        const char *expected_message=conflicting?"Array binding write":"captured binding effect facts";
        XrLirDiagnostic diagnostic={0};
        XrLirStatus status=xr_lir_module_finish(m,&diagnostic);
        if (status!=expected || (!safe && !strstr(diagnostic.message,expected_message)))
            fprintf(stderr,"Slice callable case %u: status %u (expected %u), f%u b%u i%u: %s; expected message: %s\n",
                shape,(unsigned)status,(unsigned)expected,diagnostic.function,diagnostic.block,
                diagnostic.instruction,diagnostic.message,safe?"none":expected_message);
        CHECK(status==expected);
        if (safe) {
            OK(xr_lir_verify(m,NULL));XrLirModule *copy=NULL;OK(xr_lir_rebuild(m,&copy));
            xr_lir_module_destroy(m);OK(xr_lir_verify(copy,NULL));xr_lir_module_destroy(copy);
        } else {
            CHECK(strstr(diagnostic.message,expected_message));
            xr_lir_module_destroy(m);
        }
    }
}

static void queries(void) {
    XrLirModule *fib = test_fib(), *sum = test_sum();
    OK(xr_lir_verify(fib, NULL));
    OK(xr_lir_verify(sum, NULL));
    CHECK(xr_lir_function_count(fib) == 2);
    XrLirFunction function = {0};
    XrLirFunctionView view;
    OK(xr_lir_function_at(fib, 0, &function));
    OK(xr_lir_function_view(fib, function, &view));
    CHECK(view.entry == 1 && view.block_count == 3 && !memcmp(view.name, "fib", 3) &&
          view.parameter_count == 1 && view.parameter_types[0] == XR_LIR_I64 && view.result == XR_LIR_I64);
    XrLirBlock block = {0};
    XrLirBlockView block_view;
    XrLirInstructionView instruction;
    OK(xr_lir_block_at(fib, function, 0, &block));
    OK(xr_lir_block_view(fib, block, &block_view));
    CHECK(block_view.instruction_count == 3 && block_view.parameter_count == 0);
    OK(xr_lir_instruction_view(fib, block, 1, &instruction));
    CHECK(instruction.op == XR_LIR_ICMP && instruction.predicate == XR_LIR_LT &&
          instruction.type == XR_LIR_I1);
    XrLirType type = XR_LIR_UNIT;
    OK(xr_lir_value_type(fib, (XrLirValue) {fib, function.id, instruction.result}, &type));
    CHECK(type == XR_LIR_I1);
    CHECK(xr_lir_function_at(fib, 2, &function) == XR_LIR_INVALID_ARGUMENT && !function.id);
    CHECK(xr_lir_instruction_view(fib, block, UINT32_MAX, &instruction) ==
              XR_LIR_INVALID_ARGUMENT &&
          !instruction.op);
    CHECK(xr_lir_define_function(fib, (XrLirFunction) {fib, 1}) == XR_LIR_INVALID_STATE);
    OK(xr_lir_verify(fib, NULL));
    xr_lir_module_destroy(fib);
    xr_lir_module_destroy(sum);
}

static XrLirModule *simple(XrLirFunction *function, XrLirBlock *entry, XrLirValue *parameter) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType type = XR_LIR_I64;
    *function = test_function(m, "identity", &type, 1, type);
    *entry = test_block(m, *function, NULL, 0);
    OK(xr_lir_set_entry(m, *function, *entry));
    OK(xr_lir_function_parameter(m, *function, 0, parameter));
    return m;
}

static void builder_rejections(void) {
    for (unsigned scenario = 0; scenario < 7; ++scenario) {
        XrLirFunction f;
        XrLirBlock entry;
        XrLirValue argument, output = {0};
        XrLirModule *m = simple(&f, &entry, &argument);
        XrLirInstruction instruction = {.op = XR_LIR_ADD, .type = XR_LIR_I64, .operand_count = 2};
        XrLirValue operands[] = {argument, argument};
        instruction.operands = operands;
        if (scenario == 0)
            instruction.type = XR_LIR_F64;
        if (scenario == 1)
            operands[1].id = 999;
        if (scenario == 2) {
            instruction.op = XR_LIR_CALL;
            instruction.callee = f;
            instruction.operand_count = 0;
        }
        if (scenario == 3) {
            instruction.op = XR_LIR_CALL_INTRINSIC;
            instruction.intrinsic = 17;
            instruction.operand_count = 0;
        }
        if (scenario == 4) {
            instruction.op = XR_LIR_CONST;
            instruction.type = XR_LIR_I1;
            instruction.bits = 2;
            instruction.operand_count = 0;
        }
        if (scenario == 5) {
            instruction.op = XR_LIR_CONST;
            instruction.type = XR_LIR_I8;
            instruction.bits = 256;
            instruction.operand_count = 0;
        }
        if (scenario == 6) {
            instruction.op = XR_LIR_CONST;
            instruction.type = XR_LIR_F64;
            instruction.bits = UINT64_C(0x7ff0000000000001);
            instruction.operand_count = 0;
        }
        CHECK(xr_lir_emit_value(m, entry, &instruction, &output) != XR_LIR_OK && !output.id);
        CHECK(xr_lir_module_finish(m, NULL) != XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
    XrLirFunction f;
    XrLirBlock entry;
    XrLirValue value;
    XrLirModule *m = simple(&f, &entry, &value);
    CHECK(xr_lir_module_finish(m, NULL) == XR_LIR_VERIFY_ERROR);
    xr_lir_module_destroy(m);
    m = simple(&f, &entry, &value);
    test_return(m, entry, value);
    XrLirInstruction instruction = {.op = XR_LIR_CONST, .type = XR_LIR_I64};
    CHECK(xr_lir_emit_value(m, entry, &instruction, &value) == XR_LIR_INVALID_STATE && !value.id);
    xr_lir_module_destroy(m);
}

static void foreign_handles(void) {
    for (unsigned scenario = 0; scenario < 5; ++scenario) {
        XrLirFunction f, other;
        XrLirBlock entry, foreign;
        XrLirValue argument, other_argument;
        XrLirModule *m = simple(&f, &entry, &argument),
                    *different = simple(&other, &foreign, &other_argument);
        XrLirType type = XR_LIR_I64;
        XrLirFunction second = test_function(m, "second", &type, 1, type);
        XrLirValue second_argument = {0};
        OK(xr_lir_function_parameter(m, second, 0, &second_argument));
        CHECK(argument.id == second_argument.id && argument.id == other_argument.id);
        XrLirValue operands[] = {argument, scenario == 0 ? second_argument : other_argument},
                   output = {0};
        XrLirInstruction instruction = {
            .op = XR_LIR_ADD, .type = type, .operands = operands, .operand_count = 2};
        XrLirStatus status;
        if (scenario < 2)
            status = xr_lir_emit_value(m, entry, &instruction, &output);
        else if (scenario == 2) {
            instruction = (XrLirInstruction) {.op = XR_LIR_CALL,
                                              .type = type,
                                              .callee = other,
                                              .operands = &argument,
                                              .operand_count = 1};
            status = xr_lir_emit_value(m, entry, &instruction, &output);
        } else if (scenario == 3)
            status = xr_lir_set_entry(m, second, foreign);
        else {
            instruction = (XrLirInstruction) {.op = XR_LIR_BR,
                                              .type = XR_LIR_UNIT,
                                              .edges = {{.target = foreign}},
                                              .edge_count = 1};
            status = xr_lir_set_terminator(m, entry, &instruction);
        }
        CHECK(status != XR_LIR_OK && !output.id && xr_lir_module_finish(m, NULL) != XR_LIR_OK);
        xr_lir_module_destroy(m);
        xr_lir_module_destroy(different);
    }
}

static void verifier_rejections(void) {
    XrLirModule *m = test_fib();
    XrLirDiagnostic d;
    XrLirInstructionView *constant = &m->functions[0].blocks[0].instructions[0].view;
    constant->type = XR_LIR_F64;
    CHECK(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR && d.function == 1);
    constant->type = XR_LIR_I64;
    XrLirInstructionView *comparison = &m->functions[0].blocks[0].instructions[1].view;
    uint32_t *arguments = (uint32_t *) comparison->operands, saved = arguments[0];
    arguments[0] = UINT32_MAX;
    CHECK(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR);
    arguments[0] = saved;
    XrLirInstructionView *call = &m->functions[0].blocks[2].instructions[2].view;
    CHECK(call->op == XR_LIR_CALL);
    call->type = XR_LIR_F64;
    CHECK(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR);
    call->type = XR_LIR_I64;
    --m->functions[0].blocks[0].instruction_count;
    CHECK(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR);
    ++m->functions[0].blocks[0].instruction_count;
    OK(xr_lir_verify(m, &d));
    xr_lir_module_destroy(m);
    m = test_sum();
    XrLirEdgeView *edge = &m->functions[0].blocks[0].instructions[2].view.edges[0];
    --edge->argument_count;
    CHECK(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR);
    ++edge->argument_count;
    XrLirInstructionView *add = &m->functions[0].blocks[2].instructions[0].view;
    arguments = (uint32_t *) add->operands;
    saved = arguments[0];
    arguments[0] = add->result;
    CHECK(xr_lir_verify(m, &d) == XR_LIR_VERIFY_ERROR && strstr(d.message, "dominate"));
    arguments[0] = saved;
    OK(xr_lir_verify(m, &d));
    xr_lir_module_destroy(m);
}

static void definition_prevalidation_rejections(void) {
    XrLirModule *m = test_fib();
    XrLirFunctionData *f = &m->functions[0];
    XrLirBlockData *later = &f->blocks[2];
    XrLirInstructionView *comparison = &f->blocks[0].instructions[1].view;
    uint32_t *arguments = (uint32_t *)comparison->operands;
    uint32_t original = arguments[0], target = later->instructions[2].view.result;
    XrLirValueData *value = &f->values[target - 1];
    CHECK(value->block == 3 && value->instruction == 2);
    CHECK(xr_lir_internal_value_definition(f, target) == &later->instructions[2].view);
    CHECK(!xr_lir_internal_value_definition(NULL, target));
    arguments[0] = target;
    XrLirDiagnostic diagnostic = {0};
    XrLirInstructionData *storage = later->instructions;
    later->instructions = NULL;
    CHECK(!xr_lir_internal_value_definition(f, target));
    CHECK(xr_lir_verify(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
          diagnostic.status == XR_LIR_VERIFY_ERROR && diagnostic.function == 1 &&
          diagnostic.block == 3 && diagnostic.instruction == 0);
    later->instructions = storage;
    uint32_t count = later->instruction_count, coordinate = value->instruction;
    CHECK(later->instruction_capacity < UINT32_MAX);
    later->instruction_count = later->instruction_capacity + 1;
    value->instruction = later->instruction_capacity;
    CHECK(!xr_lir_internal_value_definition(f, target));
    CHECK(xr_lir_verify(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
          diagnostic.status == XR_LIR_VERIFY_ERROR && diagnostic.function == 1 &&
          diagnostic.block == 3 && diagnostic.instruction == 0);
    later->instruction_count = count;
    value->instruction = count;
    CHECK(!xr_lir_internal_value_definition(f, target));
    CHECK(xr_lir_verify(m, &diagnostic) == XR_LIR_VERIFY_ERROR && diagnostic.function == 1);
    value->instruction = coordinate;
    CHECK(xr_lir_verify(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
          strstr(diagnostic.message, "dominate"));
    arguments[0] = original;
    OK(xr_lir_verify(m, &diagnostic));
    xr_lir_module_destroy(m);
    puts("cross-block definition storage rejects before lookup; restored dominance remains enforced");
}

static void graph_edges(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType boolean = XR_LIR_I1, integer = XR_LIR_I64;
    XrLirFunction f = test_function(m, "choose", &boolean, 1, integer);
    XrLirBlock join = test_block(m, f, &integer, 1), entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue condition = {0}, answer = {0};
    OK(xr_lir_function_parameter(m, f, 0, &condition));
    OK(xr_lir_block_parameter(m, join, 0, &answer));
    XrLirValue a = test_constant(m, entry, integer, 11), b = test_constant(m, entry, integer, 29);
    XrLirInstruction branch = {.op = XR_LIR_CONDBR,
                               .type = XR_LIR_UNIT,
                               .operands = &condition,
                               .operand_count = 1,
                               .edges = {{join, &a, 1}, {join, &b, 1}},
                               .edge_count = 2};
    OK(xr_lir_set_terminator(m, entry, &branch));
    test_return(m, join, answer);
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_verify(m, NULL));
    XrLirInstructionView view;
    OK(xr_lir_instruction_view(m, entry, 2, &view));
    CHECK(view.edges[0].target == view.edges[1].target &&
          view.edges[0].arguments[0] != view.edges[1].arguments[0]);
    xr_lir_module_destroy(m);
    for (unsigned scenario = 0; scenario < 3; ++scenario) {
        XrLirValue parameter;
        m = simple(&f, &entry, &parameter);
        if (scenario == 0)
            test_branch(m, entry, entry, NULL, 0);
        else if (scenario == 1) {
            test_return(m, entry, parameter);
            XrLirBlock unreachable = test_block(m, f, NULL, 0);
            test_return(m, unreachable, parameter);
        } else {
            XrLirBlock left = test_block(m, f, NULL, 0), right = test_block(m, f, NULL, 0),
                       merge = test_block(m, f, NULL, 0);
            condition = test_constant(m, entry, XR_LIR_I1, 1);
            branch = (XrLirInstruction) {.op = XR_LIR_CONDBR,
                                         .type = XR_LIR_UNIT,
                                         .operands = &condition,
                                         .operand_count = 1,
                                         .edges = {{.target = left}, {.target = right}},
                                         .edge_count = 2};
            OK(xr_lir_set_terminator(m, entry, &branch));
            a = test_constant(m, left, integer, 7);
            test_branch(m, left, merge, NULL, 0);
            test_branch(m, right, merge, NULL, 0);
            test_return(m, merge, a);
        }
        XrLirStatus status = xr_lir_module_finish(m, NULL);
        CHECK(status == XR_LIR_VERIFY_ERROR && !m->finished);
        xr_lir_module_destroy(m);
    }
}

static void owned_inputs_and_growth(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    char *name = xr_malloc(6), *path = xr_malloc(10);
    XrLirType *type = xr_malloc(sizeof(*type));
    CHECK(name && path && type);
    memcpy(name, "owned", 6);
    memcpy(path, "source.xr", 10);
    *type = XR_LIR_I64;
    XrLirFunctionSpec spec = {
        .name = name, .name_length = 5, .parameters = type, .parameter_count = 1, .result = *type};
    XrLirFunction f = {0};
    OK(xr_lir_declare_function(m, &spec, &f));
    memset(name, 'x', 5);
    *type = XR_LIR_F64;
    xr_free(name);
    xr_free(type);
    OK(xr_lir_define_function(m, f));
    XrLirBlock entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue parameter = {0};
    OK(xr_lir_function_parameter(m, f, 0, &parameter));
    XrLirInstruction constant = {
        .op = XR_LIR_CONST, .type = XR_LIR_I64, .source = {path, 9, 2, 3, 2, 8}};
    XrLirValue result = {0};
    OK(xr_lir_emit_value(m, entry, &constant, &result));
    memset(path, 'z', 9);
    xr_free(path);
    for (uint32_t i = 0; i < 300; ++i)
        result = test_constant(m, entry, XR_LIR_I64, i);
    test_return(m, entry, parameter);
    for (uint32_t i = 0; i < 40; ++i) {
        char other_name[32];
        snprintf(other_name, sizeof(other_name), "extra_%u", i);
        XrLirFunction other = test_function(m, other_name, NULL, 0, XR_LIR_UNIT);
        XrLirBlock block = test_block(m, other, NULL, 0);
        OK(xr_lir_set_entry(m, other, block));
        test_return(m, block, (XrLirValue) {0});
    }
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_verify(m, NULL));
    XrLirFunctionView view;
    OK(xr_lir_function_view(m, f, &view));
    CHECK(!strcmp(view.name, "owned") && view.parameter_types[0] == XR_LIR_I64 &&
          view.value_count > 255);
    XrLirInstructionView instruction;
    OK(xr_lir_instruction_view(m, entry, 0, &instruction));
    CHECK(!strcmp(instruction.source.path, "source.xr") && instruction.source.line == 2 &&
          instruction.source.column == 3);
    XrLirType actual;
    OK(xr_lir_value_type(m, result, &actual));
    CHECK(actual == XR_LIR_I64);
    xr_lir_module_destroy(m);
}

static void rune_constant_domain(void) {
    const uint64_t invalid[] = {UINT64_C(0xd800), UINT64_C(0xdfff),
        UINT64_C(0x110000), UINT64_C(0x100000041), UINT64_MAX};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction f = test_function(m, "rune", NULL, 0, XR_LIR_RUNE);
        XrLirBlock entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirValue value = {0};
        XrLirInstruction literal = {.op=XR_LIR_CONST,.type=XR_LIR_RUNE,.bits=invalid[i]};
        CHECK(xr_lir_emit_value(m, entry, &literal, &value) == XR_LIR_VERIFY_ERROR && !value.id);
        xr_lir_module_destroy(m);
    }
}

static void constants_and_swap(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirFunction f = test_function(m, "constants", NULL, 0, XR_LIR_UNIT);
    XrLirBlock entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    const uint64_t bits[] = {1,
                             128,
                             32768,
                             UINT64_C(0x80000000),
                             UINT64_C(0x8000000000000000),
                             255,
                             65535,
                             UINT64_C(0xffffffff),
                             UINT64_MAX,
                             UINT64_C(0x80000000),
                             UINT64_C(0x7ff8000000000000),
                             0};
    for (unsigned i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i)
        test_constant(m, entry, (XrLirType) (XR_LIR_I1 + i), bits[i]);
    test_return(m, entry, (XrLirValue) {0});
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_verify(m, NULL));
    for (unsigned i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i) {
        XrLirInstructionView instruction;
        OK(xr_lir_instruction_view(m, entry, i, &instruction));
        CHECK(instruction.op == XR_LIR_CONST && instruction.type == (XrLirType) (XR_LIR_I1 + i) &&
              instruction.bits == bits[i]);
    }
    xr_lir_module_destroy(m);
    m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType scalar = XR_LIR_I64, types[] = {scalar, scalar, scalar};
    f = test_function(m, "swap", &scalar, 1, scalar);
    entry = test_block(m, f, NULL, 0);
    XrLirBlock loop = test_block(m, f, types, 3), body = test_block(m, f, NULL, 0),
               done = test_block(m, f, &scalar, 1);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue n = {0}, a = {0}, b = {0}, count = {0}, answer = {0};
    OK(xr_lir_function_parameter(m, f, 0, &n));
    OK(xr_lir_block_parameter(m, loop, 0, &a));
    OK(xr_lir_block_parameter(m, loop, 1, &b));
    OK(xr_lir_block_parameter(m, loop, 2, &count));
    OK(xr_lir_block_parameter(m, done, 0, &answer));
    XrLirValue zero = test_constant(m, entry, scalar, 0), one = test_constant(m, entry, scalar, 1);
    XrLirValue initial[] = {zero, one, n};
    test_branch(m, entry, loop, initial, 3);
    XrLirValue condition = test_binary(m, loop, XR_LIR_ICMP, count, zero, XR_LIR_GT);
    XrLirInstruction branch = {.op = XR_LIR_CONDBR,
                               .type = XR_LIR_UNIT,
                               .operands = &condition,
                               .operand_count = 1,
                               .edges = {{.target = body}, {done, &a, 1}},
                               .edge_count = 2};
    OK(xr_lir_set_terminator(m, loop, &branch));
    XrLirValue remaining = test_binary(m, body, XR_LIR_SUB, count, one, XR_LIR_PREDICATE_NONE);
    XrLirValue carried[] = {b, a, remaining};
    test_branch(m, body, loop, carried, 3);
    memset(carried, 0, sizeof(carried));
    test_return(m, done, answer);
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_verify(m, NULL));
    XrLirInstructionView backedge;
    OK(xr_lir_instruction_view(m, body, 1, &backedge));
    CHECK(backedge.edges[0].arguments[0] == b.id && backedge.edges[0].arguments[1] == a.id);
    xr_lir_module_destroy(m);
}

static void first_failure_diagnostic(void) {
    XrLirFunction f;
    XrLirBlock entry;
    XrLirValue parameter, output = {0};
    XrLirModule *m = simple(&f, &entry, &parameter);
    char *path = xr_malloc(12);
    CHECK(path != NULL);
    memcpy(path, "bad-call.xr", 12);
    XrLirInstruction invalid = {
        .op = XR_LIR_CALL, .type = XR_LIR_I64, .callee = f, .source = {path, 11, 7, 5, 7, 17}};
    CHECK(xr_lir_emit_value(m, entry, &invalid, &output) == XR_LIR_VERIFY_ERROR && !output.id);
    memset(path, 'x', 11);
    xr_free(path);
    XrLirDiagnostic diagnostic;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        memset(&diagnostic, 0xa5, sizeof(diagnostic));
        CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_VERIFY_ERROR);
        CHECK(diagnostic.status == XR_LIR_VERIFY_ERROR && diagnostic.function == f.id &&
              diagnostic.block == entry.id && diagnostic.instruction == 1);
        CHECK(diagnostic.source.path && !strcmp(diagnostic.source.path, "bad-call.xr") &&
              diagnostic.source.line == 7 && diagnostic.source.column == 5 &&
              diagnostic.source.end_line == 7 && diagnostic.source.end_column == 17);
        CHECK(strstr(diagnostic.message, "signature"));
    }
    invalid = (XrLirInstruction) {.op = XR_LIR_CONST, .type = XR_LIR_I64};
    CHECK(xr_lir_emit_value(m, entry, &invalid, &output) == XR_LIR_VERIFY_ERROR);
    CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
          !strcmp(diagnostic.source.path, "bad-call.xr"));
    xr_lir_module_destroy(m);
    memset(&diagnostic, 0xa5, sizeof(diagnostic));
    CHECK(xr_lir_module_finish(NULL, &diagnostic) == XR_LIR_INVALID_ARGUMENT &&
          diagnostic.status == XR_LIR_INVALID_ARGUMENT && !diagnostic.source.path &&
          !diagnostic.function);
    memset(&diagnostic, 0xa5, sizeof(diagnostic));
    CHECK(xr_lir_verify(NULL, &diagnostic) == XR_LIR_INVALID_ARGUMENT &&
          diagnostic.status == XR_LIR_INVALID_ARGUMENT && !diagnostic.source.path);
    m = simple(&f, &entry, &parameter);
    CHECK(xr_lir_module_finish(m, NULL) == XR_LIR_VERIFY_ERROR);
    CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
          diagnostic.status == XR_LIR_VERIFY_ERROR && diagnostic.function == f.id &&
          diagnostic.block == entry.id && strstr(diagnostic.message, "terminator"));
    xr_lir_module_destroy(m);
    m = test_fib();
    memset(&diagnostic, 0xa5, sizeof(diagnostic));
    CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_INVALID_STATE &&
          diagnostic.status == XR_LIR_INVALID_STATE && !diagnostic.source.path);
    OK(xr_lir_verify(m, NULL));
    xr_lir_module_destroy(m);
}

static void intrinsic_and_float(void) {
    XrLirType input = XR_LIR_F64;
    XrLirIntrinsic intrinsic = {71, &input, 1, XR_LIR_F64, true, 0};
    XrLirRegistry registry = {&intrinsic, 1};
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(&registry, &m));
    input = XR_LIR_I1;
    intrinsic.id = 0;
    XrLirType type = XR_LIR_F64;
    XrLirFunction f = test_function(m, "float_identity", &type, 1, type);
    XrLirBlock entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue parameter = {0}, converted = {0}, result = {0};
    OK(xr_lir_function_parameter(m, f, 0, &parameter));
    XrLirInstruction conversion = {
        .op = XR_LIR_FCAST, .type = XR_LIR_F64, .operands = &parameter, .operand_count = 1};
    OK(xr_lir_emit_value(m, entry, &conversion, &converted));
    XrLirInstruction call = {.op = XR_LIR_CALL_INTRINSIC,
                             .type = XR_LIR_F64,
                             .intrinsic = 71,
                             .operands = &converted,
                             .operand_count = 1};
    OK(xr_lir_emit_value(m, entry, &call, &result));
    test_return(m, entry, result);
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_verify(m, NULL));
    XrLirInstructionView instruction;
    OK(xr_lir_instruction_view(m, entry, 0, &instruction));
    CHECK(instruction.op == XR_LIR_FCAST && instruction.type == XR_LIR_F64 &&
          instruction.operands[0] == parameter.id);
    OK(xr_lir_instruction_view(m, entry, 1, &instruction));
    CHECK(instruction.op == XR_LIR_CALL_INTRINSIC && instruction.intrinsic == 71 &&
          instruction.operands[0] == converted.id);
    xr_lir_module_destroy(m);
    intrinsic = (XrLirIntrinsic) {71, &type, 1, XR_LIR_F64, false, 0};
    m = NULL;
    CHECK(xr_lir_module_create(&registry, &m) == XR_LIR_UNSUPPORTED && !m);
}

static void intrinsic_query_and_transfer(void) {
    XrLirType *input = xr_malloc(sizeof(*input));
    CHECK(input);
    *input = XR_LIR_I64;
    XrLirIntrinsic entries[] = {{19, input, 1, XR_LIR_I64, true, 0}, {71, NULL, 0, XR_LIR_UNIT, true, 0}};
    XrLirRegistry registry = {entries, 2};
    XrLirModule *source = NULL, *copy = NULL;
    OK(xr_lir_module_create(&registry, &source));
    *input = XR_LIR_I1;
    xr_free(input);
    XrLirIntrinsic view = {0};
    CHECK(!xr_lir_intrinsic_count(source));
    CHECK(xr_lir_intrinsic_at(source, 0, &view) == XR_LIR_INVALID_ARGUMENT && !view.id &&
          !view.parameters);
    XrLirType type = XR_LIR_I64;
    XrLirFunction function = test_function(source, "registered", &type, 1, type);
    XrLirBlock block = test_block(source, function, NULL, 0);
    OK(xr_lir_set_entry(source, function, block));
    XrLirValue parameter = {0}, result = {0};
    OK(xr_lir_function_parameter(source, function, 0, &parameter));
    XrLirInstruction call = {.op = XR_LIR_CALL_INTRINSIC,
                             .type = type,
                             .intrinsic = 19,
                             .operands = &parameter,
                             .operand_count = 1,
                             .source = {"intrinsic-owner.xr", 18, 3, 2, 3, 6}};
    OK(xr_lir_emit_value(source, block, &call, &result));
    test_return(source, block, result);
    OK(xr_lir_module_finish(source, NULL));
    CHECK(xr_lir_intrinsic_count(source) == 2 && !xr_lir_intrinsic_count(NULL));
    OK(xr_lir_intrinsic_at(source, 0, &entries[0]));
    OK(xr_lir_intrinsic_at(source, 1, &entries[1]));
    CHECK(entries[0].id == 19 && entries[0].parameter_count == 1 &&
          entries[0].parameters[0] == type);
    CHECK(entries[1].id == 71 && !entries[1].parameters && entries[1].result == XR_LIR_UNIT &&
          entries[1].scalar_sync);
    OK(xr_lir_intrinsic_view(source, 19, &view));
    CHECK(view.parameters == entries[0].parameters && view.result == type && view.scalar_sync);
    CHECK(xr_lir_intrinsic_at(source, 2, &view) == XR_LIR_INVALID_ARGUMENT && !view.id &&
          !view.parameters);
    CHECK(xr_lir_intrinsic_view(source, 0, &view) == XR_LIR_INVALID_ARGUMENT && !view.id);
    CHECK(xr_lir_intrinsic_view(source, 1, &view) == XR_LIR_INVALID_ARGUMENT && !view.id);
    CHECK(xr_lir_intrinsic_view(NULL, 19, &view) == XR_LIR_INVALID_ARGUMENT && !view.id);
    CHECK(xr_lir_intrinsic_at(source, 0, NULL) == XR_LIR_INVALID_ARGUMENT);
    CHECK(xr_lir_intrinsic_view(source, 19, NULL) == XR_LIR_INVALID_ARGUMENT);
    OK(xr_lir_module_create(&registry, &copy));
    XrLirFunctionView function_view;
    XrLirInstructionView instruction_view;
    OK(xr_lir_function_view(source, function, &function_view));
    OK(xr_lir_instruction_view(source, block, 0, &instruction_view));
    XrLirFunction cloned = test_function(copy, function_view.name, function_view.parameter_types,
                                         function_view.parameter_count, function_view.result);
    XrLirBlock cloned_block = test_block(copy, cloned, NULL, 0);
    OK(xr_lir_set_entry(copy, cloned, cloned_block));
    OK(xr_lir_function_parameter(copy, cloned, 0, &parameter));
    call = (XrLirInstruction) {.op = instruction_view.op,
                               .type = instruction_view.type,
                               .intrinsic = instruction_view.intrinsic,
                               .operands = &parameter,
                               .operand_count = 1,
                               .source = instruction_view.source};
    OK(xr_lir_emit_value(copy, cloned_block, &call, &result));
    test_return(copy, cloned_block, result);
    OK(xr_lir_module_finish(copy, NULL));
    xr_lir_module_destroy(source);
    memset(entries, 0, sizeof(entries));
    OK(xr_lir_verify(copy, NULL));
    CHECK(xr_lir_intrinsic_count(copy) == 2);
    OK(xr_lir_intrinsic_view(copy, 19, &view));
    CHECK(view.parameter_count == 1 && view.parameters[0] == type && view.result == type);
    OK(xr_lir_intrinsic_view(copy, 71, &view));
    CHECK(!view.parameter_count && view.result == XR_LIR_UNIT && view.scalar_sync);
    OK(xr_lir_instruction_view(copy, cloned_block, 0, &instruction_view));
    CHECK(instruction_view.intrinsic == 19 &&
          !strcmp(instruction_view.source.path, "intrinsic-owner.xr"));
    xr_lir_module_destroy(copy);
    XrLirIntrinsic duplicate[] = {{19, &type, 1, type, true, 0}, {19, NULL, 0, XR_LIR_UNIT, true, 0}};
    registry = (XrLirRegistry) {duplicate, 2};
    copy = NULL;
    CHECK(xr_lir_module_create(&registry, &copy) == XR_LIR_INVALID_ARGUMENT && !copy);
}

/* One PRINT line borrows a literal String among scalar operands. Each attack
 * builds a malformed PRINT that the verifier refuses at emission. */
static XrLirModule *literal_program(uint32_t attack) {
    XrLirModule *m = NULL;OK(xr_lir_module_create(NULL, &m));
    unsigned char bytes[] = {'A', 0, 0xc3, 0xa9};
    XrLirLiteral literal = {0};OK(xr_lir_add_literal(m, bytes, sizeof(bytes), &literal));
    memset(bytes, 0xa5, sizeof(bytes));
    XrLirFunction f = test_function(m, "literal", NULL, 0, XR_LIR_UNIT);
    XrLirBlock block = test_block(m, f, NULL, 0);OK(xr_lir_set_entry(m, f, block));
    XrLirValue text = {0}, operands[5] = {{0}};
    XrLirInstruction make = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING, .bits=literal.id};
    OK(xr_lir_emit_value(m, block, &make, &text));
    operands[0] = text;
    operands[1] = test_constant(m, block, XR_LIR_I64, 7);
    operands[2] = test_constant(m, block, XR_LIR_U8, 255);
    operands[3] = test_constant(m, block, XR_LIR_F64, UINT64_C(0x8000000000000000));
    operands[4] = test_constant(m, block, XR_LIR_I1, 1);
    XrLirInstruction print = {.op=XR_LIR_PRINT, .type=XR_LIR_UNIT, .operands=operands, .operand_count=5};
    if (attack == 1) print.operand_count = 0;
    if (attack == 2) operands[1] = test_constant(m, block, XR_LIR_PTR, 0);
    if (attack == 3) print.bits = 1;
    if (attack == 4) operands[2] = test_constant(m, block, XR_LIR_U64, 3);
    if (attack == 5) {
        XrLirInstruction cell = {.op=XR_LIR_CELL_NEW, .type=XR_LIR_STRING_CELL, .operands=&text, .operand_count=1};
        OK(xr_lir_emit_value(m, block, &cell, &operands[1]));
    }
    if (attack == 6) {
        XrLirValue unit = {0};
        print.type = XR_LIR_I64;
        CHECK(xr_lir_emit_value(m, block, &print, &unit) != XR_LIR_OK && !unit.id);
        xr_lir_module_destroy(m);return NULL;
    }
    if (attack) {
        CHECK(xr_lir_emit_effect(m, block, &print) == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(m);return NULL;
    }
    OK(xr_lir_emit_effect(m, block, &print));
    XrLirInstruction drop = {.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT, .operands=&text, .operand_count=1};
    OK(xr_lir_emit_effect(m, block, &drop));
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};OK(xr_lir_set_terminator(m, block, &ret));
    OK(xr_lir_module_finish(m, NULL));return m;
}
static void literal_ownership(void) {
    XrLirModule *m = literal_program(0), *copies[3] = {0};
    OK(xr_lir_rebuild(m, &copies[0]));OK(xr_lir_inline(m, &copies[1]));OK(xr_lir_sccp(m, &copies[2]));
    XrLirLiteral original = {0};const uint8_t *bytes = NULL;size_t length = 0;
    OK(xr_lir_literal_at(m, 0, &original));OK(xr_lir_literal_view(m, original, &bytes, &length));
    CHECK(length == 4 && xr_lir_literal_count(m) == 1);
    for (uint32_t i = 0; i < 3; ++i) {
        XrLirLiteral owned = {0};const uint8_t *copy = NULL;size_t size = 0;
        OK(xr_lir_literal_at(copies[i], 0, &owned));OK(xr_lir_literal_view(copies[i], owned, &copy, &size));
        CHECK(copy != bytes && size == length && !memcmp(copy, bytes, size));
        CHECK(xr_lir_literal_view(copies[i], original, &copy, &size) == XR_LIR_INVALID_ARGUMENT);
    }
    xr_lir_module_destroy(m);
    const uint8_t expected[] = {'A', 0, 0xc3, 0xa9};
    for (uint32_t i = 0; i < 3; ++i) {
        XrLirLiteral owned = {0};OK(xr_lir_literal_at(copies[i], 0, &owned));
        OK(xr_lir_literal_view(copies[i], owned, &bytes, &length));
        CHECK(length == sizeof(expected) && !memcmp(bytes, expected, sizeof(expected)));
        OK(xr_lir_verify(copies[i], NULL));xr_lir_module_destroy(copies[i]);
    }
    for (uint32_t attack = 1; attack <= 6; ++attack) CHECK(!literal_program(attack));
}

/* An array has a type of its module, and an entry that uses one is not declared as a function. */
static XrLirType native_type(XrNativeValue value) {
    static const XrLirType types[] = {[XR_NATIVE_VALUE_UNIT] = XR_LIR_UNIT, [XR_NATIVE_VALUE_BOOL] = XR_LIR_I1,
        [XR_NATIVE_VALUE_I64] = XR_LIR_I64, [XR_NATIVE_VALUE_F64] = XR_LIR_F64, [XR_NATIVE_VALUE_STRING] = XR_LIR_STRING};
    return (size_t) value < sizeof(types) / sizeof(*types) ? types[value] : XR_LIR_TYPE_INVALID;
}
/* A declaration must carry the exact symbol and types of its registry entry. */
static void native_signatures(void) {
    uint32_t id = XR_NATIVE_ENTRY_FIRST;
    for (const XrNativeEntry *entry = xr_native_entry(id); entry; entry = xr_native_entry(++id)) {
        XrLirModule *m = NULL; XrLirFunction f = {0};
        XrLirType parameters[XR_NATIVE_ENTRY_PARAMETERS + 1] = {XR_LIR_I64, XR_LIR_I64, XR_LIR_I64};
        for (uint32_t p = 0; p < entry->parameter_count; ++p) parameters[p] = native_type(entry->parameters[p]);
        XrLirFunctionSpec spec = {.name=entry->symbol, .name_length=strlen(entry->symbol), .parameters=parameters,
            .parameter_count=entry->parameter_count, .result=native_type(entry->result),
            .kind=XR_LIR_FUNCTION_EXTERNAL, .extern_kind=XR_LIR_EXTERN_NATIVE, .native_entry=id};
        OK(xr_lir_module_create(NULL, &m));
        if (!xr_native_entry_external(entry)) {
            CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
            xr_lir_module_destroy(m);
            continue;
        }
        CHECK(native_entry_find(entry->symbol) == id);
        OK(xr_lir_declare_function(m, &spec, &f));
        OK(xr_lir_module_finish(m, NULL));
        OK(xr_lir_verify(m, NULL)); xr_lir_module_destroy(m); m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunctionSpec wrong = spec;
        wrong.result = spec.result == XR_LIR_UNIT ? XR_LIR_I64 : XR_LIR_UNIT;
        CHECK(xr_lir_declare_function(m, &wrong, &f) == XR_LIR_INVALID_ARGUMENT);
        wrong = spec; ++wrong.parameter_count;
        CHECK(xr_lir_declare_function(m, &wrong, &f) == XR_LIR_INVALID_ARGUMENT);
        wrong = spec; --wrong.name_length;
        CHECK(xr_lir_declare_function(m, &wrong, &f) == XR_LIR_INVALID_ARGUMENT);
        wrong = spec; wrong.native_entry = id == XR_NATIVE_ENTRY_FIRST ? id + 1 : id - 1;
        CHECK(xr_lir_declare_function(m, &wrong, &f) == XR_LIR_INVALID_ARGUMENT);
        if (entry->parameter_count) {
            parameters[0] = XR_LIR_U64;
            CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
        }
        xr_lir_module_destroy(m);
    }
    CHECK(id > XR_NATIVE_ENTRY_FIRST && !xr_native_entry(0) && !native_entry_find("xrt_overflow_check"));
}
/* A call must match the registry entry it numbers, and only an entry with
 * managed values is called this way. */
static void native_calls(void) {
    const uint32_t lookup = native_entry_find("xrt_unicode_property_id");
    const struct { uint32_t id, count; XrLirType result; bool valid; } cases[] = {
        {lookup, 1, XR_LIR_I64, true},
        {native_entry_find("xrt_path_from_drive"), 1, XR_LIR_STRING, true},
        {native_entry_find("xrt_path_working_directory"), 0, XR_LIR_STRING, true},
        {lookup, 1, XR_LIR_F64, false}, {lookup, 2, XR_LIR_I64, false}, {lookup, 0, XR_LIR_I64, false},
        {native_entry_find("xrt_os_getpid"), 0, XR_LIR_I64, false},
        {native_entry_find("os.Windows"), 0, XR_LIR_I1, false}, {0, 1, XR_LIR_I64, false}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
        XrLirType text[] = {XR_LIR_STRING, XR_LIR_STRING};
        XrLirFunction f = test_function(m, "ask", text, 2, cases[i].result);
        XrLirBlock entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirValue arguments[2], result;
        OK(xr_lir_function_parameter(m, f, 0, &arguments[0]));
        OK(xr_lir_function_parameter(m, f, 1, &arguments[1]));
        XrLirInstruction call = {.op=XR_LIR_CALL_NATIVE, .type=cases[i].result, .bits=cases[i].id,
            .operands=arguments, .operand_count=cases[i].count};
        CHECK((xr_lir_emit_value(m, entry, &call, &result) == XR_LIR_OK) == cases[i].valid);
        if (cases[i].valid) {
            XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
            OK(xr_lir_set_terminator(m, entry, &ret));
            OK(xr_lir_module_finish(m, NULL));
            OK(xr_lir_verify(m, NULL));
        }
        xr_lir_module_destroy(m);
    }
}
static void string_phi_owners(void) {
    for (unsigned attack = 0; attack < 7; ++attack) {
        XrLirModule *m = NULL; OK(xr_lir_module_create(NULL, &m));
        XrLirType types[] = {XR_LIR_I1, XR_LIR_STRING};
        XrLirFunction f = test_function(m, "choose", types, 2, XR_LIR_STRING);
        XrLirBlock entry = test_block(m,f,NULL,0), left = test_block(m,f,NULL,0), right = test_block(m,f,NULL,0);
        XrLirType outputs[] = {XR_LIR_STRING,XR_LIR_STRING};
        XrLirBlock join = test_block(m,f,outputs,attack == 2 ? 2u : 1u);
        OK(xr_lir_set_entry(m,f,entry));
        XrLirValue condition,borrowed; OK(xr_lir_function_parameter(m,f,0,&condition));
        OK(xr_lir_function_parameter(m,f,1,&borrowed));
        XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
            .edges={{left,NULL,0},{right,NULL,0}},.edge_count=2};
        OK(xr_lir_set_terminator(m,entry,&branch));
        XrLirLiteral literal = {0}; OK(xr_lir_add_literal(m,"x",1,&literal));
        XrLirValue values[2]; XrLirBlock arms[] = {left,right};
        for (unsigned arm = 0; arm < 2; ++arm) {
            XrLirInstruction string = {.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
            OK(xr_lir_emit_value(m,arms[arm],&string,&values[arm]));
            if (attack == 4 && !arm) { XrLirValue leaked; OK(xr_lir_emit_value(m,left,&string,&leaked)); }
            if (attack == 1 && !arm) {
                XrLirInstruction drop = {.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&values[arm],.operand_count=1};
                OK(xr_lir_emit_effect(m,left,&drop)); values[arm]=borrowed;
            }
            XrLirValue arguments[] = {values[arm],values[arm]};
            if (attack == 6 && arm) test_branch(m,right,right,NULL,0);
            else test_branch(m,arms[arm],join,arguments,attack == 2 ? 2u : 1u);
        }
        XrLirValue result; OK(xr_lir_block_parameter(m,join,0,&result));
        if (attack == 2) {
            XrLirValue second; OK(xr_lir_block_parameter(m,join,1,&second));
            XrLirInstruction drop = {.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&second,.operand_count=1};
            OK(xr_lir_emit_effect(m,join,&drop));
        }
        if (attack == 3 || attack == 5) {
            XrLirInstruction drop = {.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&result,.operand_count=1};
            OK(xr_lir_emit_effect(m,join,&drop));
            if (attack == 3) {
                XrLirValue retained; XrLirInstruction retain = {.op=XR_LIR_STRING_RETAIN,.type=XR_LIR_STRING,.operands=&result,.operand_count=1};
                OK(xr_lir_emit_value(m,join,&retain,&retained)); result=retained;
            } else OK(xr_lir_emit_effect(m,join,&drop));
        }
        test_return(m,join,result);
        CHECK(xr_lir_verify(m,NULL) == (attack ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
        if (!attack) OK(xr_lir_module_finish(m,NULL));
        xr_lir_module_destroy(m);
    }
}
static void string_loop_owners(void) {
    for(unsigned attack=0;attack<4;++attack) {
        XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
        XrLirType parameter=XR_LIR_STRING;
        XrLirFunction f=test_function(m,"temporary_loop",attack==3?&parameter:NULL,attack==3?1u:0u,XR_LIR_I64);
        XrLirBlock entry=test_block(m,f,NULL,0),header=test_block(m,f,(XrLirType[]){XR_LIR_I64},1),
            body=test_block(m,f,NULL,0),done=test_block(m,f,NULL,0);OK(xr_lir_set_entry(m,f,entry));
        XrLirValue zero=test_constant(m,entry,XR_LIR_I64,0);test_branch(m,entry,header,&zero,1);
        XrLirValue iteration;OK(xr_lir_block_parameter(m,header,0,&iteration));
        XrLirValue limit=test_constant(m,header,XR_LIR_I64,3),condition=test_binary(m,header,XR_LIR_ICMP,iteration,limit,XR_LIR_LT);
        XrLirInstruction branch={.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
            .edges={{body,NULL,0},{done,NULL,0}},.edge_count=2};OK(xr_lir_set_terminator(m,header,&branch));
        XrLirLiteral literal={0};OK(xr_lir_add_literal(m,"temporary",9,&literal));XrLirValue text;
        XrLirInstruction string={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
        OK(xr_lir_emit_value(m,body,&string,&text));
        XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
        if(attack!=1)OK(xr_lir_emit_effect(m,body,&drop));
        if(attack==2) {
            XrLirValue after;XrLirInstruction retain={.op=XR_LIR_STRING_RETAIN,.type=XR_LIR_STRING,.operands=&text,.operand_count=1};
            OK(xr_lir_emit_value(m,body,&retain,&after));drop.operands=&after;OK(xr_lir_emit_effect(m,body,&drop));
        }
        XrLirValue one=test_constant(m,body,XR_LIR_I64,1),next=test_binary(m,body,XR_LIR_ADD,iteration,one,XR_LIR_PREDICATE_NONE);
        test_branch(m,body,header,&next,1);test_return(m,done,iteration);
        bool invalid = attack == 1 || attack == 2;
        CHECK(xr_lir_verify(m,NULL)==(invalid?XR_LIR_VERIFY_ERROR:XR_LIR_OK));
        if(!invalid)OK(xr_lir_module_finish(m,NULL));
        xr_lir_module_destroy(m);
    }
}
/* Attack 4 fills and empties a Cell in front of the branches, which is valid. */
static void string_sequential_owners(void) {
    for(unsigned attack=0;attack<5;++attack) {
        XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));XrLirType flag=XR_LIR_I1,owned=XR_LIR_STRING;
        XrLirFunction f=test_function(m,"three_owned_branches",&flag,1,XR_LIR_STRING);
        XrLirBlock current=test_block(m,f,NULL,0);OK(xr_lir_set_entry(m,f,current));
        XrLirValue condition;OK(xr_lir_function_parameter(m,f,0,&condition));
        XrLirLiteral literal={0};OK(xr_lir_add_literal(m,"A",1,&literal));XrLirValue value;
        XrLirInstruction string={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};OK(xr_lir_emit_value(m,current,&string,&value));
        if(attack==4) {
            XrLirValue cell;XrLirInstruction create={.op=XR_LIR_CELL_NEW,.type=XR_LIR_STRING_CELL,.operands=&value,.operand_count=1};
            OK(xr_lir_emit_value(m,current,&create,&cell));XrLirInstruction drop={.op=XR_LIR_STRING_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
            OK(xr_lir_emit_effect(m,current,&drop));
        }
        for(unsigned stage=0;stage<3;++stage) {
            XrLirType pair[]={owned,owned};bool duplicate=attack==2&&stage==1;
            XrLirBlock arms[]={test_block(m,f,pair,duplicate?2u:1u),test_block(m,f,&owned,1)},join=test_block(m,f,&owned,1);
            XrLirValue arguments[]={value,value};
            if(attack==3&&stage==1){XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&value,.operand_count=1};OK(xr_lir_emit_effect(m,current,&drop));}
            XrLirInstruction branch={.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
                .edges={{arms[0],arguments,duplicate?2u:1u},{arms[1],arguments,1}},.edge_count=2};OK(xr_lir_set_terminator(m,current,&branch));
            for(unsigned arm=0;arm<2;++arm) {
                XrLirValue incoming;OK(xr_lir_block_parameter(m,arms[arm],0,&incoming));
                if(duplicate&&!arm){XrLirValue second;OK(xr_lir_block_parameter(m,arms[arm],1,&second));XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&second,.operand_count=1};OK(xr_lir_emit_effect(m,arms[arm],&drop));}
                if(attack==1&&stage==1&&!arm){XrLirValue leaked;OK(xr_lir_emit_value(m,arms[arm],&string,&leaked));}
                test_branch(m,arms[arm],join,&incoming,1);
            }
            current=join;OK(xr_lir_block_parameter(m,join,0,&value));
        }
        bool valid=!attack||attack==4;
        test_return(m,current,value);CHECK(xr_lir_verify(m,NULL)==(valid?XR_LIR_OK:XR_LIR_VERIFY_ERROR));
        if(valid)OK(xr_lir_module_finish(m,NULL));
        xr_lir_module_destroy(m);
    }
}
static void string_length_types(void) {
    for(unsigned attack=0;attack<3;++attack) {
        XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
        XrLirType type=attack==1?XR_LIR_I64:XR_LIR_STRING;
        XrLirFunction f=test_function(m,"borrowed_length",&type,1,XR_LIR_I64);
        XrLirBlock block=test_block(m,f,NULL,0);OK(xr_lir_set_entry(m,f,block));
        XrLirValue input,result={0};OK(xr_lir_function_parameter(m,f,0,&input));
        XrLirInstruction length={.op=XR_LIR_STRING_LEN,.type=attack==2?XR_LIR_STRING:XR_LIR_I64,
            .operands=&input,.operand_count=1};
        XrLirStatus status=xr_lir_emit_value(m,block,&length,&result);
        if(attack) CHECK(status!=XR_LIR_OK&&!result.id);
        else {OK(status);test_return(m,block,result);OK(xr_lir_verify(m,NULL));OK(xr_lir_module_finish(m,NULL));}
        xr_lir_module_destroy(m);
    }
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirLiteral literal={0};OK(xr_lir_add_literal(m,"kept",4,&literal));
    XrLirFunction f=test_function(m,"released_length",NULL,0,XR_LIR_I64);
    XrLirBlock block=test_block(m,f,NULL,0);OK(xr_lir_set_entry(m,f,block));
    XrLirValue text,result;
    XrLirInstruction create={.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
    OK(xr_lir_emit_value(m,block,&create,&text));
    XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,block,&drop));
    XrLirInstruction length={.op=XR_LIR_STRING_LEN,.type=XR_LIR_I64,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_value(m,block,&length,&result));test_return(m,block,result);
    CHECK(xr_lir_verify(m,NULL)==XR_LIR_VERIFY_ERROR);
    xr_lir_module_destroy(m);
}
static XrLirValue frame_string_cell(XrLirModule *m, XrLirBlock block) {
    XrLirLiteral literal = {0}; XrLirValue text, cell;
    OK(xr_lir_add_literal(m, "frame", 5, &literal));
    XrLirInstruction create = {.op=XR_LIR_STRING_LITERAL,.type=XR_LIR_STRING,.bits=literal.id};
    OK(xr_lir_emit_value(m,block,&create,&text));
    create=(XrLirInstruction){.op=XR_LIR_CELL_NEW,.type=XR_LIR_STRING_CELL,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_value(m,block,&create,&cell));
    XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,block,&drop));
    return cell;
}
static void frame_cell_drop(XrLirModule *m, XrLirBlock block, XrLirValue cell) {
    XrLirInstruction drop={.op=XR_LIR_STRING_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
    OK(xr_lir_emit_effect(m,block,&drop));
}
static void frame_cell_read(XrLirModule *m, XrLirBlock block, XrLirValue cell) {
    XrLirValue text;
    XrLirInstruction read={.op=XR_LIR_CELL_READ,.type=XR_LIR_STRING,.operands=&cell,.operand_count=1};
    OK(xr_lir_emit_value(m,block,&read,&text));
    XrLirInstruction drop={.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
    OK(xr_lir_emit_effect(m,block,&drop));
}
/* Attack 2 releases the Cell twice on one arm. It is empty by then, so the
 * second release does nothing. */
static void frame_string_cells(void) {
    for (unsigned attack=0; attack<8; ++attack) {
        XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
        XrLirType flag=XR_LIR_I1,cell_type=XR_LIR_STRING_CELL;
        XrLirFunction f=test_function(m,"frame_returns",attack==5?&cell_type:&flag,1,XR_LIR_I64);
        XrLirBlock entry=test_block(m,f,NULL,0),yes=test_block(m,f,NULL,0),no=test_block(m,f,NULL,0);
        OK(xr_lir_set_entry(m,f,entry));
        XrLirValue cell,condition;
        if (attack==5) {
            OK(xr_lir_function_parameter(m,f,0,&cell));
            condition=test_constant(m,entry,XR_LIR_I1,1);
        } else {
            cell=frame_string_cell(m,entry);
            OK(xr_lir_function_parameter(m,f,0,&condition));
        }
        if (attack==3) frame_cell_drop(m,entry,cell);
        XrLirInstruction branch={.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&condition,.operand_count=1,
            .edges={{yes,NULL,0},{no,NULL,0}},.edge_count=2};
        OK(xr_lir_set_terminator(m,entry,&branch));
        for (unsigned arm=0; arm<2; ++arm) {
            XrLirBlock block=arm?no:yes;
            frame_cell_read(m,block,cell);
            if (attack == 6 && !arm) {
                XrLirValue text, late_cell;
                XrLirInstruction read = {.op=XR_LIR_CELL_READ,.type=XR_LIR_STRING,.operands=&cell,.operand_count=1};
                OK(xr_lir_emit_value(m,block,&read,&text));
                XrLirInstruction create = {.op=XR_LIR_CELL_NEW,.type=XR_LIR_STRING_CELL,.operands=&text,.operand_count=1};
                OK(xr_lir_emit_value(m,block,&create,&late_cell));
                XrLirInstruction drop = {.op=XR_LIR_STRING_DROP,.type=XR_LIR_UNIT,.operands=&text,.operand_count=1};
                OK(xr_lir_emit_effect(m,block,&drop));
                frame_cell_read(m,block,late_cell);
                frame_cell_drop(m,block,late_cell);
            }
            if (!(attack==1 && arm)) frame_cell_drop(m,block,cell);
            if (attack==2 && !arm) frame_cell_drop(m,block,cell);
            if (attack==4 && !arm) frame_cell_read(m,block,cell);
            if (attack==7 && !arm) test_branch(m,block,entry,NULL,0);
            else test_return(m,block,test_constant(m,block,XR_LIR_I64,arm));
        }
        bool valid = attack == 0 || attack == 2 || attack == 6;
        XrLirStatus status = xr_lir_verify(m,NULL);
        if (status != (valid ? XR_LIR_OK : XR_LIR_VERIFY_ERROR)) fprintf(stderr, "frame Cell attack %u: %d\n", attack, (int)status);
        CHECK(status == (valid ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        if (valid) {
            OK(xr_lir_module_finish(m,NULL));
            XrLirModule *copy=NULL;OK(xr_lir_rebuild(m,&copy));OK(xr_lir_verify(copy,NULL));xr_lir_module_destroy(copy);
        }
        xr_lir_module_destroy(m);
    }
    // A single block may still release early when the handle is never used again.
    XrLirModule *m=NULL;OK(xr_lir_module_create(NULL,&m));
    XrLirFunction f=test_function(m,"early_release",NULL,0,XR_LIR_I64);
    XrLirBlock entry=test_block(m,f,NULL,0);OK(xr_lir_set_entry(m,f,entry));
    frame_cell_drop(m,entry,frame_string_cell(m,entry));
    test_return(m,entry,test_constant(m,entry,XR_LIR_I64,7));OK(xr_lir_module_finish(m,NULL));
    xr_lir_module_destroy(m);
    m=NULL;OK(xr_lir_module_create(NULL,&m));XrLirFunction escaped={0};
    XrLirFunctionSpec spec={.name="escaped_cell",.name_length=12,.result=XR_LIR_STRING_CELL};
    CHECK(xr_lir_declare_function(m,&spec,&escaped)==XR_LIR_INVALID_ARGUMENT && !escaped.id);
    xr_lir_module_destroy(m);
    m=NULL;OK(xr_lir_module_create(NULL,&m));
    f=test_function(m,"cell_edge",NULL,0,XR_LIR_I64);
    entry=test_block(m,f,NULL,0);XrLirType type=XR_LIR_STRING_CELL;
    XrLirBlock done=test_block(m,f,&type,1);OK(xr_lir_set_entry(m,f,entry));
    XrLirValue cell=frame_string_cell(m,entry);
    test_branch(m,entry,done,&cell,1);frame_cell_drop(m,done,cell);
    test_return(m,done,test_constant(m,done,XR_LIR_I64,7));
    CHECK(xr_lir_verify(m,NULL)==XR_LIR_VERIFY_ERROR);xr_lir_module_destroy(m);
}

#include "lir_array_block_cell_cases.h"
#include "lir_array_cell_cfg_cases.h"
#include "lir_array_loop_owner_cases.h"
#include "lir_type_pool_cases.h"
#include "lir_fixed_array_op_cases.h"
#include "lir_nullable_type_cases.h"
#include "lir_display_cases.h"
#include "lir_callable_type_cases.h"
#include "lir_owned_cell_type_cases.h"
#include "lir_string_cases.h"
#include "lir_range_cases.h"
#include "lir_task_spawn_cases.h"
#include "lir_channel_suspension_cases.h"
#include "lir_task_wait_suspension_cases.h"

/* Waits for TASK, whose owner goes with the result into the next block. */
static XrLirBlock task_await(XrLirModule *m, XrLirFunction f, XrLirBlock block, XrLirType handle, XrLirValue task,
    XrLirValue *owner) {
    XrLirBlock next = test_block(m, f, (XrLirType[]){XR_LIR_I64, handle}, 2);
    OK(xr_lir_set_terminator(m, block, &(XrLirInstruction){.op=XR_LIR_TASK_AWAIT, .type=XR_LIR_I64, .operands=&task,
        .operand_count=1, .edges={{.target=next, .arguments=&task, .argument_count=1}}, .edge_count=1}));
    OK(xr_lir_block_parameter(m, next, 1, owner));
    return next;
}
/* A handle is an owner like any other: a spawn makes it, a wait only reads it,
 * and each block either ends it or hands it on. */
static void task_owner_protocol(void) {
    enum { VALID, MISSING_RELEASE, DOUBLE_RELEASE, AWAIT_AFTER_RELEASE, NOT_HANDED_ON, WRONG_WORKER, WRONG_CONTINUATION,
        VARIANTS };
    static const char *const expected[VARIANTS] = {[MISSING_RELEASE] = "Managed owner requires release",
        [DOUBLE_RELEASE] = "Managed use follows release", [AWAIT_AFTER_RELEASE] = "Managed use follows release",
        [NOT_HANDED_ON] = "Managed owner is not released or transferred on every edge"};
    for (unsigned variant = VALID; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType element = variant == WRONG_WORKER ? XR_LIR_I1 : XR_LIR_I64;
        XrLirFunction worker = test_function(m, "worker", NULL, 0, element);
        XrLirBlock body = test_block(m, worker, NULL, 0);
        OK(xr_lir_set_entry(m, worker, body));
        test_return(m, body, test_constant(m, body, element, 1));
        XrLirFunction root = task_test_function(m, "root", XR_LIR_TYPE_INVALID, XR_LIR_UNIT, true);
        XrLirBlock entry = test_block(m, root, NULL, 0), next;
        OK(xr_lir_set_entry(m, root, entry));
        XrLirValue task = {0}, owner = {0};
        const XrLirType handle = test_task_type(m, XR_LIR_I64, 0);
        XrLirInstruction spawn = {.op=XR_LIR_GO, .type=handle, .callee=worker};
        if (variant == WRONG_WORKER) {
            CHECK(xr_lir_emit_value(m, entry, &spawn, &task) == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m); continue;
        }
        OK(xr_lir_emit_value(m, entry, &spawn, &task));
        if (variant == WRONG_CONTINUATION || variant == NOT_HANDED_ON) {
            XrLirType received = variant == WRONG_CONTINUATION ? XR_LIR_I1 : XR_LIR_I64;
            next = test_block(m, root, &received, 1);
            XrLirStatus status = xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_TASK_AWAIT, .type=XR_LIR_I64,
                .operands=&task, .operand_count=1, .edges={{.target=next}}, .edge_count=1});
            CHECK(status == (variant == WRONG_CONTINUATION ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
            if (variant == WRONG_CONTINUATION) {
                xr_lir_module_destroy(m); continue;
            }
        } else {
            if (variant == AWAIT_AFTER_RELEASE) task_release(m, entry, task);
            next = task_await(m, root, entry, handle, task, &owner);
            if (variant != MISSING_RELEASE) task_release(m, next, owner);
            if (variant == DOUBLE_RELEASE) task_release(m, next, owner);
        }
        test_return(m, next, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (variant == VALID ? status != XR_LIR_OK : !strstr(diagnostic.message, expected[variant]))
            fprintf(stderr, "task owner %u: status %d: %s\n", variant, (int)status, diagnostic.message);
        CHECK(variant == VALID ? status == XR_LIR_OK :
            status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[variant]));
        xr_lir_module_destroy(m);
    }
}

static void task_owner_branches(void) {
    enum { RELEASE_AND_JOIN, RELEASE_AND_RETURN, RELEASE_AND_REPEAT, DISAGREE_AT_JOIN, LIVE_BACKEDGE };
    for (unsigned variant = RELEASE_AND_JOIN; variant <= LIVE_BACKEDGE; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction worker = test_function(m, "worker", NULL, 0, XR_LIR_I64);
        XrLirBlock body = test_block(m, worker, NULL, 0);
        OK(xr_lir_set_entry(m, worker, body));
        test_return(m, body, test_constant(m, body, XR_LIR_I64, 1));

        XrLirType flag = XR_LIR_I1, handle = test_task_type(m, XR_LIR_I64, 0);
        XrLirFunction root = test_function(m, "branch", &flag, 1, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, root, NULL, 0);
        XrLirBlock producer = test_block(m, root, NULL, 0);
        XrLirBlock yes = test_block(m, root, &handle, 1), no = test_block(m, root, &handle, 1);
        OK(xr_lir_set_entry(m, root, entry));
        test_branch(m, entry, producer, NULL, 0);
        XrLirValue task, condition, taken, other;
        OK(xr_lir_function_parameter(m, root, 0, &condition));
        XrLirInstruction spawn = {.op=XR_LIR_GO, .type=handle, .callee=worker};
        OK(xr_lir_emit_value(m, producer, &spawn, &task));
        XrLirInstruction choose = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&condition,
            .operand_count=1, .edges={{.target=yes, .arguments=&task, .argument_count=1},
                {.target=no, .arguments=&task, .argument_count=1}}, .edge_count=2};
        OK(xr_lir_set_terminator(m, producer, &choose));

        OK(xr_lir_block_parameter(m, yes, 0, &taken));
        OK(xr_lir_block_parameter(m, no, 0, &other));
        task_release(m, yes, taken);
        if (variant != DISAGREE_AT_JOIN && variant != LIVE_BACKEDGE) task_release(m, no, other);
        if (variant == RELEASE_AND_JOIN || variant == DISAGREE_AT_JOIN) {
            XrLirBlock join = test_block(m, root, NULL, 0);
            test_branch(m, yes, join, NULL, 0);
            test_branch(m, no, join, NULL, 0);
            test_return(m, join, (XrLirValue){0});
        } else {
            test_return(m, yes, (XrLirValue){0});
            if (variant == RELEASE_AND_RETURN) test_return(m, no, (XrLirValue){0});
            else test_branch(m, no, producer, NULL, 0);
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (variant == DISAGREE_AT_JOIN || variant == LIVE_BACKEDGE) {
            CHECK(status == XR_LIR_VERIFY_ERROR &&
                strstr(diagnostic.message, "Managed owner is not released or transferred on every edge"));
        } else CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

/* The caller keeps its owner for the whole call. The callee waits for the task
 * and passes the handle on; it keeps the handle only with a reference of its
 * own, which it ends itself. */
static void task_owner_formal(void) {
    enum { AWAIT, PASS, RETAIN, RELEASE, RETAIN_WITHOUT_RELEASE, VARIANTS };
    static const char *const expected[VARIANTS] = {[RELEASE] = "Managed transfer requires an owned reference",
        [RETAIN_WITHOUT_RELEASE] = "Managed owner requires release"};
    for (unsigned variant = AWAIT; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType handle = test_task_type(m, XR_LIR_I64, 0), received = XR_LIR_I64;
        XrLirFunction reader = task_test_function(m, "reader", handle, XR_LIR_I64, variant != PASS);
        XrLirBlock entry = test_block(m, reader, NULL, 0);
        OK(xr_lir_set_entry(m, reader, entry));
        XrLirValue task, result;
        OK(xr_lir_function_parameter(m, reader, 0, &task));
        if (variant == PASS) {
            XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_I64, .callee=reader, .operands=&task, .operand_count=1};
            OK(xr_lir_emit_value(m, entry, &call, &result));
            test_return(m, entry, result);
        } else {
            XrLirBlock next = test_block(m, reader, &received, 1);
            XrLirInstruction await = {.op=XR_LIR_TASK_AWAIT, .type=XR_LIR_I64, .operands=&task, .operand_count=1,
                .edges={{.target=next}}, .edge_count=1};
            OK(xr_lir_set_terminator(m, entry, &await));
            OK(xr_lir_block_parameter(m, next, 0, &result));
            if (variant == RELEASE) task_release(m, next, task);
            if (variant == RETAIN || variant == RETAIN_WITHOUT_RELEASE) {
                XrLirValue copy;
                OK(xr_lir_emit_value(m, next, &(XrLirInstruction){.op=XR_LIR_VALUE_RETAIN, .type=handle,
                    .operands=&task, .operand_count=1}, &copy));
                if (variant == RETAIN) task_release(m, next, copy);
            }
            test_return(m, next, result);
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (expected[variant] ? !strstr(diagnostic.message, expected[variant]) : status != XR_LIR_OK)
            fprintf(stderr, "task formal %u: status %d: %s\n", variant, (int)status, diagnostic.message);
        CHECK(expected[variant] ? status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[variant]) :
            status == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

static XrLirValue group_open(XrLirModule *m, XrLirBlock block) {
    XrLirValue group = {0};
    OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_SCOPE_BEGIN, .type=XR_LIR_TASK_GROUP}, &group));
    return group;
}
static XrLirValue group_throwing_spawn(XrLirModule *m, XrLirBlock block, XrLirValue group, XrLirFunction member,
    XrLirType error) {
    XrLirValue task = {0};
    OK(xr_lir_emit_value(m, block, &(XrLirInstruction){.op=XR_LIR_SCOPED_GO, .type=test_task_type(m, XR_LIR_I64, error),
        .callee=member, .operands=&group, .operand_count=1}, &task));
    return task;
}
static XrLirValue group_spawn(XrLirModule *m, XrLirBlock block, XrLirValue group, XrLirFunction member) {
    return group_throwing_spawn(m, block, group, member, 0);
}
static void group_join(XrLirModule *m, XrLirBlock block, XrLirValue group, XrLirBlock next) {
    OK(xr_lir_set_terminator(m, block, &(XrLirInstruction){.op=XR_LIR_SCOPE_JOIN, .type=XR_LIR_UNIT,
        .operands=&group, .operand_count=1, .edges={{.target=next}}, .edge_count=1}));
}
static void group_choose(XrLirModule *m, XrLirBlock block, XrLirValue choice, XrLirBlock yes, XrLirBlock no) {
    OK(xr_lir_set_terminator(m, block, &(XrLirInstruction){.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT,
        .operands=&choice, .operand_count=1, .edges={{.target=yes}, {.target=no}}, .edge_count=2}));
}
static void group_wait(XrLirModule *m, XrLirBlock block, XrLirValue group) {
    OK(xr_lir_emit_effect(m, block, &(XrLirInstruction){.op=XR_LIR_SCOPE_WAIT, .type=XR_LIR_UNIT,
        .operands=&group, .operand_count=1}));
}
static XrLirFunction group_member(XrLirModule *m) {
    XrLirFunction member = test_function(m, "member", NULL, 0, XR_LIR_I64);
    XrLirBlock body = test_block(m, member, NULL, 0);
    OK(xr_lir_set_entry(m, member, body));
    test_return(m, body, test_constant(m, body, XR_LIR_I64, 1));
    return member;
}

static XrLirFunction group_throwing_member_named(XrLirModule *m, XrLirType error, const char *name) {
    XrLirFunction member = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name=name, .name_length=strlen(name),
        .result=XR_LIR_I64, .error=error}, &member));
    OK(xr_lir_define_function(m, member));
    XrLirBlock body = test_block(m, member, NULL, 0);
    OK(xr_lir_set_entry(m, member, body));
    XrLirValue thrown = {0};
    OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=error}, &thrown));
    OK(xr_lir_set_terminator(m, body, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
        .operands=&thrown, .operand_count=1}));
    return member;
}

static XrLirFunction group_throwing_member(XrLirModule *m, XrLirType error) {
    return group_throwing_member_named(m, error, "member");
}

/* A task group belongs to the function that opened it. It is live from its
 * SCOPE_BEGIN until exactly one SCOPE_JOIN on every path that leaves the
 * scope. The code in between is ordinary, and a member's handle is an
 * ordinary task owner. */
static void task_groups_are_joined_once(void) {
    enum { JOINED, MEMBER_AWAITED, ORDINARY_CODE, NESTED, JOINED_ON_EACH_EXIT, REOPENED, WAITED, ACCEPTED,
        JOINED_TWICE = ACCEPTED, MEMBER_AFTER_JOIN, RETURNED_LIVE, INNER_LEFT_LIVE, DISAGREE,
        LIVE_BACKEDGE, MEMBER_LEAKED, WAITED_AFTER_JOIN, WAITED_ONLY, VARIANTS };
    static const char *const expected[VARIANTS] = {
        [JOINED_TWICE] = "task group", [MEMBER_AFTER_JOIN] = "task group", [RETURNED_LIVE] = "open",
        [INNER_LEFT_LIVE] = "open", [DISAGREE] = "disagree", [LIVE_BACKEDGE] = "disagree",
        [MEMBER_LEAKED] = "Managed owner", [WAITED_AFTER_JOIN] = "task group", [WAITED_ONLY] = "open"};
    for (unsigned variant = JOINED; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction member = group_member(m);
        XrLirType flag = XR_LIR_I1, integer = XR_LIR_I64;
        XrLirFunction root = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .parameters=&flag,
            .parameter_count=1, .result=XR_LIR_UNIT, .may_suspend=true}, &root));
        OK(xr_lir_define_function(m, root));
        XrLirBlock entry = test_block(m, root, NULL, 0), scope = test_block(m, root, NULL, 0);
        XrLirBlock done = test_block(m, root, NULL, 0), next;
        OK(xr_lir_set_entry(m, root, entry));
        test_branch(m, entry, scope, NULL, 0);
        XrLirValue choice;
        OK(xr_lir_function_parameter(m, root, 0, &choice));
        XrLirValue group = group_open(m, scope), task = group_spawn(m, scope, group, member);
        if (variant != MEMBER_LEAKED && variant != MEMBER_AWAITED) task_release(m, scope, task);
        switch (variant) {
        case MEMBER_AWAITED:
            next = task_await(m, root, scope, test_task_type(m, integer, 0), task, &task);
            task_release(m, next, task);
            group_join(m, next, group, done);
            break;
        case ORDINARY_CODE: {
            XrLirBlock arms[] = {test_block(m, root, NULL, 0), test_block(m, root, NULL, 0)};
            next = test_block(m, root, NULL, 0);
            test_print(m, scope, test_constant(m, scope, integer, 7));
            OK(xr_lir_emit_effect(m, scope, &(XrLirInstruction){.op=XR_LIR_SLEEP, .type=XR_LIR_UNIT}));
            group_choose(m, scope, choice, arms[0], arms[1]);
            task_release(m, arms[0], group_spawn(m, arms[0], group, member));
            for (unsigned arm = 0; arm < 2; ++arm) test_branch(m, arms[arm], next, NULL, 0);
            group_join(m, next, group, done);
            break;
        }
        case NESTED: case INNER_LEFT_LIVE: {
            XrLirValue inner = group_open(m, scope);
            task_release(m, scope, group_spawn(m, scope, inner, member));
            next = scope;
            if (variant == NESTED) {
                next = test_block(m, root, NULL, 0);
                group_join(m, scope, inner, next);
                task_release(m, next, group_spawn(m, next, group, member));
            }
            group_join(m, next, group, done);
            break;
        }
        case JOINED_ON_EACH_EXIT: case DISAGREE: {
            XrLirBlock left = test_block(m, root, NULL, 0);
            next = test_block(m, root, NULL, 0);
            group_choose(m, scope, choice, left, next);
            group_join(m, left, group, done);
            if (variant == JOINED_ON_EACH_EXIT) group_join(m, next, group, done);
            else test_branch(m, next, done, NULL, 0);
            break;
        }
        case LIVE_BACKEDGE:
            next = test_block(m, root, NULL, 0);
            group_choose(m, scope, choice, scope, next);
            group_join(m, next, group, done);
            break;
        case WAITED: case WAITED_ONLY:
            /* A wait for the members does not take the group. */
            group_wait(m, scope, group);
            if (variant == WAITED) group_join(m, scope, group, done);
            else test_branch(m, scope, done, NULL, 0);
            break;
        case JOINED_TWICE: case MEMBER_AFTER_JOIN: case REOPENED: case WAITED_AFTER_JOIN:
            next = test_block(m, root, NULL, 0);
            group_join(m, scope, group, next);
            if (variant == JOINED_TWICE) group_join(m, next, group, done);
            else if (variant == REOPENED) group_choose(m, next, choice, scope, done);
            else if (variant == WAITED_AFTER_JOIN) {
                group_wait(m, next, group);
                test_branch(m, next, done, NULL, 0);
            } else {
                task_release(m, next, group_spawn(m, next, group, member));
                test_branch(m, next, done, NULL, 0);
            }
            break;
        case RETURNED_LIVE: test_branch(m, scope, done, NULL, 0); break;
        default: group_join(m, scope, group, done); break;
        }
        test_return(m, done, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (variant < ACCEPTED ? status != XR_LIR_OK : !strstr(diagnostic.message, expected[variant]))
            fprintf(stderr, "task group %u: status %d: %s\n", variant, (int)status, diagnostic.message);
        if (variant < ACCEPTED) {
            CHECK(status == XR_LIR_OK);
            XrLirModule *copy = NULL;
            OK(xr_lir_rebuild(m, &copy));
            OK(xr_lir_verify(copy, NULL));
            xr_lir_module_destroy(copy);
        } else CHECK(status == XR_LIR_VERIFY_ERROR && diagnostic.function == root.id &&
            strstr(diagnostic.message, expected[variant]));
        xr_lir_module_destroy(m);
    }
}

/* A join waits for its members to the end, and a cancellation that arrives
 * meanwhile stays pending. So a join has no landing: one edge for its result,
 * and a second one only for the error of a member. An abandoning join takes
 * the same edges, a join for a cancellation set aside has no other option, and
 * the one option of SCOPE_BEGIN opens an isolated group. */
static void task_group_instruction_shapes(void) {
    enum { PLAIN, ISOLATED, ABANDONED, MEMBER_ERROR, MEMBER_ERROR_ABANDONED, ACCEPTED,
        UNKNOWN_OPTION = ACCEPTED, LANDED, LANDED_ABANDONED, LANDED_MEMBER_ERROR, LANDED_WITHOUT_EDGE,
        CANCELLED_LANDED, CANCELLED_ABANDONED, UNDECLARED_LANDING, NO_ERROR_EDGE, ANOTHER_ERROR,
        BEGIN_OPTION, BACKGROUND_MEMBER, GROUP_PARAMETER, VARIANTS };
    static const uint64_t options[VARIANTS] = {[ABANDONED] = XR_LIR_AWAIT_ABANDON,
        [MEMBER_ERROR_ABANDONED] = XR_LIR_AWAIT_ABANDON,
        [UNKNOWN_OPTION] = 16, [LANDED] = XR_LIR_AWAIT_LANDED,
        [LANDED_ABANDONED] = XR_LIR_AWAIT_LANDED | XR_LIR_AWAIT_ABANDON, [LANDED_MEMBER_ERROR] = XR_LIR_AWAIT_LANDED,
        [LANDED_WITHOUT_EDGE] = XR_LIR_AWAIT_LANDED,
        [CANCELLED_LANDED] = XR_LIR_AWAIT_CANCELLED | XR_LIR_AWAIT_LANDED,
        [CANCELLED_ABANDONED] = XR_LIR_AWAIT_CANCELLED | XR_LIR_AWAIT_ABANDON};
    for (unsigned variant = PLAIN; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        bool throws = variant == MEMBER_ERROR || variant == MEMBER_ERROR_ABANDONED || variant == LANDED_MEMBER_ERROR ||
            variant == NO_ERROR_EDGE || variant == ANOTHER_ERROR;
        bool landed = variant == LANDED || variant == LANDED_ABANDONED || variant == CANCELLED_LANDED ||
            variant == UNDECLARED_LANDING;
        XrLirType error = callable_fieldless_error(m, "Failure"), other = callable_fieldless_error(m, "Other");
        XrLirType status_type = XR_LIR_U8, group_type = XR_LIR_TASK_GROUP;
        XrLirFunction member = throws ? group_throwing_member(m, error) : group_member(m), root = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_UNIT,
            .error=throws ? error : 0, .may_suspend=true}, &root));
        OK(xr_lir_define_function(m, root));
        XrLirBlock entry = test_block(m, root, NULL, 0), done = test_block(m, root, NULL, 0);
        OK(xr_lir_set_entry(m, root, entry));
        XrLirInstruction begin = {.op=XR_LIR_SCOPE_BEGIN, .type=group_type, .bits=variant == ISOLATED ? 1 : 2};
        XrLirValue group = {0}, task = {0}, received = {0};
        XrLirBlock failed = {0};
        XrLirStatus built = XR_LIR_OK;
        if (variant == BEGIN_OPTION || variant == ISOLATED) built = xr_lir_emit_value(m, entry, &begin, &group);
        else if (variant == GROUP_PARAMETER) built = xr_lir_add_block(m, root, &group_type, 1, &failed);
        else group = group_open(m, entry);
        if (variant == BACKGROUND_MEMBER) built = xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_SCOPED_GO,
            .type=test_task_type(m, XR_LIR_I64, 0), .callee=member, .operands=&group, .operand_count=1, .bits=XR_LIR_GO_BACKGROUND}, &task);
        if (variant >= BEGIN_OPTION) {
            CHECK(built != XR_LIR_OK);
            xr_lir_module_destroy(m);
            continue;
        }
        OK(built);
        task_release(m, entry, group_throwing_spawn(m, entry, group, member, throws ? error : 0));
        XrLirInstruction join = {.op=XR_LIR_SCOPE_JOIN, .type=XR_LIR_UNIT, .operands=&group, .operand_count=1,
            .bits=options[variant], .edges={{.target=done}}, .edge_count=1};
        if (throws) failed = test_block(m, root, variant == ANOTHER_ERROR ? &other : &error, 1);
        if (landed) failed = test_block(m, root, &status_type, 1);
        if (landed || (throws && variant != NO_ERROR_EDGE)) join.edges[join.edge_count++].target = failed;
        built = xr_lir_set_terminator(m, entry, &join);
        if (variant >= ACCEPTED) {
            if (built != XR_LIR_VERIFY_ERROR) fprintf(stderr, "task group join %u: accepted\n", variant);
            CHECK(built == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m);
            continue;
        }
        OK(built);
        test_return(m, done, (XrLirValue){0});
        if (throws) {
            OK(xr_lir_block_parameter(m, failed, 0, &received));
            OK(xr_lir_set_terminator(m, failed, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
                .type=XR_LIR_UNIT, .operands=&received, .operand_count=1}));
        }
        XrLirDiagnostic diagnostic = {0};
        built = xr_lir_module_finish(m, &diagnostic);
        if (built != XR_LIR_OK) fprintf(stderr, "task group join %u: %s\n", variant, diagnostic.message);
        CHECK(built == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

/* The members of a group can throw different enums. The join then passes on a
 * union that covers them all, and names the literal that describes it. */
static void task_group_error_union(void) {
    enum { DESCRIBED, UNDESCRIBED, DESCRIBED_AS_A_MEMBER, MEMBER_LEFT_OUT, ORDINAL_DESCRIBED, VARIANTS };
    for (unsigned variant = DESCRIBED; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType first = callable_fieldless_error(m, "First"), second = callable_fieldless_error(m, "Second");
        XrLirType third = callable_fieldless_error(m, "Third"), both[] = {first, second}, passed = first;
        if (variant != ORDINAL_DESCRIBED) OK(xr_lir_error_union_type(m, both, 2, &passed));
        const XrLirType thrown[] = {first, variant == MEMBER_LEFT_OUT ? third : variant == ORDINAL_DESCRIBED ? first : second};
        XrLirFunction members[] = {group_throwing_member(m, first), group_throwing_member_named(m, thrown[1], "another")};
        XrLirFunction root = {0};
        XrLirLiteral literal = {0};
        if (variant != UNDESCRIBED)
            OK(xr_lir_error_literal(m, variant == DESCRIBED_AS_A_MEMBER ? first : passed, &literal));
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_UNIT,
            .error=passed, .may_suspend=true}, &root));
        OK(xr_lir_define_function(m, root));
        XrLirBlock entry = test_block(m, root, NULL, 0), done = test_block(m, root, NULL, 0);
        XrLirBlock failed = test_block(m, root, &passed, 1);
        OK(xr_lir_set_entry(m, root, entry));
        XrLirValue group = group_open(m, entry), received = {0};
        for (unsigned n = 0; n < 2; ++n)
            task_release(m, entry, group_throwing_spawn(m, entry, group, members[n], thrown[n]));
        XrLirStatus built = xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_SCOPE_JOIN, .type=XR_LIR_UNIT,
            .operands=&group, .operand_count=1, .bits=(uint64_t)literal.id << 32,
            .edges={{.target=done}, {.target=failed}}, .edge_count=2});
        CHECK(built == (variant == DESCRIBED ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        if (variant == DESCRIBED) {
            test_return(m, done, (XrLirValue){0});
            OK(xr_lir_block_parameter(m, failed, 0, &received));
            OK(xr_lir_set_terminator(m, failed, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
                .type=XR_LIR_UNIT, .operands=&received, .operand_count=1}));
            OK(xr_lir_module_finish(m, NULL));
            XrLirModule *copy = NULL;
            OK(xr_lir_rebuild(m, &copy));
            OK(xr_lir_verify(copy, NULL));
            xr_lir_module_destroy(copy);
        }
        xr_lir_module_destroy(m);
    }
}

/* A failure path releases its tasks in any of its blocks, and has to. */
static void tasks_are_released_on_the_failure_path(void) {
    enum { RELEASED, LEFT, VARIANTS };
    for (unsigned variant = RELEASED; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction worker = group_member(m), root = {0};
        const XrLirType handle = test_task_type(m, XR_LIR_I64, 0), carried[] = {XR_LIR_U8, handle};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_UNIT,
            .may_suspend=true}, &root));
        OK(xr_lir_define_function(m, root));
        XrLirBlock entry = test_block(m, root, NULL, 0), normal = test_block(m, root, &handle, 1);
        XrLirBlock done = test_block(m, root, NULL, 0), path[3];
        for (unsigned n = 0; n < 3; ++n) path[n] = test_block(m, root, carried, n < 2 ? 2 : 1);
        OK(xr_lir_set_entry(m, root, entry));
        XrLirValue task = {0}, status[2] = {0};
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_GO,
            .type=handle, .callee=worker}, &task));
        OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_STATUS, .type=XR_LIR_U8}, status));
        OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT,
            .operands=status, .operand_count=1, .edges={{.target=normal, .arguments=&task, .argument_count=1},
                {.target=path[0], .arguments=&task, .argument_count=1}}, .edge_count=2}));
        XrLirValue owner = {0};
        OK(xr_lir_block_parameter(m, normal, 0, &owner));
        task_release(m, normal, owner);
        test_branch(m, normal, done, NULL, 0);
        test_return(m, done, (XrLirValue){0});
        for (unsigned n = 0; n < 3; ++n) {
            for (uint32_t p = 0; p < (n < 2 ? 2u : 1u); ++p) OK(xr_lir_block_parameter(m, path[n], p, &status[p]));
            if (n == 1 && variant == RELEASED) task_release(m, path[n], status[1]);
            if (n < 2) test_branch(m, path[n], path[n + 1], status, n ? 1 : 2);
            else OK(xr_lir_set_terminator(m, path[n], &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT,
                .operands=status, .operand_count=1}));
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus built = xr_lir_module_finish(m, &diagnostic);
        if ((built == XR_LIR_OK) != (variant == RELEASED))
            fprintf(stderr, "failure path %u: status %d: %s\n", variant, (int)built, diagnostic.message);
        CHECK(variant == RELEASED ? built == XR_LIR_OK :
            built == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "Managed owner"));
        xr_lir_module_destroy(m);
    }
}

static void unwind_step(XrLirModule *m, XrLirBlock block, XrLirOp op) {
    OK(xr_lir_emit_effect(m, block, &(XrLirInstruction){.op=op, .type=XR_LIR_UNIT}));
}
/* Every path of a landing sets its cancellation aside before cleanup code
 * ends it, and holds none where the function ends. A group joined for that
 * cancellation keeps it on the first edge. The second edge carries a member's
 * error, and there the join has ended the cancellation itself. */
static void cancellation_set_aside_is_balanced(void) {
    enum { CONTINUED, NESTED, ACROSS_BLOCKS, GROUP_JOINED, GROUP_ERROR, ACCEPTED,
        CONTINUED_OUTSIDE = ACCEPTED, ENDED_TWICE, GROUP_OUTSIDE, GROUP_ERROR_ENDED, LEFT_OPEN, GROUP_LEFT_OPEN,
        ENDED_ON_ONE_ARM, VARIANTS };
    static const char *const expected[VARIANTS] = {
        [CONTINUED_OUTSIDE] = "no cancellation", [ENDED_TWICE] = "no cancellation", [GROUP_OUTSIDE] = "no cancellation",
        [GROUP_ERROR_ENDED] = "no cancellation", [LEFT_OPEN] = "function ends", [GROUP_LEFT_OPEN] = "function ends",
        [ENDED_ON_ONE_ARM] = "disagrees"};
    for (unsigned variant = CONTINUED; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        bool throws = variant == GROUP_ERROR || variant == GROUP_ERROR_ENDED;
        bool grouped = throws || variant == GROUP_JOINED || variant == GROUP_OUTSIDE || variant == GROUP_LEFT_OPEN;
        XrLirType error = callable_fieldless_error(m, "Failure"), status_type = XR_LIR_U8, flag = XR_LIR_I1;
        XrLirFunction member = throws ? group_throwing_member(m, error) : group_member(m), root = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="root", .name_length=4, .result=XR_LIR_UNIT,
            .parameters=&flag, .parameter_count=1, .error=throws ? error : 0, .may_suspend=true}, &root));
        OK(xr_lir_define_function(m, root));
        XrLirBlock entry = test_block(m, root, NULL, 0), normal = test_block(m, root, NULL, 0);
        XrLirBlock landing = test_block(m, root, &status_type, 1), last = landing;
        OK(xr_lir_set_entry(m, root, entry));
        XrLirValue group = {0}, choice = {0}, status = {0}, received = {0};
        OK(xr_lir_function_parameter(m, root, 0, &choice));
        OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_SLEEP, .bits=1, .type=XR_LIR_UNIT}));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_STATUS, .type=status_type}, &status));
        OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT,
            .operands=&status, .operand_count=1, .edges={{.target=normal}, {.target=landing}}, .edge_count=2}));
        test_return(m, normal, (XrLirValue){0});
        OK(xr_lir_block_parameter(m, landing, 0, &status));
        if (variant != CONTINUED_OUTSIDE && variant != GROUP_OUTSIDE) unwind_step(m, landing, XR_LIR_UNWIND_BEGIN);
        if (variant == CONTINUED || variant == CONTINUED_OUTSIDE) unwind_step(m, landing, XR_LIR_UNWIND_CONTINUE);
        if (variant == NESTED) {
            unwind_step(m, landing, XR_LIR_UNWIND_BEGIN);
            unwind_step(m, landing, XR_LIR_UNWIND_END);
        }
        if (variant == ENDED_TWICE) unwind_step(m, landing, XR_LIR_UNWIND_END);
        if (variant == ACROSS_BLOCKS || variant == ENDED_ON_ONE_ARM) {
            XrLirBlock arms[] = {test_block(m, root, NULL, 0), test_block(m, root, NULL, 0)};
            last = test_block(m, root, NULL, 0);
            group_choose(m, landing, choice, arms[0], arms[1]);
            if (variant == ENDED_ON_ONE_ARM) unwind_step(m, arms[0], XR_LIR_UNWIND_END);
            for (unsigned arm = 0; arm < 2; ++arm) test_branch(m, arms[arm], last, NULL, 0);
        }
        if (grouped) {
            /* The cleanup code ends a scope here. */
            group = group_open(m, landing);
            task_release(m, landing, group_throwing_spawn(m, landing, group, member, throws ? error : 0));
            last = test_block(m, root, NULL, 0);
            XrLirInstruction join = {.op=XR_LIR_SCOPE_JOIN, .type=XR_LIR_UNIT, .operands=&group, .operand_count=1,
                .bits=XR_LIR_AWAIT_CANCELLED, .edges={{.target=last}}, .edge_count=throws ? 2 : 1};
            if (throws) join.edges[1].target = test_block(m, root, &error, 1);
            OK(xr_lir_set_terminator(m, landing, &join));
            if (throws) {
                OK(xr_lir_block_parameter(m, join.edges[1].target, 0, &received));
                if (variant == GROUP_ERROR_ENDED) unwind_step(m, join.edges[1].target, XR_LIR_UNWIND_END);
                OK(xr_lir_set_terminator(m, join.edges[1].target, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR,
                    .type=XR_LIR_UNIT, .operands=&received, .operand_count=1}));
            }
        }
        if (variant != LEFT_OPEN && variant != GROUP_LEFT_OPEN && variant != CONTINUED_OUTSIDE && variant != GROUP_OUTSIDE)
            unwind_step(m, last, XR_LIR_UNWIND_END);
        OK(xr_lir_set_terminator(m, last, &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT,
            .operands=&status, .operand_count=1}));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
        if (variant < ACCEPTED ? finished != XR_LIR_OK : !strstr(diagnostic.message, expected[variant]))
            fprintf(stderr, "unwinding %u: status %d: %s\n", variant, (int)finished, diagnostic.message);
        if (variant < ACCEPTED) CHECK(finished == XR_LIR_OK);
        else CHECK(finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[variant]));
        xr_lir_module_destroy(m);
    }
}

/* UNMASK takes back what one MASK yielded, not any other bool. */
static void cancel_unmask_reads_a_mask(void) {
    enum { MASKED, CONSTANT, PARAMETER, VARIANTS };
    for (unsigned variant = MASKED; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType flag = XR_LIR_I1;
        XrLirFunction f = test_function(m, "masked", &flag, 1, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirValue mask = {0};
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CANCEL_MASK, .type=flag}, &mask));
        if (variant == CONSTANT) mask = test_constant(m, entry, flag, 1);
        if (variant == PARAMETER) OK(xr_lir_function_parameter(m, f, 0, &mask));
        XrLirStatus status = xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_CANCEL_UNMASK,
            .type=XR_LIR_UNIT, .operands=&mask, .operand_count=1});
        if (variant == MASKED) {
            OK(status);
            test_return(m, entry, (XrLirValue){0});
            OK(xr_lir_module_finish(m, NULL));
        } else CHECK(status == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(m);
    }
}

/* A mark opens an edit or ends one. */
static void edit_mark_opens_or_ends(void) {
    for (uint64_t bits = 0; bits < 3; ++bits) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction f = test_function(m, "marked", NULL, 0, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirStatus status = xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_EDIT_MARK,
            .type=XR_LIR_UNIT, .bits=bits});
        if (bits < 2) {
            OK(status);
            test_return(m, entry, (XrLirValue){0});
            OK(xr_lir_module_finish(m, NULL));
        } else CHECK(status == XR_LIR_VERIFY_ERROR);
        xr_lir_module_destroy(m);
    }
}

/* An Iterator is an ordinary owner. A loop closes it and then drops it. */
static void iterator_is_dropped_once(void) {
    enum { CLOSED, KEPT, DROPPED_TWICE, USED_AFTER_DROP, CLOSED_AFTER_DROP, VARIANTS };
    for (unsigned variant = CLOSED; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType string = XR_LIR_STRING, iterator = XR_LIR_TYPE_INVALID;
        OK(xr_lir_iterator_type(m, XR_LIR_RUNE, XR_LIR_TYPE_INVALID, XR_LIR_TYPE_INVALID, &iterator));
        XrLirFunction f = test_function(m, "each", &string, 1, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirValue text, runes = {0}, more = {0};
        OK(xr_lir_function_parameter(m, f, 0, &text));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_RUNES, .type=iterator,
            .operands=&text, .operand_count=1}, &runes));
        XrLirInstruction test = {.op=XR_LIR_ITERATOR_ADVANCE, .type=XR_LIR_I1, .bits=XR_LIR_PULL_HAS_NEXT,
            .operands=&runes, .operand_count=1};
        XrLirInstruction close = {.op=XR_LIR_ITERATOR_CLOSE, .type=XR_LIR_UNIT, .operands=&runes, .operand_count=1};
        XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=&runes, .operand_count=1};
        OK(xr_lir_emit_value(m, entry, &test, &more));
        if (variant != CLOSED_AFTER_DROP) OK(xr_lir_emit_effect(m, entry, &close));
        if (variant != KEPT) OK(xr_lir_emit_effect(m, entry, &drop));
        if (variant == DROPPED_TWICE) OK(xr_lir_emit_effect(m, entry, &drop));
        if (variant == USED_AFTER_DROP) OK(xr_lir_emit_value(m, entry, &test, &more));
        if (variant == CLOSED_AFTER_DROP) OK(xr_lir_emit_effect(m, entry, &close));
        test_return(m, entry, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (variant == CLOSED) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "Managed"));
        xr_lir_module_destroy(m);
    }
}

/* The signature alone determines propagation, including for recursive calls. */
static XrLirFunction fail_fact_function(XrLirModule *m, const char *name, bool may_suspend) {
    XrLirType parameter = XR_LIR_I64;
    XrLirFunctionSpec spec = {.name = name, .name_length = strlen(name), .parameters = &parameter,
        .parameter_count = 1, .result = XR_LIR_I64, .may_suspend = may_suspend};
    XrLirFunction f = {0};
    OK(xr_lir_declare_function(m, &spec, &f));
    OK(xr_lir_define_function(m, f));
    return f;
}
static void fail_fact_body(XrLirModule *m, XrLirFunction f, XrLirOp op, XrLirFunction callee) {
    XrLirBlock entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue input;
    OK(xr_lir_function_parameter(m, f, 0, &input));
    XrLirValue result = op == XR_LIR_CALL ? test_call(m, entry, callee, input) :
        test_binary(m, entry, op, input, op == XR_LIR_DIV ? input : test_constant(m, entry, XR_LIR_I64, 2), 0);
    test_return(m, entry, result);
}
static bool fail_fact(XrLirModule *m, XrLirFunction f) {
    XrLirFunctionView view;
    OK(xr_lir_function_view(m, f, &view));
    CHECK(view.may_error == (view.error != 0));
    return view.may_suspend;
}
static void function_failure_facts(void) {
    for (unsigned quiet_print = 0; quiet_print < 2; ++quiet_print) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType type = XR_LIR_I64;
        XrLirFunctionSpec print_spec = {.name = "xrt_clock_utc_offset_at", .name_length = 23, .parameters = &type,
            .parameter_count = 1, .result = XR_LIR_I64, .kind = XR_LIR_FUNCTION_EXTERNAL,
            .extern_kind = XR_LIR_EXTERN_NATIVE,
            .native_entry = native_entry_find("xrt_clock_utc_offset_at"), .may_suspend = !quiet_print};
        XrLirFunction print = {0};
        OK(xr_lir_declare_function(m, &print_spec, &print));
        XrLirFunction leaf = fail_fact_function(m, "leaf", false);
        XrLirFunction divider = fail_fact_function(m, "divider", false);
        XrLirFunction calls_leaf = fail_fact_function(m, "calls_leaf", false);
        XrLirFunction calls_divider = fail_fact_function(m, "calls_divider", false);
        XrLirFunction ring_a = fail_fact_function(m, "ring_a", false);
        XrLirFunction ring_b = fail_fact_function(m, "ring_b", false);
        XrLirFunction ring_c = fail_fact_function(m, "ring_c", false);
        XrLirFunction quiet_a = fail_fact_function(m, "quiet_a", false);
        XrLirFunction quiet_b = fail_fact_function(m, "quiet_b", false);
        XrLirFunction printer = fail_fact_function(m, "printer", !quiet_print);
        fail_fact_body(m, leaf, XR_LIR_ADD, (XrLirFunction){0});
        fail_fact_body(m, divider, XR_LIR_DIV, (XrLirFunction){0});
        fail_fact_body(m, calls_leaf, XR_LIR_CALL, leaf);
        fail_fact_body(m, calls_divider, XR_LIR_CALL, divider);
        /* ring_a -> ring_b -> ring_c -> ring_a, and ring_c also divides through its callee. */
        fail_fact_body(m, ring_a, XR_LIR_CALL, ring_b);
        fail_fact_body(m, ring_b, XR_LIR_CALL, ring_c);
        {
            XrLirBlock entry = test_block(m, ring_c, NULL, 0);
            OK(xr_lir_set_entry(m, ring_c, entry));
            XrLirValue input;
            OK(xr_lir_function_parameter(m, ring_c, 0, &input));
            XrLirValue first = test_call(m, entry, ring_a, input);
            test_return(m, entry, test_binary(m, entry, XR_LIR_ADD, first, test_call(m, entry, divider, input), 0));
        }
        fail_fact_body(m, quiet_a, XR_LIR_CALL, quiet_b);
        fail_fact_body(m, quiet_b, XR_LIR_CALL, quiet_a);
        {
            XrLirBlock entry = test_block(m, printer, NULL, 0);
            OK(xr_lir_set_entry(m, printer, entry));
            XrLirValue input;
            OK(xr_lir_function_parameter(m, printer, 0, &input));
            test_return(m, entry, test_call(m, entry, print, input));
        }
        XrLirDiagnostic diagnostic = {0};
        CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_OK);
        CHECK(!fail_fact(m, leaf) && !fail_fact(m, divider));
        CHECK(!fail_fact(m, calls_leaf) && !fail_fact(m, calls_divider));
        CHECK(!fail_fact(m, ring_a) && !fail_fact(m, ring_b) && !fail_fact(m, ring_c));
        CHECK(!fail_fact(m, quiet_a) && !fail_fact(m, quiet_b));
        CHECK(fail_fact(m, print) == !quiet_print && fail_fact(m, printer) == !quiet_print);
        xr_lir_module_destroy(m);
    }
    /* A body that divides may still have a cancellable signature. The
     * synchronous caller cannot discard that part of its contract. */
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirFunction divider = fail_fact_function(m, "divider", true);
    XrLirFunction caller = fail_fact_function(m, "caller", false);
    fail_fact_body(m, divider, XR_LIR_DIV, (XrLirFunction){0});
    fail_fact_body(m, caller, XR_LIR_CALL, divider);
    XrLirDiagnostic diagnostic = {0};
    CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
        strstr(diagnostic.message, "synchronous function calls a suspending target"));
    xr_lir_module_destroy(m);
}

/* A failure edge follows exactly one failure point. Its status is read only
 * by the FAIL_BR right after it; the failure edge carries every owner alive
 * at the failure point, but never the failed result; FAIL_RETURN leaves only
 * with a status that came from a failure edge. A division keeps its edge even
 * when a transform has made its divisor provably nonzero, and a call keeps it
 * when its callee turns out not to fail. */
static void failure_edges(void) {
    enum { VALID, DROP_MISSING, DOUBLE_RELEASE, STATUS_REUSED, STATUS_MISPLACED, QUIET_POINT,
        FORGED_RETURN, FORWARDS_RESULT, LIE, PROVED_DIVISION, QUIET_CALLEE, DIVISION, REMAINDER, VARIANTS };
    for (unsigned variant = VALID; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction divider = fail_fact_function(m, "divider", true);
        XrLirFunction adder = fail_fact_function(m, "adder", false);
        fail_fact_body(m, divider, XR_LIR_DIV, (XrLirFunction){0});
        fail_fact_body(m, adder, XR_LIR_ADD, (XrLirFunction){0});
        XrLirFunction f = fail_fact_function(m, "f", variant != LIE);
        XrLirType string = XR_LIR_STRING;
        XrLirType landing_types[] = {XR_LIR_U8, XR_LIR_STRING, XR_LIR_U8};
        XrLirType forward_types[] = {XR_LIR_U8, XR_LIR_STRING, XR_LIR_I64};
        uint32_t landing_count = variant == DROP_MISSING ? 1u : variant == STATUS_REUSED || variant == FORWARDS_RESULT ? 3u : 2u;
        XrLirBlock entry = test_block(m, f, NULL, 0);
        XrLirBlock normal = test_block(m, f, &string, 1);
        XrLirBlock landing = test_block(m, f, variant == FORWARDS_RESULT ? forward_types : landing_types, landing_count);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirValue input;
        OK(xr_lir_function_parameter(m, f, 0, &input));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(m, "x", 1, &literal));
        XrLirInstruction text = {.op = XR_LIR_STRING_LITERAL, .type = XR_LIR_STRING, .bits = literal.id};
        XrLirValue owner;
        OK(xr_lir_emit_value(m, entry, &text, &owner));
        XrLirValue result = variant == PROVED_DIVISION ?
            test_binary(m, entry, XR_LIR_DIV, input, test_constant(m, entry, XR_LIR_I64, 2), 0) :
            variant == DIVISION ? test_binary(m, entry, XR_LIR_DIV, input, input, 0) :
            variant == REMAINDER ? test_binary(m, entry, XR_LIR_REM, input, input, 0) :
            variant == QUIET_POINT ? test_binary(m, entry, XR_LIR_ADD, input, input, 0) :
            test_call(m, entry, variant == QUIET_CALLEE ? adder : divider, input);
        XrLirInstruction read = {.op = XR_LIR_FAIL_STATUS, .type = XR_LIR_U8};
        XrLirValue status;
        OK(xr_lir_emit_value(m, entry, &read, &status));
        if (variant == STATUS_MISPLACED) test_binary(m, entry, XR_LIR_ADD, input, input, 0);
        XrLirValue forwarded[] = {owner, variant == FORWARDS_RESULT ? result : status};
        XrLirInstruction branch = {.op = XR_LIR_FAIL_BR, .type = XR_LIR_UNIT, .operands = &status, .operand_count = 1,
            .edges = {{normal, &owner, 1}, {landing, variant == DROP_MISSING ? NULL : forwarded, landing_count - 1}},
            .edge_count = 2};
        OK(xr_lir_set_terminator(m, entry, &branch));
        XrLirValue kept;
        OK(xr_lir_block_parameter(m, normal, 0, &kept));
        XrLirInstruction drop = {.op = XR_LIR_STRING_DROP, .type = XR_LIR_UNIT, .operands = &kept, .operand_count = 1};
        OK(xr_lir_emit_effect(m, normal, &drop));
        test_return(m, normal, result);
        XrLirValue delivered;
        OK(xr_lir_block_parameter(m, landing, 0, &delivered));
        if (variant != DROP_MISSING) {
            XrLirValue released;
            OK(xr_lir_block_parameter(m, landing, 1, &released));
            drop.operands = &released;
            OK(xr_lir_emit_effect(m, landing, &drop));
            if (variant == DOUBLE_RELEASE) OK(xr_lir_emit_effect(m, landing, &drop));
        }
        XrLirValue leaving = variant == FORGED_RETURN ? test_constant(m, landing, XR_LIR_U8, 2) : delivered;
        XrLirInstruction leave = {.op = XR_LIR_FAIL_RETURN, .type = XR_LIR_UNIT, .operands = &leaving, .operand_count = 1};
        OK(xr_lir_set_terminator(m, landing, &leave));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
        static const char *const expected[VARIANTS] = {
            [DROP_MISSING] = "not released or transferred on every edge",
            [DOUBLE_RELEASE] = "Managed use follows release",
            [STATUS_REUSED] = "read outside its FAIL_BR",
            [STATUS_MISPLACED] = "between its failure point and its FAIL_BR",
            [QUIET_POINT] = "requires a suspending operation",
            [FORGED_RETURN] = "does not come from a failure edge",
            [FORWARDS_RESULT] = "forwards the result of the failed operation",
            [LIE] = "synchronous function calls a suspending target",
            [PROVED_DIVISION] = "requires a suspending operation",
            [QUIET_CALLEE] = "requires a suspending operation",
            [DIVISION] = "requires a suspending operation",
            [REMAINDER] = "requires a suspending operation",
        };
        if (variant == VALID) {
            if (finished != XR_LIR_OK) fprintf(stderr, "failure edge: %s\n", diagnostic.message);
            CHECK(finished == XR_LIR_OK && fail_fact(m, f));
            /* Every module transform keeps the failure edge and the facts. */
            XrLirStatus (*const transforms[])(const XrLirModule *, XrLirModule **) = {
                xr_lir_rebuild, xr_lir_inline, xr_lir_inline_managed, xr_lir_sccp, xr_lir_owner_elide};
            for (unsigned t = 0; t < sizeof(transforms) / sizeof(*transforms); ++t) {
                XrLirModule *copy = NULL;
                XrLirStatus copied = transforms[t](m, &copy);
                if (copied != XR_LIR_OK) fprintf(stderr, "failure edge transform %u: %d\n", t, (int)copied);
                CHECK(copied == XR_LIR_OK && fail_fact(copy, (XrLirFunction){.module = copy, .id = f.id}));
                const XrLirBlockData *block = &copy->functions[f.id - 1].blocks[entry.id - 1];
                CHECK(block->instruction_count >= 3 &&
                    block->instructions[block->instruction_count - 1].view.op == XR_LIR_FAIL_BR &&
                    block->instructions[block->instruction_count - 2].view.op == XR_LIR_FAIL_STATUS &&
                    block->instructions[block->instruction_count - 3].view.op == XR_LIR_CALL);
                xr_lir_module_destroy(copy);
            }
        } else {
            if (finished != XR_LIR_VERIFY_ERROR || !strstr(diagnostic.message, expected[variant]))
                fprintf(stderr, "failure edge variant %u: %d %s\n", variant, (int)finished, diagnostic.message);
            CHECK(finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected[variant]));
        }
        xr_lir_module_destroy(m);
    }
}

/* The first poll precedes construction, the second owns the initialized Cell.
 * Releasing an empty Cell releases nothing, but nothing can read one. */
static void managed_cell_failure_edges(bool array) {
    enum { VALID, EARLY_DROP, MISSING_DROP, READ_AFTER, VARIANTS };
    for (unsigned variant = VALID; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType type = array ? XR_LIR_ARRAY : XR_LIR_STRING, status = XR_LIR_U8;
        XrLirFunctionSpec spec = {.name="binding",.name_length=7,.parameters=&type,
            .parameter_count=1,.result=XR_LIR_I64,.may_suspend=true};
        XrLirFunction f = {0};
        OK(xr_lir_declare_function(m, &spec, &f));
        OK(xr_lir_define_function(m, f));
        XrLirValue input, cell;
        OK(xr_lir_function_parameter(m, f, 0, &input));
        if (array) {
            XrLirArrayShape shape = {XR_LIR_STRING};
            OK(xr_lir_set_array_shape(m, input, &shape));
        }
        XrLirBlock entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, entry));
        XrLirInstruction make = {.op=XR_LIR_CELL_NEW,.type=array ? XR_LIR_ARRAY_CELL : XR_LIR_STRING_CELL,
            .operands=&input,.operand_count=1};
        cell = (XrLirValue){0};
        XrLirInstruction drop = {.op=array ? XR_LIR_ARRAY_CELL_DROP : XR_LIR_STRING_CELL_DROP,
            .type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
        for (unsigned step = 0; step < 2; ++step) {
            XrLirBlock normal = test_block(m, f, NULL, 0), failed = test_block(m, f, &status, 1);
            if (step) {
                XrLirValue pair[] = {cell, input};
                XrLirInstruction write = {.op=XR_LIR_CELL_WRITE,.type=XR_LIR_UNIT,.operands=pair,.operand_count=2};
                OK(xr_lir_emit_effect(m, entry, &write));
            }
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_SLEEP,.bits=1,.type=XR_LIR_UNIT}));
            XrLirValue observed, delivered;
            XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=status};
            OK(xr_lir_emit_value(m, entry, &read, &observed));
            XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&observed,.operand_count=1,
                .edges={{.target=normal},{.target=failed}},.edge_count=2};
            OK(xr_lir_set_terminator(m, entry, &branch));
            OK(xr_lir_block_parameter(m, failed, 0, &delivered));
            if (!step) OK(xr_lir_emit_value(m, normal, &make, &cell));
            if (step ? variant != MISSING_DROP : variant == EARLY_DROP) OK(xr_lir_emit_effect(m, failed, &drop));
            if (step && variant == VALID) OK(xr_lir_emit_effect(m, failed, &drop));
            if (step && variant == READ_AFTER) {
                XrLirInstruction load = {.op=XR_LIR_CELL_READ,.type=type,.operands=&cell,.operand_count=1};
                XrLirValue loaded;
                OK(xr_lir_emit_value(m, failed, &load, &loaded));
                XrLirInstruction end = {.op=array ? XR_LIR_ARRAY_DROP : XR_LIR_STRING_DROP,
                    .type=XR_LIR_UNIT,.operands=&loaded,.operand_count=1};
                OK(xr_lir_emit_effect(m, failed, &end));
            }
            XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1};
            OK(xr_lir_set_terminator(m, failed, &leave));
            entry = normal;
        }
        OK(xr_lir_emit_effect(m, entry, &drop));
        test_return(m, entry, test_constant(m, entry, XR_LIR_I64, 0));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
        const char *expected = variant == MISSING_DROP ? "Managed Cell owner requires release on each failure exit" :
            variant == EARLY_DROP ? "value definition does not dominate its use" :
            "Managed Cell use follows release or precedes initialization";
        bool valid = variant == VALID ? finished == XR_LIR_OK :
            finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected);
        if (!valid) fprintf(stderr, "%s Cell failure variant %u: %s\n",
            array ? "Array" : "String", variant, diagnostic.message);
        CHECK(valid);
        xr_lir_module_destroy(m);
    }
}

/* A cancellation before a captured Cell exists cannot retire it. */
static void identity_cell_failure_edges(void) {
    enum { VALID, EARLY_RELEASE, RELEASE_TWICE, VARIANTS };
    for (unsigned variant = VALID; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType identity = 0;
        OK(xr_lir_cell_type(m, (XrLirCellType){XR_LIR_I64, 0}, &identity));
        XrLirFunctionSpec spec = {.name="identity",.name_length=8,.result=XR_LIR_I64,.may_suspend=true};
        XrLirFunction f = {0};
        OK(xr_lir_declare_function(m, &spec, &f));
        OK(xr_lir_define_function(m, f));
        XrLirBlock first = test_block(m, f, NULL, 0), entry = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, first));
        XrLirValue cell, value = {0};
        XrLirInstruction jump = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edges={{.target=entry}},.edge_count=1};
        OK(xr_lir_set_terminator(m, first, &jump));
        XrLirValue input = test_constant(m, entry, XR_LIR_I64, 17);
        XrLirInstruction make = {.op=XR_LIR_CELL_NEW,.type=identity,.operands=&input,.operand_count=1};
        cell = (XrLirValue){0};
        for (uint32_t step = 0; step < 2; ++step) {
            XrLirType types[] = {XR_LIR_U8, identity};
            XrLirBlock normal = test_block(m, f, types + 1, step), failure = test_block(m, f, types, step + 1);
            if (step) {
                XrLirInstruction read = {.op=XR_LIR_CELL_READ,.type=XR_LIR_I64,.operands=&cell,.operand_count=1};
                OK(xr_lir_emit_value(m, entry, &read, &value));
            }
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_SLEEP,.bits=1,.type=XR_LIR_UNIT}));
            XrLirValue status, delivered, retired = cell;
            XrLirInstruction observe = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8};
            OK(xr_lir_emit_value(m, entry, &observe, &status));
            XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
                .edges={{normal,step ? &cell : NULL,step},{failure,step ? &cell : NULL,step}},.edge_count=2};
            OK(xr_lir_set_terminator(m, entry, &branch));
            OK(xr_lir_block_parameter(m, failure, 0, &delivered));
            if (!step) {
                OK(xr_lir_emit_value(m, normal, &make, &cell));
                retired = cell;
            } else {
                OK(xr_lir_block_parameter(m, failure, 1, &retired));
                OK(xr_lir_block_parameter(m, normal, 0, &cell));
            }
            XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&retired,.operand_count=1};
            if (step || variant == EARLY_RELEASE) OK(xr_lir_emit_effect(m, failure, &drop));
            if (step && variant == RELEASE_TWICE) OK(xr_lir_emit_effect(m, failure, &drop));
            XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1};
            OK(xr_lir_set_terminator(m, failure, &leave));
            entry = normal;
        }
        OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
            .operands=&cell,.operand_count=1}));
        test_return(m, entry, value);
        XrLirDiagnostic d = {0};
        XrLirStatus status = xr_lir_module_finish(m, &d);
        const char *expected = "Managed use follows release or precedes ownership";
        bool valid = variant == VALID ? status == XR_LIR_OK : status == XR_LIR_VERIFY_ERROR && strstr(d.message, expected);
        if (!valid) fprintf(stderr, "identity Cell failure variant %u: %s\n", variant, d.message);
        CHECK(valid);
        xr_lir_module_destroy(m);
    }
}

/* A synchronous function may be used at a suspending type, but never the reverse. */
static void callable_failure_bit(void) {
    enum { QUIET_CALL, QUIET_WITH_EDGE, WIDEN, NARROW, LOUD_REF, VARIANTS };
    for (unsigned variant = QUIET_CALL; variant < VARIANTS; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirCallableParameter parameter = {.type = XR_LIR_I64};
        XrLirCallableType signature = {.parameters = &parameter, .parameter_count = 1, .result = XR_LIR_I64,
            .flags = XR_LIR_CALLABLE_NO_SUSPEND};
        XrLirType quiet_type = 0, loud_type = 0;
        OK(xr_lir_callable_type(m, &signature, &quiet_type));
        signature.flags = 0;
        OK(xr_lir_callable_type(m, &signature, &loud_type));
        XrLirFunction target = fail_fact_function(m, "target", variant == LOUD_REF);
        fail_fact_body(m, target, variant == LOUD_REF ? XR_LIR_DIV : XR_LIR_ADD, (XrLirFunction){0});
        OK(xr_lir_set_closure_target(m, target, (XrLirClosureTarget){.callable = variant == LOUD_REF ? loud_type : quiet_type}));
        XrLirFunction caller = fail_fact_function(m, "caller", variant == WIDEN);
        XrLirBlock entry = test_block(m, caller, NULL, 0);
        OK(xr_lir_set_entry(m, caller, entry));
        XrLirValue input;
        OK(xr_lir_function_parameter(m, caller, 0, &input));
        XrLirInstruction reference = {.op = XR_LIR_FUNCTION_REF, .type = variant == NARROW ? loud_type : quiet_type,
            .callee = target};
        XrLirValue value;
        if (variant == LOUD_REF) {
            CHECK(xr_lir_emit_value(m, entry, &reference, &value) == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m);
            continue;
        }
        if (variant == NARROW) reference.type = quiet_type;
        OK(xr_lir_emit_value(m, entry, &reference, &value));
        if (variant == WIDEN || variant == NARROW) {
            XrLirValue widened;
            XrLirInstruction weaken = {.op = XR_LIR_FUNCTION_WEAKEN, .type = loud_type, .operands = &value, .operand_count = 1};
            OK(xr_lir_emit_value(m, entry, &weaken, &widened));
            if (variant == NARROW) {
                XrLirValue narrowed;
                XrLirInstruction back = {.op = XR_LIR_FUNCTION_WEAKEN, .type = quiet_type, .operands = &widened, .operand_count = 1};
                CHECK(xr_lir_emit_value(m, entry, &back, &narrowed) == XR_LIR_VERIFY_ERROR);
                xr_lir_module_destroy(m);
                continue;
            }
            value = widened;
        }
        XrLirValue operands[] = {value, input}, result;
        XrLirInstruction call = {.op = XR_LIR_CALL_INDIRECT, .type = XR_LIR_I64, .operands = operands, .operand_count = 2};
        OK(xr_lir_emit_value(m, entry, &call, &result));
        if (variant == QUIET_WITH_EDGE || variant == WIDEN) {
            XrLirType landing_type = XR_LIR_U8;
            XrLirBlock normal = test_block(m, caller, NULL, 0), landing = test_block(m, caller, &landing_type, 1);
            XrLirInstruction read = {.op = XR_LIR_FAIL_STATUS, .type = XR_LIR_U8};
            XrLirValue status, delivered;
            OK(xr_lir_emit_value(m, entry, &read, &status));
            XrLirInstruction branch = {.op = XR_LIR_FAIL_BR, .type = XR_LIR_UNIT, .operands = &status, .operand_count = 1,
                .edges = {{normal, NULL, 0}, {landing, NULL, 0}}, .edge_count = 2};
            OK(xr_lir_set_terminator(m, entry, &branch));
            test_return(m, normal, result);
            OK(xr_lir_block_parameter(m, landing, 0, &delivered));
            XrLirInstruction leave = {.op = XR_LIR_FAIL_RETURN, .type = XR_LIR_UNIT, .operands = &delivered, .operand_count = 1};
            OK(xr_lir_set_terminator(m, landing, &leave));
        } else test_return(m, entry, result);
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
        if (variant == QUIET_WITH_EDGE) {
            CHECK(finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "requires a suspending operation"));
        } else {
            if (finished != XR_LIR_OK) fprintf(stderr, "callable failure %u: %s\n", variant, diagnostic.message);
            CHECK(finished == XR_LIR_OK && fail_fact(m, caller) == (variant == WIDEN) && !fail_fact(m, target));
        }
        xr_lir_module_destroy(m);
    }
}

int main(void) {
    function_failure_facts();
    failure_edges();
    managed_cell_failure_edges(false);
    managed_cell_failure_edges(true);
    identity_cell_failure_edges();
    callable_failure_bit();
    task_worker_suspension();
    sleep_checks_body_suspension();
    channel_checks_body_suspension();
    task_observation_checks_suspension();
    task_owner_protocol();
    task_owner_branches();
    task_owner_formal();
    task_groups_are_joined_once();
    task_group_instruction_shapes();
    task_group_error_union();
    tasks_are_released_on_the_failure_path();
    cancellation_set_aside_is_balanced();
    cancel_unmask_reads_a_mask();
    edit_mark_opens_or_ends();
    iterator_is_dropped_once();
    range_catalog_receivers();
    callable_type_owners();
    throwing_callable_type_identity();
    throwing_callable_type_errors();
    throwing_callable_type_rejections();
    callable_type_rejections();
    nullable_array_callable_shapes();
    callable_parameter_contracts();
    callable_reference_shapes();
    string_catalog_owners();
    string_reference_lifetime();
    nullable_type_owners();
    nullable_type_rejections();
    display_catalog_owners();
    nullable_instruction_rejections();
    owned_cell_type_receivers();
    owned_cell_type_rejections();
    fixed_array_operations();
    fixed_array_operation_rejections();
    type_pool_queries_and_receivers();
    type_pool_recursive_types(); type_pool_recursive_classes(); type_pool_rejections();
    type_pool_calls_and_state();
    array_block_cells();
    array_cell_cfg();
    array_loop_owners();
    frame_string_cells();
    string_length_types();
    string_sequential_owners();
    string_loop_owners();
    string_phi_owners();
    native_signatures();
    native_calls();
    queries();
    literal_ownership();
    builder_rejections();
    foreign_handles();
    verifier_rejections();
    typed_error_cannot_be_erased();
    erased_error_boundary();
    class_field_access_shape();
    task_observation_preserves_nominal_error();
    invoke_rejects_forged_error();
    invoke_error_landing_is_ordinary_code();
    invoke_forwards_local_owner_operands();
    checked_call_union_shape();
    sum_payload_ownership();
    sum_field_take();
    part_cases();
    test_startup_error_contract();
    discarded_managed_error_is_released_once();
    error_union_widening();
    synchronous_calls_are_proved_transitively();
    invoke_checks_declared_suspension();
    indirect_checks_declared_suspension();
    cleanup_copies_use_live_owners();
    cancelled_wait_runs_its_cleanup(false);
    cancelled_wait_runs_its_cleanup(true);
    fatal_report_names_the_delivered_error();
    startup_error_requires_an_initialized_origin();
    invoke_error_is_read_below_its_landing();
    definition_prevalidation_rejections();
    graph_edges();
    owned_inputs_and_growth();
    constants_and_swap();
    rune_constant_domain();
    intrinsic_and_float();
    intrinsic_query_and_transfer();
    first_failure_diagnostic();
    string_decode_shape();
    slice_callable_captures();
    slice_callback_loan_conditions();
    puts("scalar LIR construction, queries, ownership and rejection tests passed");
    return 0;
}
