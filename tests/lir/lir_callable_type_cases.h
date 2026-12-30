/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_callable_type_cases.h - Exact signature identity and owner retirement
 */
static void callable_type_owners(void) {
    XrLirModule *source = NULL, *target = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &source));
    OK(xr_lir_module_create(NULL, &target));
    OK(xr_lir_module_create(NULL, &copy));
    XrLirCallableParameter parameter = {.type=XR_LIR_I64, .mode=XR_PARAM_READ};
    XrLirCallableType shape = {.parameters=&parameter, .parameter_count=1, .result=XR_LIR_I64};
    XrLirType ordinary = 0, again = 0, restricted = 0, escaping = 0, nested = 0;
    OK(xr_lir_callable_type(source, &shape, &ordinary));
    OK(xr_lir_callable_type(source, &shape, &again));
    CHECK(again == ordinary);
    shape.flags = XR_LIR_CALLABLE_NO_SUSPEND;
    OK(xr_lir_callable_type(source, &shape, &restricted));
    CHECK(restricted != ordinary);
    CHECK(xr_lir_callable_accepts(source, ordinary, restricted));
    CHECK(!xr_lir_callable_accepts(source, restricted, ordinary));
    for (unsigned n = 0; n < 3; ++n) {
        XrLirCallableParameter changed = parameter;
        XrLirCallableType wrong = shape;
        wrong.parameters = &changed;
        if (n == 0) changed.type = XR_LIR_U64;
        if (n == 1) wrong.result = XR_LIR_U64;
        if (n == 2) wrong.flags |= XR_LIR_CALLABLE_C_ABI;
        XrLirType different = 0;
        OK(xr_lir_callable_type(source, &wrong, &different));
        CHECK(!xr_lir_callable_accepts(source, ordinary, different));
    }
    /* Only a type that owns a block has an owner to hand over, and taking it
     * is a different contract from reading it. */
    XrLirCallableParameter handed = {.type=XR_LIR_I64, .mode=XR_PARAM_MOVE};
    XrLirCallableType handing = {.parameters=&handed, .parameter_count=1, .result=XR_LIR_I64};
    XrLirType moved = 0, read = 0;
    XrLirModule *refused = NULL;
    OK(xr_lir_module_create(NULL, &refused));
    CHECK(xr_lir_callable_type(refused, &handing, &moved) == XR_LIR_INVALID_ARGUMENT && !moved);
    xr_lir_module_destroy(refused);
    handed.type = XR_LIR_STRING;
    OK(xr_lir_callable_type(source, &handing, &moved));
    handed.mode = XR_PARAM_READ;
    OK(xr_lir_callable_type(source, &handing, &read));
    CHECK(!xr_lir_callable_accepts(source, read, moved) && !xr_lir_callable_accepts(source, moved, read));
    shape.flags = 0;
    parameter.type = ordinary;
    parameter.escaping = true;
    OK(xr_lir_callable_type(source, &shape, &escaping));
    CHECK(escaping != ordinary);
    parameter.escaping = false;
    XrLirType nonescaping = 0;
    OK(xr_lir_callable_type(source, &shape, &nonescaping));
    CHECK(!xr_lir_callable_accepts(source, escaping, nonescaping));
    CHECK(!xr_lir_callable_accepts(source, nonescaping, escaping));
    parameter.escaping = true;
    shape.result = restricted;
    OK(xr_lir_callable_type(source, &shape, &nested));
    parameter.type = XR_LIR_U64;
    parameter.escaping = false;
    XrLirCallableType view = {0};
    OK(xr_lir_callable_type_view(source, ordinary, &view));
    CHECK(view.parameters[0].type == XR_LIR_I64 && !view.parameters[0].escaping);
    XrLirType different = 0;
    shape.result = XR_LIR_U64;
    OK(xr_lir_callable_type(target, &shape, &different));
    CHECK(different == ordinary);
    XrLirType imported = 0;
    OK(xr_lir_import_type(target, source, nested, &imported));
    CHECK(imported != different);
    OK(xr_lir_callable_type_view(target, imported, &view));
    XrLirType received_parameter = view.parameters[0].type, received_result = view.result;
    CHECK(view.parameters[0].escaping);
    XrLirFunction f = test_function(source, "entry", NULL, 0, XR_LIR_UNIT);
    XrLirBlock block = test_block(source, f, NULL, 0);
    OK(xr_lir_set_entry(source, f, block));
    test_return(source, block, (XrLirValue){0});
    XrLirFunction receiver = test_function(source, "receiver", &nested, 1, XR_LIR_UNIT);
    XrLirBlock receiver_block = test_block(source, receiver, NULL, 0);
    OK(xr_lir_set_entry(source, receiver, receiver_block));
    test_return(source, receiver_block, (XrLirValue){0});
    OK(xr_lir_module_finish(source, NULL));
    OK(xr_lir_copy_types(copy, source));
    XrLirModule *rebuilt = NULL, *inlined = NULL, *propagated = NULL;
    OK(xr_lir_rebuild(source, &rebuilt));
    OK(xr_lir_inline(source, &inlined));
    OK(xr_lir_sccp(source, &propagated));
    xr_lir_module_destroy(source);
    XrLirModule *transforms[] = {rebuilt, inlined, propagated};
    for (unsigned i = 0; i < 3; ++i) {
        OK(xr_lir_verify(transforms[i], NULL));
        OK(xr_lir_callable_type_view(transforms[i], nested, &view));
        CHECK(view.parameters[0].type == ordinary && view.result == restricted);
        xr_lir_module_destroy(transforms[i]);
    }
    OK(xr_lir_callable_type_view(target, received_parameter, &view));
    CHECK(view.parameters[0].type == XR_LIR_I64 && !view.flags);
    OK(xr_lir_callable_type_view(target, received_result, &view));
    CHECK(view.flags == XR_LIR_CALLABLE_NO_SUSPEND);
    OK(xr_lir_callable_type_view(copy, nested, &view));
    CHECK(view.parameters[0].type == ordinary && view.result == restricted);
    XrLirTypeLayout layout = {.size=123};
    CHECK(xr_lir_type_layout(copy, nested, &layout) == XR_LIR_UNSUPPORTED && layout.size == 123);
    xr_lir_module_destroy(target);
    OK(xr_lir_callable_type_view(copy, ordinary, &view));
    CHECK(view.parameters[0].type == XR_LIR_I64);
    xr_lir_module_destroy(copy);
}

