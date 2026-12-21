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
#include "xir/xxir_prelude_identity.h"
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
#include "../vm/vm_death.h"
#include "lir_slice_callable_fixture.h"
#include "lir_slice_callback_loan_fixture.h"

/* Build each error through the type interner. The type must be valid as an
 * ordinary error even when it cannot authorize a test call from startup. */
static void test_startup_error_contract(void) {
    enum { CANONICAL, OTHER_VARIANT, OTHER_FIELD, OTHER_TYPE, OTHER_MODULE, MODES };
    for (unsigned mode = CANONICAL; mode < MODES; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        const char *module = mode == OTHER_MODULE ? "fixture" : XIR_PRELUDE_CANONICAL;
        XrLirRecordIdentity identity = {.module=module, .module_length=(uint32_t)strlen(module),
            .name="TestFailure", .name_length=11, .exported=1};
        XrLirSumVariant variant = {.name=mode == OTHER_VARIANT ? "Passed" : "Failed",
            .name_length=6, .field_count=3};
        XrLirRecordField fields[] = {
            {.name="message", .name_length=7, .type=XR_LIR_STRING},
            {.name=mode == OTHER_FIELD ? "file" : "line", .name_length=4, .type=XR_LIR_I64},
            {.name="column", .name_length=6, .type=mode == OTHER_TYPE ? XR_LIR_U64 : XR_LIR_I64}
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

static void nullable_class_field_clear_shape(void) {
    for (unsigned index = 0; index < 5; ++index) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        const XrLirRecordIdentity item = {.module="fixture",.module_length=7,.name="Item",.name_length=4};
        const XrLirRecordIdentity row = {.module="fixture",.module_length=7,.name="Holder",.name_length=6};
        XrLirType child = 0, optional = 0, text = 0, holder = 0;
        OK(xr_lir_internal_named_class_type(m, &item, NULL, 0, 0, &child));
        OK(xr_lir_nullable_type(m, child, &optional));
        OK(xr_lir_nullable_type(m, XR_LIR_STRING, &text));
        const XrLirRecordField fields[] = {
            {.name="item",.name_length=4,.type=optional,.flags=XR_LIR_RECORD_MUTABLE},
            {.name="fixed",.name_length=5,.type=optional},
            {.name="child",.name_length=5,.type=child,.flags=XR_LIR_RECORD_MUTABLE},
            {.name="text",.name_length=4,.type=text,.flags=XR_LIR_RECORD_MUTABLE},
        };
        OK(xr_lir_internal_named_class_type(m, &row, fields, 4, 0, &holder));
        XrLirFunction f = test_function(m, "clear", &holder, 1, XR_LIR_I64);
        XrLirBlock block = test_block(m, f, NULL, 0);
        OK(xr_lir_set_entry(m, f, block));
        XrLirValue receiver = {0};
        OK(xr_lir_function_parameter(m, f, 0, &receiver));
        const XrLirInstruction op = {.op=XR_LIR_CLASS_REFERENCE_CLEAR,.type=XR_LIR_UNIT,
            .operands=&receiver,.operand_count=1,.bits=index};
        XrLirStatus status = xr_lir_emit_effect(m, block, &op);
        if (status == XR_LIR_OK) {
            test_return(m, block, test_constant(m, block, XR_LIR_I64, 1));
            status = xr_lir_verify(m, NULL);
        }
        CHECK(status == (index ? XR_LIR_VERIFY_ERROR : XR_LIR_OK));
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
        const XrLirType task_type = XR_LIR_TASK_I64;
        XrLirFunction function = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="observe",.name_length=7,.result=XR_LIR_UNIT,
            .parameters=&task_type,.parameter_count=1,.task_parameter_errors=&actual_error}, &function));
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
static void scalar_union_invoke_shape(void) {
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
    CHECK(xr_lir_invoke_scalar_union(module, owned_union) && xr_lir_invoke_edge_owner_type(module, owned_union));
    CHECK(xr_lir_invoke_scalar_union(module, scalar_union) && !xr_lir_invoke_edge_owner_type(module, scalar_union));
    /* An enum may carry the same owner in several members; a union may not. */
    CHECK(!xr_lir_invoke_scalar_union(module, repeated) && xr_lir_invoke_edge_owner_type(module, repeated));
    CHECK(!xr_lir_invoke_scalar_union(module, missing) && !xr_lir_invoke_edge_owner_type(module, missing));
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

static void invoke_must_forward_its_received_error(void) {
    enum { PROPAGATE, FORGED_PROPAGATION, CATCH, FORGED_CATCH, CASE_COUNT };
    for (unsigned mode=PROPAGATE;mode<CASE_COUNT;++mode) {
        XrLirModule *module=NULL;
        OK(xr_lir_module_create(NULL,&module));
        XrLirType error=try_error_type(module,"Failure");
        XrLirFunction leaf={0},caller={0};
        XrLirFunctionSpec spec={.name="leaf",.name_length=4,.result=XR_LIR_UNIT,.error=error};
        OK(xr_lir_declare_function(module,&spec,&leaf));
        OK(xr_lir_define_function(module,leaf));
        XrLirBlock body=test_block(module,leaf,NULL,0);
        OK(xr_lir_set_entry(module,leaf,body));
        XrLirValue payload=test_constant(module,body,XR_LIR_I64,23),value={0};
        XrLirInstruction create={.op=XR_LIR_SUM_NEW,.type=error,.bits=1,.operands=&payload,.operand_count=1};
        OK(xr_lir_emit_value(module,body,&create,&value));
        XrLirInstruction failed={.op=XR_LIR_RETURN_ERROR,.type=XR_LIR_UNIT,.operands=&value,.operand_count=1};
        OK(xr_lir_set_terminator(module,body,&failed));

        spec.name="caller";
        spec.name_length=6;
        OK(xr_lir_declare_function(module,&spec,&caller));
        OK(xr_lir_define_function(module,caller));
        XrLirBlock call=test_block(module,caller,NULL,0);
        XrLirBlock success=test_block(module,caller,NULL,0);
        XrLirBlock error_edge=test_block(module,caller,&error,1);
        OK(xr_lir_set_entry(module,caller,call));
        XrLirValue forged={0};
        if (mode==FORGED_CATCH)
            OK(xr_lir_emit_value(module,call,&(XrLirInstruction){.op=XR_LIR_SUM_NEW,.type=error},&forged));
        XrLirInstruction invoke={.op=XR_LIR_INVOKE,.type=XR_LIR_UNIT,.callee=leaf,
            .edges={{.target=success},{.target=error_edge}},.edge_count=2};
        OK(xr_lir_set_terminator(module,call,&invoke));
        test_return(module,success,(XrLirValue){0});
        OK(xr_lir_block_parameter(module,error_edge,0,&value));
        if (mode==FORGED_PROPAGATION)
            OK(xr_lir_emit_value(module,error_edge,&(XrLirInstruction){.op=XR_LIR_SUM_NEW,.type=error},&value));
        if (mode==CATCH || mode==FORGED_CATCH) {
            XrLirBlock handler=test_block(module,caller,&error,1);
            XrLirValue argument=mode==FORGED_CATCH ? forged : value;
            test_branch(module,error_edge,handler,&argument,1);
            OK(xr_lir_block_parameter(module,handler,0,&value));
            OK(xr_lir_set_terminator(module,handler,&failed));
        } else {
            OK(xr_lir_set_terminator(module,error_edge,&failed));
        }
        XrLirDiagnostic diagnostic={0};
        XrLirStatus result=xr_lir_module_finish(module,&diagnostic);
        if (mode==FORGED_PROPAGATION || mode==FORGED_CATCH)
            CHECK(result==XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,"dedicated normal and error successors"));
        else
            CHECK(result==XR_LIR_OK);
        xr_lir_module_destroy(module);
    }
}

static void cleanup_requires_a_registered_exit(void) {
    enum { EXACT, SKIPPED, FORGED_CAPTURE, WRONG_OWNER, PANIC_BEFORE_EXIT, CASE_COUNT };
    for (unsigned mode = EXACT; mode < CASE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirFunction owner = test_function(module, "owner", NULL, 0, XR_LIR_UNIT), cleanup = {0};
        XrLirType scalar = XR_LIR_I64;
        XrLirFunctionSpec spec = {.name = "cleanup", .name_length = 7, .parameters = &scalar,
            .parameter_count = 1, .result = XR_LIR_UNIT, .cleanup_owner = owner.id};
        OK(xr_lir_declare_function(module, &spec, &cleanup));
        OK(xr_lir_define_function(module, cleanup));
        XrLirBlock body = test_block(module, cleanup, NULL, 0);
        OK(xr_lir_set_entry(module, cleanup, body));
        test_return(module, body, (XrLirValue){0});

        XrLirBlock registration = test_block(module, owner, NULL, 0);
        XrLirBlock active = test_block(module, owner, NULL, 0);
        OK(xr_lir_set_entry(module, owner, registration));
        XrLirValue capture = test_constant(module, registration, scalar, 17);
        XrLirValue saved = capture;
        if (mode == FORGED_CAPTURE) saved = test_constant(module, registration, scalar, 99);
        OK(xr_lir_internal_cleanup_block(module, registration, 0, cleanup.id, &capture, 1));
        test_branch(module, registration, active, NULL, 0);
        OK(xr_lir_internal_cleanup_block(module, active, cleanup.id, 0, NULL, 0));
        XrLirInstruction run = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT, .callee = cleanup,
            .operands = &saved, .operand_count = 1};
        if (mode == WRONG_OWNER) {
            XrLirFunction other = test_function(module, "other", NULL, 0, XR_LIR_UNIT);
            XrLirBlock outsider = test_block(module, other, NULL, 0);
            saved = test_constant(module, outsider, scalar, 17);
            CHECK(xr_lir_emit_effect(module, outsider, &run) == XR_LIR_VERIFY_ERROR);
        } else {
            if (mode == PANIC_BEFORE_EXIT) {
                XrLirValue zero = test_constant(module, active, scalar, 0), unused = {0};
                XrLirValue operands[] = {capture, zero};
                XrLirInstruction divide = {.op = XR_LIR_DIV, .type = scalar,
                    .operands = operands, .operand_count = 2,
                    .source = {"cleanup.xr", 10, 2, 1, 2, 7}};
                OK(xr_lir_emit_value(module, active, &divide, &unused));
            }
            if (mode != SKIPPED) OK(xr_lir_emit_effect(module, active, &run));
            test_return(module, active, (XrLirValue){0});
            XrLirDiagnostic diagnostic = {0};
            XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
            if (mode == EXACT || mode == PANIC_BEFORE_EXIT) {
                CHECK(status == XR_LIR_OK);
                XrLirModule *rebuilt = NULL;
                OK(xr_lir_rebuild(module, &rebuilt));
                OK(xr_lir_verify(rebuilt, NULL));
                xr_lir_module_destroy(rebuilt);
                XrLirModule *inlined = NULL;
                OK(xr_lir_inline(module, &inlined));
                XrLirFunction inlined_cleanup = {0};
                XrLirFunctionView view = {0};
                OK(xr_lir_function_at(inlined, cleanup.id - 1, &inlined_cleanup));
                OK(xr_lir_function_view(inlined, inlined_cleanup, &view));
                CHECK(view.cleanup_owner == owner.id);
                OK(xr_lir_verify(inlined, NULL));
                xr_lir_module_destroy(inlined);
            } else {
                CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "cleanup frontier"));
            }
        }
        xr_lir_module_destroy(module);
    }
}

static void cleanup_closes_its_forwarded_endpoint(void) {
    const XrLirType endpoints[] = {XR_LIR_SENDER_STRING, XR_LIR_SENDER_STRING};
    for (uint32_t selected = 0; selected < 2; ++selected) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction owner = test_function(m, "owner", endpoints, 2, XR_LIR_UNIT);
        XrLirFunction cleanup = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="close", .name_length=5,
            .parameters=endpoints, .parameter_count=1, .result=XR_LIR_UNIT, .cleanup_owner=owner.id}, &cleanup));
        OK(xr_lir_define_function(m, cleanup));
        XrLirBlock entry = test_block(m, owner, NULL, 0);
        XrLirBlock active = test_block(m, owner, endpoints, 2);
        XrLirBlock body = test_block(m, cleanup, NULL, 0);
        OK(xr_lir_set_entry(m, owner, entry));
        OK(xr_lir_set_entry(m, cleanup, body));
        XrLirValue owners[2], moved[2], endpoint;
        for (uint32_t p = 0; p < 2; ++p) {
            OK(xr_lir_function_parameter(m, owner, p, &endpoint));
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_VALUE_RETAIN,
                .type=endpoints[p], .operands=&endpoint, .operand_count=1}, &owners[p]));
            OK(xr_lir_block_parameter(m, active, p, &moved[p]));
        }
        OK(xr_lir_internal_cleanup_block(m, entry, 0, cleanup.id, owners, 1));
        test_branch(m, entry, active, owners, 2);
        OK(xr_lir_internal_cleanup_block(m, active, cleanup.id, 0, NULL, 0));
        OK(xr_lir_emit_effect(m, active, &(XrLirInstruction){.op=XR_LIR_CALL, .type=XR_LIR_UNIT,
            .callee=cleanup, .operands=&moved[selected], .operand_count=1}));
        for (uint32_t p = 0; p < 2; ++p)
            OK(xr_lir_emit_effect(m, active, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
                .type=XR_LIR_UNIT, .operands=&moved[p], .operand_count=1}));
        test_return(m, active, (XrLirValue){0});
        OK(xr_lir_function_parameter(m, cleanup, 0, &endpoint));
        OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_CHANNEL_CLOSE,
            .type=XR_LIR_UNIT, .operands=&endpoint, .operand_count=1}));
        test_return(m, body, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (selected) {
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "cleanup frontier"));
        } else {
            CHECK(status == XR_LIR_OK);
        }
        xr_lir_module_destroy(m);
    }
}

