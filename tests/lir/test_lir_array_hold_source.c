/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_lir_array_hold_source.c - Lowered local Arrays become held chains
 */
#include "lir_source_fixture.h"
#include "lir/xlir_builder.h"
#include "lir/xlir_lower.h"
#include "lir/xlir_print.h"
#include "lir/xlir_value_homes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Text { char *bytes; size_t length, capacity; } Text;
static bool text_write(void *context, const char *bytes, size_t length) {
    Text *t = context;
    if (t->length + length + 1 > t->capacity) {
        size_t capacity = (t->length + length + 1) * 2;
        char *grown = realloc(t->bytes, capacity);
        if (!grown) return false;
        t->bytes = grown; t->capacity = capacity;
    }
    memcpy(t->bytes + t->length, bytes, length); t->length += length; t->bytes[t->length] = 0;
    return true;
}

/* The LIR of a whole program. Lowering holds local Arrays itself, and the
 * hold transformation verifies its output before lowering publishes it. */
static Text held_program(const char *text) {
    SourceFixture source = source_fixture(text);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_with_archive(&request, (XrLirLibraryEntry){0}, &lowered, &failure);
    if (status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(status == XR_LIR_OK);
    Text printed = {0};
    CHECK(xr_lir_print(lowered.module, text_write, &printed) == XR_LIR_OK);
    xr_lir_lowered_free(&lowered);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&source);
    return printed;
}
/* The body of one printed function. `name` starts with what the program calls
 * it; the number in front depends on what else the program holds. */
static char *function_text(const Text *printed, const char *name) {
    const char *start = printed->bytes;
    while ((start = strstr(start, "func @"))) {
        const char *at = start += strlen("func @");
        at += *at == '"';
        if (*at++ != 'f') continue;
        at += strspn(at, "0123456789");
        if (*at == '_' && !strncmp(at + 1, name, strlen(name))) break;
    }
    CHECK(start);
    const char *end = strstr(start, "\n  }");
    CHECK(end);
    size_t length = (size_t)(end - start);
    char *copy = malloc(length + 1);
    CHECK(copy);
    memcpy(copy, start, length); copy[length] = 0;
    return copy;
}
static size_t occurrences(const char *text, const char *needle) {
    size_t count = 0;
    for (const char *at = strstr(text, needle); at; at = strstr(at + 1, needle)) ++count;
    return count;
}

/* Every element read, write, push and length of one local Array is held; the
 * Cell round trips of its mutations disappear; one hold and one unhold remain. */
static void whole_function_chain(void) {
    Text printed = held_program(
        "fn work(n: i64) -> i64 {\n"
        "    var a: Array<i64> = []\n"
        "    var i = 0\n"
        "    while (i < n) { a.push(i); i = i + 1 }\n"
        "    i = 0\n"
        "    while (i < len(a)) { a[i] = a[i] * 3 + 1; i = i + 1 }\n"
        "    var total = 0\n"
        "    i = 0\n"
        "    while (i < len(a)) { total = total + a[i]; i = i + 1 }\n"
        "    return total\n"
        "}\nprint(work(10))\n");
    char *work = function_text(&printed, "work");
    CHECK(occurrences(work, "array_hold ") == 1 && occurrences(work, "array_unhold") == 1);
    CHECK(occurrences(work, "array_held_push") == 1 && occurrences(work, "array_held_set") == 1 &&
        occurrences(work, "array_held_get") == 2 && occurrences(work, "array_held_len") == 2);
    CHECK(!strstr(work, "cell_new") && !strstr(work, "cell_read") && !strstr(work, "call_intrinsic #2(") &&
        strstr(work, "array held"));
    free(work); free(printed.bytes);
}

/* Passing the Array to a call is an alias: it sees the unheld owner and the
 * chain is held again after the call. The callee's borrowed parameter is not
 * an owner and stays unheld. */
static void call_alias_in_loop(void) {
    Text printed = held_program(
        "fn total(a: Array<i64>) -> i64 {\n"
        "    var s = 0\n"
        "    var i = 0\n"
        "    while (i < len(a)) { s = s + a[i]; i = i + 1 }\n"
        "    return s\n"
        "}\n"
        "fn work(n: i64) -> i64 {\n"
        "    var a: Array<i64> = []\n"
        "    var s = 0\n"
        "    var i = 0\n"
        "    while (i < n) { a.push(i); s = s + total(a); i = i + 1 }\n"
        "    return s\n"
        "}\nprint(work(10))\n");
    char *total = function_text(&printed, "total");
    char *work = function_text(&printed, "work");
    CHECK(!strstr(total, "array_hold") && !strstr(total, "array_held"));
    CHECK(occurrences(work, "array_held_push") == 1 && occurrences(work, "array_hold ") == 2 &&
        occurrences(work, "array_unhold") == 2);
    const char *call = strstr(work, "call @f1_total");
    CHECK(call);
    const char *unhold = strstr(work, "array_unhold");
    const char *again = strstr(call, "array_hold ");
    CHECK(unhold && unhold < call && again);
    free(total); free(work); free(printed.bytes);
}

/* A call that can fail ends its block, so the copy lent to a callback is
 * dropped behind both edges. The loan still shares the owner's reference:
 * a retained copy would make every later write copy the whole value. The
 * callbacks may suspend, which is what lets a cancellation end the call. */