static XrLirType callable_fieldless_error(XrLirModule *m, const char *name) {
    XrLirRecordIdentity identity = {.module="fixture", .module_length=7,
        .name=name, .name_length=(uint32_t)strlen(name)};
    const XrLirSumVariant variants[] = {{.name="Missing", .name_length=7}, {.name="Bad", .name_length=3}};
    XrLirType error = 0;
    OK(xr_lir_error_sum_type(m, &identity, NULL, 0, variants, 2, &error));
    return error;
}

static void throwing_callable_type_identity(void) {
    XrLirModule *source = NULL, *target = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &source));
    OK(xr_lir_module_create(NULL, &target));
    OK(xr_lir_module_create(NULL, &copy));
    XrLirType parse_error = callable_fieldless_error(source, "ParseError");
    XrLirType other_error = callable_fieldless_error(source, "OtherError");
    XrLirRecordIdentity record = {.module="fixture", .module_length=7, .name="Item", .name_length=4};
    const XrLirRecordField field = {.name="text", .name_length=4, .type=XR_LIR_STRING};
    XrLirType item = 0;
    OK(xr_lir_record_type(source, &record, &field, 1, &item));
    XrLirCallableParameter text = {.type=XR_LIR_STRING, .mode=XR_PARAM_READ};
    XrLirCallableType signature = {.parameters=&text, .parameter_count=1, .result=item,
        .throws=true, .error_type=parse_error};
    XrLirType reader = 0, again = 0, quiet = 0, other = 0, plain = 0;
    OK(xr_lir_callable_type(source, &signature, &reader));
    OK(xr_lir_callable_type(source, &signature, &again));
    CHECK(reader == again);
    signature.flags = XR_LIR_CALLABLE_NO_SUSPEND;
    OK(xr_lir_callable_type(source, &signature, &quiet));
    CHECK(xr_lir_callable_accepts(source, reader, quiet));
    CHECK(!xr_lir_callable_accepts(source, quiet, reader));
    signature.error_type = other_error;
    OK(xr_lir_callable_type(source, &signature, &other));
    CHECK(other != quiet && !xr_lir_callable_accepts(source, quiet, other));
    signature.throws = false;
    signature.error_type = 0;
    OK(xr_lir_callable_type(source, &signature, &plain));
    CHECK(!xr_lir_callable_accepts(source, reader, plain) && !xr_lir_callable_accepts(source, plain, reader));

    /* Put a different, same-shaped Error at the source's ordinal in the receiver. */
    XrLirType unrelated = callable_fieldless_error(target, "UnrelatedError");
    CHECK(unrelated == parse_error);
    XrLirType imported = 0;
    OK(xr_lir_import_type(target, source, quiet, &imported));
    XrLirFunction f = test_function(source, "entry", NULL, 0, XR_LIR_UNIT);
    XrLirBlock body = test_block(source, f, NULL, 0);
    OK(xr_lir_set_entry(source, f, body));
    test_return(source, body, (XrLirValue){0});
    OK(xr_lir_module_finish(source, NULL));
    OK(xr_lir_copy_types(copy, source));
    xr_lir_module_destroy(source);

    OK(xr_lir_callable_type_view(copy, reader, &signature));
    CHECK(signature.throws && signature.result == item && signature.error_type == parse_error);
    OK(xr_lir_callable_type_view(target, imported, &signature));
    CHECK(signature.throws && signature.error_type != unrelated && signature.parameters[0].type == XR_LIR_STRING);
    XrLirRecordIdentity identity = {0};
    CHECK(xr_lir_error_sum_identity(target, signature.error_type, &identity));
    CHECK(identity.name_length == 10 && !memcmp(identity.name, "ParseError", 10));
    CHECK(xr_lir_record_identity(target, signature.result, &identity) == XR_LIR_OK);
    CHECK(identity.name_length == 4 && !memcmp(identity.name, "Item", 4));
    CHECK(xr_lir_internal_type_valid(target, imported, false));
    xr_lir_module_destroy(copy);
    xr_lir_module_destroy(target);
}

