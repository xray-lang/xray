/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_type_pool_cases.h - Exact aggregate shapes across receiving owners
 */
#include "lir/xlir_types.h"
#include "lir_recursive_type_fixture.h"

static XrLirModule *type_pool_identity(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType type = 0;
    OK(xr_lir_fixed_array_type(m, XR_LIR_U8, 11, &type));
    XrLirIntrinsic intrinsic = {99, &type, 1, type, true, 0};
    XrLirRegistry registry = {&intrinsic, 1};
    OK(xr_lir_set_registry(m, &registry));
    XrLirFunction f = test_function(m, "fixed_identity", &type, 1, type);
    XrLirBlock entry = test_block(m, f, NULL, 0), done = test_block(m, f, &type, 1);
    XrLirValue input = {0}, result = {0};
    OK(xr_lir_function_parameter(m, f, 0, &input));
    OK(xr_lir_block_parameter(m, done, 0, &result));
    OK(xr_lir_set_entry(m, f, entry));
    test_branch(m, entry, done, &input, 1);
    test_return(m, done, result);
    OK(xr_lir_module_finish(m, NULL));
    return m;
}

static void type_pool_queries_and_receivers(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    const uint32_t counts[] = {1, 7, 8, 9, 11, 16, 17, 256, 65535};
    for (size_t n = 0; n < sizeof(counts) / sizeof(*counts); ++n) {
        XrLirType type = 0, again = 0;
        OK(xr_lir_fixed_array_type(m, XR_LIR_U8, counts[n], &type));
        OK(xr_lir_fixed_array_type(m, XR_LIR_U8, counts[n], &again));
        CHECK(type == again && type >= XR_LIR_TYPE_COUNT);
        XrLirTypeView view;
        XrLirTypeLayout layout;
        XrLirScalarPart leaf;
        OK(xr_lir_type_view(m, type, &view));
        OK(xr_lir_type_layout(m, type, &layout));
        OK(xr_lir_type_scalar(m, type, counts[n] - 1, &leaf));
        CHECK(view.kind == XR_LIR_TYPE_FIXED_ARRAY && view.element == XR_LIR_U8 && view.count == counts[n]);
        CHECK(layout.size == counts[n] && layout.alignment == 1 && layout.scalar_count == counts[n] && !layout.managed);
        CHECK(leaf.type == XR_LIR_U8 && leaf.offset == counts[n] - 1);
        leaf = (XrLirScalarPart){XR_LIR_I64, 77};
        CHECK(xr_lir_type_scalar(m, type, counts[n], &leaf) == XR_LIR_INVALID_ARGUMENT &&
            leaf.type == XR_LIR_I64 && leaf.offset == 77);
    }
    XrLirModule *receiver = NULL;
    OK(xr_lir_module_create(NULL, &receiver));
    XrLirType first = 0, imported = 0;
    OK(xr_lir_fixed_array_type(receiver, XR_LIR_U8, 11, &first));
    OK(xr_lir_import_type(receiver, m, XR_LIR_TYPE_COUNT, &imported));
    CHECK(imported != first);
    xr_lir_module_destroy(m);
    XrLirTypeView view;
    OK(xr_lir_type_view(receiver, imported, &view));
    CHECK(view.count == 1);
    OK(xr_lir_type_view(receiver, first, &view));
    CHECK(view.count == 11);
    xr_lir_module_destroy(receiver);

    XrLirModule *source = type_pool_identity(), *copies[3] = {0};
    OK(xr_lir_rebuild(source, &copies[0]));
    OK(xr_lir_inline(source, &copies[1]));
    OK(xr_lir_sccp(source, &copies[2]));
    xr_lir_module_destroy(source);
    for (size_t n = 0; n < 3; ++n) {
        OK(xr_lir_verify(copies[n], NULL));
        CHECK(xr_lir_constructed_type_count(copies[n]) == 1);
        XrLirFunction f;
        XrLirFunctionView function;
        OK(xr_lir_function_at(copies[n], 0, &f));
        OK(xr_lir_function_view(copies[n], f, &function));
        OK(xr_lir_type_view(copies[n], function.result, &view));
        CHECK(view.count == 11 && function.parameter_types[0] == function.result);
        XrLirIntrinsic intrinsic;
        OK(xr_lir_intrinsic_view(copies[n], 99, &intrinsic));
        CHECK(intrinsic.result == function.result && intrinsic.parameters[0] == function.result);
        xr_lir_module_destroy(copies[n]);
    }
}