static void callback_loan_across_failure_edge(void) {
    Text printed = held_program(
        "fn first(a: Array<i64>) -> i64 { Task.checkpoint(); return a[0] }\n"
        "fn size(s: string) -> i64 { Task.checkpoint(); return len(s) }\n"
        "fn via<T>(a: T, f: fn(T) -> i64) -> i64 { return f(a) }\n"
        "fn lend(a: Array<i64>) -> i64 { return via<Array<i64>>(a, first) }\n"
        "fn work(n: i64) -> i64 {\n"
        "    var a: Array<i64> = [1, 2]\n"
        "    var s = 0\n"
        "    for (var i = 0; i < n; i++) { const w = via<Array<i64>>(a, first); a[0] = i; s = s + w }\n"
        "    return s\n"
        "}\n"
        "fn text(n: i64) -> i64 {\n"
        "    var a = \"\"\n"
        "    var s = 0\n"
        "    for (var i = 0; i < n; i++) { const w = via<string>(a, size); a += \"y\"; s = s + w }\n"
        "    return s\n"
        "}\n"
        "print(work(10) + text(10) + lend([3]))\n");
    static const char *const names[] = {"lend(", "work(", "text("};
    for (unsigned n = 0; n < sizeof(names) / sizeof(names[0]); ++n) {
        char *body = function_text(&printed, names[n]);
        CHECK(strstr(body, "fail_br ") && strstr(body, "_via$"));
        CHECK(!strstr(body, "array_retain ") && !strstr(body, "string_retain "));
        free(body);
    }
    free(printed.bytes);
}

/* A lent copy reads its source for as long as the copy is read. While that
 * lasts the source keeps its reference and a consuming call needs its own;
 * once the loan is over, the last copy takes the source over. */
static void loan_delays_handing_over(void) {
    Text printed = held_program(
        "fn five() -> i64 { return 5 }\n"
        "fn total(a: string) -> i64 {\n"
        "    var t = 0\n"
        "    for (var i = 0; i < len(a); i++) { t += i * len(a); if (t > 1000000) { t = 0 } }\n"
        "    return t\n"
        "}\n"
        "fn grown(b: string) -> i64 {\n"
        "    var c = b\n"
        "    for (var i = 0; i < 40; i++) { c += \"ab\"; if (len(c) > 1000) { c = \"\" } }\n"
        "    return len(c)\n"
        "}\n"
        "fn pair(a: string, v: i64, f: fn() -> i64) -> i64 { return len(a) * 1000 + v + f() }\n"
        "fn during(n: i64, f: fn() -> i64) -> i64 {\n"
        "    const x = \"n=${n + 1}\"\n"
        "    return pair(x, grown(x), f)\n"
        "}\n"
        "fn after(n: i64, f: fn() -> i64) -> i64 {\n"
        "    const x = \"n=${n + 1}\"\n"
        "    const read = total(x)\n"
        "    return read + grown(x) + f()\n"
        "}\n"
        "print(during(1, five), after(1, five))\n");
    static const char *const names[] = {"during(", "after("};
    for (unsigned n = 0; n < sizeof(names) / sizeof(names[0]); ++n) {
        char *body = function_text(&printed, names[n]);
        CHECK(strstr(body, "fail_br ") && strstr(body, "_grown$consume\"("));
        CHECK(occurrences(body, "string_retain ") == (n ? 0u : 1u));
        free(body);
    }
    free(printed.bytes);
}

/* The failed invoke may drop the iterator before reaching the error handler.
 * Its dedicated landing needs an ordinary owner. An unrelated local Array
 * still uses the held representation. */
static void invoke_landing_iterator_unheld(void) {
    Text printed = held_program(
        "enum Stopped { Halt }\n"
        "fn visit(i: i64) throws(Stopped) { if (i == 9) { throw Stopped.Halt } }\n"
        "fn work() -> i64 {\n"
        "    var total = 0\n"
        "    { const side: Array<i64> = [8, 9]; total = side[0] }\n"
        "    for (i in [1, 2, 3]) {\n"
        "        try! visit(i)\n"
        "        total += i\n"
        "    }\n"
        "    return total\n"
        "}\nprint(work())\n");
    char *work = function_text(&printed, "work");
    CHECK(strstr(work, "invoke ") && strstr(work, "array_drop "));
    CHECK(occurrences(work, "array_hold ") == 1 && occurrences(work, "array_unhold ") == 1);
    CHECK(occurrences(work, "array_held_get ") == 1 && !strstr(work, "array_held_len "));
    free(work); free(printed.bytes);
}

/* Lowering can release a round trip's copied owner after the read-back when
 * the element written reads at another index. The owner has no other use, so
 * the round trip is still one held set. */
static void late_release_round_trip(void) {
    Text printed = held_program(
        "fn update() -> i64 {\n"
        "    var values: Array<i64> = [3, 5, 7]\n"
        "    var round = 0\n"
        "    while (round < 2) {\n"
        "        var index = 0\n"
        "        while (index + round < len(values)) {\n"
        "            values[index] = values[index + round] * 3 + 1\n"
        "            index += 1\n"
        "        }\n"
        "        round += 1\n"
        "    }\n"
        "    return values[0]\n"
        "}\nprint(update())\n");
    char *update = function_text(&printed, "update");
    CHECK(occurrences(update, "array_held_set") == 1 && !strstr(update, "cell_new") &&
        occurrences(update, "array_hold ") == 1 && occurrences(update, "array_unhold") == 1);
    free(update); free(printed.bytes);
}

/* A snapshot read after the mutation needs the original backing. */
static void snapshot_after_write(void) {
    Text printed = held_program(
        "fn snapshot(n: i64) -> i64 {\n"
        "    var values: Array<i64> = [3, 5, 7]\n"
        "    const old = values\n"
        "    values[0] = values[1] + n\n"
        "    return old[0] + values[0]\n"
        "}\nprint(snapshot(1))\n");
    char *body = function_text(&printed, "snapshot");
    const char *retain = strstr(body, "array_retain ");
    const char *write = strstr(body, "array_held_set ");
    CHECK(retain && write && retain < write && occurrences(write, "array_held_get ") == 2);
    free(body);
    free(printed.bytes);
}

/* String elements are released one by one on cleanup and are not held. */
static void string_elements_unheld(void) {
    Text printed = held_program(
        "fn names(n: i64) -> i64 {\n"
        "    var a: Array<string> = []\n"
        "    var i = 0\n"
        "    while (i < n) { a.push(\"x\"); i = i + 1 }\n"
        "    return len(a)\n"
        "}\nprint(names(3))\n");
    CHECK(!strstr(printed.bytes, "array_hold") && !strstr(printed.bytes, "array_held"));
    free(printed.bytes);
}