static void cleanup_proves_each_forwarded_owner(void) {
    const XrLirType types[] = {XR_LIR_STRING, XR_LIR_STRING, XR_LIR_I1};
    for (uint32_t swap = 0; swap < 2; ++swap) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction owner = test_function(m, "owner", types, 3, XR_LIR_UNIT);
        XrLirFunction cleanup = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="use", .name_length=3,
            .parameters=types, .parameter_count=1, .result=XR_LIR_UNIT, .cleanup_owner=owner.id}, &cleanup));
        OK(xr_lir_define_function(m, cleanup));
        XrLirBlock entry = test_block(m, owner, NULL, 0);
        XrLirBlock active = test_block(m, owner, types, 2);
        XrLirBlock join = test_block(m, owner, types, 2);
        XrLirBlock body = test_block(m, cleanup, NULL, 0);
        OK(xr_lir_set_entry(m, owner, entry));
        OK(xr_lir_set_entry(m, cleanup, body));
        XrLirValue owners[2], moved[2], joined[2], choose;
        OK(xr_lir_function_parameter(m, owner, 2, &choose));
        for (uint32_t p = 0; p < 2; ++p) {
            XrLirValue input;
            OK(xr_lir_function_parameter(m, owner, p, &input));
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_STRING_RETAIN,
                .type=XR_LIR_STRING, .operands=&input, .operand_count=1}, &owners[p]));
            OK(xr_lir_block_parameter(m, active, p, &moved[p]));
            OK(xr_lir_block_parameter(m, join, p, &joined[p]));
        }
        OK(xr_lir_internal_cleanup_block(m, entry, 0, cleanup.id, owners, 1));
        test_branch(m, entry, active, owners, 2);
        OK(xr_lir_internal_cleanup_block(m, active, cleanup.id, 0, NULL, 0));
        XrLirValue other[2] = {moved[swap], moved[1 - swap]};
        OK(xr_lir_set_terminator(m, active, &(XrLirInstruction){.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT,
            .operands=&choose, .operand_count=1, .edges={{join,moved,2}, {join,other,2}}, .edge_count=2}));
        OK(xr_lir_internal_cleanup_block(m, join, cleanup.id, 0, NULL, 0));
        OK(xr_lir_emit_effect(m, join, &(XrLirInstruction){.op=XR_LIR_CALL, .type=XR_LIR_UNIT,
            .callee=cleanup, .operands=joined, .operand_count=1}));
        for (uint32_t p = 0; p < 2; ++p)
            OK(xr_lir_emit_effect(m, join, &(XrLirInstruction){.op=XR_LIR_STRING_DROP,
                .type=XR_LIR_UNIT, .operands=&joined[p], .operand_count=1}));
        test_return(m, join, (XrLirValue){0});
        test_return(m, body, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (swap) CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "cleanup frontier"));
        else CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

static void cleanup_proves_transitive_calls(void) {
    enum { STRAIGHT_LINE, RECURSIVE, CHECKPOINT, MASKED_CHECKPOINT };
    for (unsigned mode = STRAIGHT_LINE; mode <= MASKED_CHECKPOINT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirFunction owner = test_function(module, "owner", NULL, 0, XR_LIR_UNIT);
        XrLirFunction helper, leaf;
        XrLirFunctionSpec spec = {.name="helper", .name_length=6, .result=XR_LIR_UNIT,
            .may_suspend=mode == CHECKPOINT};
        OK(xr_lir_declare_function(module, &spec, &helper));
        OK(xr_lir_define_function(module, helper));
        spec.name="leaf";
        spec.name_length=4;
        OK(xr_lir_declare_function(module, &spec, &leaf));
        OK(xr_lir_define_function(module, leaf));
        XrLirFunction cleanup = {0};
        OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name="cleanup", .name_length=7,
            .result=XR_LIR_UNIT, .cleanup_owner=owner.id}, &cleanup));
        OK(xr_lir_define_function(module, cleanup));
        XrLirBlock registration = test_block(module, owner, NULL, 0);
        XrLirBlock active = test_block(module, owner, NULL, 0);
        OK(xr_lir_set_entry(module, owner, registration));
        OK(xr_lir_internal_cleanup_block(module, registration, 0, cleanup.id, NULL, 0));
        test_branch(module, registration, active, NULL, 0);
        OK(xr_lir_internal_cleanup_block(module, active, cleanup.id, 0, NULL, 0));
        XrLirBlock cleanup_body = test_block(module, cleanup, NULL, 0);
        OK(xr_lir_set_entry(module, cleanup, cleanup_body));
        XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_UNIT, .callee=helper};
        OK(xr_lir_emit_effect(module, mode == MASKED_CHECKPOINT ? cleanup_body : active, &call));
        test_return(module, cleanup_body, (XrLirValue){0});
        call.callee = cleanup;
        OK(xr_lir_emit_effect(module, active, &call));
        test_return(module, active, (XrLirValue){0});

        XrLirBlock helper_body = test_block(module, helper, NULL, 0);
        OK(xr_lir_set_entry(module, helper, helper_body));
        call.callee = leaf;
        OK(xr_lir_emit_effect(module, helper_body, &call));
        test_return(module, helper_body, (XrLirValue){0});
        XrLirBlock leaf_body = test_block(module, leaf, NULL, 0);
        OK(xr_lir_set_entry(module, leaf, leaf_body));
        if (mode == RECURSIVE) {
            call.callee = helper;
            OK(xr_lir_emit_effect(module, leaf_body, &call));
        } else if (mode == CHECKPOINT || mode == MASKED_CHECKPOINT) {
            OK(xr_lir_emit_effect(module, leaf_body, &(XrLirInstruction){.op=XR_LIR_TASK_CHECK_CANCELLED,
                .type=XR_LIR_UNIT, .source={"test.xr", 7, 1, 1, 1, 2}}));
        }
        test_return(module, leaf_body, (XrLirValue){0});
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode != CHECKPOINT) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "synchronous function calls a suspending target"));
        xr_lir_module_destroy(module);
    }
}

static void synchronous_cleanup_rejects_yield(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirFunction owner = test_function(m, "owner", NULL, 0, XR_LIR_UNIT), cleanup = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="cleanup", .name_length=7,
        .result=XR_LIR_UNIT, .cleanup_owner=owner.id}, &cleanup));
    OK(xr_lir_define_function(m, cleanup));
    XrLirBlock body = test_block(m, cleanup, NULL, 0);
    OK(xr_lir_set_entry(m, cleanup, body));
    CHECK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_TASK_YIELD,
        .type=XR_LIR_UNIT}) == XR_LIR_VERIFY_ERROR);
    xr_lir_module_destroy(m);
}

static void cleanup_suffix_precedes_retirement(void) {
    enum { CLEAN, EARLY_DROP, RETURN_HELD, RETURN_ORIGINAL, EARLY_RETAIN };
    for (unsigned mode = CLEAN; mode <= EARLY_RETAIN; ++mode) {
        bool returning = mode >= RETURN_HELD;
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirFunction owner = test_function(module, "owner", NULL, 0, returning ? XR_LIR_STRING : XR_LIR_UNIT);
        XrLirFunction cleanup[2] = {{0}};
        const char *names[] = {"outer", "inner"};
        for (uint32_t n = 0; n < 2; ++n) {
            XrLirFunctionSpec spec = {.name = names[n], .name_length = 5, .result = XR_LIR_UNIT,
                .cleanup_owner = owner.id};
            OK(xr_lir_declare_function(module, &spec, &cleanup[n]));
            OK(xr_lir_define_function(module, cleanup[n]));
            XrLirBlock body = test_block(module, cleanup[n], NULL, 0);
            OK(xr_lir_set_entry(module, cleanup[n], body));
            test_return(module, body, (XrLirValue){0});
        }
        XrLirType string = XR_LIR_STRING;
        XrLirBlock outer = test_block(module, owner, NULL, 0);
        XrLirBlock inner = test_block(module, owner, &string, 1);
        XrLirBlock active = test_block(module, owner, &string, 1);
        OK(xr_lir_set_entry(module, owner, outer));
        XrLirLiteral literal = {0};
        OK(xr_lir_add_literal(module, (const uint8_t *)"owner", 5, &literal));
        XrLirValue value = {0};
        OK(xr_lir_emit_value(module, outer, &(XrLirInstruction){.op = XR_LIR_STRING_LITERAL,
            .type = string, .bits = literal.id}, &value));
        OK(xr_lir_internal_cleanup_block(module, outer, 0, cleanup[0].id, NULL, 0));
        test_branch(module, outer, inner, &value, 1);
        OK(xr_lir_block_parameter(module, inner, 0, &value));
        OK(xr_lir_internal_cleanup_block(module, inner, cleanup[0].id, cleanup[1].id, NULL, 0));
        test_branch(module, inner, active, &value, 1);
        OK(xr_lir_block_parameter(module, active, 0, &value));
        OK(xr_lir_internal_cleanup_block(module, active, cleanup[1].id, 0, NULL, 0));
        XrLirInstruction drop = {.op = XR_LIR_STRING_DROP, .type = XR_LIR_UNIT,
            .operands = &value, .operand_count = 1};
        XrLirInstruction run = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT, .callee = cleanup[1]};
        OK(xr_lir_emit_effect(module, active, &run));
        if (mode == EARLY_DROP) OK(xr_lir_emit_effect(module, active, &drop));
        XrLirValue held = {0};
        XrLirInstruction retain = {.op=XR_LIR_STRING_RETAIN, .type=string, .operands=&value, .operand_count=1};
        if (mode == EARLY_RETAIN) OK(xr_lir_emit_value(module, active, &retain, &held));
        run.callee = cleanup[0];
        OK(xr_lir_emit_effect(module, active, &run));
        if (returning && mode != EARLY_RETAIN) OK(xr_lir_emit_value(module, active, &retain, &held));
        if (mode == RETURN_ORIGINAL) drop.operands = &held;
        if (mode != EARLY_DROP) OK(xr_lir_emit_effect(module, active, &drop));
        test_return(module, active, mode == RETURN_ORIGINAL ? value : held);
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode == EARLY_DROP || mode == EARLY_RETAIN || mode == RETURN_ORIGINAL) {
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "cleanup frontier"));
        } else {
            CHECK(status == XR_LIR_OK);
        }
        xr_lir_module_destroy(module);
    }
}

static XrLirFunction pipe_call_target(XrLirModule *m, XrLirType *result) {
    static const char module[] = "stdlib-module-v1:module=3:sys:path=10:sys/sys.xr";
    const XrLirRecordIdentity identity = {.module=module, .module_length=sizeof(module)-1,
        .name="Pipe", .name_length=4, .exported=1};
    const XrLirRecordField fields[] = {
        {.name="_readHandle", .name_length=11, .type=XR_LIR_I64, .flags=XR_LIR_RECORD_MUTABLE},
        {.name="_writeHandle", .name_length=12, .type=XR_LIR_I64, .flags=XR_LIR_RECORD_MUTABLE},
    };
    XrLirType pipe = 0, pair = 0, ends = 0;
    OK(xr_lir_internal_named_class_type(m, &identity, fields, 2, 0, &pipe));
    OK(xr_lir_nullable_type(m, pipe, result));
    OK(xr_lir_tuple_i64_type(m, 2, &pair));
    OK(xr_lir_nullable_type(m, pair, &ends));
    XrLirFunction f = test_function(m, "Pipe_open", NULL, 0, *result);
    XrLirBlock entry = test_block(m, f, NULL, 0), yes = test_block(m, f, &pipe, 1);
    XrLirBlock no = test_block(m, f, &pipe, 1);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue invalid = test_constant(m, entry, XR_LIR_I64, UINT64_MAX);
    XrLirValue args[] = {invalid,invalid}, owner, endpoints, tag;
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CLASS_NEW,.type=pipe,
        .operands=args,.operand_count=2}, &owner));
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_HOST_PIPE_OPEN,.type=ends,
        .bits=XR_NATIVE_CALLABLE_SYS_PIPE_OPEN,.source={"sys.xr",6,243,20,243,20}}, &endpoints));
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_NULLABLE_IS_SOME,.type=XR_LIR_I1,
        .operands=&endpoints,.operand_count=1}, &tag));
    OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
        .operands=&tag,.operand_count=1,.edges={{yes,&owner,1},{no,&owner,1}},.edge_count=2}));
    XrLirValue unpacked, value;
    OK(xr_lir_block_parameter(m, yes, 0, &owner));
    OK(xr_lir_emit_value(m, yes, &(XrLirInstruction){.op=XR_LIR_NULLABLE_UNWRAP,.type=pair,
        .operands=&endpoints,.operand_count=1,.source={"sys.xr",6,245,23,245,23}}, &unpacked));
    for (uint32_t field = 0; field < 2; ++field) {
        OK(xr_lir_emit_value(m, yes, &(XrLirInstruction){.op=XR_LIR_RECORD_FIELD,.type=XR_LIR_I64,
            .operands=&unpacked,.operand_count=1,.bits=field}, &value));
        XrLirValue write[] = {owner,value};
        OK(xr_lir_emit_effect(m, yes, &(XrLirInstruction){.op=XR_LIR_CLASS_SCALAR_WRITE,.type=XR_LIR_UNIT,
            .operands=write,.operand_count=2,.bits=field}));
    }
    OK(xr_lir_emit_value(m, yes, &(XrLirInstruction){.op=XR_LIR_NULLABLE_SOME,.type=*result,
        .operands=&owner,.operand_count=1}, &value));
    OK(xr_lir_emit_effect(m, yes, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&owner,.operand_count=1}));
    test_return(m, yes, value);
    OK(xr_lir_block_parameter(m, no, 0, &owner));
    OK(xr_lir_emit_effect(m, no, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&owner,.operand_count=1}));
    OK(xr_lir_emit_value(m, no, &(XrLirInstruction){.op=XR_LIR_NULLABLE_NONE,.type=*result}, &value));
    test_return(m, no, value);
    return f;
}

static XrLirFunction pipe_ignores_open_result(XrLirModule *m, XrLirType result) {
    XrLirTypeView option;
    XrLirType pair = 0, endpoints = 0;
    OK(xr_lir_type_view(m, result, &option));
    OK(xr_lir_tuple_i64_type(m, 2, &pair));
    OK(xr_lir_nullable_type(m, pair, &endpoints));
    XrLirFunction f = test_function(m, "discarded_pipe", NULL, 0, result);
    XrLirBlock entry = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, entry));
    XrLirValue invalid = test_constant(m, entry, XR_LIR_I64, UINT64_MAX);
    XrLirValue fields[] = {invalid,invalid}, owner, ignored, none;
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CLASS_NEW,.type=option.element,
        .operands=fields,.operand_count=2}, &owner));
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_HOST_PIPE_OPEN,.type=endpoints,
        .bits=XR_NATIVE_CALLABLE_SYS_PIPE_OPEN,.source={"sys.xr",6,243,20,243,20}}, &ignored));
    OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&owner,.operand_count=1}));
    OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_NULLABLE_NONE,.type=result}, &none));
    test_return(m, entry, none);
    return f;
}