/* A signature names one error, with or without fields, or a union of them. */
static void throwing_callable_type_errors(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType errors[3] = {callable_fieldless_error(m, "ParseError"), try_error_type(m, "PayloadError")};
    OK(xr_lir_error_union_type(m, errors, 2, &errors[2]));
    for (unsigned n = 0; n < 3; ++n) {
        XrLirCallableType signature = {.result=XR_LIR_I64, .throws=true, .error_type=errors[n]}, found;
        XrLirType output = 0;
        OK(xr_lir_callable_type(m, &signature, &output));
        OK(xr_lir_callable_type_view(m, output, &found));
        CHECK(found.throws && found.error_type == errors[n]);
    }
    xr_lir_module_destroy(m);
}

static void throwing_callable_type_rejections(void) {
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirType error = callable_fieldless_error(m, "ParseError");
        XrLirCallableType signature = {.result=XR_LIR_I64, .throws=true, .error_type=error};
        switch (attempt) {
        case 0: signature.throws = false; break;
        case 1: signature.error_type = XR_LIR_I64; break;
        default: signature.flags = XR_LIR_CALLABLE_C_ABI | XR_LIR_CALLABLE_NO_SUSPEND; break;
        }
        XrLirType output = 0;
        CHECK(xr_lir_callable_type(m, &signature, &output) == XR_LIR_INVALID_ARGUMENT && !output);
        xr_lir_module_destroy(m);
    }
}

static void callable_type_rejections(void) {
    for (unsigned attempt = 0; attempt < 9; ++attempt) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirCallableParameter parameter = {.type=XR_LIR_I64, .mode=XR_PARAM_READ};
        XrLirCallableType shape = {.parameters=&parameter, .parameter_count=1, .result=XR_LIR_I64};
        switch (attempt) {
        case 0: shape.parameters = NULL; break;
        case 1: shape.flags = 128; break;
        case 2: shape.flags = XR_LIR_CALLABLE_C_ABI; break;
        case 3: parameter.mode = (XrParamMode)99; break;
        case 4: parameter.type = XR_LIR_TYPE_COUNT; break;
        case 5: parameter.array_element = XR_LIR_I64; break;
        case 6: shape.result = XR_LIR_ARRAY; break;
        case 7: shape.throws = true; break;
        default: parameter.mode = XR_PARAM_REF; break;
        }
        XrLirType output = 0;
        XrLirStatus expected = attempt == 7 ? XR_LIR_UNSUPPORTED : XR_LIR_INVALID_ARGUMENT;
        CHECK(xr_lir_callable_type(m, &shape, &output) == expected && !output);
        xr_lir_module_destroy(m);
    }
}