static void type_pool_rejections(void) {
    const uint32_t counts[] = {0, 65536, UINT32_MAX};
    for (size_t n = 0; n < sizeof(counts) / sizeof(*counts); ++n) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType output = XR_LIR_I64;
        CHECK(xr_lir_fixed_array_type(m, XR_LIR_U8, counts[n], &output) == XR_LIR_INVALID_ARGUMENT);
        CHECK(output == XR_LIR_I64 && !xr_lir_module_is_readable(m));
        xr_lir_module_destroy(m);
    }
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType output = XR_LIR_I64;
    XrLirType signed_words, unsigned_words;
    OK(xr_lir_fixed_array_type(m, XR_LIR_I64, 11, &signed_words));
    OK(xr_lir_fixed_array_type(m, XR_LIR_U64, 11, &unsigned_words));
    XrLirScalarPart last;
    OK(xr_lir_type_scalar(m, signed_words, 10, &last));
    CHECK(signed_words != unsigned_words && last.type == XR_LIR_I64 && last.offset == 80);
    CHECK(xr_lir_fixed_array_type(m, XR_LIR_I32, 11, &output) == XR_LIR_INVALID_ARGUMENT && output == XR_LIR_I64);
    xr_lir_module_destroy(m);
    m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType type = 0;
    OK(xr_lir_fixed_array_type(m, XR_LIR_U8, 11, &type));
    XrLirFunction f = test_function(m, "bad_constant", NULL, 0, type);
    XrLirBlock block = test_block(m, f, NULL, 0);
    OK(xr_lir_set_entry(m, f, block));
    XrLirInstruction instruction = {.op = XR_LIR_CONST, .type = type};
    XrLirValue value = {0};
    CHECK(xr_lir_emit_value(m, block, &instruction, &value) != XR_LIR_OK && !value.id);
    xr_lir_module_destroy(m);
}

/* struct Folder { entries: Array<Entry> } and enum Entry { File(i64), Sub(Folder) }: both have
 * their names before either has its fields. */
typedef struct FolderRows { XrLirType folder, entry; } FolderRows;
static const XrLirRecordIdentity folder_name = {.module="test",.module_length=4,.name="Folder",.name_length=6};
static const XrLirRecordIdentity entry_name = {.module="test",.module_length=4,.name="Entry",.name_length=5};
static const XrLirSumVariant entry_arms[] = {{.name="File",.name_length=4,.field_count=1},
    {.name="Sub",.name_length=3,.field_begin=1,.field_count=1}};