typedef struct PipeCallProbe {
    bool fail_open, fail_cleanup;
    unsigned provider_polls, cleanup_prints;
    XrtBillingOwner *billing;
} PipeCallProbe;

static bool pipe_call_current(void *context) {
    PipeCallProbe *probe = context;
    if (!probe->provider_polls++ && probe->fail_open) {
        XrtValueRoot *root = xrt_execution_resource_root(0);
        CHECK(xrt_native_values_prepare(root, &probe->billing) == XRT_MANAGED_OK);
        CHECK(xrt_billing_owner_retain(probe->billing));
        xrt_billing_owner_fail_after(probe->billing, 0);
    }
    return true;
}

static void pipe_call_cleanup_output(void *context, bool entering) {
    PipeCallProbe *probe = context;
    if (!entering) return;
    ++probe->cleanup_prints;
    if (probe->fail_cleanup) {
        for (uint32_t id = 1; ; ++id) {
            const XrtSourceLocation *site = xrt_execution_location(id);
            CHECK(site);
            if (site->line == 4 && site->column == 5) {
                xrt_fatal_static(xrt_exec_current(), 420, "cleanup failed", id);
            }
        }
    }
}

static void run_checked_pipe_call(XrLirModule *m, XrLirFunction caller) {
    XrRbcProgram *program = NULL;
    XrRbcCompileDiagnostic diagnostic = {0};
    XrRbcCompileStatus compiled = xr_rbc_compile(m, caller, &program, &diagnostic);
    if (compiled != XR_RBC_COMPILE_OK) fprintf(stderr, "%s\n", diagnostic.message);
    CHECK(compiled == XR_RBC_COMPILE_OK);
    for (unsigned mode = 0; mode < 4; ++mode) {
        /* A physical allocation failure exits before deferred work. Arm the
         * cleanup panic independently to prove that its callback still fires
         * on the normal edge and is bypassed on the fatal edge. */
        if (!mode && vm_death_name) continue;
        if (mode) {
            const char *report = mode == 3 ? "[Uncaught Panic] E0420: cleanup failed\n" :
                "XR_RUN_6002: value operation rejected (status 3) at sys.xr:243:20-243:20\n";
            if (!vm_death_enter_report("checked_pipe_call_preserves_its_failure", __LINE__, mode,
                "-", report, strlen(report), 1, "")) continue;
        }
        PipeCallProbe probe = {.fail_open=mode == 1 || mode == 2, .fail_cleanup=mode >= 2};
        XrtHostExecutionControl control = {.context=&probe, .current=pipe_call_current};
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
        xrt_stdout_set_guard(pipe_call_cleanup_output, &probe);
        XrRbcOutcome *outcome = xr_rbc_execution_run_controlled(execution, &control);
        xrt_stdout_set_guard(NULL, NULL);
        CHECK(probe.provider_polls >= 1 && probe.cleanup_prints == 1);
        CHECK(mode == 0 && xr_rbc_outcome_status(outcome) == XR_RBC_OK);
        CHECK(xr_rbc_execution_free(&execution) == XR_OS_IO_OK);
        xr_rbc_outcome_free(&outcome);
        if (probe.billing) xrt_billing_owner_drop(probe.billing);
    }
    xr_rbc_program_destroy(program);
}

static void fail_process_frame_after_print(void *context, bool entering) {
    if (entering) {
        ++*(unsigned *)context;
        return;
    }
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_execution_resource_root(0), &billing) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(billing, 0);
}

static void process_constructor_oom_source(void) {
    static const char sys[] = "stdlib-module-v1:module=3:sys:path=10:sys/sys.xr";
    for (uint32_t variant = 0; variant < 3; ++variant) {
        const char *report = variant ?
            "XR_RUN_6002: value operation rejected (status 3) at caller.xr:4:7-4:7\n" :
            "XR_RUN_6002: value operation rejected (status 3) at process.xr:12:5-12:9\n";
        if (!vm_death_enter_report(__func__, __LINE__, variant+1, "-", report, strlen(report), 1, "42\n"))
            continue;
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        const char *module = variant == 2 ? "fixture" : sys;
        XrLirRecordIdentity identity = {.module=module,.module_length=(uint32_t)strlen(module),
            .name="Process",.name_length=7,.exported=1};
        const XrLirType parameters[] = {XR_LIR_I64,XR_LIR_I1};
        const XrLirRecordField fields[] = {{.name="id",.name_length=2,.type=XR_LIR_I64},
            {.name="open",.name_length=4,.type=XR_LIR_I1}};
        const XrLirRecordField pair[] = {{.type=XR_LIR_I64},{.type=XR_LIR_I1}};
        XrLirType process, payload;
        OK(xr_lir_internal_named_class_type(m, &identity, fields, 2, 0, &process));
        OK(xr_lir_tuple_type(m, pair, 2, &payload));
        XrLirFunction make_fields = test_function(m, "fields", parameters, 2, payload);
        XrLirBlock fields_body = test_block(m, make_fields, NULL, 0);
        OK(xr_lir_set_entry(m, make_fields, fields_body));
        XrLirValue arguments[2], record, owner;
        for (uint32_t p = 0; p < 2; ++p) OK(xr_lir_function_parameter(m, make_fields, p, &arguments[p]));
        if (variant == 1)
            OK(xr_lir_emit_effect(m, fields_body, &(XrLirInstruction){.op=XR_LIR_PRINT,.type=XR_LIR_UNIT,
                .operands=arguments,.operand_count=1}));
        OK(xr_lir_emit_value(m, fields_body, &(XrLirInstruction){.op=XR_LIR_RECORD_NEW,.type=payload,
            .operands=arguments,.operand_count=2}, &record));
        test_return(m, fields_body, record);

        XrLirFunction construct = test_function(m, "init", parameters, 2, process);
        XrLirBlock body = test_block(m, construct, NULL, 0);
        OK(xr_lir_set_entry(m, construct, body));
        for (uint32_t p = 0; p < 2; ++p) OK(xr_lir_function_parameter(m, construct, p, &arguments[p]));
        OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_CALL,.type=payload,
            .callee=make_fields,.operands=arguments,.operand_count=2}, &record));
        for (uint32_t p = 0; p < 2; ++p)
            OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_RECORD_FIELD,.type=parameters[p],
                .bits=p,.operands=&record,.operand_count=1}, &arguments[p]));
        OK(xr_lir_emit_value(m, body, &(XrLirInstruction){.op=XR_LIR_CLASS_NEW,.type=process,
            .operands=arguments,.operand_count=2,.source={"process.xr",10,12,5,12,9}}, &owner));
        test_return(m, body, owner);

        XrLirFunction caller = test_function(m, "caller", NULL, 0, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, caller, NULL, 0);
        OK(xr_lir_set_entry(m, caller, entry));
        arguments[0] = test_constant(m, entry, XR_LIR_I64, 42);
        arguments[1] = test_constant(m, entry, XR_LIR_I1, 1);
        OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_PRINT,.type=XR_LIR_UNIT,
            .operands=arguments,.operand_count=1}));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CALL,.type=process,
            .callee=construct,.operands=arguments,.operand_count=2,.source={"caller.xr",9,4,7,4,7}}, &owner));
        OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
            .operands=&owner,.operand_count=1}));
        test_return(m, entry, (XrLirValue){0});
        OK(xr_lir_module_finish(m, NULL));

        XrRbcProgram *program = NULL;
        XrRbcExecution *execution = NULL;
        CHECK(xr_rbc_compile(m, caller, &program, NULL) == XR_RBC_COMPILE_OK);
        CHECK(xr_rbc_program_prepare(program, NULL, 0, &execution) == XR_RBC_OK);
        unsigned prints = 0;
        xrt_stdout_set_guard(fail_process_frame_after_print, &prints);
        (void)xr_rbc_execution_run_controlled(execution, NULL);
        exit(2);
    }
}