static void nullable_array_callable_shapes(void) {
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        XrLirModule *module = NULL;
        OK(xr_lir_module_create(NULL, &module));
        XrLirType bytes = 0, integers = 0;
        OK(xr_lir_nullable_array_type(module, XR_LIR_U8, &bytes));
        OK(xr_lir_nullable_array_type(module, XR_LIR_I64, &integers));
        XrLirCallableParameter parameter = {.type=bytes, .mode=XR_PARAM_READ};
        XrLirCallableType signature = {.parameters=&parameter, .parameter_count=1, .result=bytes};
        XrLirType read = 0, other = 0;
        OK(xr_lir_callable_type(module, &signature, &read));
        signature.result = integers;
        OK(xr_lir_callable_type(module, &signature, &other));
        CHECK(!xr_lir_callable_accepts(module, read, other));
        signature.result = bytes;
        parameter.type = integers;
        OK(xr_lir_callable_type(module, &signature, &other));
        CHECK(!xr_lir_callable_accepts(module, read, other));
        parameter.type = bytes;
        if (attempt < 2) {
            signature.flags = XR_LIR_CALLABLE_C_ABI | XR_LIR_CALLABLE_NO_SUSPEND;
            if (attempt == 0) parameter.type = XR_LIR_I64;
            else signature.result = XR_LIR_I64;
        } else {
            parameter.mode = attempt == 2 ? XR_PARAM_MOVE : XR_PARAM_REF;
        }
        XrLirType changed = 0;
        XrLirStatus status = xr_lir_callable_type(module, &signature, &changed);
        if (attempt == 2) {
            OK(status);
            CHECK(!xr_lir_callable_accepts(module, read, changed));
        } else CHECK(status == XR_LIR_INVALID_ARGUMENT && !changed);
        xr_lir_module_destroy(module);
    }
}

static void callable_parameter_contracts(void) {
    XrLirModule *module = NULL;
    OK(xr_lir_module_create(NULL, &module));
    XrLirType callable = 0;
    XrLirCallableType signature = {.result=XR_LIR_I64};
    OK(xr_lir_callable_type(module, &signature, &callable));
    XrLirType parameters[] = {XR_LIR_I64, callable, callable};
    XrLirFunctionCallableParameter rows[] = {
        {.parameter=1, .contract={.type=callable, .escaping=true}},
        {.parameter=2, .contract={.type=callable, .escaping=true}}
    };
    XrLirFunctionSpec spec = {.name="receiver", .name_length=8, .parameters=parameters,
        .parameter_count=3, .result=XR_LIR_UNIT, .callable_parameters=rows, .callable_parameter_count=2};
    XrLirFunction function = {0};
    OK(xr_lir_declare_function(module, &spec, &function));
    CHECK(module->functions[0].callable_parameters != rows);
    memset(rows, 0, sizeof(rows));
    OK(xr_lir_define_function(module, function));
    XrLirBlock block = test_block(module, function, NULL, 0);
    OK(xr_lir_set_entry(module, function, block));
    test_return(module, block, (XrLirValue){0});
    OK(xr_lir_module_finish(module, NULL));
    XrLirFunctionData *data = &module->functions[0];
    XrLirFunctionCallableParameter *owned = data->callable_parameters;
    for (unsigned mutation = 0; mutation < 9; ++mutation) {
        XrLirFunctionCallableParameter saved = owned[0];
        if (mutation == 0) owned[0].parameter = 0;
        if (mutation == 1) owned[0].contract.type = XR_LIR_I64;
        if (mutation == 2) owned[0].contract.array_element = XR_LIR_I64;
        if (mutation == 3) owned[0].contract.mode = (XrParamMode)99;
        if (mutation == 4) data->callable_parameter_count = 1;
        if (mutation == 5) data->callable_parameters = NULL;
        if (mutation == 6) data->callable_parameter_count = 0;
        if (mutation == 7) owned[0].contract.mode = XR_PARAM_REF;
        if (mutation == 8) owned[0].contract.mode = XR_PARAM_MOVE;
        CHECK(xr_lir_verify(module, NULL) != XR_LIR_OK);
        owned[0] = saved;
        data->callable_parameters = owned;
        data->callable_parameter_count = 2;
    }
    XrLirModule *copies[3] = {0};
    OK(xr_lir_rebuild(module, &copies[0]));
    OK(xr_lir_inline(module, &copies[1]));
    OK(xr_lir_sccp(module, &copies[2]));
    for (unsigned i = 0; i < 3; ++i) CHECK(copies[i]->functions[0].callable_parameters != owned);
    xr_lir_module_destroy(module);
    for (unsigned i = 0; i < 3; ++i) {
        XrLirFunctionView view = {0};
        OK(xr_lir_verify(copies[i], NULL));
        OK(xr_lir_function_view(copies[i], (XrLirFunction){copies[i], 1}, &view));
        CHECK(!copies[i]->functions[0].closure.callable && view.callable_parameter_count == 2);
        CHECK(view.callable_parameters[0].parameter == 1 && view.callable_parameters[0].contract.escaping &&
            view.callable_parameters[0].contract.type == callable && view.callable_parameters[0].contract.mode == XR_PARAM_READ);
        CHECK(view.callable_parameters[1].parameter == 2 && view.callable_parameters[1].contract.escaping &&
            view.callable_parameters[1].contract.type == callable && view.callable_parameters[1].contract.mode == XR_PARAM_READ);
        xr_lir_module_destroy(copies[i]);
    }
    puts("callable formal contracts own exact rows across transforms and producer retirement");
}