/* Direct calls from the named function to defined functions once lowering
 * expands small calls, and whether the lowered module verified. */
static uint32_t calls_after_inlining(const char *text, const char *name) {
    SourceFixture source = source_fixture(text);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, true};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    XrLirStatus status = xr_lir_lower_program_with_archive(&request, (XrLirLibraryEntry){0}, &lowered, &failure);
    if (status != XR_LIR_OK) fprintf(stderr, "lower: %s\n", failure.diagnostic.message);
    CHECK(status == XR_LIR_OK);
    uint32_t calls = UINT32_MAX;
    for (uint32_t f = 1; f <= xr_lir_function_count(lowered.module); ++f) {
        XrLirFunctionView view;
        CHECK(xr_lir_function_view(lowered.module, (XrLirFunction){lowered.module, f}, &view) == XR_LIR_OK);
        if (view.name_length != strlen(name) || memcmp(view.name, name, view.name_length)) continue;
        calls = 0;
        for (uint32_t b = 0; b < view.block_count; ++b) {
            XrLirBlock block; XrLirBlockView shape;
            CHECK(xr_lir_block_at(lowered.module, (XrLirFunction){lowered.module, f}, b, &block) == XR_LIR_OK);
            CHECK(xr_lir_block_view(lowered.module, block, &shape) == XR_LIR_OK);
            for (uint32_t n = 0; n < shape.instruction_count; ++n) {
                XrLirInstructionView v;
                CHECK(xr_lir_instruction_view(lowered.module, block, n, &v) == XR_LIR_OK);
                XrLirFunctionView callee;
                if (v.op == XR_LIR_CALL && xr_lir_function_view(lowered.module,
                        (XrLirFunction){lowered.module, v.callee}, &callee) == XR_LIR_OK &&
                    callee.kind == XR_LIR_FUNCTION_DEFINITION) ++calls;
            }
        }
    }
    CHECK(calls != UINT32_MAX);
    xr_lir_lowered_free(&lowered);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&source);
    return calls;
}
/* Calls carrying managed values expand: a consumed Array that comes back, a
 * borrowed Array and String the caller keeps using, a String kept across the
 * call, two borrowed Arrays at once and a new Array handed back, each called
 * inside a loop. Recursion, Cell storage and calls outside every loop keep
 * their calls. */
static void inlined_managed_calls(void) {
    CHECK(calls_after_inlining(
        "fn mark(f: move Array<i64>, p: i64, n: i64) -> Array<i64> {\n    var g = move f\n    var m = p * p\n"
        "    while (m <= n) { g[m] = 0; m = m + p }\n    return g\n}\n"
        "fn main() {\n    var a: Array<i64> = [1, 1, 1, 1, 1, 1, 1, 1, 1, 1]\n    var p = 2\n"
        "    while (p < 4) { a = mark(move a, p, 9); p = p + 1 }\n    print(a[4])\n}\nmain()\n", "f2_main") == 0);
    CHECK(calls_after_inlining(
        "fn total(a: Array<i64>) -> i64 {\n    var t = 0\n    var i = 0\n"
        "    while (i < len(a)) { t = t + a[i]; i = i + 1 }\n    return t\n}\n"
        "fn shout(s: string) -> i64 { return len(s) * 2 }\n"
        "fn pick(a: Array<i64>, b: Array<i64>, first: bool) -> i64 {\n    if (first) { return a[0] }\n    return b[0]\n}\n"
        "fn main() {\n    const keep: Array<i64> = [3, 4]\n    const other: Array<i64> = [9]\n    const name = \"xr\"\n"
        "    var s = 0\n    var r = 0\n    while (r < 3) { s = s + total(keep) + shout(name) + pick(keep, other, r > 0); r = r + 1 }\n"
        "    print(s + len(keep) + len(name) + other[0])\n}\nmain()\n", "f4_main") == 0);
    CHECK(calls_after_inlining(
        "fn squares(n: i64) -> Array<i64> {\n    var a: Array<i64> = []\n    var i = 0\n"
        "    while (i < n) { a.push(i * i); i = i + 1 }\n    return a\n}\n"
        "fn main() {\n    var t = 0\n    var k = 0\n"
        "    while (k < 2) { const label = \"q\"; const sq = squares(4); t = t + sq[3] + len(label); k = k + 1 }\n"
        "    print(t)\n}\nmain()\n", "f2_main") == 0);
    /* Outside every loop a call runs once per entry and stays a call. */
    CHECK(calls_after_inlining(
        "fn squares(n: i64) -> Array<i64> {\n    var a: Array<i64> = []\n    var i = 0\n"
        "    while (i < n) { a.push(i * i); i = i + 1 }\n    return a\n}\n"
        "fn main() {\n    const sq = squares(4)\n    print(sq[3])\n}\nmain()\n", "f2_main") == 1);
    CHECK(calls_after_inlining(
        "fn fib(n: i64) -> i64 {\n    if (n < 2) { return n }\n    return fib(n - 1) + fib(n - 2)\n}\n"
        "fn main() {\n    print(fib(10))\n}\nmain()\n", "f2_main") == 1);
}

/* A consumed formal returned unchanged needs no extra call even outside
 * loops. A body with effects or recursion must still execute. */
static void consumed_identity_calls(void) {
    CHECK(calls_after_inlining(
        "class Echo { init() {}\n idText(text: string) -> string { return text } }\n"
        "fn wrap(e: Echo, text: string) -> string { return e.idText(text) }\n"
        "print(wrap(Echo(), \"method\"))\n", "f1_wrap$consume") == 0);
    CHECK(calls_after_inlining(
        "fn observe(text: string) -> string { print(text)\n return text }\n"
        "fn wrap(text: string) -> string { return observe(text) }\n"
        "print(wrap(\"side effect\"))\n", "f2_wrap$consume") == 1);
    CHECK(calls_after_inlining(
        "fn repeat(n: i64, text: string) -> string { if (n == 0) { return text }\n"
        "    return repeat(n - 1, text) }\n"
        "print(repeat(3, \"recursive\"))\n", "f1_repeat$consume") == 1);
}