static void checked_pipe_call_preserves_its_failure(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType result = 0, witness = XR_LIR_U64;
    XrLirFunction wrapper = pipe_call_target(m, &result);
    XrLirFunction ignored = pipe_ignores_open_result(m, result);
    XrLirFunction caller = test_function(m, "caller", NULL, 0, XR_LIR_UNIT), cleanup = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="cleanup",.name_length=7,
        .result=XR_LIR_UNIT,.cleanup_owner=caller.id}, &cleanup));
    OK(xr_lir_define_function(m, cleanup));
    XrLirBlock body = test_block(m, cleanup, NULL, 0);
    OK(xr_lir_set_entry(m, cleanup, body));
    XrLirValue marker = test_constant(m, body, XR_LIR_I64, 41);
    OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_PRINT,.type=XR_LIR_UNIT,
        .operands=&marker, .operand_count=1,.source={"probe.xr",8,4,5,4,15}}));
    test_return(m, body, (XrLirValue){0});
    XrLirBlock entry = test_block(m, caller, NULL, 0), active = test_block(m, caller, NULL, 0);
    XrLirBlock normal = test_block(m, caller, &result, 1), failed = test_block(m, caller, &witness, 1);
    OK(xr_lir_set_entry(m, caller, entry));
    OK(xr_lir_internal_cleanup_block(m, entry, 0, cleanup.id, NULL, 0));
    test_branch(m, entry, active, NULL, 0);
    OK(xr_lir_internal_cleanup_block(m, active, cleanup.id, 0, NULL, 0));
    OK(xr_lir_internal_cleanup_block(m, normal, cleanup.id, 0, NULL, 0));
    OK(xr_lir_internal_cleanup_block(m, failed, cleanup.id, 0, NULL, 0));
    XrLirValue unrelated = test_constant(m, active, witness, 1), value, fault;
    XrLirSource site = {"probe.xr",8,3,9,3,20};
    OK(xr_lir_set_terminator(m, active, &(XrLirInstruction){.op=XR_LIR_CHECKED_PIPE_CALL,.type=result,
        .callee=wrapper,.edges={{.target=normal},{.target=failed}},.edge_count=2,.source=site}));
    XrLirInstruction clean = {.op=XR_LIR_CALL,.type=XR_LIR_UNIT,.callee=cleanup};
    OK(xr_lir_block_parameter(m, normal, 0, &value));
    OK(xr_lir_emit_effect(m, normal, &clean));
    OK(xr_lir_emit_effect(m, normal, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&value,.operand_count=1}));
    test_return(m, normal, (XrLirValue){0});
    OK(xr_lir_block_parameter(m, failed, 0, &fault));
    OK(xr_lir_emit_effect(m, failed, &clean));
    OK(xr_lir_set_terminator(m, failed, &(XrLirInstruction){.op=XR_LIR_MANAGED_FAILURE,.type=XR_LIR_UNIT,
        .operands=&fault,.operand_count=1,.bits=XR_LIR_MANAGED_PIPE_CALL,.source=site}));
    XrLirDiagnostic diagnostic = {0};
    XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
    if (status != XR_LIR_OK)
        fprintf(stderr, "checked Pipe call at %u/%u/%u: %s\n", diagnostic.function, diagnostic.block,
            diagnostic.instruction, diagnostic.message);
    CHECK(status == XR_LIR_OK);
    run_checked_pipe_call(m, caller);

    XrLirInstructionView *raise = &m->functions[caller.id-1].blocks[failed.id-1].instructions[1].view;
    XrLirInstructionView saved = *raise;
    /* Raw register bytecode also has failure modes with no LIR predecessor. */
    const uint32_t bytecode_modes[] = {XR_LIR_MANAGED_SHIFT, XR_LIR_MANAGED_DIRECT};
    CHECK(xr_lir_internal_instruction_check(m, caller.id, &saved, NULL) == XR_LIR_OK);
    for (size_t n = 0; n < sizeof(bytecode_modes) / sizeof(bytecode_modes[0]); ++n) {
        XrLirInstructionView rejected = saved;
        rejected.bits = bytecode_modes[n];
        CHECK(xr_lir_internal_instruction_check(m, caller.id, &rejected, NULL) == XR_LIR_VERIFY_ERROR);
    }
    raise->bits = XR_LIR_MANAGED_PIPE_ROOT;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    *raise = saved;
    raise->operands = &unrelated.id;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    *raise = saved;
    ++raise->source.line;
    ++raise->source.end_line;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    *raise = saved;
    XrLirInstructionView *call = &m->functions[caller.id-1].blocks[active.id-1].instructions[1].view;
    call->callee = UINT32_MAX;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    call->callee = ignored.id;
    CHECK(xr_lir_verify(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
        strstr(diagnostic.message, "must return its provider endpoints"));
    call->callee = wrapper.id;
    XrLirInstructionView *read = &m->functions[wrapper.id-1].blocks[1].instructions[1].view;
    CHECK(read->op == XR_LIR_RECORD_FIELD && !read->bits);
    read->bits = 1;
    CHECK(xr_lir_verify(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
        strstr(diagnostic.message, "must return its provider endpoints"));
    read->bits = 0;
    XrLirBlockData *landing = &m->functions[caller.id-1].blocks[failed.id-1];
    XrLirInstructionData run = landing->instructions[0];
    landing->instructions[0].view = saved;
    --landing->instruction_count;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    landing->instructions[0] = run;
    ++landing->instruction_count;
    XrLirInstructionView *provider = &m->functions[wrapper.id-1].blocks[0].instructions[2].view;
    CHECK(provider->op == XR_LIR_HOST_PIPE_OPEN);
    saved = *provider;
    provider->op = XR_LIR_NULLABLE_NONE;
    provider->bits = 0;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    *provider = saved;
    OK(xr_lir_verify(m, NULL));
    XrLirModule *copy = NULL;
    OK(xr_lir_rebuild(m, &copy));
    OK(xr_lir_verify(copy, NULL));
    xr_lir_module_destroy(copy);
    copy = NULL;
    OK(xr_lir_inline(m, &copy));
    OK(xr_lir_verify(copy, NULL));
    xr_lir_module_destroy(copy);
    xr_lir_module_destroy(m);
}

static void suspension_landing_requires_the_original_failure(bool sleep) {
    enum { EXACT, REVERSED, SKIPPED_CLEANUP, EXTRA_EFFECT, WRONG_LOCATION, WRONG_OPERATION };
    for (unsigned fault = EXACT; fault <= WRONG_OPERATION; ++fault) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType types[] = {XR_LIR_SENDER_STRING, XR_LIR_STRING};
        if (sleep) types[0]=XR_LIR_I64;
        XrLirFunction owner = test_function(m,"wait",types,sleep ? 1 : 2,XR_LIR_UNIT), cleanup = {0};
        XrLirFunctionSpec spec = {.name="cleanup",.name_length=7,.result=XR_LIR_UNIT,.cleanup_owner=owner.id};
        OK(xr_lir_declare_function(m,&spec,&cleanup));
        OK(xr_lir_define_function(m,cleanup));
        XrLirBlock body = test_block(m,cleanup,NULL,0);
        OK(xr_lir_set_entry(m,cleanup,body));
        test_return(m,body,(XrLirValue){0});

        XrLirBlock entry = test_block(m,owner,NULL,0), check = test_block(m,owner,NULL,0);
        XrLirBlock failed = test_block(m,owner,NULL,0), normal = test_block(m,owner,NULL,0);
        OK(xr_lir_set_entry(m,owner,entry));
        OK(xr_lir_internal_cleanup_block(m,entry,0,cleanup.id,NULL,0));
        test_branch(m,entry,check,NULL,0);
        OK(xr_lir_internal_cleanup_block(m,check,cleanup.id,0,NULL,0));
        OK(xr_lir_internal_cleanup_block(m,failed,cleanup.id,0,NULL,0));
        OK(xr_lir_internal_cleanup_block(m,normal,cleanup.id,0,NULL,0));
        XrLirValue args[2], pending = {0};
        OK(xr_lir_function_parameter(m,owner,0,&args[0]));
        if (!sleep) OK(xr_lir_function_parameter(m,owner,1,&args[1]));
        XrLirSource site = {.path="send.xr",.path_length=7,.line=2,.column=3,.end_line=2,.end_column=3};
        XrLirInstruction guard = {.op=sleep ? XR_LIR_SLEEP_GUARD : XR_LIR_CHANNEL_SEND_GUARD,.type=XR_LIR_I1,
            .operands=args,.operand_count=sleep ? 1u : 2u,.source=site};
        OK(xr_lir_emit_value(m,check,&guard,&pending));
        XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&pending,.operand_count=1,
            .edges={{.target=fault == REVERSED ? normal : failed},{.target=fault == REVERSED ? failed : normal}},
            .edge_count=2,.source=site};
        OK(xr_lir_set_terminator(m,check,&branch));
        XrLirInstruction call = {.op=XR_LIR_CALL,.callee=cleanup,.type=XR_LIR_UNIT};
        OK(xr_lir_emit_effect(m,normal,&call));
        test_return(m,normal,(XrLirValue){0});
        if (fault == EXTRA_EFFECT) (void)test_constant(m,failed,XR_LIR_I64,17);
        if (fault != SKIPPED_CLEANUP) OK(xr_lir_emit_effect(m,failed,&call));
        if (fault == WRONG_LOCATION) {
            ++site.line;
            ++site.end_line;
        }
        XrLirInstruction raise = {.op=(sleep != (fault==WRONG_OPERATION)) ? XR_LIR_SLEEP_RAISE : XR_LIR_CHANNEL_SEND_RAISE,.type=XR_LIR_UNIT,.source=site};
        OK(xr_lir_set_terminator(m,failed,&raise));
        XrLirDiagnostic diagnostic = {0};
        CHECK(xr_lir_module_finish(m,&diagnostic) == (fault == EXACT ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        xr_lir_module_destroy(m);
    }
}

static void cleanup_invoke_checks_the_complete_callee(void) {
    enum { EXACT, DIVIDE_IN_CALLEE, EFFECT_ON_FAILURE, CATCH, REPLACED_CATCH, REPEATED_CATCH_ERROR, MODE_COUNT };
    for (unsigned mode = EXACT; mode < MODE_COUNT; ++mode) {
        bool catches = mode >= CATCH;
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType error = try_error_type(module, "Failure"), scalar = XR_LIR_I64;
        XrLirFunction leaf = {0}, owner = {0}, cleanup = {0};
        XrLirFunctionSpec typed = {.name = "leaf", .name_length = 4, .result = scalar, .error = error};
        OK(xr_lir_declare_function(module, &typed, &leaf));
        OK(xr_lir_define_function(module, leaf));
        XrLirBlock body = test_block(module, leaf, NULL, 0);
        OK(xr_lir_set_entry(module, leaf, body));
        XrLirValue result = test_constant(module, body, scalar, 17);
        if (mode == DIVIDE_IN_CALLEE) {
            XrLirValue args[] = {result, test_constant(module, body, scalar, 0)};
            OK(xr_lir_emit_value(module, body, &(XrLirInstruction){.op = XR_LIR_DIV, .type = scalar,
                .operands = args, .operand_count = 2, .source = {"cleanup.xr", 10, 2, 1, 2, 7}}, &result));
        }
        test_return(module, body, result);
        typed.name = "owner";
        typed.name_length = 5;
        if (catches) typed.error = 0;
        OK(xr_lir_declare_function(module, &typed, &owner));
        OK(xr_lir_define_function(module, owner));
        OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name = "cleanup", .name_length = 7,
            .result = XR_LIR_UNIT, .cleanup_owner = owner.id}, &cleanup));
        OK(xr_lir_define_function(module, cleanup));
        body = test_block(module, cleanup, NULL, 0);
        OK(xr_lir_set_entry(module, cleanup, body));
        test_return(module, body, (XrLirValue){0});

        XrLirBlock registration = test_block(module, owner, NULL, 0);
        XrLirBlock call = test_block(module, owner, NULL, 0);
        XrLirBlock normal = test_block(module, owner, &scalar, 1);
        XrLirBlock failed = test_block(module, owner, &error, 1);
        XrLirBlock handler = {0};
        XrLirValue other = {0};
        XrLirType handler_types[] = {error, error};
        if (catches) handler = test_block(module, owner, handler_types, mode == REPEATED_CATCH_ERROR ? 2 : 1);
        OK(xr_lir_set_entry(module, owner, registration));
        if (mode == REPLACED_CATCH)
            OK(xr_lir_emit_value(module, registration, &(XrLirInstruction){
                .op = XR_LIR_SUM_NEW, .type = error}, &other));
        OK(xr_lir_internal_cleanup_block(module, registration, 0, cleanup.id, NULL, 0));
        test_branch(module, registration, call, NULL, 0);
        OK(xr_lir_internal_cleanup_block(module, call, cleanup.id, 0, NULL, 0));
        OK(xr_lir_set_terminator(module, call, &(XrLirInstruction){.op = XR_LIR_INVOKE, .type = scalar,
            .callee = leaf, .edges = {{.target = normal}, {.target = failed}}, .edge_count = 2}));
        XrLirBlock exits[] = {normal, failed};
        for (uint32_t e = 0; e < 2; ++e) {
            OK(xr_lir_internal_cleanup_block(module, exits[e], cleanup.id, 0, NULL, 0));
            if (e && mode == EFFECT_ON_FAILURE) {
                XrLirValue extra = test_constant(module, failed, scalar, 42);
                OK(xr_lir_emit_effect(module, failed, &(XrLirInstruction){.op = XR_LIR_PRINT,
                    .type = XR_LIR_UNIT, .operands = &extra, .operand_count = 1}));
            }
            OK(xr_lir_emit_effect(module, exits[e], &(XrLirInstruction){.op = XR_LIR_CALL,
                .type = XR_LIR_UNIT, .callee = cleanup}));
            OK(xr_lir_block_parameter(module, exits[e], 0, &result));
            if (e && catches) {
                XrLirValue received[] = {mode == REPLACED_CATCH ? other : result, result};
                test_branch(module, exits[e], handler, received, mode == REPEATED_CATCH_ERROR ? 2 : 1);
                continue;
            }
            OK(xr_lir_set_terminator(module, exits[e], &(XrLirInstruction){
                .op = e ? XR_LIR_RETURN_ERROR : XR_LIR_RET, .type = XR_LIR_UNIT,
                .operands = &result, .operand_count = 1}));
        }
        if (catches) test_return(module, handler, test_constant(module, handler, scalar, 23));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode == EFFECT_ON_FAILURE || mode == REPEATED_CATCH_ERROR)
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "cleanup frontier"));
        else if (mode == REPLACED_CATCH)
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "dedicated normal and error successors"));
        else CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(module);
    }
}

/* A callee under an active cleanup may divide only by a proved nonzero
 * divisor: a nonzero constant, or a value that the division's sole entry edge
 * has tested against zero. */
static void cleanup_invoke_accepts_a_guarded_divisor(void) {
    enum { EQ_FALSE_EDGE, NE_TRUE_EDGE, CONSTANT, EQ_TRUE_EDGE, MERGED, MODE_COUNT };
    for (unsigned mode = EQ_FALSE_EDGE; mode < MODE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType error = try_error_type(module, "Failure"), scalar = XR_LIR_I64;
        XrLirType pair[] = {scalar, scalar};
        XrLirFunction leaf = {0}, owner = {0}, cleanup = {0};
        XrLirFunctionSpec typed = {.name = "leaf", .name_length = 4, .parameters = pair, .parameter_count = 2,
            .result = scalar, .error = error};
        OK(xr_lir_declare_function(module, &typed, &leaf));
        OK(xr_lir_define_function(module, leaf));
        XrLirBlock entry = test_block(module, leaf, NULL, 0);
        XrLirBlock zero = test_block(module, leaf, NULL, 0);
        XrLirBlock divide = test_block(module, leaf, NULL, 0);
        OK(xr_lir_set_entry(module, leaf, entry));
        XrLirValue a = {0}, b = {0};
        OK(xr_lir_function_parameter(module, leaf, 0, &a));
        OK(xr_lir_function_parameter(module, leaf, 1, &b));
        XrLirValue nothing = test_constant(module, entry, scalar, 0);
        XrLirValue test = test_binary(module, entry, XR_LIR_ICMP, b, nothing,
            mode == NE_TRUE_EDGE ? XR_LIR_NE : XR_LIR_EQ);
        bool divide_on_true = mode == NE_TRUE_EDGE || mode == CONSTANT || mode == EQ_TRUE_EDGE;
        OK(xr_lir_set_terminator(module, entry, &(XrLirInstruction){.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT,
            .operands = &test, .operand_count = 1, .edge_count = 2,
            .edges = {{.target = divide_on_true ? divide : zero}, {.target = divide_on_true ? zero : divide}}}));
        if (mode == MERGED) test_branch(module, zero, divide, NULL, 0);
        else test_return(module, zero, test_constant(module, zero, scalar, 0));
        XrLirValue divisor = mode == CONSTANT ? test_constant(module, divide, scalar, 3) : b;
        test_return(module, divide, test_binary(module, divide, XR_LIR_DIV, a, divisor, XR_LIR_PREDICATE_NONE));

        typed = (XrLirFunctionSpec){.name = "owner", .name_length = 5, .result = scalar, .error = error};
        OK(xr_lir_declare_function(module, &typed, &owner));
        OK(xr_lir_define_function(module, owner));
        OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name = "cleanup", .name_length = 7,
            .result = XR_LIR_UNIT, .cleanup_owner = owner.id}, &cleanup));
        OK(xr_lir_define_function(module, cleanup));
        XrLirBlock body = test_block(module, cleanup, NULL, 0);
        OK(xr_lir_set_entry(module, cleanup, body));
        test_return(module, body, (XrLirValue){0});
        XrLirBlock registration = test_block(module, owner, NULL, 0);
        XrLirBlock call = test_block(module, owner, NULL, 0);
        XrLirBlock normal = test_block(module, owner, &scalar, 1);
        XrLirBlock failed = test_block(module, owner, &error, 1);
        OK(xr_lir_set_entry(module, owner, registration));
        OK(xr_lir_internal_cleanup_block(module, registration, 0, cleanup.id, NULL, 0));
        test_branch(module, registration, call, NULL, 0);
        OK(xr_lir_internal_cleanup_block(module, call, cleanup.id, 0, NULL, 0));
        XrLirValue arguments[2] = {test_constant(module, call, scalar, 10), {0}};
        arguments[1] = test_constant(module, call, scalar, 2);
        OK(xr_lir_set_terminator(module, call, &(XrLirInstruction){.op = XR_LIR_INVOKE, .type = scalar,
            .callee = leaf, .operands = arguments, .operand_count = 2,
            .edges = {{.target = normal}, {.target = failed}}, .edge_count = 2}));
        XrLirBlock exits[] = {normal, failed};
        for (uint32_t e = 0; e < 2; ++e) {
            XrLirValue received = {0};
            OK(xr_lir_internal_cleanup_block(module, exits[e], cleanup.id, 0, NULL, 0));
            OK(xr_lir_emit_effect(module, exits[e], &(XrLirInstruction){.op = XR_LIR_CALL,
                .type = XR_LIR_UNIT, .callee = cleanup}));
            OK(xr_lir_block_parameter(module, exits[e], 0, &received));
            OK(xr_lir_set_terminator(module, exits[e], &(XrLirInstruction){
                .op = e ? XR_LIR_RETURN_ERROR : XR_LIR_RET, .type = XR_LIR_UNIT,
                .operands = &received, .operand_count = 1}));
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(module);
    }
}

static XrLirBlock directory_status_edge(XrLirModule *m, XrLirFunction f, XrLirBlock from, bool escalate) {
    XrLirType type = XR_LIR_U8;
    XrLirBlock normal = test_block(m, f, NULL, 0), failure = test_block(m, f, &type, 1);
    XrLirValue status, delivered;
    OK(xr_lir_emit_value(m, from, &(XrLirInstruction){.op=XR_LIR_FAIL_STATUS,.type=type}, &status));
    OK(xr_lir_set_terminator(m, from, &(XrLirInstruction){.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,
        .operands=&status,.operand_count=1,.edges={{normal,NULL,0},{failure,NULL,0}},.edge_count=2}));
    OK(xr_lir_block_parameter(m, failure, 0, &delivered));
    if (escalate) {
        XrLirValue received[] = {test_constant(m, failure, type, 0), delivered};
        OK(xr_lir_emit_value(m, failure, &(XrLirInstruction){.op=XR_LIR_FAIL_DOUBLE,.type=type,
            .operands=received,.operand_count=2}, &delivered));
    }
    OK(xr_lir_set_terminator(m, failure, &(XrLirInstruction){.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,
        .operands=&delivered,.operand_count=1}));
    return normal;
}

