/* Copyright (c) 2026 Xinglei Xu. MIT License. */

/* The fields of a class that holds a function over the class itself. */
static XrLirType self_naming_class(XrLirModule *m, XrLirType *callable) {
    XrLirType owner = 0, optional = 0;
    OK(xr_lir_internal_class_declare(m, &owner));
    XrLirCallableParameter parameter = {.type = owner};
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result = owner, .parameters = &parameter, .parameter_count = 1},
        callable));
    OK(xr_lir_nullable_type(m, *callable, &optional));
    const XrLirRecordField fields[] = {{"press", 5, optional, 0, 0}, {"n", 1, XR_LIR_I64, 0, 0}};
    XrLirRecordIdentity identity = {.module = "fixture", .module_length = 7, .name = "Button", .name_length = 6};
    CHECK(xr_lir_internal_class_is_open(m, owner));
    CHECK(xr_lir_internal_signature_object(m, *callable, owner) == owner);
    OK(xr_lir_internal_class_define(m, owner, &identity, fields, 2, 0));
    CHECK(!xr_lir_internal_class_is_open(m, owner));
    return owner;
}

static void open_class_keeps_one_row(void) {
    XrLirModule *m = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType callable = 0, owner = self_naming_class(m, &callable), again = 0, payload = 0, optional = 0;
    /* The signature still names a later row after the fields are there. */
    CHECK(xr_lir_internal_signature_object(m, callable, owner) == owner);
    CHECK(xr_lir_class_payload(m, owner, &payload) && payload > callable && callable > owner);
    OK(xr_lir_internal_class_type(m, payload, 0, &again));
    CHECK(again == owner);
    XrLirCallableParameter parameter = {.type = owner};
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result = owner, .parameters = &parameter, .parameter_count = 1},
        &again));
    CHECK(again == callable);
    /* Now it is a class like every other one. */
    OK(xr_lir_nullable_type(m, owner, &optional));
    XrLirFunction root = test_function(m, "root", NULL, 0, XR_LIR_UNIT);
    XrLirBlock entry = test_block(m, root, NULL, 0);
    OK(xr_lir_set_entry(m, root, entry));
    test_return(m, entry, (XrLirValue){0});
    OK(xr_lir_module_finish(m, NULL));

    OK(xr_lir_module_create(NULL, &copy));
    OK(xr_lir_copy_types(copy, m));
    CHECK(xr_lir_class_payload(copy, owner, &again) && again == payload);
    CHECK(xr_lir_internal_signature_object(copy, callable, owner) == owner);
    OK(xr_lir_internal_class_type(copy, payload, 0, &again));
    CHECK(again == owner);
    xr_lir_module_destroy(copy);

    /* An import keeps its rows in the order of their needs, which has no place
     * for such a class. */
    copy = NULL;
    OK(xr_lir_module_create(NULL, &copy));
    CHECK(xr_lir_import_type(copy, m, optional, &again) == XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(copy);

    XrLirModule *rebuilt = NULL;
    OK(xr_lir_rebuild(m, &rebuilt));
    OK(xr_lir_verify(rebuilt, NULL));
    CHECK(xr_lir_class_payload(rebuilt, owner, &again) && again == payload);
    xr_lir_module_destroy(rebuilt);
    xr_lir_module_destroy(m);
}

/* Two open classes that name each other stay two types. */
static void open_classes_stay_apart(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType first = 0, second = 0, forth = 0, back = 0;
    OK(xr_lir_internal_class_declare(m, &first));
    OK(xr_lir_internal_class_declare(m, &second));
    CHECK(first != second);
    XrLirCallableParameter parameter = {.type = first};
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result = second, .parameters = &parameter, .parameter_count = 1},
        &forth));
    parameter.type = second;
    OK(xr_lir_callable_type(m, &(XrLirCallableType){.result = first, .parameters = &parameter, .parameter_count = 1},
        &back));
    CHECK(forth != back);
    XrLirRecordIdentity identity = {.module = "fixture", .module_length = 7, .name = "A", .name_length = 1};
    XrLirRecordField field = {"f", 1, back, 0, 0};
    OK(xr_lir_internal_class_define(m, first, &identity, &field, 1, 0));
    CHECK(!xr_lir_internal_class_is_open(m, first) && xr_lir_internal_class_is_open(m, second));
    identity.name = "B";
    field.type = forth;
    OK(xr_lir_internal_class_define(m, second, &identity, &field, 1, 0));
    XrLirType rows[2] = {0};
    CHECK(xr_lir_class_payload(m, first, &rows[0]) && xr_lir_class_payload(m, second, &rows[1]) && rows[0] != rows[1]);
    xr_lir_module_destroy(m);
}