/* The one-based landing formal of the named consuming body, zero for none. */
static uint32_t landing_of(const char *text, const char *name) {
    SourceFixture source = source_fixture(text);
    XrLirLowerRequest request = {source.closed, source.source.snapshot, false, false};
    XrLirLowered lowered = {0};
    XrLirLowerFailure failure = {0};
    CHECK(xr_lir_lower_program_with_archive(&request, (XrLirLibraryEntry){0}, &lowered, &failure) == XR_LIR_OK);
    uint32_t landing = UINT32_MAX;
    for (uint32_t f = 1; f <= xr_lir_function_count(lowered.module); ++f) {
        XrLirFunctionView view;
        CHECK(xr_lir_function_view(lowered.module, (XrLirFunction){lowered.module, f}, &view) == XR_LIR_OK);
        if (view.name_length != strlen(name) || memcmp(view.name, name, view.name_length)) continue;
        bool *members = calloc((size_t)view.value_count + 1, sizeof(*members));
        CHECK(members);
        landing = xr_lir_landing_formal(lowered.module, f, members);
        CHECK(landing == xr_lir_landing_formal(lowered.module, f, NULL));
        size_t count = 0;
        for (uint32_t v = 1; v <= view.value_count; ++v) count += members[v];
        CHECK(landing ? count >= 1 : count == 0);
        for (uint32_t p = 0; p < view.parameter_count; ++p) CHECK(!members[view.parameters[p]]);
        free(members);
    }
    CHECK(landing != UINT32_MAX);
    xr_lir_lowered_free(&lowered);
    xr_lir_lower_failure_free(&failure);
    source_fixture_free(&source);
    return landing;
}
/* A `move` Array or a consumed String that the body only holds, reads,
 * updates or appends to and returns on every path, or a `move` Map changed
 * through one Cell and returned from it, lives in its caller's result landing. Any
 * other use of it, a path that returns another value, or a dropped formal
 * keeps it adopted. */
static void landing_formals(void) {
    const char *call = "fn main() {\n    var a: Array<i64> = [1, 2, 3]\n    a = f(move a, 1)\n    print(a[0])\n}\nmain()\n";
    char text[2048];
    snprintf(text, sizeof(text), "fn f(a: move Array<i64>, i: i64) -> Array<i64> {\n    var b = move a\n"
        "    b[i] = b[i] + 1\n    b.push(i)\n    return b\n}\n%s", call);
    CHECK(landing_of(text, "f1_f") == 1);
    snprintf(text, sizeof(text), "fn f(n: i64, a: move Array<i64>) -> Array<i64> {\n    var b = move a\n"
        "    var i = 0\n    while (i < len(b)) { b[i] = b[i] * n; i = i + 1 }\n"
        "    if (n > 2) { return b }\n    b.push(n)\n    return b\n}\n"
        "fn main() {\n    var a: Array<i64> = [1, 2, 3]\n    a = f(3, move a)\n    print(a[0])\n}\nmain()\n");
    CHECK(landing_of(text, "f1_f") == 2);
    snprintf(text, sizeof(text), "fn g(a: Array<i64>) -> i64 { return len(a) }\n"
        "fn f(a: move Array<i64>, i: i64) -> Array<i64> {\n    var b = move a\n"
        "    b[i] = g(b)\n    return b\n}\n%s", call);
    CHECK(landing_of(text, "f2_f") == 0);
    snprintf(text, sizeof(text), "fn f(a: move Array<i64>, i: i64) -> Array<i64> {\n    var b = move a\n"
        "    if (i > 0) { return [i] }\n    return b\n}\n%s", call);
    CHECK(landing_of(text, "f1_f") == 0);
    snprintf(text, sizeof(text), "fn f(a: move Array<i64>, i: i64) -> Array<i64> {\n    var b = move a\n"
        "    b = [i]\n    return b\n}\n%s", call);
    CHECK(landing_of(text, "f1_f") == 0);
    /* A consumed String appended to on one held chain and returned lands the
     * same way; reading it elsewhere, returning another String or rebinding
     * it keeps it adopted. */
    const char *text_call = "fn main() {\n    var s = \"a\"\n    s = f(s, 2)\n    print(s)\n}\nmain()\n";
    snprintf(text, sizeof(text), "fn f(s: string, n: i64) -> string {\n    var t = s\n"
        "    var i = 0\n    while (i < n) { t += \"x\"; i = i + 1 }\n    return t\n}\n%s", text_call);
    CHECK(landing_of(text, "f1_f$consume") == 1);
    snprintf(text, sizeof(text), "fn f(n: i64, s: string) -> string {\n    var t = s\n"
        "    if (n > 2) { return t }\n    t += \"y\"\n    return t\n}\n"
        "fn main() {\n    var s = \"a\"\n    s = f(1, s)\n    print(s)\n}\nmain()\n");
    CHECK(landing_of(text, "f1_f$consume") == 2);
    snprintf(text, sizeof(text), "fn g(s: string) -> i64 { return len(s) }\n"
        "fn f(s: string, n: i64) -> string {\n    var t = s\n    t += \"${g(t)}\"\n    return t\n}\n%s",
        text_call);
    CHECK(landing_of(text, "f2_f$consume") == 0);
    snprintf(text, sizeof(text), "fn f(s: string, n: i64) -> string {\n    var t = s\n"
        "    if (n > 0) { return \"z\" }\n    return t\n}\n%s", text_call);
    CHECK(landing_of(text, "f1_f$consume") == 0);
    snprintf(text, sizeof(text), "fn f(s: string, n: i64) -> string {\n    var t = s\n"
        "    t = \"z\"\n    t += \"!\"\n    return t\n}\n%s", text_call);
    CHECK(landing_of(text, "f1_f$consume") == 0);
    /* A consumed Map bound to one Cell, changed through it and returned
     * read from it lands; a read kept from before a later change, a read
     * used for anything but the return, or a rebound Cell keeps it adopted. */
    const char *map_call = "fn main() {\n    var m = {\"a\": 1}\n    m = f(move m, 2)\n    print(m[\"a\"])\n}\nmain()\n";
    snprintf(text, sizeof(text), "fn f(m: move Map<string, i64>, n: i64) -> Map<string, i64> {\n    var t = move m\n"
        "    if (n > 3) { t.set(\"b\", n)\n        return t }\n    t.set(\"a\", n)\n    t.delete(\"c\")\n"
        "    return t\n}\n%s", map_call);
    CHECK(landing_of(text, "f1_f") == 1);
    snprintf(text, sizeof(text), "fn f(m: move Map<string, i64>, n: i64) -> Map<string, i64> {\n    var t = move m\n"
        "    const before = t\n    t.set(\"a\", n)\n    return before\n}\n%s", map_call);
    CHECK(landing_of(text, "f1_f") == 0);
    snprintf(text, sizeof(text), "fn f(m: move Map<string, i64>, n: i64) -> Map<string, i64> {\n    var t = move m\n"
        "    t.set(\"a\", t[\"a\"] + n)\n    return t\n}\n%s", map_call);
    CHECK(landing_of(text, "f1_f") == 0);
    snprintf(text, sizeof(text), "fn f(m: move Map<string, i64>, n: i64) -> Map<string, i64> {\n    var t = move m\n"
        "    t = {\"z\": n}\n    t.set(\"a\", n)\n    return t\n}\n%s", map_call);
    CHECK(landing_of(text, "f1_f") == 0);
}