static void directory_requires_masked_close_and_poll(void) {
    enum { EXACT, OMITTED_POLL, UNLANDED_POLL, SPURIOUS_CLOSE_EDGE, OTHER_TOKEN, CASE_COUNT };
    for (unsigned mode = EXACT; mode < CASE_COUNT; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType scalar = XR_LIR_I64;
        XrLirFunction owner, cleanup;
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="owner",.name_length=5,
            .result=XR_LIR_UNIT,.may_suspend=true}, &owner));
        OK(xr_lir_define_function(m, owner));
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="close",.name_length=5,
            .parameters=&scalar,.parameter_count=1,.result=XR_LIR_UNIT,.cleanup_owner=owner.id,
            .may_suspend=false}, &cleanup));
        OK(xr_lir_define_function(m, cleanup));
        XrLirBlock body = test_block(m, cleanup, NULL, 0);
        OK(xr_lir_set_entry(m, cleanup, body));
        XrLirValue token;
        OK(xr_lir_function_parameter(m, cleanup, 0, &token));
        if (mode == OTHER_TOKEN) token = test_constant(m, body, scalar, 12);
        OK(xr_lir_emit_effect(m, body, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE,
            .type=XR_LIR_UNIT,.operands=&token,.operand_count=1,.source={"cleanup.xr",10,3,9,3,9}}));
        if (mode == SPURIOUS_CLOSE_EDGE) body = directory_status_edge(m, cleanup, body, false);
        test_return(m, body, (XrLirValue){0});
        XrLirBlock entry = test_block(m, owner, NULL, 0), active = test_block(m, owner, NULL, 0);
        OK(xr_lir_set_entry(m, owner, entry));
        XrLirValue capture = test_constant(m, entry, scalar, 17);
        OK(xr_lir_internal_cleanup_block(m, entry, 0, cleanup.id, &capture, 1));
        test_branch(m, entry, active, NULL, 0);
        OK(xr_lir_internal_cleanup_block(m, active, cleanup.id, 0, NULL, 0));
        OK(xr_lir_emit_effect(m, active, &(XrLirInstruction){.op=XR_LIR_CALL,
            .type=XR_LIR_UNIT,.callee=cleanup,.operands=&capture,.operand_count=1}));
        XrLirBlock done = active;
        if (mode != OMITTED_POLL) {
            OK(xr_lir_emit_effect(m, done, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_CLEANUP_POLL,
                .type=XR_LIR_UNIT,.source={"cleanup.xr",10,5,5,5,5}}));
            if (mode != UNLANDED_POLL) done = directory_status_edge(m, owner, done, true);
        }
        test_return(m, done, (XrLirValue){0});
        XrLirDiagnostic d = {0};
        XrLirStatus status = xr_lir_module_finish(m, &d);
        if (status != (mode == EXACT ? XR_LIR_OK : XR_LIR_VERIFY_ERROR))
            fprintf(stderr, "directory mode %u: %d %s\n", mode, (int)status, d.message);
        CHECK(status == (mode == EXACT ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        xr_lir_module_destroy(m);
    }
}

static void directory_cleanup_requires_a_complete_exit(void) {
    enum { EXACT, OMITTED_POLL, EARLY_POLL, OTHER_TOKEN, MANAGED_EDGE, CASE_COUNT };
    for (unsigned mode = EXACT; mode < CASE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType scalar = XR_LIR_I64;
        XrLirFunction owner = test_function(module, "owner", NULL, 0, XR_LIR_UNIT), cleanup = {0};
        XrLirFunctionSpec spec = {.name="close", .name_length=5, .parameters=&scalar,
            .parameter_count=1, .result=XR_LIR_UNIT, .cleanup_owner=owner.id};
        OK(xr_lir_declare_function(module, &spec, &cleanup));
        OK(xr_lir_define_function(module, cleanup));
        XrLirBlock body = test_block(module, cleanup, NULL, 0);
        OK(xr_lir_set_entry(module, cleanup, body));
        XrLirValue token = {0};
        OK(xr_lir_function_parameter(module, cleanup, 0, &token));
        if (mode == OTHER_TOKEN) token = test_constant(module, body, scalar, 15);
        XrLirInstruction close = {.op=XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE, .type=XR_LIR_UNIT,
            .operands=&token, .operand_count=1, .source={"cleanup.xr", 10, 3, 9, 3, 9}};
        OK(xr_lir_emit_effect(module, body, &close));
        test_return(module, body, (XrLirValue){0});

        XrLirBlock registration = test_block(module, owner, NULL, 0);
        XrLirType string = XR_LIR_STRING;
        bool managed = mode == MANAGED_EDGE;
        XrLirBlock active = test_block(module, owner, managed ? &string : NULL, managed);
        OK(xr_lir_set_entry(module, owner, registration));
        XrLirValue capture = test_constant(module, registration, scalar, 17);
        OK(xr_lir_internal_cleanup_block(module, registration, 0, cleanup.id, &capture, 1));
        XrLirValue live = {0};
        if (managed) {
            XrLirLiteral literal = {0};
            OK(xr_lir_add_literal(module, "held", 4, &literal));
            XrLirInstruction construct = {.op=XR_LIR_STRING_LITERAL, .type=string, .bits=literal.id};
            OK(xr_lir_emit_value(module, registration, &construct, &live));
        }
        test_branch(module, registration, active, managed ? &live : NULL, managed);
        OK(xr_lir_internal_cleanup_block(module, active, cleanup.id, 0, NULL, 0));
        XrLirInstruction run = {.op=XR_LIR_CALL, .type=XR_LIR_UNIT, .callee=cleanup,
            .operands=&capture, .operand_count=1};
        XrLirInstruction poll = {.op=XR_LIR_HOST_DIRECTORY_CLEANUP_POLL, .type=XR_LIR_UNIT,
            .source={"cleanup.xr", 10, 5, 5, 5, 5}};
        if (mode == EARLY_POLL) OK(xr_lir_emit_effect(module, active, &poll));
        OK(xr_lir_emit_effect(module, active, &run));
        if (mode != EARLY_POLL && mode != OMITTED_POLL) OK(xr_lir_emit_effect(module, active, &poll));
        if (managed) {
            XrLirBlock next = test_block(module, owner, &string, 1);
            OK(xr_lir_block_parameter(module, active, 0, &live));
            test_branch(module, active, next, &live, 1);
            OK(xr_lir_block_parameter(module, next, 0, &live));
            XrLirInstruction drop = {.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
                .operands=&live, .operand_count=1};
            OK(xr_lir_emit_effect(module, next, &drop));
            test_return(module, next, (XrLirValue){0});
        } else test_return(module, active, (XrLirValue){0});
        CHECK(xr_lir_module_finish(module, NULL) == (mode == EXACT ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
        xr_lir_module_destroy(module);
    }
}

static void directory_next_requires_exact_successors(void) {
    enum { COMPLETE, NO_FRAME, WRONG_SOURCE, WRONG_CAPTURE, WRONG_PRIMARY, LOOP,
        LOOP_NOT_RETIRED, LOOP_EXIT_WRONG_SOURCE, LOOP_SECOND_NEXT, LOOP_RETIRED_CELL, LOOP_LIVE_CELL,
        LOOP_CELL_CLEANUP, LOOP_CELL_DOUBLE_DROP, LOOP_NAME, LOOP_NAME_ON_EOF };
    const XrLirSource read = {"cleanup.xr", 10, 8, 12, 8, 12};
    const XrLirSource close = {"cleanup.xr", 10, 5, 9, 5, 9};
    const XrLirSource returned = {"cleanup.xr", 10, 8, 5, 8, 25};
    for (unsigned fault = COMPLETE; fault <= LOOP_NAME_ON_EOF; ++fault) {
        bool loop = fault >= LOOP;
        bool live_cell = fault == LOOP_LIVE_CELL || fault == LOOP_CELL_CLEANUP || fault == LOOP_CELL_DOUBLE_DROP;
        bool cell_test = fault == LOOP_RETIRED_CELL || live_cell;
        XrLirModule *m = NULL;
        if (cell_test) OK(xr_lir_array_module_create(NULL, &m));
        else OK(xr_lir_module_create(NULL, &m));
        XrLirType optional = XR_LIR_TYPE_INVALID, scalar = XR_LIR_I64, status = XR_LIR_U64;
        OK(xr_lir_nullable_type(m, XR_LIR_STRING, &optional));
        XrLirFunction owner = test_function(m, "owner", NULL, 0, loop ? scalar : optional), callback = {0};
        OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="callback",.name_length=8,
            .parameters=&scalar,.parameter_count=1,.result=XR_LIR_UNIT,.cleanup_owner=owner.id}, &callback));
        OK(xr_lir_define_function(m, callback));
        XrLirBlock callback_body = test_block(m, callback, NULL, 0);
        OK(xr_lir_set_entry(m, callback, callback_body));
        XrLirValue formal = {0};
        OK(xr_lir_function_parameter(m, callback, 0, &formal));
        OK(xr_lir_emit_effect(m, callback_body, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE,
            .type=XR_LIR_UNIT,.operands=&formal,.operand_count=1,.source=close}));
        test_return(m, callback_body, (XrLirValue){0});

        XrLirBlock entry = test_block(m, owner, NULL, 0), active = test_block(m, owner, NULL, 0);
        XrLirBlock normal = test_block(m, owner, &optional, 1), failure = test_block(m, owner, &status, 1);
        OK(xr_lir_set_entry(m, owner, entry));
        if (fault != NO_FRAME)
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_FRAME,
                .type=XR_LIR_UNIT,.source=read}));
        XrLirValue capture = {0}, wrong = {0};
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CONST,.type=scalar,.bits=1}, &capture));
        OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CONST,.type=scalar,.bits=2}, &wrong));
        XrLirValue cell = {0};
        XrLirInstruction drop = {.op=XR_LIR_ARRAY_CELL_DROP,.type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
        if (cell_test) {
            uint32_t intrinsic = 0;
            XrLirValue array = {0};
            OK(xr_lir_array_operation(m, XR_LIR_STRING, XR_LIR_ARRAY_OP_NEW, &intrinsic));
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CALL_INTRINSIC,
                .type=XR_LIR_ARRAY,.intrinsic=intrinsic}, &array));
            OK(xr_lir_emit_value(m, entry, &(XrLirInstruction){.op=XR_LIR_CELL_NEW,
                .type=XR_LIR_ARRAY_CELL,.operands=&array,.operand_count=1}, &cell));
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_ARRAY_DROP,
                .type=XR_LIR_UNIT,.operands=&array,.operand_count=1}));
            if (fault == LOOP_RETIRED_CELL) OK(xr_lir_emit_effect(m, entry, &drop));
        }
        OK(xr_lir_internal_cleanup_block(m, entry, 0, callback.id, &capture, 1));
        OK(xr_lir_set_terminator(m, entry, &(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,
            .edge_count=1,.edges={{.target=active}}}));
        OK(xr_lir_internal_cleanup_block(m, active, callback.id, 0, NULL, 0));
        OK(xr_lir_set_terminator(m, active, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_NEXT_CHECKED,
            .type=optional,.operands=&capture,.operand_count=1,.edge_count=2,
            .edges={{.target=normal},{.target=failure}},.source=read}));
        XrLirValue success[2] = {{0}}, failed[2] = {{0}};
        OK(xr_lir_block_parameter(m, normal, 0, &success[0]));
        OK(xr_lir_block_parameter(m, failure, 0, &failed[0]));
        XrLirInstruction step = {.op=XR_LIR_HOST_DIRECTORY_CLOSE_CHECKED,.type=status,
            .operands=fault == WRONG_CAPTURE ? &wrong : &capture,.operand_count=1,
            .bits=callback.id,.source=fault == WRONG_SOURCE ? read : close};
        OK(xr_lir_emit_value(m, failure, &step, &failed[1]));
        if (loop) {
            bool forwards = fault == LOOP_NAME || fault == LOOP_NAME_ON_EOF;
            XrLirBlock eof = test_block(m, owner, forwards ? &optional : NULL, forwards);
            OK(xr_lir_internal_cleanup_block(m, normal, callback.id, 0, NULL, 0));
            OK(xr_lir_internal_cleanup_block(m, eof, callback.id, 0, NULL, 0));
            XrLirValue tested = {0};
            OK(xr_lir_emit_value(m, normal, &(XrLirInstruction){.op=XR_LIR_NULLABLE_IS_SOME,
                .type=XR_LIR_I1,.operands=success,.operand_count=1,.source=read}, &tested));
            if (fault != LOOP_NOT_RETIRED && !forwards)
                OK(xr_lir_emit_effect(m, normal, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
                    .type=XR_LIR_UNIT,.operands=success,.operand_count=1,.source=read}));
            XrLirBlock some = active;
            if (forwards) {
                some = test_block(m, owner, &optional, 1);
                OK(xr_lir_internal_cleanup_block(m, some, callback.id, 0, NULL, 0));
                XrLirBlock arms[] = {some, eof};
                for (uint32_t arm = 0; arm < 2; ++arm) {
                    XrLirValue received = {0};
                    OK(xr_lir_block_parameter(m, arms[arm], 0, &received));
                    if (arm == (uint32_t)(fault == LOOP_NAME_ON_EOF)) {
                        XrLirValue name = {0}, length = {0};
                        OK(xr_lir_emit_value(m, arms[arm], &(XrLirInstruction){.op=XR_LIR_NULLABLE_UNWRAP,
                            .type=XR_LIR_STRING,.operands=&received,.operand_count=1,.source=read}, &name));
                        OK(xr_lir_emit_value(m, arms[arm], &(XrLirInstruction){.op=XR_LIR_STRING_LEN,
                            .type=XR_LIR_I64,.operands=&name,.operand_count=1,.source=read}, &length));
                        OK(xr_lir_emit_effect(m, arms[arm], &(XrLirInstruction){.op=XR_LIR_STRING_DROP,
                            .type=XR_LIR_UNIT,.operands=&name,.operand_count=1,.source=read}));
                    }
                    OK(xr_lir_emit_effect(m, arms[arm], &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
                        .type=XR_LIR_UNIT,.operands=&received,.operand_count=1,.source=read}));
                }
                OK(xr_lir_set_terminator(m, some, &(XrLirInstruction){.op=XR_LIR_BR,.type=XR_LIR_UNIT,
                    .edge_count=1,.edges={{.target=active}},.source=read}));
            }
            if (fault == LOOP_SECOND_NEXT) {
                const XrLirSource second_read = {"cleanup.xr", 10, 9, 12, 9, 12};
                some = test_block(m, owner, NULL, 0);
                XrLirBlock second = test_block(m, owner, &optional, 1);
                XrLirBlock second_failure = test_block(m, owner, &status, 1);
                OK(xr_lir_internal_cleanup_block(m, some, callback.id, 0, NULL, 0));
                OK(xr_lir_internal_cleanup_block(m, second, callback.id, 0, NULL, 0));
                OK(xr_lir_set_terminator(m, some, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_NEXT_CHECKED,
                    .type=optional,.operands=&capture,.operand_count=1,.edge_count=2,
                    .edges={{.target=second},{.target=second_failure}},.source=second_read}));
                XrLirValue name = {0}, present = {0}, fault_status[2] = {{0}};
                OK(xr_lir_block_parameter(m, second, 0, &name));
                OK(xr_lir_emit_value(m, second, &(XrLirInstruction){.op=XR_LIR_NULLABLE_IS_SOME,
                    .type=XR_LIR_I1,.operands=&name,.operand_count=1,.source=second_read}, &present));
                OK(xr_lir_emit_effect(m, second, &(XrLirInstruction){.op=XR_LIR_VALUE_DROP,
                    .type=XR_LIR_UNIT,.operands=&name,.operand_count=1,.source=second_read}));
                OK(xr_lir_set_terminator(m, second, &(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
                    .operands=&present,.operand_count=1,.edge_count=2,.edges={{.target=active},{.target=eof}}}));
                OK(xr_lir_block_parameter(m, second_failure, 0, &fault_status[0]));
                OK(xr_lir_emit_value(m, second_failure, &step, &fault_status[1]));
                OK(xr_lir_set_terminator(m, second_failure, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_FAIL,
                    .type=XR_LIR_UNIT,.operands=fault_status,.operand_count=2,.source=second_read}));
            }
            OK(xr_lir_set_terminator(m, normal, &(XrLirInstruction){.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
                .operands=&tested,.operand_count=1,.edge_count=2,
                .edges={{some,forwards ? success : NULL,forwards},{eof,forwards ? success : NULL,forwards}}}));
            if (fault == LOOP_EXIT_WRONG_SOURCE) step.source = read;
            OK(xr_lir_emit_value(m, eof, &step, &success[1]));
            if (live_cell) OK(xr_lir_emit_effect(m, eof, &drop));
            OK(xr_lir_emit_effect(m, eof, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_RETURN_GUARD,
                .type=XR_LIR_UNIT,.operands=&success[1],.operand_count=1,.source=returned}));
            OK(xr_lir_set_terminator(m, eof, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
                .operands=&wrong,.operand_count=1,.source=returned}));
        } else {
            OK(xr_lir_emit_value(m, normal, &step, &success[1]));
            OK(xr_lir_emit_effect(m, normal, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_RETURN_GUARD,
                .type=XR_LIR_UNIT,.operands=success,.operand_count=2,.source=returned}));
            OK(xr_lir_set_terminator(m, normal, &(XrLirInstruction){.op=XR_LIR_RET,.type=XR_LIR_UNIT,
                .operands=success,.operand_count=1,.source=returned}));
        }
        if (fault == WRONG_PRIMARY) failed[0] = failed[1];
        if (fault == LOOP_CELL_CLEANUP || fault == LOOP_CELL_DOUBLE_DROP) OK(xr_lir_emit_effect(m, failure, &drop));
        if (fault == LOOP_CELL_DOUBLE_DROP) OK(xr_lir_emit_effect(m, failure, &drop));
        OK(xr_lir_set_terminator(m, failure, &(XrLirInstruction){.op=XR_LIR_HOST_DIRECTORY_FAIL,
            .type=XR_LIR_UNIT,.operands=failed,.operand_count=2,.source=read}));

        XrLirDiagnostic diagnostic = {0};
        XrLirStatus verified = xr_lir_module_finish(m, &diagnostic);
        if (fault == COMPLETE || fault == LOOP || fault == LOOP_RETIRED_CELL ||
            fault == LOOP_CELL_CLEANUP || fault == LOOP_NAME)
            CHECK(verified == XR_LIR_OK);
        else if (fault == LOOP_LIVE_CELL) CHECK(verified == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,
            "directory exit requires retired Managed Cells"));
        else if (fault == LOOP_CELL_DOUBLE_DROP) CHECK(verified == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,
            "Managed Cell use follows release or precedes initialization"));
        else CHECK(verified == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,
            fault == LOOP_NOT_RETIRED ? "Managed owner is not released" : "cleanup frontier"));
        xr_lir_module_destroy(m);
    }
}

