/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_values.c - Strings, arrays and records that outlive their producers
 *
 * KEY CONCEPT:
 *   Assert independent expected values and explicit ownership at every exit.
 */
#include "xir/xxir_scalar.h"
#include "xir/xxir_type_arena.h"
#include "xir/xxir_cell_owner_internal.h"
#include "types/xty_pool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include "xir_value_compile_owner.h"
#include "xir/xxir_value.c"
static void bytes_equal(const XrXirValue *value, const char *expected, size_t count) {
    const char *bytes = NULL; size_t length = 0;
    CHECK(xr_xir_string_view(value, &bytes, &length));
    CHECK(length == count && !memcmp(bytes, expected, count));
}
static void unicode_cases(void) {
    int64_t predicate = -1;
    CHECK(xr_xir_rune_is_number(0xd800, &predicate) == XR_XIR_RUN_BAD_ARGUMENT);
    CHECK(xr_xir_rune_is_alphanumeric(0x110000, &predicate) == XR_XIR_RUN_BAD_ARGUMENT);
    CHECK(xr_xir_rune_is_number(-1, &predicate) == XR_XIR_RUN_BAD_ARGUMENT);
    CHECK(xr_xir_rune_is_alphanumeric(INT64_MAX, &predicate) == XR_XIR_RUN_BAD_ARGUMENT);
    CHECK(predicate == -1);
    CHECK(xr_xir_rune_is_number(0x2160, NULL) == XR_XIR_RUN_BAD_ARGUMENT);
    CHECK(xr_xir_rune_is_alphanumeric(0xb2, NULL) == XR_XIR_RUN_BAD_ARGUMENT);
    CHECK(xr_xir_rune_is_number(0x2160, &predicate) == XR_XIR_RUN_OK && predicate == 1);
    CHECK(xr_xir_rune_is_alphanumeric(0xb2, &predicate) == XR_XIR_RUN_OK && predicate == 1);
    XrXirDomain *domain = NULL;
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    const uint64_t initial = domain->live_bytes;
    static const char valid[] = "A\0\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80";
    XrXirValue value = {0}, copy = {0}, empty = {0};
    CHECK(xr_xir_string_new(domain, valid, sizeof(valid) - 1, &value) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_value_copy(&value, &copy) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_new(domain, NULL, 0, &empty) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_append(&copy, &empty) == XR_XIR_VALUE_OK);
    size_t runes = 0;
    CHECK(xr_xir_string_runes(&copy, &runes) && runes == 5);
    bytes_equal(&copy, valid, sizeof(valid) - 1);
    CHECK(xr_xir_value_copy(&value, &copy) == XR_XIR_VALUE_BAD_ARGUMENT);
    const char *invalid[] = {"\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\x80", "\xE4\xB8", "\xFF"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        XrXirValue rejected = {0};
        CHECK(xr_xir_string_new(domain, invalid[i], strlen(invalid[i]), &rejected) == XR_XIR_VALUE_BAD_UTF8);
        CHECK(!rejected.type);
    }
    xr_xir_value_drop(&value); xr_xir_value_drop(&copy); xr_xir_value_drop(&empty);
    CHECK(domain->live_bytes == initial);
    xr_xir_domain_drop(domain);
}
static void cow_cases(void) {
    XrXirDomain *domain = NULL;
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    XrXirValue left = {0}, suffix = {0}, copy = {0};
    CHECK(xr_xir_string_new(domain, "abc", 3, &left) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_new(domain, "!", 1, &suffix) == XR_XIR_VALUE_OK);
    const char *before = NULL, *after = NULL; size_t size = 0;
    CHECK(xr_xir_string_view(&left, &before, &size));
    const size_t calls = value_compile_calls;
    CHECK(xr_xir_string_append(&left, &suffix) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_view(&left, &after, &size) && before == after);
    CHECK(value_compile_calls == calls);
    CHECK(xr_xir_value_copy(&left, &copy) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_append(&left, &left) == XR_XIR_VALUE_OK);
    bytes_equal(&left, "abc!abc!", 8); bytes_equal(&copy, "abc!", 4);
    CHECK(xr_xir_string_append(&left, &left) == XR_XIR_VALUE_OK);
    bytes_equal(&left, "abc!abc!abc!abc!", 16);
    xr_xir_value_drop(&copy); xr_xir_value_drop(&suffix);
    xr_xir_domain_drop(domain);
    bytes_equal(&left, "abc!abc!abc!abc!", 16);
    xr_xir_value_drop(&left);
}
typedef struct ValueGate { bool active; uint32_t admissions, releases; } ValueGate;
static void value_gate_release(void *owner) { ++((ValueGate *) owner)->releases; }
static XrXirValueStatus value_gate_admit(void *context, const XrXirFunctionBinding *binding,
                                       XrXirType type) {
    ValueGate *gate = context;
    ++gate->admissions;
    return gate->active && binding->owner == gate && binding->release == value_gate_release &&
        binding->entry == 3 && type == (XrXirType) 256 ? XR_XIR_VALUE_OK : XR_XIR_VALUE_BAD_ARGUMENT;
}
static void arena_identity_and_revocation(void) {
    XrXirDomain *domain = NULL;
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    uint64_t baseline = domain->live_bytes;
    XrXirCallableParameter parameter = {XR_XIR_STRING, 0,0};
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER, .parameters = &parameter, .parameter_count = 1,
            .result = XR_XIR_I64, .flags = XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind = XR_XIR_TYPE_CELL, .element = (XrXirType) 256},
        {.kind = XR_XIR_TYPE_ARRAY, .element = XR_XIR_STRING},
        {.kind = XR_XIR_TYPE_ARRAY, .element = (XrXirType) 258},
        {.kind = XR_XIR_TYPE_ARRAY, .element = (XrXirType) 256},
    };
    XrXirTypes types = {nodes, 5, NULL, NULL};
    XrCompileResourceLimits limits = value_compile_limits();
    XrXirTypeArena *arena = NULL, *foreign = NULL;
    CHECK(value_compile_arena(&types, 100, limits, &arena) == XR_XIR_VALUE_OK);
    CHECK(value_compile_arena(&types, 100, limits, &foreign) == XR_XIR_VALUE_OK);
    const XrXirTypes *owned = xr_xir_compile_type_arena_types(arena);
    CHECK(owned->nodes != nodes && owned->nodes[0].parameters != &parameter);
    parameter.type = XR_XIR_BOOL; nodes[0].result = XR_XIR_BOOL;
    CHECK(owned->nodes[0].parameters[0].type == XR_XIR_STRING && owned->nodes[0].result == XR_XIR_I64);
    CHECK(xr_xir_type_is_array(owned, (XrXirType) 260) && !xr_xir_type_is_callable(owned, (XrXirType) 260));
    ValueGate gate = {true, 0, 0};
    XrXirFunctionBinding binding = {&gate, value_gate_release, 3, NULL, 0};
    XrXirValueAdmission admission = {arena, domain, value_gate_admit, &gate, 0};
    XrXirValue function = {0}, cell = {0}, copy = {0}, rejected = {0};
    CHECK(xr_xir_function_new(domain, arena, (XrXirType) 256, &binding, &admission, &function) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_value_valid(&function) && xr_xir_value_arena(&function) == arena);
    CHECK(xr_xir_value_argument(&function, arena, (XrXirType) 256));
    CHECK(!xr_xir_value_argument(&function, foreign, (XrXirType) 256));
    CHECK(!xr_xir_value_argument(&function, NULL, (XrXirType) 256));
    int64_t frame_slot = 0;
    CHECK(xr_xir_owned_slot_copy(&frame_slot, 0, arena, (XrXirType) 256, function.payload) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_owned_slot_copy(&frame_slot, 0, foreign, (XrXirType) 256, function.payload) == XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(frame_slot == function.payload);
    xr_xir_owned_slot_clear(&frame_slot, 0);
    CHECK(!frame_slot && !gate.releases);
    uint32_t admitted = gate.admissions;
    XrXirValueAdmission wrong = {foreign, domain, value_gate_admit, &gate, 0};
    CHECK(xr_xir_value_admit(&function, (XrXirType) 256, &wrong) == XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(gate.admissions == admitted);
    XrXirValue forged = function; forged.type = 257;
    CHECK(!xr_xir_value_valid(&forged));
    CHECK(xr_xir_value_copy(&forged, &rejected) == XR_XIR_VALUE_BAD_ARGUMENT && !rejected.type);
    CHECK(xr_xir_function_new(domain, arena, (XrXirType) 258, &binding, &admission, &rejected) == XR_XIR_VALUE_BAD_ARGUMENT);
    binding.entry = 4;
    CHECK(xr_xir_function_new(domain, arena, (XrXirType) 256, &binding, &admission, &rejected) == XR_XIR_VALUE_BAD_ARGUMENT);
    binding.entry = 3;
    CHECK(xr_xir_cell_new(domain, arena, (XrXirType) 257, &function, &admission, &cell) == XR_XIR_VALUE_OK);
    gate.active = false;
    CHECK(xr_xir_value_admit(&function, (XrXirType) 256, &admission) == XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_value_admit(&cell, (XrXirType) 257, &admission) == XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_cell_authorized_write(&cell, NULL, &function, &admission) == XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_value_copy(&function, &copy) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_cell_authorized_read(&cell, NULL, &rejected) == XR_XIR_VALUE_OK);
    xr_xir_compile_type_arena_drop(foreign); xr_xir_compile_type_arena_drop(arena);
    CHECK(xr_xir_value_valid(&function));
    xr_xir_value_drop(&cell); xr_xir_value_drop(&function);
    xr_xir_value_drop(&rejected); CHECK(!gate.releases);
    xr_xir_value_drop(&copy); CHECK(gate.releases == 1);
    CHECK(domain->live_bytes == baseline);
    xr_xir_domain_drop(domain);
}
#include "xir_array_value_cases.h"
#include "xir_nominal_fixture.h"
static void nominal_arena_admission(void) {
    NominalFixture f; nominal_fixture(&f);
    XrXirTypes types = {NULL, 0, &f.table, NULL};
    XrXirDomain *domain = NULL;
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    const uint64_t initial = domain->live_bytes;
    ValueCompileOwner owner = {0};
    CHECK(value_compile_owner_new(&owner, value_compile_limits(),100)==XR_XIR_OK);
    XrXirCompileLimits structural=owner.context.limits;
    XrXirTypeArena *arena=(XrXirTypeArena *)(uintptr_t)1, *occupied=arena;
    XrCompileResourceStats before=value_compile_stats(&owner.context);
    CHECK(xr_xir_compile_type_arena_new(&owner.context,&types,&arena)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(!memcmp(&arena,&occupied,sizeof(arena)));
    XrCompileResourceStats after=value_compile_stats(&owner.context);
    CHECK(!memcmp(&before,&after,sizeof(before)));
    arena=NULL;
    CHECK(xr_xir_compile_type_arena_new(&owner.context,&types,&arena)==XR_XIR_VALUE_BAD_ARGUMENT && !arena);
    CHECK(domain->live_bytes==initial);
    for(uint32_t i=0;i<2;++i){f.declarations[i].parameter_count=0;f.declarations[i].constraints=NULL;}
    f.fields[0].type=XR_XIR_I64;
    XrXirTypeNode node={XR_XIR_TYPE_NOMINAL,XR_XIR_UNIT,NULL,0,XR_XIR_UNIT,0,0,{0}};
    types.nodes=&node;types.count=1;
    CHECK(xr_xir_compile_types_structure_verify(&owner.context,&types)==XR_XIR_OK);
    CHECK(xr_xir_compile_type_arena_new(&owner.context,&types,&arena)==XR_XIR_VALUE_BAD_ARGUMENT && !arena);
    CHECK(!memcmp(&structural,&owner.context.limits,sizeof(structural)));
    CHECK(domain->live_bytes==initial);
    CHECK(value_compile_stats(&owner.context).held_bytes==owner.baseline.held_bytes);
    value_compile_owner_release(&owner);xr_xir_domain_drop(domain);
}

static void nominal_arena_ownership(void) {
    NominalIdentityFixture f; nominal_identity_fixture(&f);
    XrXirType field_types[] = {XR_XIR_I64, XR_XIR_STRING};
    XrXirTypeNode node = {XR_XIR_TYPE_NOMINAL, XR_XIR_UNIT, NULL, 0, XR_XIR_UNIT, 0, 0, {0, NULL, 0, field_types, 2}};
    XrXirTypes types = {&node, 1, &f.table, NULL};
    XrXirDomain *domain = NULL;
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    uint64_t baseline = domain->live_bytes;
    const XrCompileResourceLimits limits=value_compile_limits();
    const ValueCompileProbe probe={&types,NULL,XR_XIR_UNIT,0,100};
    value_compile_boundaries(&probe,limits);
    XrXirTypeArena *arena=NULL;
    CHECK(value_compile_arena(&types,100,limits,&arena)==XR_XIR_VALUE_OK);
    CHECK(domain->live_bytes==baseline);
    const XrXirNominalTable *table = xr_xir_compile_type_arena_types(arena)->nominals;
    CHECK(table && table != &f.table && table->identities != f.identities && table->count == 2);
    CHECK((uintptr_t) table->identities % _Alignof(XrXirNominalIdentity) == 0);
    CHECK((uintptr_t) table->identities[1].fields % _Alignof(XrXirNominalFieldIdentity) == 0);
    CHECK(table->identities[0].fields != table->identities[1].fields);
    CHECK(xr_xir_compile_type_arena_retain(arena));
    xr_xir_compile_type_arena_drop(arena);
    CHECK(!memcmp(table->identities[0].module.bytes, "alpha", 5));
    xr_xir_compile_type_arena_drop(arena);
    CHECK(domain->live_bytes == baseline);
    arena=NULL;
    CHECK(value_compile_arena(&types,100,limits,&arena)==XR_XIR_VALUE_OK);
    memset(&f, 0xCC, sizeof(f)); memset(field_types, 0xCC, sizeof(field_types)); memset(&node, 0xCC, sizeof(node));
    CHECK(xr_xir_compile_type_arena_types(arena)->nodes[0].nominal.fields[0] == XR_XIR_I64);
    CHECK(xr_xir_compile_type_arena_types(arena)->nodes[0].nominal.fields[1] == XR_XIR_STRING);
    table = xr_xir_compile_type_arena_types(arena)->nominals;
    CHECK(!memcmp(table->identities[0].fields[0].name.bytes, "value", 5));
    CHECK(table->identities[0].fields[0].name.bytes[5] == 0);
    CHECK(table->identities[1].fields[0].flags == XR_XIR_FIELD_MUTABLE);
    xr_xir_compile_type_arena_drop(arena);
    CHECK(domain->live_bytes == baseline);
    xr_xir_domain_drop(domain);
}

#include "xir_struct_value_cases.h"
static void string_queries(void) {
    XrXirDomain *domain = NULL;
    CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
    const char text[] = "a\0b\xF0\x9F\x98\x80";
    XrXirValue a = {0}, b = {0}, prefix = {0}, empty = {0}, different = {0};
    CHECK(xr_xir_string_new(domain, text, sizeof(text) - 1, &a) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_new(domain, text, sizeof(text) - 1, &b) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_new(domain, "a", 1, &prefix) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_new(domain, NULL, 0, &empty) == XR_XIR_VALUE_OK);
    CHECK(xr_xir_string_new(domain, "a\0c\xF0\x9F\x98\x80", 7, &different) == XR_XIR_VALUE_OK);
    uint64_t before = domain->live_bytes;
    bool equal = false; int64_t length = -1;
    CHECK(xr_xir_string_equal(&a, &b, &equal) && equal);
    CHECK(xr_xir_string_equal(&a, &prefix, &equal) && !equal);
    CHECK(xr_xir_string_equal(&a, &different, &equal) && !equal);
    CHECK(xr_xir_string_equal(&empty, &empty, &equal) && equal);
    CHECK(xr_xir_string_length(&a, &length) == XR_XIR_VALUE_OK && length == 4);
    CHECK(xr_xir_string_length(&empty, &length) == XR_XIR_VALUE_OK && !length);
    XrXirValue invalid = {0}; length = 19; equal = true;
    CHECK(xr_xir_string_length(&invalid, &length) == XR_XIR_VALUE_BAD_ARGUMENT && length == 19);
    CHECK(!xr_xir_string_equal(&a, &invalid, &equal) && equal);
    CHECK(!xr_xir_string_equal(&a, &b, NULL));
    CHECK(domain->live_bytes == before);
    xr_xir_domain_drop(domain);
    xr_xir_value_drop(&a);
    CHECK(xr_xir_string_length(&b, &length) == XR_XIR_VALUE_OK && length == 4);
    xr_xir_value_drop(&b); xr_xir_value_drop(&prefix); xr_xir_value_drop(&empty); xr_xir_value_drop(&different);
}
static void string_predicates(void) {
    static const struct { const char *text, *pattern; size_t text_length, pattern_length;
        bool contains, starts, ends; } cases[] = {
        {"", "", 0, 0, true, true, true},
        {"", "a", 0, 1, false, false, false},
        {"abc", "", 3, 0, true, true, true},
        {"abc", "abc", 3, 3, true, true, true},
        {"abc", "abcd", 3, 4, false, false, false},
        {"abc", "b", 3, 1, true, false, false},
        {"a\0b", "a\0", 3, 2, true, true, false},
        {"a\0b", "\0b", 3, 2, true, false, true},
        {"a\0b", "a\0c", 3, 3, false, false, false},
        {"\xE4\xB8\xAD\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80", 7, 4, true, false, true},
        {"e\xCC\x81", "\xC3\xA9", 3, 2, false, false, false},
        {"xxabcdefghijklmnop", "abcdefghijklmnop", 18, 16, true, false, true},
        {"xxabcdefghijklmnoq", "abcdefghijklmnop", 18, 16, false, false, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        XrXirDomain *domain = NULL;
        CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
        XrXirValue text = {0}, pattern = {0}, copy = {0};
        CHECK(xr_xir_string_new(domain, cases[i].text, cases[i].text_length, &text) == XR_XIR_VALUE_OK);
        CHECK(xr_xir_string_new(domain, cases[i].pattern, cases[i].pattern_length, &pattern) == XR_XIR_VALUE_OK);
        CHECK(xr_xir_value_copy(&text, &copy) == XR_XIR_VALUE_OK);
        const size_t calls = value_compile_calls, blocks = value_compile_live; bool result;
        CHECK(xr_xir_string_contains(&text, &pattern, &result) && result == cases[i].contains);
        CHECK(xr_xir_string_starts_with(&text, &pattern, &result) && result == cases[i].starts);
        CHECK(xr_xir_string_ends_with(&text, &pattern, &result) && result == cases[i].ends);
        CHECK(xr_xir_string_contains(&text, &copy, &result) && result);
        XrXirValue invalid = {0}; result = true;
        CHECK(!xr_xir_string_contains(&invalid, &pattern, &result) && result);
        CHECK(!xr_xir_string_starts_with(&text, &invalid, &result) && result);
        CHECK(!xr_xir_string_ends_with(&invalid, &pattern, &result) && result);
        CHECK(!xr_xir_string_contains(&text, &pattern, NULL));
        CHECK(!xr_xir_string_starts_with(&text, &pattern, NULL));
        CHECK(!xr_xir_string_ends_with(&text, &pattern, NULL));
        CHECK(value_compile_calls == calls && value_compile_live == blocks);
        xr_xir_domain_drop(domain); xr_xir_value_drop(&text);
        CHECK(xr_xir_string_contains(&copy, &pattern, &result) && result == cases[i].contains);
        CHECK(xr_xir_string_starts_with(&copy, &pattern, &result) && result == cases[i].starts);
        CHECK(xr_xir_string_ends_with(&copy, &pattern, &result) && result == cases[i].ends);
        xr_xir_value_drop(&copy); xr_xir_value_drop(&pattern);
    }
}
static void string_search_coordinates(void) {
    static const struct { const char *text, *pattern; size_t bytes, pattern_bytes;
        int64_t start, first, last; } cases[] = {
        {"", "", 0, 0, 0, 0, 0}, {"", "a", 0, 1, 0, -1, -1},
        {"abcabc", "bc", 6, 2, 2, 4, 4}, {"abc", "", 3, 0, 3, 3, 3},
        {"abc", "c", 3, 1, 3, -1, 2}, {"abc", "abcd", 3, 4, 0, -1, -1},
        {"A\xE4\xB8\xAD\xF0\x9F\x98\x80" "B", "B", 9, 1, 0, 3, 3},
        {"A\xE4\xB8\xAD\xF0\x9F\x98\x80" "B", "\xF0\x9F\x98\x80", 9, 4, 3, -1, 2},
        {"\xE4\xB8\xAD" "a\xE4\xB8\xAD" "a", "a", 8, 1, 2, 3, 3},
        {"e\xCC\x81", "\xC3\xA9", 3, 2, 0, -1, -1},
        {"e\xCC\x81", "\xCC\x81", 3, 2, 0, 1, 1},
        {"a\0b\0", "\0", 4, 1, 2, 3, 3},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        XrXirDomain *domain = NULL; XrXirValue text = {0}, pattern = {0};
        CHECK(value_domain_new(65536, &domain) == XR_XIR_VALUE_OK);
        CHECK(xr_xir_string_new(domain, cases[i].text, cases[i].bytes, &text) == XR_XIR_VALUE_OK);
        CHECK(xr_xir_string_new(domain, cases[i].pattern, cases[i].pattern_bytes, &pattern) == XR_XIR_VALUE_OK);
        const size_t calls = value_compile_calls, blocks = value_compile_live; int64_t result = 99, count = 0;
        CHECK(xr_xir_string_index_of(&text, &pattern, cases[i].start, &result) == XR_XIR_VALUE_OK && result == cases[i].first);
        CHECK(xr_xir_string_last_index_of(&text, &pattern, &result) == XR_XIR_VALUE_OK && result == cases[i].last);
        CHECK(xr_xir_string_length(&text, &count) == XR_XIR_VALUE_OK);
        result = 99;
        CHECK(xr_xir_string_index_of(&text, &pattern, -1, &result) == XR_XIR_VALUE_BOUNDS && result == 99);
        CHECK(xr_xir_string_index_of(&text, &pattern, count + 1, &result) == XR_XIR_VALUE_BOUNDS && result == 99);
        XrXirValue invalid = {0};
        CHECK(xr_xir_string_index_of(&invalid, &pattern, 0, &result) == XR_XIR_VALUE_BAD_ARGUMENT && result == 99);
        CHECK(xr_xir_string_last_index_of(&text, &invalid, &result) == XR_XIR_VALUE_BAD_ARGUMENT && result == 99);
        CHECK(xr_xir_string_index_of(&text, &pattern, 0, NULL) == XR_XIR_VALUE_BAD_ARGUMENT);
        CHECK(xr_xir_string_last_index_of(&text, &pattern, NULL) == XR_XIR_VALUE_BAD_ARGUMENT);
        CHECK(value_compile_calls == calls && value_compile_live == blocks);
        xr_xir_domain_drop(domain);
        CHECK(xr_xir_string_index_of(&text, &pattern, cases[i].start, &result) == XR_XIR_VALUE_OK && result == cases[i].first);
        xr_xir_value_drop(&text); xr_xir_value_drop(&pattern);
    }
}
#include "xir_nullable_unit_cases.h"
int main(void) {
    nullable_unit_value_cases();
    string_search_coordinates();
    string_predicates();
    string_queries();
    struct_value_cases();
    nominal_arena_ownership();
    nominal_arena_admission();
    array_value_cases();
    arena_identity_and_revocation(); unicode_cases(); cow_cases();
    puts("Strict Unicode, CoW growth, independent lifetime and owned copies passed");
    CHECK(!value_compile_live && !value_compile_bytes);
    return 0;
}