/* A function that binds or returns its String formals has a consuming twin
 * that adopts each of them, the adopts lead its entry block, and a caller that
 * no longer needs its argument hands the one reference over, while one that
 * still reads it passes a copy. A `move` formal is adopted by the function
 * itself, by its own type. */
static void consumed_string_map_formals(void) {
    Text printed = held_program(
        "fn tag(s: string, n: i64) -> string {\n    var t = s\n    t += \"x\"\n    return t\n}\n"
        "fn put(m: move Map<string, i64>, n: i64) -> Map<string, i64> {\n    var t = move m\n    t.set(\"k\", n)\n"
        "    return t\n}\n"
        "fn both(s: string, n: i64, a: string) -> i64 {\n    var t = s\n    var b = a\n    t += \"y\"\n"
        "    b += \"${len(t) + n}\"\n    return len(b)\n}\n"
        "fn main() {\n    var s = \"a\"\n    s = tag(s, 1)\n    const kept = tag(s, 2)\n    print(s)\n"
        "    print(kept)\n    var m = {\"k\": 0}\n    m = put(move m, 3)\n    print(m[\"k\"])\n"
        "    var a = \"b\"\n    print(both(s, 1, a))\n}\nmain()\n");
    char *tag = function_text(&printed, "tag$consume\"(%0: string consumed, %1: i64) -> string");
    CHECK(strstr(tag, "^b0:\n    %2 = adopt string %0\n    %3 = string_hold string %2\n"));
    CHECK(strstr(tag, "string_held_append unit %3, %4\n    string_drop unit %4\n"
        "    %5 = string_unhold string %3\n    ret %5") && !strstr(tag, "fail_status") &&
        !strstr(tag, "string_retain"));
    char *put = function_text(&printed, "put(%0: map_string_i64 consumed, %1: i64)");
    CHECK(strstr(put, "^b0:\n    %2 = adopt map_string_i64 %0\n"));
    char *both = function_text(&printed, "both$consume\"(%0: string consumed, %1: i64, %2: string consumed)");
    CHECK(strstr(both, "^b0:\n    %3 = adopt string %0\n    %4 = adopt string %2\n"));
    char *main_body = function_text(&printed, "main()");
    CHECK(occurrences(main_body, "call @\"f1_tag$consume\"") == 2 && occurrences(main_body, "call @f2_put(") == 1);
    /* Only the call followed by another read of its argument copies it. */
    CHECK(occurrences(main_body, "string_retain") == 1);
    free(tag); free(put); free(both); free(main_body); free(printed.bytes);
}

/* Only direct, owning argument positions can carry a request for a twin.
 * The borrowed positions stay borrowed even when they lead to a return. */