static void cleanup_arithmetic_rejects_panic_landing(void) {
    enum { EXACT, WRONG_DIVISOR, WRONG_CODE, WRONG_SPAN, MISSING_CLEANUP,
        EXTRA_PREDECESSOR, REGISTER_ON_PANIC, NO_FRONTIER, CASE_COUNT };
    const XrLirType parameters[] = {XR_LIR_I64, XR_LIR_I64};
    const XrLirSource source = {"cleanup.xr", 10, 12, 7, 12, 13};
    for (unsigned mode = EXACT; mode < CASE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirFunction owner = test_function(module, "owner", parameters, 2, XR_LIR_I64);
        XrLirBlock entry = test_block(module, owner, NULL, 0);
        OK(xr_lir_set_entry(module, owner, entry));
        XrLirInstruction panic = {.op = XR_LIR_ARITHMETIC_PANIC, .type = XR_LIR_UNIT,
            .bits = mode == WRONG_CODE ? 421 : 420, .source = source};
        if (mode == NO_FRONTIER) {
            OK(xr_lir_set_terminator(module, entry, &panic));
            XrLirDiagnostic diagnostic = {0};
            CHECK(xr_lir_module_finish(module, &diagnostic) == XR_LIR_VERIFY_ERROR &&
                strstr(diagnostic.message, "active cleanup frontier"));
            xr_lir_module_destroy(module);
            continue;
        }
        XrLirFunction cleanup = {0};
        XrLirFunctionSpec spec = {.name = "cleanup", .name_length = 7,
            .result = XR_LIR_UNIT, .cleanup_owner = owner.id};
        OK(xr_lir_declare_function(module, &spec, &cleanup));
        OK(xr_lir_define_function(module, cleanup));
        XrLirBlock cleanup_entry = test_block(module, cleanup, NULL, 0);
        OK(xr_lir_set_entry(module, cleanup, cleanup_entry));
        test_return(module, cleanup_entry, (XrLirValue){0});
        XrLirBlock check = test_block(module, owner, NULL, 0);
        XrLirBlock nonzero = test_block(module, owner, NULL, 0);
        XrLirBlock zero = test_block(module, owner, NULL, 0);
        XrLirValue operands[2] = {{0}}, result = {0}, condition = {0};
        OK(xr_lir_function_parameter(module, owner, 0, &operands[0]));
        OK(xr_lir_function_parameter(module, owner, 1, &operands[1]));
        if (mode == EXTRA_PREDECESSOR) {
            XrLirBlock split = test_block(module, owner, NULL, 0);
            OK(xr_lir_internal_cleanup_block(module, split, cleanup.id, 0, NULL, 0));
            OK(xr_lir_internal_cleanup_block(module, entry, 0, cleanup.id, NULL, 0));
            test_branch(module, entry, split, NULL, 0);
            XrLirValue choose = test_constant(module, split, XR_LIR_I1, 1);
            XrLirInstruction branch = {.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT, .operands = &choose,
                .operand_count = 1, .edge_count = 2, .edges = {{.target = check}, {.target = nonzero}}};
            OK(xr_lir_set_terminator(module, split, &branch));
        } else {
            OK(xr_lir_internal_cleanup_block(module, entry, 0, cleanup.id, NULL, 0));
            test_branch(module, entry, check, NULL, 0);
        }
        uint32_t registration = 0;
        if (mode == REGISTER_ON_PANIC) {
            XrLirFunction later = {0};
            spec.name = "later"; spec.name_length = 5;
            OK(xr_lir_declare_function(module, &spec, &later));
            OK(xr_lir_define_function(module, later));
            XrLirBlock body = test_block(module, later, NULL, 0);
            OK(xr_lir_set_entry(module, later, body));
            test_return(module, body, (XrLirValue){0});
            registration = later.id;
        }
        OK(xr_lir_internal_cleanup_block(module, check, cleanup.id, 0, NULL, 0));
        OK(xr_lir_internal_cleanup_block(module, nonzero, cleanup.id, 0, NULL, 0));
        OK(xr_lir_internal_cleanup_block(module, zero, cleanup.id, registration, NULL, 0));
        XrLirValue tested[] = {operands[mode == WRONG_DIVISOR ? 0 : 1],
            test_constant(module, check, XR_LIR_I64, 0)};
        XrLirInstruction compare = {.op = XR_LIR_ICMP, .type = XR_LIR_I1, .predicate = XR_LIR_NE,
            .operands = tested, .operand_count = 2, .source = source};
        OK(xr_lir_emit_value(module, check, &compare, &condition));
        XrLirInstruction branch = {.op = XR_LIR_CONDBR, .type = XR_LIR_UNIT, .operands = &condition,
            .operand_count = 1, .edge_count = 2, .edges = {{.target = nonzero}, {.target = zero}}, .source = source};
        OK(xr_lir_set_terminator(module, check, &branch));
        XrLirInstruction divide = {.op = XR_LIR_DIV, .type = XR_LIR_I64,
            .operands = operands, .operand_count = 2, .source = source};
        OK(xr_lir_emit_value(module, nonzero, &divide, &result));
        XrLirInstruction run = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT, .callee = cleanup};
        OK(xr_lir_emit_effect(module, nonzero, &run));
        test_return(module, nonzero, result);
        if (mode == EXACT) {
            OK(xr_lir_emit_value(module, zero, &divide, &result));
            OK(xr_lir_emit_effect(module, zero, &run));
            test_return(module, zero, result);
        } else {
            if (mode != MISSING_CLEANUP) OK(xr_lir_emit_effect(module, zero, &run));
            if (mode == WRONG_SPAN) --panic.source.column;
            OK(xr_lir_set_terminator(module, zero, &panic));
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode == EXACT) {
            CHECK(status == XR_LIR_OK);
            XrLirModule *copy = NULL;
            XrLirStatus (*const rebuild[])(const XrLirModule *, XrLirModule **) = {
                xr_lir_rebuild, xr_lir_inline, xr_lir_sccp};
            for (unsigned i = 0; i < sizeof(rebuild) / sizeof(*rebuild); ++i) {
                OK(rebuild[i](module, &copy));
                OK(xr_lir_verify(copy, NULL));
                const XrLirBlockData *landing = &copy->functions[owner.id - 1].blocks[zero.id - 1];
                CHECK(landing->instruction_count == 3);
                const XrLirInstructionView *point = &landing->instructions[0].view;
                CHECK(point->op == XR_LIR_DIV && !point->edge_count &&
                    point->source.line == source.line && point->source.column == source.column);
                CHECK(landing->instructions[1].view.op == XR_LIR_CALL &&
                    landing->instructions[2].view.op == XR_LIR_RET);
                xr_lir_module_destroy(copy);
                copy = NULL;
            }
        } else {
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "cleanup frontier"));
        }
        xr_lir_module_destroy(module);
    }
}