static FolderRows folder_declare(XrLirModule *m) {
    FolderRows rows = {0};
    const XrLirRecordField entries = {.name="entries",.name_length=7};
    const XrLirRecordField parts[] = {{.name="size",.name_length=4}, {.name="inside",.name_length=6}};
    OK(xr_lir_internal_declare_recursive_type(m, &folder_name, &entries, 1, NULL, 0, &rows.folder));
    OK(xr_lir_internal_declare_recursive_type(m, &entry_name, parts, 2, entry_arms, 2, &rows.entry));
    OK(xr_lir_require_inline_array_element(m, rows.entry));
    return rows;
}
static XrLirStatus folder_define(XrLirModule *m, FolderRows rows, XrLirType size) {
    const XrLirRecordField entries = {.type=XR_LIR_ARRAY,.array_element=rows.entry};
    const XrLirRecordField parts[] = {{.type=size}, {.type=rows.folder}};
    XrLirStatus status = xr_lir_internal_define_recursive_type(m, rows.folder, &entries);
    return status == XR_LIR_OK ? xr_lir_internal_define_recursive_type(m, rows.entry, parts) : status;
}
static void type_pool_recursive_types(void) {
    XrLirModule *source = NULL, *target = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &source));
    const FolderRows rows = folder_declare(source), again = folder_declare(source);
    CHECK(rows.folder != rows.entry && again.folder == rows.folder && again.entry == rows.entry);
    OK(folder_define(source, rows, XR_LIR_I64));
    OK(folder_define(source, again, XR_LIR_I64));
    OK(xr_lir_array_catalog_install(source));
    OK(xr_lir_module_finish(source, NULL));
    OK(xr_lir_verify(source, NULL));

    /* The rows of a receiver lie elsewhere, and a second import finds them. */
    OK(xr_lir_module_create(NULL, &target));
    XrLirType shift = 0, received = 0, duplicate = 0;
    OK(xr_lir_fixed_array_type(target, XR_LIR_U8, 11, &shift));
    OK(xr_lir_import_type(target, source, rows.entry, &received));
    OK(xr_lir_import_type(target, source, rows.entry, &duplicate));
    OK(xr_lir_array_catalog_install(target));
    OK(xr_lir_module_finish(target, NULL));
    CHECK(received == duplicate && received != rows.entry && xr_lir_constructed_type_count(target) == 3);
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t count = 0, variant_count = 0;
    CHECK(xr_lir_sum_variants(target, received, &fields, &count, &variants, &variant_count) && count == 2);
    const XrLirType folder = fields[1].type;
    OK(xr_lir_aggregate_fields(target, folder, &fields, &count));
    CHECK(count == 1 && fields[0].type == XR_LIR_ARRAY && fields[0].array_element == received &&
        fields[0].name_length == 7 && !memcmp(fields[0].name, "entries", 7));
    xr_lir_module_destroy(target);
    OK(xr_lir_rebuild(source, &copy));
    xr_lir_module_destroy(source);
    OK(xr_lir_verify(copy, NULL));
    xr_lir_module_destroy(copy);

    /* A second definition must agree, and no definition may leave out the type. */
    source = NULL;
    OK(xr_lir_module_create(NULL, &source));
    const FolderRows changed = folder_declare(source);
    OK(folder_define(source, changed, XR_LIR_I64));
    CHECK(folder_define(source, changed, XR_LIR_I1) == XR_LIR_INVALID_ARGUMENT && !xr_lir_module_is_readable(source));
    xr_lir_module_destroy(source);
    source = NULL;
    OK(xr_lir_module_create(NULL, &source));
    (void)folder_declare(source);
    CHECK(xr_lir_module_finish(source, NULL) != XR_LIR_OK);
    xr_lir_module_destroy(source);

    /* A struct of plain bytes has nothing through which it could lead back. */
    source = NULL;
    OK(xr_lir_module_create(NULL, &source));
    XrLirType plain = 0;
    XrLirRecordField number = {.name="n",.name_length=1};
    OK(xr_lir_internal_declare_recursive_type(source, &folder_name, &number, 1, NULL, 0, &plain));
    number.type = XR_LIR_I64;
    CHECK(xr_lir_internal_define_recursive_type(source, plain, &number) == XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(source);

    /* An ordinary struct of the same name is another type. */
    source = NULL;
    OK(xr_lir_module_create(NULL, &source));
    XrLirRecordField kids[] = {{.name="kids",.name_length=4,.type=XR_LIR_ARRAY}};
    XrLirType recursive = 0, ordinary = 0;
    OK(recursive_array_type(source, &folder_name, kids, 1, NULL, 0, &recursive));
    kids[0].array_element = XR_LIR_I64;
    OK(xr_lir_record_type(source, &entry_name, kids, 1, &ordinary));
    CHECK(recursive != ordinary);
    xr_lir_module_destroy(source);
}

/* class Button { press: (fn(Wide) -> Button)?; n: i64 } and
 * class Wide extends Button { more: fn(Wide) -> i64 }. */
