/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * lir_record_identity_cases.h - Nominal identity, schema and receiving boundaries
 */
#include "base/xhash.h"

static void record_schema_conflicts(void) {
    for (unsigned conflict = 0; conflict < 6; ++conflict) {
        XrLirModule *m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordArgument actual = {.type=XR_LIR_I64};
        XrLirRecordIdentity id = {.module="ab", .module_length=2, .name="Value", .name_length=5,
            .arguments=&actual, .argument_count=1};
        XrLirRecordField fields[] = {{"value", 5, XR_LIR_I64, 0, 0}, {"extra", 5, XR_LIR_I64, 0, 0}};
        XrLirType first, untouched = XR_LIR_I64;
        OK(xr_lir_record_type(m, &id, fields, 1, &first));
        actual.type = XR_LIR_STRING;
        fields[0].type = XR_LIR_STRING;
        uint32_t count = 1;
        switch (conflict) {
            case 0: fields[0].name = "other"; break;
            case 1: fields[0].flags = XR_LIR_RECORD_PRIVATE; break;
            case 2: count = 2; break;
            case 3: id.exported = 1; break;
            case 4: id.flags = XR_LIR_RECORD_MODULE_LITERAL; break;
            // Reusing an exact instance also fixes its concrete field types.
            case 5: actual.type = XR_LIR_I64; break;
        }
        CHECK(xr_lir_record_type(m, &id, fields, count, &untouched) == XR_LIR_INVALID_ARGUMENT);
        CHECK(untouched == XR_LIR_I64 && m->type_count == 1 && m->record_declarations.count == 1);
        xr_lir_module_destroy(m);
    }
}

static void record_index_corruption(XrLirModule *m, XrLirType record, XrLirType later, XrLirType optional) {
    XrLirDeclarationIndex *index = &m->record_declarations;
    uint32_t ordinal = record - XR_LIR_TYPE_COUNT + 1;
    uint32_t slot = 0, empty = 0;
    while (slot < index->capacity && index->slots[slot] != ordinal) ++slot;
    while (empty < index->capacity && index->slots[empty]) ++empty;
    CHECK(slot < index->capacity && empty < index->capacity);
    uint32_t *slots = index->slots;
    index->slots = NULL;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    index->slots = slots;
    --index->capacity;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    ++index->capacity;
    index->slots[slot] = m->type_count + 1;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    index->slots[slot] = optional - XR_LIR_TYPE_COUNT + 1;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    // An equivalent specialization cannot replace the first declaration.
    index->slots[slot] = later - XR_LIR_TYPE_COUNT + 1;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    index->slots[slot] = 0;
    --index->count;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    index->slots[slot] = ordinal;
    ++index->count;
    index->slots[empty] = ordinal;
    ++index->count;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    index->slots[empty] = 0;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    --index->count;
    OK(xr_lir_verify(m, NULL));
}

static void record_declaration_growth(void) {
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirType optional, a, b, split, other, again;
    OK(xr_lir_nullable_type(m, XR_LIR_I64, &optional));
    XrLirRecordField field = {"value", 5, XR_LIR_I64, 0, 0};
    XrLirRecordArgument actual = {.type=XR_LIR_I64};
    XrLirRecordIdentity id = {.module="ab", .module_length=2, .name="Value", .name_length=5,
        .arguments=&actual, .argument_count=1};
    OK(xr_lir_record_type(m, &id, &field, 1, &a));
    actual.type = XR_LIR_STRING;
    field.type = XR_LIR_STRING;
    OK(xr_lir_record_type(m, &id, &field, 1, &b));
    CHECK(a != b && m->record_declarations.count == 1);

    // Both keys hash the bytes "abValue", but the module boundary differs.
    XrLirRecordIdentity key = {.module="a", .module_length=1, .name="bValue", .name_length=6};
    CHECK(xr_hash_bytes_update(xr_hash_bytes(id.module, 2), id.name, 5) ==
          xr_hash_bytes_update(xr_hash_bytes(key.module, 1), key.name, 6));
    OK(xr_lir_record_type(m, &key, NULL, 0, &split));
    key = (XrLirRecordIdentity){.module="cd", .module_length=2, .name="Value", .name_length=5};
    OK(xr_lir_record_type(m, &key, NULL, 0, &other));
    CHECK(split != other && m->record_declarations.count == 3);
    uint32_t capacity = m->record_declarations.capacity;
    char name[16];
    key.name = name;
    for (unsigned i = 0; i < 96; ++i) {
        CHECK(snprintf(name, sizeof(name), "Extra%03u", i) == 8);
        key.name_length = 8;
        OK(xr_lir_record_type(m, &key, NULL, 0, &again));
    }
    CHECK(m->record_declarations.capacity > capacity && m->record_declarations.count == 99);
    OK(xr_lir_record_type(m, &id, &field, 1, &again));
    CHECK(again == b && m->record_declarations.count == 99);
    OK(xr_lir_module_finish(m, NULL));
    record_index_corruption(m, a, b, optional);
    // This is a valid individual record but conflicts with its sibling's schema.
    m->types[b - XR_LIR_TYPE_COUNT].record.exported = 1;
    CHECK(xr_lir_verify(m, NULL) == XR_LIR_VERIFY_ERROR);
    m->types[b - XR_LIR_TYPE_COUNT].record.exported = 0;
    OK(xr_lir_verify(m, NULL));
    xr_lir_module_destroy(m);
}