static void cleanup_callback_assertion_is_terminal(void) {
    enum { DIRECT_ASSERTION, NESTED_RETURN, NESTED_ASSERTION, MODE_COUNT };
    for (unsigned mode = DIRECT_ASSERTION; mode < MODE_COUNT; ++mode) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType error = try_error_type(module, "Failure");
        XrLirFunction leaf = {0};
        OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name = "leaf", .name_length = 4,
            .result = XR_LIR_UNIT, .error = error}, &leaf));
        OK(xr_lir_define_function(module, leaf));
        XrLirBlock leaf_entry = test_block(module, leaf, NULL, 0);
        OK(xr_lir_set_entry(module, leaf, leaf_entry));
        test_return(module, leaf_entry, (XrLirValue){0});

        XrLirFunction owner = test_function(module, "owner", NULL, 0, XR_LIR_UNIT);
        XrLirFunction caller = owner, inner = {0};
        if (mode != DIRECT_ASSERTION) {
            OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name = "callback", .name_length = 8,
                .result = XR_LIR_UNIT, .cleanup_owner = owner.id}, &caller));
            OK(xr_lir_define_function(module, caller));
            XrLirBlock register_callback = test_block(module, owner, NULL, 0);
            XrLirBlock run_callback = test_block(module, owner, NULL, 0);
            OK(xr_lir_set_entry(module, owner, register_callback));
            OK(xr_lir_internal_cleanup_block(module, register_callback, 0, caller.id, NULL, 0));
            test_branch(module, register_callback, run_callback, NULL, 0);
            OK(xr_lir_internal_cleanup_block(module, run_callback, caller.id, 0, NULL, 0));
            OK(xr_lir_emit_effect(module, run_callback, &(XrLirInstruction){.op = XR_LIR_CALL,
                .type = XR_LIR_UNIT, .callee = caller}));
            test_return(module, run_callback, (XrLirValue){0});
        }
        OK(xr_lir_declare_function(module, &(XrLirFunctionSpec){.name = "inner", .name_length = 5,
            .result = XR_LIR_UNIT, .cleanup_owner = caller.id}, &inner));
        OK(xr_lir_define_function(module, inner));
        XrLirBlock inner_entry = test_block(module, inner, NULL, 0);
        OK(xr_lir_set_entry(module, inner, inner_entry));
        test_return(module, inner_entry, (XrLirValue){0});

        XrLirBlock registration = test_block(module, caller, NULL, 0);
        XrLirBlock active = test_block(module, caller, NULL, 0);
        OK(xr_lir_set_entry(module, caller, registration));
        OK(xr_lir_internal_cleanup_block(module, registration, 0, inner.id, NULL, 0));
        test_branch(module, registration, active, NULL, 0);
        OK(xr_lir_internal_cleanup_block(module, active, inner.id, 0, NULL, 0));
        XrLirInstruction cleanup = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT, .callee = inner};
        if (mode == NESTED_RETURN) {
            OK(xr_lir_emit_effect(module, active, &cleanup));
            test_return(module, active, (XrLirValue){0});
        } else {
            XrLirBlock normal = test_block(module, caller, NULL, 0);
            XrLirBlock failed = test_block(module, caller, &error, 1);
            OK(xr_lir_set_terminator(module, active, &(XrLirInstruction){.op = XR_LIR_INVOKE,
                .type = XR_LIR_UNIT, .callee = leaf,
                .edges = {{.target = normal}, {.target = failed}}, .edge_count = 2}));
            OK(xr_lir_internal_cleanup_block(module, normal, inner.id, 0, NULL, 0));
            OK(xr_lir_internal_cleanup_block(module, failed, inner.id, 0, NULL, 0));
            OK(xr_lir_emit_effect(module, normal, &cleanup));
            if (mode == NESTED_ASSERTION) OK(xr_lir_emit_effect(module, failed, &cleanup));
            test_return(module, normal, (XrLirValue){0});
            XrLirValue error_value = {0};
            XrLirLiteral metadata = {0};
            OK(xr_lir_block_parameter(module, failed, 0, &error_value));
            OK(xr_lir_error_literal(module, error, &metadata));
            OK(xr_lir_set_terminator(module, failed, &(XrLirInstruction){.op = XR_LIR_PANIC_ERROR,
                .type = XR_LIR_UNIT, .operands = &error_value, .operand_count = 1, .bits = metadata.id,
                .source = {"cleanup.xr", 10, 2, 5, 2, 10}}));
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(module, &diagnostic);
        if (mode == NESTED_ASSERTION) {
            CHECK(status == XR_LIR_VERIFY_ERROR && diagnostic.function == caller.id &&
                strstr(diagnostic.message, "cleanup frontier"));
        } else CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(module);
    }
}

static void discarded_invoke_error_cannot_be_observed(void) {
    enum { UNUSED, READ_IN_SUCCESSOR, FORWARD_IN_SUCCESSOR, CASE_COUNT };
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
        test_return(m,success,(XrLirValue){0});
        XrLirValue captured={0},none={0};
        OK(xr_lir_block_parameter(m,failed,0,&captured));
        test_branch(m,failed,absent,NULL,0);
        OK(xr_lir_emit_value(m,absent,&(XrLirInstruction){.op=XR_LIR_NULLABLE_NONE,.type=optional},&none));
        XrLirValue values[]={none,captured};
        test_branch(m,absent,join,values,mode==FORWARD_IN_SUCCESSOR ? 2u : 1u);
        if (mode==READ_IN_SUCCESSOR) {
            XrLirValue tag={0};
            OK(xr_lir_emit_value(m,join,&(XrLirInstruction){.op=XR_LIR_SUM_TAG,.type=XR_LIR_I64,
                .operands=&captured,.operand_count=1},&tag));
        }
        test_return(m,join,(XrLirValue){0});
        XrLirDiagnostic diagnostic={0};
        XrLirStatus status=xr_lir_module_finish(m,&diagnostic);
        if (mode==UNUSED) CHECK(status==XR_LIR_OK);
        else CHECK(status==XR_LIR_VERIFY_ERROR && strstr(diagnostic.message,"dedicated normal and error successors"));
        xr_lir_module_destroy(m);
    }
}

/* An error union is identified by its members, and SUM_WIDEN is the only way
 * into it: a member or smaller union enters, and a landing may widen what it
 * received but never forge an error of its own. */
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

    enum { THROWN, NOT_MEMBER, FORWARDED, FORGED, SHARED, CATCH_WIDENED, CATCH_FORGED, MODES };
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
        if (mode == CATCH_FORGED)
            OK(xr_lir_emit_value(m, call, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=second}, &foreign));
        OK(xr_lir_set_terminator(m, call, &(XrLirInstruction){.op=XR_LIR_INVOKE, .type=XR_LIR_UNIT, .callee=leaf,
            .edges={{.target=success}, {.target=landing}}, .edge_count=2}));
        test_return(m, success, (XrLirValue){0});
        XrLirValue received = {0}, source = {0}, tag = {0};
        OK(xr_lir_block_parameter(m, landing, 0, &received));
        source = mode == CATCH_FORGED ? foreign : received;
        if (mode == FORGED) OK(xr_lir_emit_value(m, landing, &(XrLirInstruction){.op=XR_LIR_SUM_NEW, .type=second}, &source));
        OK(xr_lir_emit_value(m, landing, &(XrLirInstruction){.op=XR_LIR_SUM_WIDEN, .type=pair, .operands=&source,
            .operand_count=1}, &widened));
        if (mode == SHARED)
            OK(xr_lir_emit_value(m, landing, &(XrLirInstruction){.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
                .operands=&widened, .operand_count=1}, &tag));
        XrLirBlock outgoing = landing;
        if (mode == CATCH_WIDENED || mode == CATCH_FORGED) {
            outgoing = test_block(m, caller, &pair, 1);
            test_branch(m, landing, outgoing, &widened, 1);
            OK(xr_lir_block_parameter(m, outgoing, 0, &widened));
        }
        OK(xr_lir_set_terminator(m, outgoing, &(XrLirInstruction){.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT,
            .operands=&widened, .operand_count=1}));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (mode == FORWARDED || mode == CATCH_WIDENED) CHECK(status == XR_LIR_OK);
        else CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "dedicated normal and error successors"));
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
        else CHECK(status == XR_LIR_VERIFY_ERROR &&
            strstr(diagnostic.message, "dedicated normal and error successors"));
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
            bool safe=shape==SLICE_CALLBACK_LOAN_DIRECT || shape==SLICE_CALLBACK_LOAN_INDIRECT || shape==SLICE_CALLBACK_LOAN_DERIVED;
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

static void clock_signatures(void) {
    static const char *names[] = {"xrt_clock_realtime_nanos", "xrt_clock_process_cpu_nanos",
        "xrt_clock_monotonic_nanos"};
    for (uint32_t kind=0; kind<3; ++kind) {
        XrLirModule *m = NULL; XrLirFunction f = {0};
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunctionSpec spec = {.name=names[kind], .name_length=strlen(names[kind]),
            .result=XR_LIR_I64, .kind=XR_LIR_FUNCTION_EXTERNAL,
            .extern_kind=(XrLirExternKind)(XR_LIR_EXTERN_CLOCK_REALTIME + kind)};
        OK(xr_lir_declare_function(m, &spec, &f));
        OK(xr_lir_module_finish(m, NULL));
        OK(xr_lir_verify(m, NULL)); xr_lir_module_destroy(m); m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        spec.result = XR_LIR_UNIT;
        CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
        xr_lir_module_destroy(m);
    }
}
static void offset_signature(void) {
    const XrLirType argument = XR_LIR_I64, wrong = XR_LIR_U64;
    XrLirModule *m = NULL; XrLirFunction f = {0};
    XrLirFunctionSpec spec = {.name="xrt_clock_utc_offset_at", .name_length=23,
        .result=XR_LIR_I64, .kind=XR_LIR_FUNCTION_EXTERNAL, .extern_kind=XR_LIR_EXTERN_UTC_OFFSET_AT,
        .parameters=&argument, .parameter_count=1};
    OK(xr_lir_module_create(NULL, &m)); OK(xr_lir_declare_function(m, &spec, &f));
    OK(xr_lir_module_finish(m, NULL)); OK(xr_lir_verify(m, NULL)); xr_lir_module_destroy(m); m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    spec.parameter_count = 0;
    CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
    spec.parameter_count = 1; spec.parameters = &wrong;
    CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
    spec.parameters = &argument; spec.result = XR_LIR_UNIT;
    CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(m);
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
        test_return(m,current,value);CHECK(xr_lir_verify(m,NULL)==(attack?XR_LIR_VERIFY_ERROR:XR_LIR_OK));
        if(!attack)OK(xr_lir_module_finish(m,NULL));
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
        bool valid = attack == 0 || attack == 6;
        CHECK(xr_lir_verify(m,NULL)==(valid?XR_LIR_OK:XR_LIR_VERIFY_ERROR));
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

static void task_owner_protocol(void) {
    enum { VALID, MISSING_RELEASE, DOUBLE_RELEASE, AWAIT_AFTER_RELEASE, WRONG_WORKER, WRONG_CONTINUATION };
    for (unsigned variant = VALID; variant <= WRONG_CONTINUATION; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType element = variant == WRONG_WORKER ? XR_LIR_I1 : XR_LIR_I64;
        XrLirFunction worker = test_function(m, "worker", NULL, 0, element);
        XrLirBlock body = test_block(m, worker, NULL, 0);
        OK(xr_lir_set_entry(m, worker, body));
        test_return(m, body, test_constant(m, body, element, 1));
        XrLirFunction root = test_function(m, "root", NULL, 0, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, root, NULL, 0);
        OK(xr_lir_set_entry(m, root, entry));
        XrLirValue task = {0};
        XrLirInstruction spawn = {.op=XR_LIR_GO, .type=XR_LIR_TASK_I64, .callee=worker};
        if (variant == WRONG_WORKER) {
            CHECK(xr_lir_emit_value(m, entry, &spawn, &task) == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m); continue;
        }
        OK(xr_lir_emit_value(m, entry, &spawn, &task));
        XrLirType received = variant == WRONG_CONTINUATION ? XR_LIR_I1 : XR_LIR_I64;
        XrLirBlock next = test_block(m, root, &received, 1);
        XrLirInstruction release = {.op=XR_LIR_TASK_RELEASE, .type=XR_LIR_UNIT, .operands=&task, .operand_count=1};
        if (variant == AWAIT_AFTER_RELEASE) OK(xr_lir_emit_effect(m, entry, &release));
        XrLirInstruction await = {.op=XR_LIR_TASK_AWAIT, .type=XR_LIR_I64, .operands=&task, .operand_count=1,
            .edges={{.target=next}}, .edge_count=1};
        if (variant == WRONG_CONTINUATION) {
            CHECK(xr_lir_set_terminator(m, entry, &await) == XR_LIR_VERIFY_ERROR);
            xr_lir_module_destroy(m); continue;
        }
        OK(xr_lir_set_terminator(m, entry, &await));
        if (variant != MISSING_RELEASE && variant != AWAIT_AFTER_RELEASE) OK(xr_lir_emit_effect(m, next, &release));
        if (variant == DOUBLE_RELEASE) OK(xr_lir_emit_effect(m, next, &release));
        test_return(m, next, (XrLirValue){0});
        CHECK(xr_lir_module_finish(m, NULL) == (variant == VALID ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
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

        XrLirType flag = XR_LIR_I1;
        XrLirFunction root = test_function(m, "branch", &flag, 1, XR_LIR_UNIT);
        XrLirBlock entry = test_block(m, root, NULL, 0);
        XrLirBlock producer = test_block(m, root, NULL, 0);
        XrLirBlock yes = test_block(m, root, NULL, 0), no = test_block(m, root, NULL, 0);
        OK(xr_lir_set_entry(m, root, entry));
        test_branch(m, entry, producer, NULL, 0);
        XrLirValue task, condition;
        OK(xr_lir_function_parameter(m, root, 0, &condition));
        XrLirInstruction spawn = {.op=XR_LIR_GO, .type=XR_LIR_TASK_I64, .callee=worker};
        OK(xr_lir_emit_value(m, producer, &spawn, &task));
        XrLirInstruction choose = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operands=&condition,
            .operand_count=1, .edges={{.target=yes}, {.target=no}}, .edge_count=2};
        OK(xr_lir_set_terminator(m, producer, &choose));

        XrLirInstruction release = {.op=XR_LIR_TASK_RELEASE, .type=XR_LIR_UNIT, .operands=&task, .operand_count=1};
        OK(xr_lir_emit_effect(m, yes, &release));
        if (variant != DISAGREE_AT_JOIN && variant != LIVE_BACKEDGE)
            OK(xr_lir_emit_effect(m, no, &release));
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
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "incoming task owners disagree at join"));
        } else CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

/* A Task parameter borrows its caller's owner: the callee may await it and
 * pass it on, but never retires it, and only a raise that leaves the handle
 * with that owner may take it. */
static void task_owner_borrowed(void) {
    enum { AWAIT, PASS, RELEASE, RAISE_BORROWED, RAISE_UNMARKED, RAISE_LOCAL_MARKED };
    for (unsigned variant = AWAIT; variant <= RAISE_LOCAL_MARKED; ++variant) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirFunction worker = test_function(m, "worker", NULL, 0, XR_LIR_I64);
        XrLirBlock body = test_block(m, worker, NULL, 0);
        OK(xr_lir_set_entry(m, worker, body));
        test_return(m, body, test_constant(m, body, XR_LIR_I64, 1));
        XrLirType handle = XR_LIR_TASK_I64;
        XrLirFunction reader = test_function(m, "reader", &handle, 1, XR_LIR_I64);
        XrLirBlock entry = test_block(m, reader, NULL, 0);
        OK(xr_lir_set_entry(m, reader, entry));
        XrLirValue task;
        OK(xr_lir_function_parameter(m, reader, 0, &task));
        if (variant == RAISE_LOCAL_MARKED) {
            XrLirInstruction spawn = {.op=XR_LIR_GO, .type=XR_LIR_TASK_I64, .callee=worker};
            OK(xr_lir_emit_value(m, entry, &spawn, &task));
        }
        if (variant >= RAISE_BORROWED) {
            XrLirInstruction raise = {.op=XR_LIR_TASK_AWAIT_RAISE, .type=XR_LIR_UNIT, .operands=&task,
                .operand_count=1, .bits=variant == RAISE_UNMARKED ? 0u : (uint32_t)XR_LIR_AWAIT_BORROWED};
            CHECK(xr_lir_set_terminator(m, entry, &raise) == (variant == RAISE_BORROWED ? XR_LIR_OK : XR_LIR_VERIFY_ERROR));
            xr_lir_module_destroy(m);
            continue;
        }
        XrLirValue result;
        if (variant == PASS) {
            XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_I64, .callee=reader, .operands=&task, .operand_count=1};
            OK(xr_lir_emit_value(m, entry, &call, &result));
            test_return(m, entry, result);
        } else {
            if (variant == RELEASE) {
                XrLirInstruction release = {.op=XR_LIR_TASK_RELEASE, .type=XR_LIR_UNIT, .operands=&task, .operand_count=1};
                OK(xr_lir_emit_effect(m, entry, &release));
            }
            XrLirType received = XR_LIR_I64;
            XrLirBlock next = test_block(m, reader, &received, 1);
            XrLirInstruction await = {.op=XR_LIR_TASK_AWAIT, .type=XR_LIR_I64, .operands=&task, .operand_count=1,
                .edges={{.target=next}}, .edge_count=1};
            OK(xr_lir_set_terminator(m, entry, &await));
            OK(xr_lir_block_parameter(m, next, 0, &result));
            test_return(m, next, result);
        }
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus status = xr_lir_module_finish(m, &diagnostic);
        if (variant == RELEASE) {
            CHECK(status == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "borrowed task handle cannot be retired or stored"));
        } else CHECK(status == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

/* The signature alone determines propagation, including for recursive calls. */
static XrLirFunction fail_fact_function(XrLirModule *m, const char *name, bool may_cancel) {
    XrLirType parameter = XR_LIR_I64;
    XrLirFunctionSpec spec = {.name = name, .name_length = strlen(name), .parameters = &parameter,
        .parameter_count = 1, .result = XR_LIR_I64, .may_suspend = may_cancel};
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
    return view.may_cancel;
}
static void function_failure_facts(void) {
    for (unsigned quiet_print = 0; quiet_print < 2; ++quiet_print) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType type = XR_LIR_I64;
        XrLirFunctionSpec print_spec = {.name = "xrt_clock_utc_offset_at", .name_length = 23, .parameters = &type,
            .parameter_count = 1, .result = XR_LIR_I64, .kind = XR_LIR_FUNCTION_EXTERNAL,
            .extern_kind = XR_LIR_EXTERN_UTC_OFFSET_AT, .may_suspend = !quiet_print};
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
            [QUIET_POINT] = "requires a cancellable operation",
            [FORGED_RETURN] = "does not come from a failure edge",
            [FORWARDS_RESULT] = "forwards the result of the failed operation",
            [LIE] = "synchronous function calls a suspending target",
            [PROVED_DIVISION] = "requires a cancellable operation",
            [QUIET_CALLEE] = "requires a cancellable operation",
            [DIVISION] = "requires a cancellable operation",
            [REMAINDER] = "requires a cancellable operation",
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

/* The first poll precedes construction, the second owns the initialized Cell. */
static void managed_cell_failure_edges(bool array) {
    enum { VALID, EARLY_DROP, MISSING_DROP, TWICE, VARIANTS };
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
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_TASK_CHECK_CANCELLED,.type=XR_LIR_UNIT}));
            XrLirValue observed, delivered;
            XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=status};
            OK(xr_lir_emit_value(m, entry, &read, &observed));
            XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&observed,.operand_count=1,
                .edges={{.target=normal},{.target=failed}},.edge_count=2};
            OK(xr_lir_set_terminator(m, entry, &branch));
            OK(xr_lir_block_parameter(m, failed, 0, &delivered));
            if (!step) OK(xr_lir_emit_value(m, normal, &make, &cell));
            if (step ? variant != MISSING_DROP : variant == EARLY_DROP) OK(xr_lir_emit_effect(m, failed, &drop));
            if (step && variant == TWICE) OK(xr_lir_emit_effect(m, failed, &drop));
            XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1};
            OK(xr_lir_set_terminator(m, failed, &leave));
            entry = normal;
        }
        OK(xr_lir_emit_effect(m, entry, &drop));
        test_return(m, entry, test_constant(m, entry, XR_LIR_I64, 0));
        XrLirDiagnostic diagnostic = {0};
        XrLirStatus finished = xr_lir_module_finish(m, &diagnostic);
        const char *expected = variant == MISSING_DROP ? "Managed Cell owner requires release on each failure exit" :
            "Managed Cell use follows release or precedes initialization";
        bool valid = variant == VALID ? finished == XR_LIR_OK :
            finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, expected);
        if (!valid) fprintf(stderr, "%s Cell failure variant %u: %s\n",
            array ? "Array" : "String", variant, diagnostic.message);
        CHECK(valid);
        xr_lir_module_destroy(m);
    }
}

