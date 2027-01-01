/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * rbc_record_push_fixture.c - Source-backed pushes into a part of a record or a Map.
 *
 * KEY CONCEPT:
 *   A live snapshot protects the original item. The same program shape
 *   uses more pushes to expose any copy on every iteration.
 */
#include "../lir/lir_source_fixture.h"
#include "lir/xlir_lower.h"
#include "vm/register/xrbc_lir.h"

/* Compiles the function `grow` of TEXT. */
static XrRbcProgram *grow_program(const char *text) {
    SourceFixture source = source_fixture(text);
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    OK(xr_lir_lower_program_with_archive(&request, (XrLirLibraryEntry){0}, &lowered, &failure));
    source_fixture_free(&source);
    XrLirFunction grow = {0};
    for (uint32_t i = 0; i < xr_lir_function_count(lowered.module); ++i) {
        XrLirFunction function = {0};
        XrLirFunctionView view = {0};
        OK(xr_lir_function_at(lowered.module, i, &function));
        OK(xr_lir_function_view(lowered.module, function, &view));
        const char *name = NULL;
        size_t length = 0;
        bool internal = false;
        xr_lir_function_display_name(&view, &name, &length, &internal);
        if (!internal && length == 4 && !memcmp(name, "grow", length)) {
            CHECK(!grow.module);
            grow = function;
        }
    }
    XrRbcProgram *program = NULL;
    CHECK(grow.module && xr_rbc_compile(lowered.module, grow, &program, NULL) == XR_RBC_COMPILE_OK);
    xr_lir_lowered_free(&lowered);
    xr_lir_lower_failure_free(&failure);
    return program;
}

XrRbcProgram *rbc_record_push_fixture(unsigned pushes, bool siblings) {
    char text[512];
    int size = snprintf(text, sizeof(text), "struct Bag { %sitems: Array<i64> }\n"
        "fn grow() -> i64 { var b = Bag{%sitems: [7]}\nconst saved = b\nvar i = 0\n"
        "while (i < %u) { b.items.push(i); i += 1 }\n"
        "return len(b.items) + len(saved.items) + saved.items[0] + b.items[%u]%s }\ngrow()\n",
        siblings ? "tag: i64; " : "", siblings ? "tag: -7, " : "", pushes, pushes, siblings ? " + b.tag" : "");
    CHECK(size > 0 && (size_t)size < sizeof(text));
    return grow_program(text);
}

/* Adds to an Array or a Map that a Map holds as a value or as a part of a value.
 * NAME says which one, and TURN how many allocations one turn makes beside
 * its growth: the text of a computed key, or the frame of a callee that owns a
 * value. Returns NULL after the last one. */
XrRbcProgram *rbc_map_push_fixture(unsigned place, unsigned pushes, const char **name, size_t *turn) {
    static const struct { const char *name, *type, *value, *part, *edit; size_t turn; } places[] = {
        {"value", "Map<string, Array<i64>>", "{\"k\": [7], \"other\": [1]}", "[\"k\"]", "b[\"k\"].push(i)", 0},
        {"integer key", "Map<i64, Array<i64>>", "{3: [7]}", "[3]", "b[3].push(i)", 0},
        {"computed key", "Map<string, Array<i64>>", "{\"k3\": [7]}", "[\"k3\"]", "b[\"k${len(b)+2}\"].push(i)", 2},
        {"record value", "Map<string, Bag>", "{\"k\": Bag{tag: 1, items: [7]}}", "[\"k\"].items", "b[\"k\"].items.push(i)", 0},
        {"nested Map", "Map<string, Map<i64, Array<i64>>>", "{\"k\": {5: [7]}}", "[\"k\"][5]", "b[\"k\"][5].push(i)", 0},
        {"key of a nested Map", "Map<string, Map<i64, i64>>", "{\"k\": {0: 7}}", "[\"k\"]", "b[\"k\"][i + 1] = i", 0},
        {"nested Array", "Map<string, Array<Array<i64>>>", "{\"k\": [[7]]}", "[\"k\"][0]", "b[\"k\"][0].push(i)", 0},
        {"Map in a record", "Holder", "Holder{map: {\"k\": [7]}}", ".map[\"k\"]", "b.map[\"k\"].push(i)", 0},
        {"lent value", "Map<string, Array<i64>>", "{\"k\": [7]}", "[\"k\"]", "add(ref b[\"k\"], i)", 0},
        {"lent Map", "Map<string, Array<i64>>", "{\"k\": [7]}", "[\"k\"]", "addTo(ref b, i)", 1},
    };
    if (place >= sizeof(places) / sizeof(*places)) return NULL;
    *name = places[place].name;
    *turn = places[place].turn;
    const char *part = places[place].part;
    char text[1024];
    int size = snprintf(text, sizeof(text), "struct Bag { tag: i64; items: Array<i64> }\n"
        "struct Holder { map: Map<string, Array<i64>> }\n"
        "fn add(list: ref Array<i64>, i: i64) { list.push(i) }\n"
        "fn addTo(map: ref Map<string, Array<i64>>, i: i64) { map[\"k\"].push(i) }\n"
        "fn grow() -> i64 { var b: %s = %s\nconst saved = b\nvar i = 0\n"
        "while (i < %u) { %s; i += 1 }\n"
        "return len(b%s) + len(saved%s) + saved%s[0] + b%s[%u] }\ngrow()\n",
        places[place].type, places[place].value, pushes, places[place].edit, part, part, part, part, pushes);
    CHECK(size > 0 && (size_t)size < sizeof(text));
    return grow_program(text);
}