static void forwarded_owners(void) {
    Text printed = held_program(
        "fn relay(a:string,b:string)->string{return leaf(b,a)}\n"
        "fn leaf(x:string,y:string)->string{return x}\n"
        "print(relay(\"left\",\"right\"))\n");
    CHECK(strstr(printed.bytes, "relay$consume\"(%0: string, %1: string consumed)") &&
        strstr(printed.bytes, "leaf$consume\"(%0: string consumed, %1: string)"));
    free(printed.bytes);
    /* A second caller reaches a previously discovered function whose own
     * argument transfer has not been decided yet. */
    printed = held_program(
        "fn leaf(s:string)->string{return s}\n"
        "fn shared(s:string)->string{return leaf(s)}\n"
        "fn through(s:string)->string{return shared(s)}\n"
        "print(shared(\"first\"))\nprint(through(\"second\"))\n");
    CHECK(strstr(printed.bytes, "through$consume\"(%0: string consumed)") &&
        strstr(printed.bytes, "shared$consume\"(%0: string consumed)"));
    free(printed.bytes);
    /* In the self call, b needs a before the last argument makes a
     * consuming. The return of c seeds the entire rotation. */
    printed = held_program(
        "fn rotate(a:string,b:string,c:string,n:i64)->string{\n"
        "    if (n == 0) {return c}\n"
        "    return rotate(b,c,a,n-1)\n"
        "}\nprint(rotate(\"left\",\"middle\",\"right\",2))\n");
    CHECK(strstr(printed.bytes, "rotate$consume\"(%0: string consumed, %1: string consumed, "
        "%2: string consumed, %3: i64)"));
    free(printed.bytes);
    printed = held_program(
        "fn one(a:string,b:string,n:i64)->string{\n"
        "    if (n == 0) {return a}\n"
        "    return two(b,a,n-1)\n"
        "}\n"
        "fn two(a:string,b:string,n:i64)->string{return one(b,a,n)}\n"
        "print(one(\"one\",\"two\",2))\n");
    CHECK(strstr(printed.bytes, "one$consume\"(%0: string consumed, %1: string, %2: i64)") &&
        strstr(printed.bytes, "two$consume\"(%0: string, %1: string consumed, %2: i64)"));
    free(printed.bytes);
    printed = held_program(
        "fn one(a:string,n:i64)->i64{\n"
        "    if (n == 0) {return len(a)}\n"
        "    return two(a,n-1)\n"
        "}\n"
        "fn two(a:string,n:i64)->i64{return one(a,n)}\n"
        "print(one(\"one\",2))\n");
    CHECK(!strstr(printed.bytes, "$consume"));
    free(printed.bytes);
    printed = held_program(
        "enum ReadError { Invalid { count: i64 } }\n"
        "fn check(value: string, ok: bool) throws(ReadError) -> i64 {\n"
        "    if (!ok) { throw ReadError.Invalid { count: len(value) } }\n"
        "    return len(value)\n"
        "}\n"
        "fn middle(s:string,early:bool)->string{\n"
        "    if (early) {return s}\n"
        "    const n = (try? check(s,false)) ?? -1\n"
        "    print(n)\n"
        "    return leaf(s)\n"
        "}\n"
        "fn leaf(s:string)->string{return s}\n"
        "fn outer(s:string)->string{return middle(s,false)}\n"
        "print(outer(\"live\"))\n");
    CHECK(strstr(printed.bytes, "leaf$consume") && !strstr(printed.bytes, "middle$consume") &&
        !strstr(printed.bytes, "outer$consume"));
    free(printed.bytes);
    printed = held_program(
        "fn held(s:string)->string{\n"
        "    const read=fn()->string{return s}\n"
        "    print(read())\n"
        "    return s\n"
        "}\n"
        "print(held(\"capture\"))\n");
    CHECK(!strstr(printed.bytes, "held$consume"));
    free(printed.bytes);
    /* The first call has an owning entry. The subsequent closure still
     * borrows the parameter for the entire body. */
    printed = held_program(
        "fn leaf(s:string)->string{return s}\n"
        "fn relay(s:string)->string{\n"
        "    const value=leaf(s)\n"
        "    const read=fn()->string{return s}\n"
        "    print(read())\n"
        "    return value\n"
        "}\nprint(relay(\"late\"))\n");
    CHECK(strstr(printed.bytes, "leaf$consume") && !strstr(printed.bytes, "relay$consume"));
    free(printed.bytes);
    printed = held_program(
        "fn echo(s:string)->string{return s}\n"
        "const job = go echo(\"job\")\n"
        "print(await job)\n");
    CHECK(!strstr(printed.bytes, "echo$consume"));
    free(printed.bytes);
    /* The worker is already admitted when the later caller names it. The
     * direct call can still pass its owner to a separate consuming entry. */
    printed = held_program(
        "fn echo(s:string)->string{return s}\n"
        "fn later(s:string)->string{return echo(s)}\n"
        "const job = go echo(\"job\")\n"
        "print(later(\"direct\"))\n"
        "print(await job)\n");
    CHECK(strstr(printed.bytes, "echo$consume\"(%0: string consumed)") &&
        strstr(printed.bytes, "later$consume\"(%0: string consumed)"));
    free(printed.bytes);
}

/* An edit of an Array field takes the record apart and retires it before the
 * hold tests the Array for sharing, whatever the other fields are and whatever
 * stands behind the edit. Otherwise every push would copy the Array. */
/* The exit, which reads the field as well, and the failure pads can print
 * before or between the parts of the edit. Read only the actual normal path
 * from the projection the push edits to the backedge. */
static char *record_edit_path(const char *grow, const char *push) {
    Text path = {0};
    const char *at = NULL;
    for (const char *field = strstr(grow, "record_field"); field && field < push; field = strstr(field + 1, "record_field"))
        at = field;
    CHECK(at);
    for (size_t limit = occurrences(grow, "\n  ^b"); limit; --limit) {
        const char *end = strstr(at, "\n  ^b");
        if (!end) end = at + strlen(at);
        CHECK(text_write(&path, at, (size_t)(end - at)));
        const char *split = strstr(at, "fail_br ");
        if (!split || split >= end) {
            const char *back = strstr(at, "br ^b");
            CHECK(back && back < end);
            return path.bytes;
        }
        unsigned target = 0;
        CHECK(sscanf(split, "fail_br %*[^,], ^b%u", &target) == 1);
        char label[40];
        snprintf(label, sizeof(label), "\n  ^b%u(", target);
        at = strstr(grow, label);
        CHECK(at);
        ++at;
    }
    CHECK(false);
    return NULL;
}

static void record_push_order(const char *text) {
    Text printed = held_program(text);
    char *grow = function_text(&printed, "grow");
    const char *push = strstr(grow, "array_held_push");
    CHECK(push && !strstr(push + 1, "array_held_push"));
    char *field = record_edit_path(grow, push);
    push = strstr(field, "array_held_push");
    CHECK(push && field < push);
    const char *hold = strstr(field, "array_hold ");
    const char *drop = strstr(field, "value_drop ");
    CHECK(hold && hold < push && drop && drop < hold);
    free(field);
    free(grow);
    free(printed.bytes);
}