/* A cancellation before a lexical Cell exists cannot retire it. */
static void identity_cell_failure_edges(void) {
    enum { VALID, EARLY_RELEASE, OPEN_SCOPE, RELEASE_TWICE, VARIANTS };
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
        XrLirValue scope, cell, value = {0};
        XrLirInstruction open = {.op=XR_LIR_FUNCTION_SCOPE_ENTER,.type=XR_LIR_FUNCTION_SCOPE};
        OK(xr_lir_emit_value(m, first, &open, &scope));
        XrLirInstruction jump = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edges={{.target=entry}},.edge_count=1};
        OK(xr_lir_set_terminator(m, first, &jump));
        XrLirValue input = test_constant(m, entry, XR_LIR_I64, 17);
        XrLirInstruction make = {.op=XR_LIR_CELL_NEW,.type=identity,.operands=&input,.operand_count=1};
        cell = (XrLirValue){0};
        XrLirInstruction close = {.op=XR_LIR_FUNCTION_SCOPE_LEAVE,.type=XR_LIR_UNIT,.operands=&scope,.operand_count=1};
        for (uint32_t step = 0; step < 2; ++step) {
            XrLirType types[] = {XR_LIR_U8, identity};
            XrLirBlock normal = test_block(m, f, NULL, 0), failure = test_block(m, f, types, step + 1);
            if (step) {
                XrLirInstruction read = {.op=XR_LIR_CELL_READ,.type=XR_LIR_I64,.operands=&cell,.operand_count=1};
                OK(xr_lir_emit_value(m, entry, &read, &value));
            }
            OK(xr_lir_emit_effect(m, entry, &(XrLirInstruction){.op=XR_LIR_TASK_CHECK_CANCELLED,.type=XR_LIR_UNIT}));
            XrLirValue status, delivered, retired = cell;
            XrLirInstruction observe = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8};
            OK(xr_lir_emit_value(m, entry, &observe, &status));
            XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
                .edges={{.target=normal},{failure,step ? &cell : NULL,step}},.edge_count=2};
            OK(xr_lir_set_terminator(m, entry, &branch));
            OK(xr_lir_block_parameter(m, failure, 0, &delivered));
            if (!step) {
                OK(xr_lir_emit_value(m, normal, &make, &cell));
                retired = cell;
            } else OK(xr_lir_block_parameter(m, failure, 1, &retired));
            XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=&retired,.operand_count=1};
            if (step || variant == EARLY_RELEASE) OK(xr_lir_emit_effect(m, failure, &drop));
            if (step && variant == RELEASE_TWICE) OK(xr_lir_emit_effect(m, failure, &drop));
            if (step || variant != OPEN_SCOPE) OK(xr_lir_emit_effect(m, failure, &close));
            XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&delivered,.operand_count=1};
            OK(xr_lir_set_terminator(m, failure, &leave));
            entry = normal;
        }
        OK(xr_lir_emit_effect(m, entry, &close));
        test_return(m, entry, value);
        XrLirDiagnostic d = {0};
        XrLirStatus status = xr_lir_module_finish(m, &d);
        const char *expected = variant == OPEN_SCOPE ? "function scope parent or selected-edge lifetime" :
            "Cell use follows release or precedes ownership";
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
            CHECK(finished == XR_LIR_VERIFY_ERROR && strstr(diagnostic.message, "requires a cancellable operation"));
        } else {
            if (finished != XR_LIR_OK) fprintf(stderr, "callable failure %u: %s\n", variant, diagnostic.message);
            CHECK(finished == XR_LIR_OK && fail_fact(m, caller) == (variant == WIDEN) && !fail_fact(m, target));
        }
        xr_lir_module_destroy(m);
    }
}

/* A cleanup body that fails while its frame leaves is a double fault: the
 * status it delivers escalates through FAIL_DOUBLE before anything reads it.
 * Returning that status unchanged is rejected. */
static void failing_cleanup_escalates(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirFunction owner, cleanup = {0};
    OK(xr_lir_declare_function(m, &(XrLirFunctionSpec){.name="owner",.name_length=5,
        .result=XR_LIR_UNIT,.may_suspend=true}, &owner));
    OK(xr_lir_define_function(m, owner));
    XrLirType scalar = XR_LIR_I64;
    XrLirFunctionSpec spec = {.name = "cleanup", .name_length = 7, .parameters = &scalar,
        .parameter_count = 1, .result = XR_LIR_UNIT, .cleanup_owner = owner.id, .may_suspend = true};
    OK(xr_lir_declare_function(m, &spec, &cleanup));
    OK(xr_lir_define_function(m, cleanup));
    XrLirBlock body = test_block(m, cleanup, NULL, 0);
    OK(xr_lir_set_entry(m, cleanup, body));
    XrLirValue divisor;
    OK(xr_lir_function_parameter(m, cleanup, 0, &divisor));
    test_binary(m, body, XR_LIR_DIV, divisor, divisor, 0);
    test_return(m, body, (XrLirValue){0});
    XrLirType status_type = XR_LIR_U8;
    XrLirBlock entry = test_block(m, owner, NULL, 0), done = test_block(m, owner, NULL, 0);
    XrLirBlock landing = test_block(m, owner, &status_type, 1);
    OK(xr_lir_set_entry(m, owner, entry));
    XrLirValue argument = test_constant(m, entry, scalar, 3);
    XrLirInstruction run = {.op = XR_LIR_CALL, .type = XR_LIR_UNIT, .callee = cleanup,
        .operands = &argument, .operand_count = 1};
    OK(xr_lir_emit_effect(m, entry, &run));
    XrLirInstruction read = {.op = XR_LIR_FAIL_STATUS, .type = XR_LIR_U8};
    XrLirValue status, delivered;
    OK(xr_lir_emit_value(m, entry, &read, &status));
    XrLirInstruction branch = {.op = XR_LIR_FAIL_BR, .type = XR_LIR_UNIT, .operands = &status, .operand_count = 1,
        .edges = {{done, NULL, 0}, {landing, NULL, 0}}, .edge_count = 2};
    OK(xr_lir_set_terminator(m, entry, &branch));
    test_return(m, done, (XrLirValue){0});
    OK(xr_lir_block_parameter(m, landing, 0, &delivered));
    XrLirInstruction leave = {.op = XR_LIR_FAIL_RETURN, .type = XR_LIR_UNIT, .operands = &delivered, .operand_count = 1};
    OK(xr_lir_set_terminator(m, landing, &leave));
    XrLirDiagnostic diagnostic = {0};
    CHECK(xr_lir_module_finish(m, &diagnostic) == XR_LIR_VERIFY_ERROR &&
        strstr(diagnostic.message, "escalate through FAIL_DOUBLE"));
    xr_lir_module_destroy(m);
}

int main(int argc, char **argv) {
    if (vm_death_child(argc,argv)) {
        VM_REPLAY(checked_pipe_call_preserves_its_failure());
        VM_REPLAY(process_constructor_oom_source());
        return 2;
    }
    CHECK(argc==1);
    function_failure_facts();
    failure_edges();
    managed_cell_failure_edges(false);
    managed_cell_failure_edges(true);
    identity_cell_failure_edges();
    callable_failure_bit();
    failing_cleanup_escalates();
    task_owner_protocol();
    task_owner_branches();
    task_owner_borrowed();
    range_catalog_receivers();
    callable_type_owners();
    throwing_callable_type_identity();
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
    type_pool_rejections();
    type_pool_calls_and_state();
    array_block_cells();
    array_cell_cfg();
    array_loop_owners();
    frame_string_cells();
    string_length_types();
    string_sequential_owners();
    string_loop_owners();
    string_phi_owners();
    offset_signature();
    clock_signatures();
    queries();
    literal_ownership();
    builder_rejections();
    foreign_handles();
    verifier_rejections();
    typed_error_cannot_be_erased();
    nullable_class_field_clear_shape();
    task_observation_preserves_nominal_error();
    invoke_rejects_forged_error();
    invoke_must_forward_its_received_error();
    invoke_forwards_local_owner_operands();
    scalar_union_invoke_shape();
    sum_payload_ownership();
    sum_field_take();
    test_startup_error_contract();
    discarded_managed_error_is_released_once();
    error_union_widening();
    cleanup_requires_a_registered_exit();
    cleanup_closes_its_forwarded_endpoint();
    cleanup_proves_each_forwarded_owner();
    cleanup_proves_transitive_calls();
    synchronous_cleanup_rejects_yield();
    cleanup_suffix_precedes_retirement();
    checked_pipe_call_preserves_its_failure();
    process_constructor_oom_source();
    suspension_landing_requires_the_original_failure(false);
    suspension_landing_requires_the_original_failure(true);
    cleanup_invoke_checks_the_complete_callee();
    cleanup_invoke_accepts_a_guarded_divisor();
    directory_cleanup_requires_a_complete_exit();
    directory_requires_masked_close_and_poll();
    directory_next_requires_exact_successors();
    cleanup_arithmetic_rejects_panic_landing();
    cleanup_callback_assertion_is_terminal();
    startup_error_requires_an_initialized_origin();
    discarded_invoke_error_cannot_be_observed();
    definition_prevalidation_rejections();
    graph_edges();
    owned_inputs_and_growth();
    constants_and_swap();
    rune_constant_domain();
    intrinsic_and_float();
    intrinsic_query_and_transfer();
    first_failure_diagnostic();
    slice_callable_captures();
    slice_callback_loan_conditions();
    puts("scalar LIR construction, queries, ownership and rejection tests passed");
    return 0;
}
