/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * rbc_record_push_fixture.c - Source-backed record push for VM fault injection.
 *
 * KEY CONCEPT:
 *   A live snapshot protects the original item. The same program shape
 *   uses more pushes to expose any copy on every iteration.
 */
#include "../lir/lir_source_fixture.h"
#include "lir/xlir_lower.h"
#include "vm/register/xrbc_lir.h"

XrRbcProgram *rbc_record_push_fixture(unsigned pushes, bool siblings) {
    char text[512];
    int size = snprintf(text, sizeof(text), "struct Bag { %sitems: Array<i64> }\n"
        "fn grow() -> i64 { var b = Bag{%sitems: [7]}\nconst saved = b\nvar i = 0\n"
        "while (i < %u) { b.items.push(i); i += 1 }\n"
        "return len(b.items) + len(saved.items) + saved.items[0] + b.items[%u]%s }\ngrow()\n",
        siblings ? "tag: i64; " : "", siblings ? "tag: -7, " : "", pushes, pushes, siblings ? " + b.tag" : "");
    CHECK(size > 0 && (size_t)size < sizeof(text));
    SourceFixture source = source_fixture(text);
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    OK(xr_lir_lower_program_checked(&request, &lowered, &failure));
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