static void function_name_growth(void) {
    static const char first[] = "f2dc42c86", second[] = "fcc6c4bab";
    CHECK(xr_hash_bytes(first, sizeof(first) - 1) == xr_hash_bytes(second, sizeof(second) - 1));
    XrLirModule *m = NULL;
    OK(xr_lir_module_create(NULL, &m));
    char name[16] = "f2dc42c86";
    XrLirFunctionSpec spec = {.name=name, .name_length=sizeof(first) - 1, .result=XR_LIR_I64};
    XrLirFunction f;
    OK(xr_lir_declare_function(m, &spec, &f));
    CHECK(f.id == 1);
    memcpy(name, second, sizeof(second));
    OK(xr_lir_declare_function(m, &spec, &f));
    CHECK(f.id == 2);
    uint32_t capacity = m->function_names.capacity, functions = m->function_capacity;
    for (unsigned i = 0; i < 96; ++i) {
        CHECK(snprintf(name, sizeof(name), "helper%03u", i) == 9);
        OK(xr_lir_declare_function(m, &spec, &f));
        CHECK(f.id == i + 3);
    }
    CHECK(m->function_names.capacity > capacity && m->function_capacity > functions);
    CHECK(m->function_count == 98 && m->function_names.count == 98);
    CHECK(!memcmp(m->functions[0].name, first, sizeof(first) - 1));
    CHECK(!memcmp(m->functions[1].name, second, sizeof(second) - 1));
    spec.name = second;
    spec.result = XR_LIR_I1;
    CHECK(xr_lir_declare_function(m, &spec, &f) == XR_LIR_INVALID_ARGUMENT);
    CHECK(!f.id && !f.module && m->function_count == 98 && m->function_names.count == 98);
    xr_lir_module_destroy(m);
}

/* An Array argument names its element. The element must be a type that is there
 * and that an Array can have, and it is part of the identity. */