static void callable_reference_shapes(void) {
    XrLirModule *module = NULL;
    OK(xr_lir_module_create(NULL, &module));
    XrLirType optional = 0, optional_ref = 0;
    OK(xr_lir_nullable_type(module, XR_LIR_I64, &optional));
    OK(xr_lir_value_ref_type(module, optional, &optional_ref));
    const XrLirType references[] = {XR_LIR_I64_REF, XR_LIR_STRING_REF, XR_LIR_ARRAY_REF, optional_ref};
    for (unsigned c = 0; c < sizeof(references) / sizeof(references[0]); ++c) {
        XrLirCallableParameter parameter = {.type=references[c], .mode=XR_PARAM_REF,
            .array_element=references[c] == XR_LIR_ARRAY_REF ? XR_LIR_I64 : 0};
        XrLirCallableType signature = {.parameters=&parameter, .parameter_count=1, .result=XR_LIR_UNIT};
        XrLirType type = 0;
        OK(xr_lir_callable_type(module, &signature, &type));
        XrLirCallableType view;
        OK(xr_lir_callable_type_view(module, type, &view));
        CHECK(view.parameters[0].type == references[c] && view.parameters[0].mode == XR_PARAM_REF);
        XrParamMode values[] = {XR_PARAM_READ, XR_PARAM_MOVE};
        for (unsigned m = 0; m < sizeof(values) / sizeof(values[0]); ++m) {
            XrLirModule *invalid = NULL;
            OK(xr_lir_module_create(NULL, &invalid));
            if (references[c] == optional_ref) {
                OK(xr_lir_nullable_type(invalid, XR_LIR_I64, &optional));
                OK(xr_lir_value_ref_type(invalid, optional, &parameter.type));
            }
            parameter.mode = values[m];
            XrLirType rejected = 0;
            CHECK(xr_lir_callable_type(invalid, &signature, &rejected) == XR_LIR_INVALID_ARGUMENT && !rejected);
            xr_lir_module_destroy(invalid);
        }
    }
    const XrLirType elements[] = {XR_LIR_I64, XR_LIR_U8};
    for (unsigned n = 0; n < sizeof(elements) / sizeof(elements[0]); ++n) {
        XrLirType slice = 0, type = 0;
        OK(xr_lir_slice_type(module, elements[n], &slice));
        XrLirCallableParameter parameter = {.type=slice, .mode=XR_PARAM_READ};
        XrLirCallableType signature = {.parameters=&parameter, .parameter_count=1, .result=XR_LIR_UNIT};
        OK(xr_lir_callable_type(module, &signature, &type));
        XrLirCallableType view;
        OK(xr_lir_callable_type_view(module, type, &view));
        CHECK(view.parameters[0].type == slice && view.parameters[0].mode == XR_PARAM_READ);
    }
    OK(xr_lir_module_finish(module, NULL));
    OK(xr_lir_verify(module, NULL));
    xr_lir_module_destroy(module);
    /* A call lends a reference to a variable, never the variable. */
    const XrLirType cells[] = {XR_LIR_I64_CELL, XR_LIR_STRING_CELL, XR_LIR_ARRAY_CELL, XR_LIR_VIEW_CELL, 0};
    for (unsigned c = 0; c < sizeof(cells) / sizeof(cells[0]); ++c) {
        XrLirModule *invalid = NULL;
        OK(xr_lir_module_create(NULL, &invalid));
        XrLirCallableParameter parameter = {.type=cells[c], .mode=XR_PARAM_REF,
            .array_element=cells[c] == XR_LIR_ARRAY_CELL ? XR_LIR_I64 : 0};
        if (!cells[c]) OK(xr_lir_cell_type(invalid, (XrLirCellType){XR_LIR_I64, 0}, &parameter.type));
        XrLirCallableType signature = {.parameters=&parameter, .parameter_count=1, .result=XR_LIR_UNIT};
        XrLirType rejected = 0;
        CHECK(xr_lir_callable_type(invalid, &signature, &rejected) == XR_LIR_INVALID_ARGUMENT && !rejected);
        xr_lir_module_destroy(invalid);
    }
}