static void record_push_cases(void) {
    record_push_order("struct Bag { items: Array<i64> }\n"
        "fn grow(n:i64) { var b = Bag{items: []}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(len(b.items)) }\ngrow(10)\n");
    record_push_order("struct Bag { items: Array<i64>\n    tag: string }\n"
        "fn grow(n:i64) { var b = Bag{items: [], tag: \"kept\"}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(len(b.items), b.tag) }\ngrow(10)\n");
    record_push_order("struct Bag { items: Array<i64> }\n"
        "fn grow(n:i64) { var b = Bag{items: []}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); print(i); i += 1 }\nprint(len(b.items)) }\ngrow(10)\n");
    record_push_order("struct Bag { id:i64; items:Array<i64>; hot:bool; rate:f64 }\n"
        "fn grow(n:i64) { var b = Bag{id: 9, items: [], hot: true, rate: 2.5}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(b.rate, len(b.items), b.hot, b.id) }\ngrow(10)\n");
    record_push_order("struct Bag { items:Array<i64>; mark:rune }\n"
        "fn grow(n:i64) { var b = Bag{items: [], mark: 'X'}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(len(b.items), b.mark) }\ngrow(10)\n");
    record_push_order("struct Bag { items:Array<i64>; other:Array<i64> }\n"
        "fn grow(n:i64) { var b = Bag{items: [], other: [7]}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(len(b.items), b.other[0]) }\ngrow(10)\n");
    /* A cleanup is ordinary code behind the loop. */
    record_push_order("struct Bag { items: Array<i64> }\n"
        "fn grow(n:i64) { var b = Bag{items: []}\nvar i = 0\n"
        "while (i < n) { b.items.push(i); i += 1 }\nprint(len(b.items))\ndefer { print(n) } }\ngrow(10)\n");
}

/* How often a type appears in the block heads of one printed body. */
static size_t block_parameters(const char *body, const char *type) {
    size_t count = 0;
    for (const char *at = strstr(body, "\n  ^b"); at; at = strstr(at + 1, "\n  ^b")) {
        const char *end = strchr(at + 1, '\n');
        CHECK(end);
        size_t width = strlen(type);
        for (const char *c = at; c + width <= end; ++c) count += !strncmp(c, type, width);
    }
    return count;
}
/* A binding a loop never assigns is one value, so no edge carries it: a fixed
 * array would otherwise be copied whole on every round. The binding the loop
 * assigns still arrives through the loop head. */
static void loop_invariant_values(void) {
    Text printed = held_program(
        "fn work(n: i64) -> i64 {\n"
        "    var a = [7; 64]\n"
        "    a[1] = 8\n"
        "    var step = n + 1\n"
        "    var sum = 0\n"
        "    for (var i = 0; i < n; i++) {\n"
        "        for (var j = 0; j < 3; j++) { if (j == 1) { sum += a[i & 63] } else { sum += step } }\n"
        "    }\n"
        "    return sum\n"
        "}\nprint(work(10))\n");
    char *work = function_text(&printed, "work");
    CHECK(block_parameters(work, "[i64;64]") == 0);
    CHECK(block_parameters(work, "i64") > 0);
    free(work); free(printed.bytes);
    printed = held_program(
        "fn work(n: i64) -> i64 {\n"
        "    var a = [7; 64]\n"
        "    for (var i = 0; i < n; i++) { a[i & 63] = i }\n"
        "    return a[3]\n"
        "}\nprint(work(10))\n");
    work = function_text(&printed, "work");
    CHECK(block_parameters(work, "[i64;64]") > 0);
    free(work); free(printed.bytes);
}

/* A push edits a module Array where it is, whatever its elements are. A
 * reference taken out of the slot would make every push copy the Array. */
static void module_slot_edited_in_place(void) {
    static const char *const programs[] = {
        "struct Pair {\n    a: i64\n    b: string\n}\nvar rows: Array<Pair> = []\n"
        "fn work(n: i64) { rows.push(Pair{a: n, b: \"x\"}) }\nwork(1)\n",
        "fn twice(n: i64) -> i64 { return n * 2 }\nvar rows: Array<Task<i64>> = []\n"
        "fn work(n: i64) { rows.push(go twice(n)) }\nwork(1)\n"};
    for (size_t n = 0; n < sizeof(programs) / sizeof(*programs); ++n) {
        Text printed = held_program(programs[n]);
        char *work = function_text(&printed, "work(");
        CHECK(strstr(work, "array_borrow") && !strstr(work, "state_read") && !strstr(work, "state_write"));
        CHECK(!strstr(work, "array_ref_read") && !strstr(work, "array_ref_write"));
        free(work); free(printed.bytes);
    }
}

/* A view, even one that never runs, and a call that borrows the binding leave
 * the loops around them held. Only the borrow itself uses a Cell. A binding
 * that loops do nothing but lend stays in one. */
static void borrowed_bindings_stay_held(void) {
    Text printed = held_program(
        "fn add(a: ref Array<i64>, v: i64) { a.push(v) }\n"
        "fn viewed(n: i64, c: bool) -> i64 {\n"
        "    var a: Array<i64> = []\n"
        "    for (var i = 0; i < n; i++) { a.push(i) }\n"
        "    if (c) { const v: Slice<i64> = a[:]; return v[0] }\n"
        "    return len(a)\n"
        "}\n"
        "fn written(n: i64) -> i64 {\n"
        "    var a: Array<i64> = []\n"
        "    for (var i = 0; i < n; i++) { a.push(i) }\n"
        "    const w: MutSlice<i64> = a[:]\n"
        "    for (var i = 0; i < n; i++) { w[i] = 1 }\n"
        "    for (var i = 0; i < n; i++) { a.push(i) }\n"
        "    return len(a)\n"
        "}\n"
        "fn called(n: i64) -> i64 {\n"
        "    var a: Array<i64> = []\n"
        "    for (var i = 0; i < n; i++) { a.push(i) }\n"
        "    add(ref a, 1)\n"
        "    for (var i = 0; i < n; i++) { a.push(i) }\n"
        "    return len(a)\n"
        "}\n"
        "fn only(n: i64) -> i64 {\n"
        "    var a: Array<i64> = []\n"
        "    for (var i = 0; i < n; i++) { add(ref a, i) }\n"
        "    return len(a)\n"
        "}\nprint(viewed(3, true), written(3), called(3), only(3))\n");
    char *viewed = function_text(&printed, "viewed"), *written = function_text(&printed, "written"),
        *called = function_text(&printed, "called"), *only = function_text(&printed, "only");
    CHECK(occurrences(viewed, "array_held_push") == 1 && !strstr(viewed, "cell_new"));
    CHECK(occurrences(written, "array_held_push") == 2 && occurrences(written, "cell_new") == 1 &&
        occurrences(written, "cell_take") == 1 && !strstr(written, "cell_read"));
    CHECK(occurrences(called, "array_held_push") == 2 && occurrences(called, "cell_new") == 1 &&
        occurrences(called, "cell_take") == 1 && !strstr(called, "cell_read"));
    const char *lent = strstr(only, "call @");
    CHECK(lent && occurrences(only, "cell_new") == 1 && strstr(only, "cell_new") < strstr(only, "^b1(") &&
        occurrences(only, "cell_take") == 1 && strstr(lent, "ret ") > strstr(lent, "cell_take") &&
        strstr(lent, "cell_take") > strstr(lent, "br ^b1("));
    free(viewed); free(written); free(called); free(only); free(printed.bytes);
}
/* A function that works on the elements of a lent Array takes it out of the
 * place of the caller once, behind what does not need it, and every way out
 * puts it back. One that does little keeps going through the place. */