static void record_array_arguments(void) {
    static const char *const row_names[] = {"First", "Second"};
    XrLirModule *m = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &m));
    XrLirRecordField scalar = {.name="n", .name_length=1, .type=XR_LIR_I64};
    XrLirType rows[2], slots[4], again, received;
    for (unsigned r = 0; r < 2; ++r) {
        XrLirRecordIdentity row = {.module="test", .module_length=4, .name=row_names[r],
            .name_length=(uint32_t)strlen(row_names[r])};
        OK(xr_lir_record_type(m, &row, &scalar, 1, &rows[r]));
        OK(xr_lir_require_inline_array_element(m, rows[r]));
    }
    XrLirRecordArgument actual = {.type=XR_LIR_ARRAY, .array_element=rows[0], .source_type=70};
    XrLirRecordIdentity slot = {.module="test", .module_length=4, .name="Slot", .name_length=4,
        .arguments=&actual, .argument_count=1};
    XrLirRecordField value = {.name="value", .name_length=5, .type=XR_LIR_ARRAY, .array_element=rows[0]};
    OK(xr_lir_record_type(m, &slot, &value, 1, &slots[0]));
    OK(xr_lir_record_type(m, &slot, &value, 1, &again));
    CHECK(again == slots[0]);
    /* The same physical element under another name of the producer. */
    actual.source_type = 71;
    OK(xr_lir_record_type(m, &slot, &value, 1, &slots[1]));
    actual.array_element = value.array_element = rows[1];
    OK(xr_lir_record_type(m, &slot, &value, 1, &slots[2]));
    /* No field has to keep a value of the argument. */
    XrLirRecordIdentity tag = slot;
    tag.name = "Tag"; tag.name_length = 3;
    OK(xr_lir_record_type(m, &tag, &scalar, 1, &slots[3]));
    for (unsigned a = 0; a < 4; ++a)
        for (unsigned b = 0; b < a; ++b) CHECK(slots[a] != slots[b]);
    OK(xr_lir_array_catalog_install(m));
    OK(xr_lir_module_finish(m, NULL));
    OK(xr_lir_verify(m, NULL));

    /* Another numbering of the receiving pool keeps the names of the rows. */
    OK(xr_lir_module_create(NULL, &copy));
    OK(xr_lir_nullable_type(copy, XR_LIR_I64, &again));
    const XrLirType wanted[] = {slots[3], slots[0], slots[2]};
    for (unsigned n = 0; n < 3; ++n) {
        const unsigned row = n != 1;
        XrLirRecordIdentity identity;
        OK(xr_lir_import_type(copy, m, wanted[n], &received));
        OK(xr_lir_record_identity(copy, received, &identity));
        CHECK(received != wanted[n] && identity.argument_count == 1 && identity.arguments[0].type == XR_LIR_ARRAY);
        XrLirType element = identity.arguments[0].array_element;
        CHECK(xr_lir_inline_array_ordinal(copy, element) && identity.arguments[0].source_type == (row ? 71u : 70u));
        const XrLirRecordField *fields; uint32_t count;
        OK(xr_lir_aggregate_fields(copy, received, &fields, &count));
        CHECK(count == 1 && (n ? fields[0].type == XR_LIR_ARRAY && fields[0].array_element == element :
            fields[0].type == XR_LIR_I64));
        OK(xr_lir_record_identity(copy, element, &identity));
        CHECK(identity.name_length == strlen(row_names[row]) &&
            !memcmp(identity.name, row_names[row], identity.name_length));
    }
    OK(xr_lir_array_catalog_install(copy));
    OK(xr_lir_module_finish(copy, NULL));
    OK(xr_lir_verify(copy, NULL));
    xr_lir_module_destroy(copy);
    xr_lir_module_destroy(m);

    for (unsigned refused = 0; refused < 4; ++refused) {
        m = NULL;
        OK(xr_lir_module_create(NULL, &m));
        XrLirRecordIdentity row = {.module="test", .module_length=4, .name="Row", .name_length=3};
        OK(xr_lir_record_type(m, &row, &scalar, 1, &rows[0]));
        actual = (XrLirRecordArgument){.type=XR_LIR_ARRAY, .array_element=rows[0]};
        if (refused == 0) actual.array_element = XR_LIR_TYPE_INVALID;
        /* Case 1: no Array of the module has such rows. */
        if (refused == 2) actual.array_element = rows[0] + 1;
        if (refused == 3) {
            OK(xr_lir_require_inline_array_element(m, rows[0]));
            actual.type = rows[0];
        }
        CHECK(xr_lir_record_type(m, &tag, &scalar, 1, &again) == XR_LIR_INVALID_ARGUMENT);
        xr_lir_module_destroy(m);
    }
}