/* Only the position itself in a signature may name a class without its fields.
 * The same uses of a class with fields are fine. */
static void open_class_rejections(void) {
    for (unsigned mode = 0; mode < 18; ++mode) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType owner = 0, output = 0;
        bool open = mode < 11;
        if (open) OK(xr_lir_internal_class_declare(m, &owner));
        else {
            XrLirType callable = 0;
            owner = self_naming_class(m, &callable);
        }
        XrLirRecordIdentity identity = {.module = "fixture", .module_length = 7, .name = "Row", .name_length = 3};
        XrLirRecordField field = {"f", 1, owner, 0, 0};
        XrLirCallableParameter parameter = {.type = XR_LIR_ARRAY, .array_element = owner};
        XrLirStatus status = XR_LIR_OK;
        switch (open ? mode : mode - 11) {
            case 0: status = xr_lir_nullable_type(m, owner, &output); break;
            case 1: status = xr_lir_record_type(m, &identity, &field, 1, &output); break;
            case 2: status = xr_lir_internal_named_class_type(m, &identity, &field, 1, 0, &output); break;
            case 3: { /* A derived class starts with the fields of its parent. */
                XrLirRecordField fields[2] = {{"press", 5, 0, 0, 0}, {"n", 1, XR_LIR_I64, 0, 0}};
                parameter = (XrLirCallableParameter){.type = owner};
                OK(xr_lir_callable_type(m, &(XrLirCallableType){.result = owner, .parameters = &parameter,
                    .parameter_count = 1}, &fields[0].type));
                OK(xr_lir_nullable_type(m, fields[0].type, &fields[0].type));
                status = xr_lir_internal_named_class_type(m, &identity, fields, 2, owner, &output);
                break;
            }
            case 4: { /* An argument of a generic declaration. */
                const XrLirRecordArgument argument = {.type = owner};
                field.type = XR_LIR_I64;
                identity.arguments = &argument;
                identity.argument_count = 1;
                status = xr_lir_record_type(m, &identity, &field, 1, &output);
                break;
            }
            case 5: status = xr_lir_tuple_type(m, &(XrLirRecordField){.type = owner}, 1, &output); break;
            case 6:
                if (!open) OK(xr_lir_require_inline_array_element(m, owner));
                status = xr_lir_callable_type(m, &(XrLirCallableType){.result = XR_LIR_I64, .parameters = &parameter,
                    .parameter_count = 1}, &output);
                break;
            case 7:
                if (!open) OK(xr_lir_require_inline_array_element(m, owner));
                status = xr_lir_callable_type(m, &(XrLirCallableType){.result = XR_LIR_ARRAY, .result_element = owner},
                    &output);
                break;
            case 8: status = xr_lir_internal_class_define(m, owner, &identity, &field, 1, 0); break;
            case 9: { /* It gets its fields once. */
                field.type = XR_LIR_I64;
                OK(xr_lir_internal_class_define(m, owner, &identity, &field, 1, 0));
                identity.name = "Two";
                status = xr_lir_internal_class_define(m, owner, &identity, &field, 1, 0);
                break;
            }
            default: { /* A finished module has the fields of all its classes. */
                XrLirFunction root = test_function(m, "root", NULL, 0, XR_LIR_UNIT);
                XrLirBlock entry = test_block(m, root, NULL, 0);
                OK(xr_lir_set_entry(m, root, entry));
                test_return(m, entry, (XrLirValue){0});
                status = xr_lir_module_finish(m, NULL);
                break;
            }
        }
        if ((status == XR_LIR_OK) == open) fprintf(stderr, "open class mode %u: status %d\n", mode, (int)status);
        CHECK(open ? status != XR_LIR_OK && !output : status == XR_LIR_OK);
        xr_lir_module_destroy(m);
    }
}

static void open_class_type_cases(void) {
    open_class_keeps_one_row();
    open_classes_stay_apart();
    open_class_rejections();
    puts("a class before its fields is named by signatures only");
}