typedef struct ButtonRows { XrLirType button, wide; } ButtonRows;
static ButtonRows button_declare(XrLirModule *m) {
    static const XrLirRecordIdentity button = {.module="test",.module_length=4,.name="Button",.name_length=6};
    static const XrLirRecordIdentity wide = {.module="test",.module_length=4,.name="Wide",.name_length=4};
    const XrLirRecordField fields[] = {{.name="press",.name_length=5,.flags=XR_LIR_RECORD_MUTABLE},
        {.name="n",.name_length=1}, {.name="more",.name_length=4}};
    ButtonRows rows = {0};
    OK(xr_lir_internal_declare_recursive_class(m, &button, fields, 2, 0, &rows.button));
    OK(xr_lir_internal_declare_recursive_class(m, &wide, fields, 3, rows.button, &rows.wide));
    return rows;
}
static XrLirStatus button_define(XrLirModule *m, ButtonRows rows, XrLirType inherited) {
    const XrLirCallableParameter parameter = {.type=rows.wide};
    XrLirRecordField fields[] = {{.type=0}, {.type=XR_LIR_I64}, {.type=0}};
    XrLirType press = 0;
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result=rows.button,.parameters=&parameter,.parameter_count=1},
        &press));
    OK(xr_lir_nullable_type(m, press, &fields[0].type));
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result=XR_LIR_I64,.parameters=&parameter,.parameter_count=1},
        &fields[2].type));
    XrLirStatus status = xr_lir_internal_define_recursive_type(m, rows.button, fields);
    fields[1].type = inherited;
    return status == XR_LIR_OK ? xr_lir_internal_define_recursive_type(m, rows.wide, fields) : status;
}
static void button_check(const XrLirModule *m, ButtonRows rows) {
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    XrLirType payload = 0;
    XrLirCallableType press, more;
    CHECK(xr_lir_class_parent(m, rows.wide) == rows.button && !xr_lir_class_parent(m, rows.button));
    CHECK(xr_lir_class_payload(m, rows.wide, &payload));
    OK(xr_lir_aggregate_fields(m, payload, &fields, &count));
    XrLirTypeView optional;
    CHECK(count == 3 && fields[0].flags == XR_LIR_RECORD_MUTABLE && !fields[1].flags);
    OK(xr_lir_type_view(m, fields[0].type, &optional));
    OK(xr_lir_callable_type_view(m, optional.element, &press));
    OK(xr_lir_callable_type_view(m, fields[2].type, &more));
    CHECK(press.result == rows.button && press.parameters[0].type == rows.wide && more.parameters[0].type == rows.wide);
}
static void type_pool_recursive_classes(void) {
    XrLirModule *source = NULL, *target = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &source));
    const ButtonRows rows = button_declare(source), again = button_declare(source);
    CHECK(rows.button != rows.wide && again.button == rows.button && again.wide == rows.wide);
    OK(button_define(source, rows, XR_LIR_I64));
    OK(button_define(source, again, XR_LIR_I64));
    button_check(source, rows);
    OK(xr_lir_module_finish(source, NULL));
    OK(xr_lir_verify(source, NULL));

    OK(xr_lir_module_create(NULL, &target));
    XrLirType shift = 0;
    ButtonRows received = {0};
    OK(xr_lir_fixed_array_type(target, XR_LIR_U8, 11, &shift));
    OK(xr_lir_import_type(target, source, rows.button, &received.button));
    OK(xr_lir_import_type(target, source, rows.wide, &received.wide));
    OK(xr_lir_module_finish(target, NULL));
    CHECK(received.button != rows.button &&
        xr_lir_constructed_type_count(target) == xr_lir_constructed_type_count(source) + 1);
    button_check(target, received);
    xr_lir_module_destroy(target);
    OK(xr_lir_rebuild(source, &copy));
    xr_lir_module_destroy(source);
    OK(xr_lir_verify(copy, NULL));
    button_check(copy, rows);
    xr_lir_module_destroy(copy);

    /* Every class of a finished module has its fields, and a derived class
     * starts with those of its parent. */
    for (unsigned wrong = 0; wrong < 2; ++wrong) {
        source = NULL;
        OK(xr_lir_module_create(NULL, &source));
        const ButtonRows open = button_declare(source);
        if (wrong) OK(button_define(source, open, XR_LIR_U64));
        CHECK(xr_lir_module_finish(source, NULL) != XR_LIR_OK);
        xr_lir_module_destroy(source);
    }
    source = NULL;
    OK(xr_lir_module_create(NULL, &source));
    const ButtonRows base = button_declare(source);
    const XrLirRecordIdentity other = {.module="test",.module_length=4,.name="Other",.name_length=5};
    const XrLirRecordField renamed[] = {{.name="push",.name_length=4,.flags=XR_LIR_RECORD_MUTABLE},
        {.name="n",.name_length=1}};
    XrLirType output = 0;
    CHECK(xr_lir_internal_declare_recursive_class(source, &other, renamed, 2, base.button, &output) ==
        XR_LIR_INVALID_ARGUMENT && !output);
    xr_lir_module_destroy(source);
}