static void record_identity_cases(void) {
    record_schema_conflicts();
    record_array_arguments();
    record_declaration_growth();
    function_name_growth();
    XrLirModule *m = NULL, *copy = NULL;
    OK(xr_lir_module_create(NULL, &m)); OK(xr_lir_module_create(NULL, &copy));
    char module[] = "alpha", name[] = "Value", last[] = "z", first[] = "a";
    XrLirRecordField fields[] = {{last,1,XR_LIR_I64,XR_LIR_RECORD_MUTABLE, 0}, {first,1,XR_LIR_STRING,XR_LIR_RECORD_PRIVATE, 0}};
    XrLirRecordArgument actual = {.type=XR_LIR_ARRAY,.array_element=XR_LIR_I64};
    XrLirRecordIdentity identity = {.module=module,.module_length=5,.name=name,.name_length=5,
        .arguments=&actual,.argument_count=1,.exported=1,.flags=XR_LIR_RECORD_MODULE_LITERAL};
    XrLirType a, b, c, d, again, received;
    OK(xr_lir_record_type(m,&identity,fields,2,&a));
    OK(xr_lir_record_type(m,&identity,fields,2,&again)); CHECK(a==again);
    actual.array_element=XR_LIR_STRING;
    OK(xr_lir_record_type(m,&identity,fields,2,&b)); CHECK(a!=b);
    identity.module="other";
    OK(xr_lir_record_type(m,&identity,fields,2,&c)); CHECK(c!=a && c!=b);
    identity.name="Other";
    OK(xr_lir_record_type(m,&identity,fields,2,&d)); CHECK(d!=a && d!=b && d!=c);
    memset(module,'x',5); memset(name,'x',5); last[0]='x'; first[0]='x';
    actual=(XrLirRecordArgument){.type=XR_LIR_PTR};
    OK(xr_lir_module_finish(m,NULL));
    OK(xr_lir_copy_types(copy,m));
    OK(xr_lir_import_type(copy,m,a,&received)); CHECK(a==received);
    xr_lir_module_destroy(m); m=NULL;
    OK(xr_lir_record_identity(copy,received,&identity));
    CHECK(identity.module_length==5 && !memcmp(identity.module,"alpha",5) &&
        identity.name_length==5 && !memcmp(identity.name,"Value",5) && identity.exported==1 &&
        identity.flags==XR_LIR_RECORD_MODULE_LITERAL && identity.argument_count==1 &&
        identity.arguments[0].type==XR_LIR_ARRAY && identity.arguments[0].array_element==XR_LIR_I64);
    const XrLirRecordField *owned; uint32_t count;
    OK(xr_lir_aggregate_fields(copy,received,&owned,&count));
    CHECK(count==2 && owned[0].name[0]=='z' && owned[1].name[0]=='a' &&
        owned[0].flags==XR_LIR_RECORD_MUTABLE && owned[1].flags==XR_LIR_RECORD_PRIVATE);
    OK(xr_lir_module_finish(copy,NULL)); OK(xr_lir_verify(copy,NULL)); xr_lir_module_destroy(copy);
    for (unsigned conflict=0;conflict<9;++conflict) {
        OK(xr_lir_module_create(NULL,&m));
        XrLirRecordField field={"value",5,XR_LIR_I64,0, 0};
        identity=(XrLirRecordIdentity){.module="test",.module_length=4,.name="Value",.name_length=5};
        OK(xr_lir_record_type(m,&identity,&field,1,&a));
        if(conflict==0) field.type=XR_LIR_STRING;
        if(conflict==1) field.name="other";
        if(conflict==2) field.flags=XR_LIR_RECORD_MUTABLE;
        if(conflict==3) identity.exported=1;
        if(conflict==4) identity.flags=XR_LIR_RECORD_MODULE_LITERAL;
        if(conflict==5) { actual=(XrLirRecordArgument){.type=XR_LIR_I64};identity.arguments=&actual;identity.argument_count=1; }
        if(conflict==6) identity.module="te\0t";
        if(conflict==7) identity.name=NULL;
        if(conflict==8) field.flags=XR_LIR_RECORD_PRIVATE|XR_LIR_RECORD_PROTECTED;
        XrLirType untouched=XR_LIR_I64;
        CHECK(xr_lir_record_type(m,&identity,&field,1,&untouched)==XR_LIR_INVALID_ARGUMENT && untouched==XR_LIR_I64);
        xr_lir_module_destroy(m); m=NULL;
    }
    OK(xr_lir_module_create(NULL,&m));
    XrLirRecordField duplicate[]={{"x",1,XR_LIR_I64,0, 0},{"x",1,XR_LIR_I64,0, 0}};
    identity=(XrLirRecordIdentity){.module="test",.module_length=4,.name="Bad",.name_length=3};
    CHECK(xr_lir_record_type(m,&identity,duplicate,2,&a)==XR_LIR_INVALID_ARGUMENT);
    xr_lir_module_destroy(m);
}
