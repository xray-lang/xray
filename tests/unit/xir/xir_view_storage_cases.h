/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_view_storage_cases.h - Mutable views and writes through an object keep the other owner
 *
 * KEY CONCEPT:
 *   Each refused allocation leaves the root, its alias and every loan as they were.
 */
#ifndef XIR_VIEW_STORAGE_CASES_H
#define XIR_VIEW_STORAGE_CASES_H
static size_t view_storage_case(size_t point) {
    const XrXirTypeNode nodes[] = {{.kind = XR_XIR_TYPE_ARRAY, .element = XR_XIR_I64},
        {.kind = XR_XIR_TYPE_CELL, .element = (XrXirType)256}};
    const XrXirTypes types = {nodes, 2, NULL, NULL};
    XrXirTypeArena *arena = NULL; XrXirDomain *domain = NULL;
    CHECK(value_compile_arena(&types, 65536, value_compile_limits(), &arena) == XR_XIR_VALUE_OK);
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    XrXirValueAdmission admission = {arena, domain, NULL, NULL, 65536};
    const XrXirValue numbers[] = {{XR_XIR_I64, 0, 17}, {XR_XIR_I64, 0, 29}, {XR_XIR_I64, 0, 43}};
    XrXirValue array = {0}, cell = {0}, output = {0}; XrXirFaultDetail fault = {0};
    CHECK(xr_xir_array_new((XrXirType)256, numbers, 3, &admission, &array) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_cell_new(domain, arena, (XrXirType)257, &array, &admission, &cell) == XR_XIR_VALUE_OK);
    const XirCell *holder = (const XirCell *)object_pointer(&cell);
    const XrXirCellAuthority authority = {&cell, &admission, 1}, child_authority = {&cell, &array, 2};
    const XrXirViewStorageSpec spec = {authority, 1, 2, XR_XIR_TYPE_MUT_SLICE};
    const XrXirViewStorageSpec child_spec = {child_authority, 1, 1, XR_XIR_TYPE_MUT_SLICE};
    const XrXirViewStorageSpec too_long = {child_authority, 1, 2, XR_XIR_TYPE_MUT_SLICE};
    XrXirViewStorage view = {0}, child = {0};
    size_t begin = value_compile_calls, blocks = value_compile_live; uint64_t bytes = domain->live_bytes;
    value_compile_fail_at = point == SIZE_MAX ? SIZE_MAX : begin + point;
    XrXirValueStatus status = xr_xir_view_storage_begin(&cell, NULL, &spec, &admission, &view);
    size_t sites = value_compile_calls - begin; value_compile_fail_at = SIZE_MAX;
    if (point != SIZE_MAX) {
        CHECK(status == XR_XIR_VALUE_OOM && view_storage_empty(&view) && xr_xir_cell_unborrowed(&cell));
        CHECK(holder->value.payload == array.payload);
        CHECK(value_compile_live == blocks && domain->live_bytes == bytes);
    } else {
        /* The alias keeps the old array; the view writes to a copy of its own. */
        CHECK(status == XR_XIR_VALUE_OK && holder->value.payload != array.payload);
        int64_t length = 0;
        CHECK(xr_xir_view_storage_len(&view, &authority, &admission, &length) == XR_XIR_VALUE_OK && length == 2);
        CHECK(xr_xir_view_storage_get(&view, &authority, 0, &admission, &output, &fault) == XR_XIR_VALUE_OK &&
            output.payload == 29);
        xr_xir_value_drop(&output);
        CHECK(xr_xir_view_storage_get(&view, &authority, 2, &admission, &output, &fault) == XR_XIR_VALUE_BOUNDS &&
            fault.index == 2 && fault.length == 2);
        CHECK(xr_xir_view_storage_reborrow(&view, &authority, &too_long, &admission, &child) != XR_XIR_VALUE_OK);
        CHECK(view_storage_empty(&child));
        CHECK(xr_xir_view_storage_reborrow(&view, &authority, &child_spec, &admission, &child) == XR_XIR_VALUE_OK);
        CHECK(xr_xir_view_storage_get(&child, &child_authority, 0, &admission, &output, &fault) ==
            XR_XIR_VALUE_OK && output.payload == 43);
        xr_xir_value_drop(&output);
        xr_xir_view_storage_end(&child); xr_xir_view_storage_end(&view);
        CHECK(xr_xir_cell_unborrowed(&cell));
    }
    xr_xir_value_drop(&array); xr_xir_value_drop(&cell);
    xr_xir_domain_drop(domain); xr_xir_compile_type_arena_drop(arena);
    CHECK(!value_compile_live);
    return sites;
}
static XrXirTypeArena *object_projection_arena(void) {
    const XrXirNominalFieldIdentity record_fields[] = {{{"items", 5}, XR_XIR_FIELD_MUTABLE},
        {{"sentinel", 8}, XR_XIR_FIELD_MUTABLE}};
    const XrXirNominalFieldIdentity class_fields[] = {{{"record", 6}, XR_XIR_FIELD_MUTABLE}};
    const XrXirNominalIdentity identities[] = {
        {{"rc", 2}, {"Record", 6}, 1, 0, record_fields, 2, XR_XIR_NOMINAL_STRUCT, NULL, 0, 0, {0}, 0},
        {{"rc", 2}, {"Owner", 5}, 1, 0, class_fields, 1, XR_XIR_NOMINAL_CLASS, NULL, 0, 0, {0}, 0}};
    const XrXirNominalTable table = {NULL, 2, identities};
    const XrXirType record[] = {(XrXirType)256, XR_XIR_I64}, object[] = {(XrXirType)257};
    const XrXirTypeNode nodes[] = {{.kind = XR_XIR_TYPE_ARRAY, .element = XR_XIR_I64},
        {.kind = XR_XIR_TYPE_NOMINAL, .nominal = {0, NULL, 0, record, 2}},
        {.kind = XR_XIR_TYPE_NOMINAL, .nominal = {1, NULL, 0, object, 1}}};
    const XrXirTypes types = {nodes, 3, &table, NULL}; XrXirTypeArena *arena = NULL;
    CHECK(value_compile_arena(&types, 65536, value_compile_limits(), &arena) == XR_XIR_VALUE_OK);
    return arena;
}
/* Write one element through object.record.items while an alias holds the items. */
static size_t object_projection_case(size_t point, bool bounds) {
    XrXirTypeArena *arena = object_projection_arena(); XrXirDomain *domain = NULL;
    CHECK(value_domain_new(1048576, &domain) == XR_XIR_VALUE_OK);
    XrXirValueAdmission admission = {arena, domain, NULL, NULL, 65536};
    XrXirValue number = {XR_XIR_I64, 0, 17}, array = {0}, record = {0}, object = {0}, out = {0};
    CHECK(xr_xir_array_new((XrXirType)256, &number, 1, &admission, &array) == XR_XIR_VALUE_OK);
    const XrXirValue fields[] = {array, {XR_XIR_I64, 0, 42}};
    CHECK(xr_xir_struct_new((XrXirType)257, fields, 2, &admission, &record) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_class_new((XrXirType)258, &record, 1, &admission, &object) == XR_XIR_VALUE_OK);
    xr_xir_value_drop(&record);
    XirObject *identity = object_pointer(&object);
    const XrXirStorageLayout *layout = class_body_layout(identity);
    const unsigned char *body = (const unsigned char *)((XirClassObject *)identity + 1) + layout->field_offsets[0];
    unsigned char original[16]; memcpy(original, body, sizeof(original));
    const XrXirValuePathStep steps[] = {{XR_XIR_PATH_FIELD, (XrXirType)258, 0},
        {XR_XIR_PATH_FIELD, (XrXirType)257, 0}, {XR_XIR_PATH_INDEX, (XrXirType)256, bounds ? 1 : 0}};
    const XrXirValuePath path = {steps, 3};
    const XrXirValuePlace place = {(XrXirType)258, &object.payload};
    XrXirFaultDetail fault = {0}; number.payload = 29;
    size_t begin = value_compile_calls, blocks = value_compile_live; uint64_t bytes = domain->live_bytes;
    value_compile_fail_at = point == SIZE_MAX ? SIZE_MAX : begin + point;
    XrXirValueStatus status = xr_xir_value_path_write(&place, &path, &number, &admission, &fault);
    size_t sites = value_compile_calls - begin; value_compile_fail_at = SIZE_MAX;
    CHECK(admission.scratch_bytes == 65536);
    if (point != SIZE_MAX || bounds) {
        CHECK(status == (bounds ? XR_XIR_VALUE_BOUNDS : XR_XIR_VALUE_OOM));
        CHECK(!memcmp(original, body, sizeof(original)));
        CHECK(value_compile_live == blocks && domain->live_bytes == bytes);
    } else {
        CHECK(status == XR_XIR_VALUE_OK);
        XrXirValue after = {(XrXirType)256, 0, 0}; memcpy(&after.payload, body, sizeof(after.payload));
        CHECK(after.payload != array.payload && !memcmp(body + 8, original + 8, 8));
        CHECK(xr_xir_array_get(&after, 0, &admission, &out, &fault) == XR_XIR_VALUE_OK && out.payload == 29);
        xr_xir_value_drop(&out);
    }
    CHECK(xr_xir_array_get(&array, 0, &admission, &out, &fault) == XR_XIR_VALUE_OK && out.payload == 17);
    xr_xir_value_drop(&out); xr_xir_value_drop(&array); xr_xir_value_drop(&object);
    xr_xir_domain_drop(domain); xr_xir_compile_type_arena_drop(arena);
    CHECK(!value_compile_live);
    return sites;
}
static void view_storage_cases(void) {
    size_t sites = view_storage_case(SIZE_MAX);
    CHECK(sites);
    for (size_t i = 0; i < sites; ++i) (void)view_storage_case(i);
    printf("Mutable view of a shared array: %zu allocation failures preserve it\n", sites);
    sites = object_projection_case(SIZE_MAX, false);
    CHECK(sites);
    for (size_t i = 0; i < sites; ++i) (void)object_projection_case(i, false);
    (void)object_projection_case(SIZE_MAX, true);
    printf("Write through an object: %zu allocation failures preserve its field\n", sites);
}
#endif // XIR_VIEW_STORAGE_CASES_H