static void type_pool_calls_and_state(void) {
    for (unsigned wrong = 0; wrong < 2; ++wrong) {
        XrLirModule *m = type_pool_identity();
        /* A finished source supplies its pool to a fresh writable receiver. */
        XrLirModule *target = NULL;
        OK(xr_lir_module_create(NULL, &target));
        OK(xr_lir_copy_types(target, m));
        xr_lir_module_destroy(m);
        XrLirType fixed = XR_LIR_TYPE_COUNT, actual = fixed;
        if (wrong) OK(xr_lir_fixed_array_type(target, XR_LIR_U8, 7, &actual));
        XrLirFunction callee = test_function(target, "callee", &fixed, 1, fixed);
        XrLirBlock body = test_block(target, callee, NULL, 0);
        XrLirValue input = {0};
        OK(xr_lir_function_parameter(target, callee, 0, &input));
        OK(xr_lir_set_entry(target, callee, body));
        test_return(target, body, input);
        XrLirFunction caller = test_function(target, "caller", &actual, 1, fixed);
        XrLirBlock block = test_block(target, caller, NULL, 0);
        OK(xr_lir_function_parameter(target, caller, 0, &input));
        OK(xr_lir_set_entry(target, caller, block));
        XrLirInstruction call = {.op = XR_LIR_CALL, .type = fixed, .callee = callee,
            .operands = &input, .operand_count = 1};
        XrLirValue output = {0};
        XrLirStatus status = xr_lir_emit_value(target, block, &call, &output);
        if (wrong) CHECK(status != XR_LIR_OK && !output.id);
        else {
            OK(status);
            test_return(target, block, output);
            OK(xr_lir_module_finish(target, NULL));
        }
        xr_lir_module_destroy(target);
    }

    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType fixed = 0;
    OK(xr_lir_fixed_array_type(m, XR_LIR_U8, 11, &fixed));
    XrLirStateModule module = {0};
    XrLirStateSlot slot = {.payload = fixed, .size = 11, .alignment = 1};
    XrLirStateLayout layout = {.modules = &module, .module_count = 1, .slots = &slot,
        .slot_count = 1, .payload_size = 11, .payload_alignment = 1};
    OK(xr_lir_set_state_layout(m, &layout));
    XrLirType parameters[] = {fixed, XR_LIR_STATE};
    XrLirFunction root = test_function(m, "state_fixed", parameters, 2, fixed);
    OK(xr_lir_set_state_entry(m, root));
    XrLirBlock block = test_block(m, root, NULL, 0);
    OK(xr_lir_set_entry(m, root, block));
    XrLirValue input = {0}, state = {0};
    OK(xr_lir_function_parameter(m, root, 0, &input));
    OK(xr_lir_function_parameter(m, root, 1, &state));
    XrLirInstruction instruction = {.op = XR_LIR_MODULE_BEGIN, .type = XR_LIR_UNIT,
        .operands = &state, .operand_count = 1};
    OK(xr_lir_emit_effect(m, block, &instruction));
    XrLirValue operands[] = {state, input};
    instruction = (XrLirInstruction){.op = XR_LIR_STATE_INITIALIZE, .type = XR_LIR_UNIT,
        .operands = operands, .operand_count = 2};
    OK(xr_lir_emit_effect(m, block, &instruction));
    instruction = (XrLirInstruction){.op = XR_LIR_MODULE_READY, .type = XR_LIR_UNIT,
        .operands = &state, .operand_count = 1};
    OK(xr_lir_emit_effect(m, block, &instruction));
    instruction.op = XR_LIR_STATE_REFERENCE;
    instruction.type = XR_LIR_STATE_REF;
    XrLirValue reference = {0}, result = {0};
    OK(xr_lir_emit_value(m, block, &instruction, &reference));
    instruction = (XrLirInstruction){.op = XR_LIR_STATE_READ, .type = fixed,
        .operands = &reference, .operand_count = 1};
    OK(xr_lir_emit_value(m, block, &instruction, &result));
    test_return(m, block, result);
    OK(xr_lir_module_finish(m, NULL));
    XrLirModule *copy = NULL;
    OK(xr_lir_rebuild(m, &copy));
    xr_lir_module_destroy(m);
    OK(xr_lir_state_layout_view(copy, &layout));
    XrLirTypeView shape;
    OK(xr_lir_type_view(copy, layout.slots[0].payload, &shape));
    CHECK(shape.count == 11 && layout.slots[0].size == 11);
    xr_lir_module_destroy(copy);
}