static void lent_arrays_are_held(void) {
    Text printed = held_program(
        "enum Bad { Late }\n"
        "fn scaled(a: ref Array<i64>) { for (var i = 0; i < len(a); i++) { a[i] = a[i] * 3 } }\n"
        "fn cleared(a: ref Array<i64>, c: bool) { if (c) { for (var i = 0; i < len(a); i++) { a[i] = 0 } } }\n"
        "fn checked(a: ref Array<i64>, n: i64) throws(Bad) -> i64 {\n"
        "    if (n < 0) { return n }\n"
        "    for (var i = 0; i < len(a); i++) { if (a[i] == n) { throw Bad.Late }; if (a[i] > n) { return i } }\n"
        "    return len(a)\n"
        "}\n"
        "fn swapped(a: ref Array<i64>, i: i64, j: i64) { const t = a[i]; a[i] = a[j]; a[j] = t }\n"
        "fn first(a: ref Array<i64>) { a[0] = a[0] + 1 }\n"
        "fn passed(a: ref Array<i64>) { for (var i = 0; i < 3; i++) { first(ref a) } }\n"
        "var a = [1, 2, 3]\n"
        "scaled(ref a)\ncleared(ref a, false)\nswapped(ref a, 0, 1)\nfirst(ref a)\npassed(ref a)\n"
        "try { print(checked(ref a, 2)) } catch (e) { print(e) }\n");
    static const struct { const char *name; size_t takes, gives; } expected[] = {
        {"scaled", 1, 1}, {"cleared", 1, 1}, {"checked", 1, 3}, {"swapped", 1, 1}, {"passed", 0, 0}};
    for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); ++i) {
        char *text = function_text(&printed, expected[i].name);
        const size_t takes = expected[i].takes, gives = expected[i].gives;
        /* Either way one move: nothing keeps a second owner meanwhile. */
        CHECK(occurrences(text, "cell_take") == takes && !strstr(text, "array_ref_read") &&
            !strstr(text, "owner_empty") && occurrences(text, "array_ref_write") == gives &&
            occurrences(text, "array_hold ") == takes && occurrences(text, "array_unhold") == gives);
        free(text);
    }
    char *cleared = function_text(&printed, "cleared"), *checked = function_text(&printed, "checked"),
        *first = function_text(&printed, "first");
    /* A call that has nothing to do moves nothing. */
    CHECK(strstr(cleared, "condbr") < strstr(cleared, "cell_take") && strstr(checked, "condbr") < strstr(checked, "cell_take"));
    CHECK(!strstr(first, "cell_take") && !strstr(first, "array_ref_write"));
    free(cleared); free(checked); free(first); free(printed.bytes);
}
/* A text grows in place wherever it lives, unless something that runs between
 * its read and its write can change it. */
static void text_updates_in_place(void) {
    Text printed = held_program(
        "class H { s: string; init() { this.s = \"\" } }\n"
        "fn next(i: i64) -> string { return i.toString() }\n"
        "fn change(h: H) -> string { h.s = \"x\"; return \"y\" }\n"
        "fn formal(s: ref string, i: i64) { s += next(i) }\n"
        "fn field(h: H, i: i64) { h.s += \"a\" + i.toString() }\n"
        "fn changed(h: H) { h.s += change(h) }\n"
        "const h = H()\nvar t = \"\"\nformal(ref t, 1)\nfield(h, 2)\nchanged(h)\nprint(t, h.s)\n");
    char *formal = function_text(&printed, "formal"), *field = function_text(&printed, "field"),
        *changed = function_text(&printed, "changed");
    CHECK(!strstr(formal, "string_concat"));
    CHECK(occurrences(field, "class_take") == 1 && occurrences(field, "string_held_append") == 1 &&
        occurrences(field, "class_write") == 1 && !strstr(field, "class_field"));
    CHECK(strstr(changed, "string_concat") && !strstr(changed, "string_held_append") &&
        !strstr(changed, "class_take") && occurrences(changed, "class_write") == 1);
    free(formal); free(field); free(changed); free(printed.bytes);
}

int main(void) {
    borrowed_bindings_stay_held();
    lent_arrays_are_held();
    text_updates_in_place();
    module_slot_edited_in_place();
    loop_invariant_values();
    record_push_cases();
    consumed_string_map_formals();
    forwarded_owners();
    landing_formals();
    inlined_managed_calls();
    consumed_identity_calls();
    whole_function_chain();
    call_alias_in_loop();
    callback_loan_across_failure_edge();
    loan_delays_handing_over();
    invoke_landing_iterator_unheld();
    string_elements_unheld();
    late_release_round_trip();
    snapshot_after_write();
    puts("lowered local Arrays: String and Map formals consumed, whole-function chains held, call aliases unheld and held again, String elements "
        "unheld, late-released round trips held");
    return 0;
}
