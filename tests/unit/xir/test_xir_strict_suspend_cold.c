/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_strict_suspend_cold.c - Source promises through cold Checked and Catalog
 */
#include "base/xfileio.h"
#include "base/xio_policy.h"
#include "base/xresource_limits.h"
#include "base/xsha256.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_library_catalog.h"
#include "xir/xxir_source.h"
#include "xir/xxir_source_corpus.h"
#include "xir/xxir_source_calls.h"
#include "types/xty_pool.h"
#include "shared/xr_core_intrinsic.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xir/xxir_internal.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

static XrXirCompileContext context_new(void) {
    XrXirCompileContext compile = {.limits = xr_xir_compile_default_limits()};
    const XrCompileResourceLimits limits = XR_RESOURCE_DEFAULT_COMPILER_LIMITS;
    CHECK(xr_compile_resources_new(&limits, &compile.resources) == XR_COMPILE_RESOURCE_OK);
    return compile;
}

static XrXirStatus check_text(const XrXirCompileContext *compile, const char *root,
    const XrModuleIdentityAuthority *authority, const char *path, const char *text,
    XrXirLinkageKind kind, const XrXirLibraryCatalog *catalog, XrXirSourceResult *result,
    XrXirSourceDiagnostic *diagnostic) {
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(compile->resources, &session) == XR_COMPILE_RESOURCE_OK);
    char entry[2048];
    int length = snprintf(entry, sizeof(entry), "%s/%s", root, path);
    CHECK(length > 0 && (size_t)length < sizeof(entry));
    /* The packages of a catalog, and a library file of the test, come from its own directory. */
    const char *stdlib = catalog || authority->kind == XR_MODULE_IDENTITY_STDLIB ? root : XR_STRICT_SUSPEND_COLD_STDLIB;
    XrXirSourceRequest request = {.session = session, .entry_path = entry, .authority = authority,
        .context = compile, .stdlib_path = stdlib, .linkage_kind = kind, .libraries = catalog,
        .target = XR_XIR_HOST_TARGET};
    XrXirSourceText input = {path, text, strlen(text)};
    XrXirStatus status = xr_xir_compile_source_check_text(&request, &input, result, diagnostic, NULL);
    xr_compile_session_free(session);
    return status;
}

static uint32_t read_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
        (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static void write_u32(uint8_t *bytes, uint32_t value) {
    for (uint32_t n = 0; n < 4; ++n) bytes[n] = (uint8_t)(value >> (8 * n));
}

static void update_packet_digest(uint8_t *bytes, size_t length) {
    XrSHA256Context hash;
    xr_sha256_init(&hash);
    xr_sha256_update(&hash, bytes, 32);
    xr_sha256_update(&hash, bytes + 64, length - 64);
    xr_sha256_final(&hash, bytes + 32);
}

static uint32_t method(const XrXirModule *module, bool override) {
    uint32_t found = UINT32_MAX;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunctionIdentity *identity = &module->declarations->functions[f];
        const XrXirFunction *function = &module->functions[f];
        if (identity->method_kind != XR_XIR_READ_METHOD ||
            (bool)(identity->promises & XR_XIR_FUNCTION_OVERRIDE) != override ||
            function->name_length != 5 || memcmp(function->name, "pulse", 5)) continue;
        CHECK(found == UINT32_MAX);
        found = f;
    }
    CHECK(found != UINT32_MAX);
    return found;
}

static void assert_promises(const XrXirModule *module) {
    const XrXirFunctionIdentity *identities = module->declarations->functions;
    CHECK(identities[method(module, false)].promises == XR_XIR_FUNCTION_NO_SUSPEND);
    CHECK(identities[method(module, true)].promises == XR_XIR_FUNCTION_OVERRIDE);
}

static bool wire_identity(const uint8_t *bytes, const XrXirFunctionIdentity *identity) {
    const uint32_t expected[] = {identity->module, identity->exported, identity->nominal_owner,
        identity->member_access, identity->promises, identity->method_kind,
        identity->test_role, identity->test_timeout_milliseconds, identity->native_callable,
        identity->capture_owner, identity->capture_count, identity->test_panic_code};
    for (size_t n = 0; n < sizeof(expected) / sizeof(*expected); ++n)
        if (read_u32(bytes + 4 * n) != expected[n]) return false;
    return true;
}

static size_t identity_table(const XrXirCheckedPacket *packet, const XrXirModule *module) {
    const size_t row = 48;
    CHECK(packet->length >= 64 && module->function_count <= (packet->length - 64) / row);
    size_t found = 0;
    for (size_t n = 64; n <= packet->length - row * module->function_count; ++n) {
        uint32_t f = 0;
        while (f < module->function_count &&
            wire_identity(packet->bytes + n + row * f, &module->declarations->functions[f])) ++f;
        if (f != module->function_count) continue;
        CHECK(!found);
        found = n;
    }
    CHECK(found);
    return found;
}

static void reject_short_identities(const XrXirCompileContext *receiving, XrXirCheckedPacket *packet,
    size_t table, uint32_t functions) {
    /* A forged current header and digest cannot authorize rows lacking the diagnostic field. */
    CHECK(functions && table <= packet->length && functions <= (packet->length - table) / 48);
    uint8_t *rows = packet->bytes + table;
    for (size_t i = 0; i < functions; ++i) memmove(rows + 44 * i, rows + 48 * i, 44);
    size_t end = (size_t)functions * 48;
    memmove(rows + (size_t)functions * 44, rows + end, packet->length - table - end);
    packet->length -= (size_t)functions * 4;
    CHECK(packet->length >= 64 && packet->length <= UINT32_MAX);
    write_u32(packet->bytes + 24, (uint32_t)packet->length - 64);
    update_packet_digest(packet->bytes, packet->length);
    XrXirArtifact *rejected = NULL;
    XrXirStatus status = xr_xir_compile_checked_read(receiving, packet->bytes, packet->length, &rejected, NULL);
    CHECK(status == XR_XIR_BAD_STRUCTURE && !rejected);
}

/* A generator may be given up where nothing can wait, so none of its cleanups
 * suspends or creates a task. Every exit has its own copy of a cleanup; the one
 * diagnostic names the innermost defer statement. A cancelled wait also leaves
 * a function, so a value that it consumed is gone for the cleanup behind it.
 * So does the deadline of a test, wherever a loop closes. A function that
 * promises not to suspend runs its cleanups without a cancellation, so only the
 * values that a cleanup finds at a real exit count for that promise. */
static void cleanup_waits(const char *root, const XrModuleIdentityAuthority *authority) {
#define CHILD "fn child() -> i64 { return 1 }\n"
#define VALUES "fn values() -> Iterator<i64> {\n"
#define RUN "fn run(cb: fn()) { cb() }\n"
#define OPEN "export open class Res { suspend fn size() -> i64 { return 1 } }\n"
#define SLOW "class Slow extends Res { override size() -> i64 { Task.yieldNow(); return 2 } }\n"
#define KINDS "fn slow() -> i64 { Task.yieldNow(); return 9 }\nfn quick() -> i64 { return 7 }\n" \
    "fn call(cb: fn() -> i64) -> i64 { return cb() }\n"
#define TIMED "fn take(d: move Array<i64>) {}\n@test(timeout: 9)\nfn work() {\n"
#define PLAIN "fn take(d: move Array<i64>) {}\n\nfn work() {\n"
#define DATA " var data = [1]\n defer { print(len(data)) }\n"
#define WAITING_EXIT VALUES " defer { Task.yieldNow() }\n yield 1\n yield 2\n}\n"
#define WAITING_PROBE "@strict(suspend)\nfn probe() {\n var cb = quick\n defer { print(cb()) }\n cb = slow\n}\n"
#define E0392 "E0392: a deferred call must not suspend or start a task"
#define E0396 "E0396: 'data' used after move, on at least one path (moved at line 4)"
#define E0396_TIMED "E0396: 'data' used after move, on at least one path (moved at line 6)"
#define PROMISE "E0385: `probe` must never suspend: `probe` -> `slow`, which may suspend"
    static const struct {
        const char *text;
        int line, column;
        const char *message; /* NULL for a program that is accepted. */
    } cases[] = {
        {WAITING_EXIT, 2, 2, E0392},
        {VALUES " { defer { Task.yieldNow() }; print(1) }\n yield 1\n}\n", 2, 4, E0392},
        {VALUES " var n = 0\n defer { Task.yieldNow() }\n while (true) { n = n + 1; yield n }\n}\n", 3, 2, E0392},
        {"enum Bad { No }\nfn values() -> Iterator<i64, Bad> {\n yield 1\n { defer { Task.yieldNow() }; throw Bad.No }\n}\n",
            4, 4, E0392},
        {CHILD VALUES " defer {\n  defer { const task = go child() }\n }\n yield 1\n}\n", 4, 3, E0392},
        {CHILD VALUES " { defer { const task = go child() }; print(1) }\n yield 1\n}\n", 3, 4, E0392},
        {"fn pause() { Task.yieldNow() }\n" VALUES " defer { print(1) }\n defer { pause() }\n yield 1\n}\n", 4, 2, E0392},
        {CHILD "fn start() { const task = go child() }\n" VALUES " defer { start() }\n yield 1\n}\n", 4, 2, E0392},
        {CHILD RUN VALUES " defer { run(fn() { const task = go child() }) }\n yield 1\n}\n", 4, 2, E0392},
        {RUN VALUES " defer { run(fn() { Task.yieldNow() }) }\n Task.yieldNow()\n yield 1\n}\n", 3, 2,
            E0392 ": `values` -> parameter `cb` of `run` -> the closure at line 3, which may suspend"},
        {"fn values(cb: escaping suspend fn()) -> Iterator<i64> {\n defer { cb() }\n yield 1\n}\n", 2, 2, E0392},
        {"fn values(cbs: Array<suspend fn()>) -> Iterator<i64> {\n defer { cbs[0]() }\n yield 1\n}\n", 2, 2, E0392},
        {"interface Closer { suspend fn close() }\nfn values<T: Closer>(c: T) -> Iterator<i64> {\n defer { c.close() }\n yield 1\n}\n",
            3, 2, E0392},
        {OPEN SLOW "fn values(r: Res) -> Iterator<i64> {\n defer { print(r.size()) }\n yield 1\n}\n", 4, 2, E0392},
        {"fn work(cb: fn(move Array<i64>)) {\n var data = [1]\n defer { print(len(data)) }\n cb(move data)\n"
            " data = [2]\n}\n", 3, 10, E0396},
        {TIMED DATA " take(move data)\n for (i in 0..3) { print(i) }\n data = [2]\n}\n", 5, 10, E0396_TIMED},
        {KINDS WAITING_PROBE, 8, 2, PROMISE},
        /* Following a call in the failed promise must neither replace a
         * prior generator failure nor lose the original defer location. */
        {KINDS WAITING_PROBE WAITING_EXIT, 8, 2, PROMISE},
        {KINDS WAITING_EXIT WAITING_PROBE, 5, 2, E0392},
        {KINDS "@strict(suspend)\nfn probe(flag: bool) {\n var cb = quick\n defer { print(cb()) }\n"
            " defer { if (flag) { cb = slow; assert(false, \"stop\") }; cb = quick }\n}\n", 0, 0, NULL},
        {KINDS "@strict(suspend)\nfn probe(flag: bool) {\n var cb = quick\n defer { print(call(cb)) }\n"
            " defer { if (flag) { cb = slow; assert(false, \"stop\") }; cb = quick }\n}\n", 0, 0, NULL},
        {KINDS "@strict(suspend)\nfn probe() -> i64 {\n var cb = slow\n cb = quick\n return call(cb)\n}\n", 0, 0, NULL},
        {KINDS "@strict(suspend)\nfn probe() -> i64 {\n var cb = slow\n cb = quick\n return cb()\n}\n", 0, 0, NULL},
        {PLAIN DATA " take(move data)\n for (i in 0..3) { print(i) }\n data = [2]\n}\n", 0, 0, NULL},
        {TIMED DATA " for (i in 0..3) { take(move data); data = [2] }\n}\n", 0, 0, NULL},
        {OPEN "fn work(r: Res) {\n defer { print(r.size()) }\n Task.yieldNow()\n}\n", 0, 0, NULL},
        {OPEN "fn values(r: Res) -> Iterator<i64> {\n defer { print(r.size()) }\n yield 1\n}\n", 3, 2, E0392},
        {"export open class Res { size() -> i64 { return 1 } }\nfn values(r: Res) -> Iterator<i64> {\n"
            " defer { print(r.size()) }\n yield 1\n}\n", 0, 0, NULL},
        {"fn values(cb: escaping fn()) -> Iterator<i64> {\n defer { cb() }\n yield 1\n}\n", 0, 0, NULL},
        {RUN VALUES " defer { run(fn() { print(1) }) }\n Task.yieldNow()\n yield 1\n}\n", 0, 0, NULL},
        {CHILD VALUES " scope { go child(); Task.yieldNow() }\n yield 1\n}\n", 0, 0, NULL},
        {CHILD "enum Bad { No }\nfn values(n: i64) -> Iterator<i64, Bad> {\n"
            " scope { go child(); if (n > 0) { throw Bad.No } }\n yield 1\n}\n", 0, 0, NULL},
        {CHILD "fn work() { defer { const task = go child() }; Task.yieldNow() }\n", 0, 0, NULL},
        {VALUES " const wait = fn() { defer { Task.yieldNow() }; print(1) }\n yield 1\n}\n", 0, 0, NULL},
        {"@strict(suspend)\nfn work(cb: fn(move Array<i64>)) {\n var data = [1]\n defer { print(len(data)) }\n"
            " cb(move data)\n data = [2]\n}\n", 0, 0, NULL}
    };
#undef CHILD
#undef VALUES
#undef RUN
#undef OPEN
#undef SLOW
#undef KINDS
#undef TIMED
#undef PLAIN
#undef DATA
#undef WAITING_EXIT
#undef WAITING_PROBE
#undef E0392
#undef E0396
#undef E0396_TIMED
#undef PROMISE
    XrXirCompileContext compile = context_new(), receiving = context_new();
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        XrXirSourceResult result = {0};
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = check_text(&compile, root, authority, "cleanup.xr", cases[i].text, XR_XIR_PROGRAM,
            NULL, &result, &diagnostic);
        const char *expected = cases[i].message ? cases[i].message : "";
        if (diagnostic.line != cases[i].line || diagnostic.column != cases[i].column || strcmp(diagnostic.message, expected))
            fprintf(stderr, "cleanup %zu: %u %d:%d %s\n", i, (unsigned)status, diagnostic.line, diagnostic.column,
                diagnostic.message);
        CHECK(diagnostic.line == cases[i].line && diagnostic.column == cases[i].column);
        CHECK(!strcmp(diagnostic.message, expected) && (status == XR_XIR_OK) == !cases[i].message);
        if (status != XR_XIR_OK) continue;
        XrXirCheckedPacket packet = {0};
        XrXirArtifact *checked = NULL;
        CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
        CHECK(xr_xir_compile_checked_read(&receiving, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
        xr_xir_compile_artifact_free(checked);
        xr_xir_compile_checked_packet_free(&packet);
        xr_xir_compile_source_result_free(&result);
    }
    xr_compile_resources_release(receiving.resources);
    xr_compile_resources_release(compile.resources);
}

static void expectation_signatures(const char *root, const XrModuleIdentityAuthority *authority) {
    static const char *const rejected[] = {
        "fn ordinary() { expect(false) }",
        "enum Other { Refused }\nfn other() throws(Other) { throw Other.Refused }\n@test\nfn example() { other() }",
        "@test\nfn example() { expect(true, __line: 2) }",
        "@test\nfn example() { expectEqual(3, 3, \"ok\", 4) }",
        "@test\nfn example() { expect(true, null) }",
        "@test\nfn example() { assertEqual(1, 1) }",
        "@test\nfn example() { assertThrows(() => {}) }",
        "@test\nfn example() { assertPanics(() => {}) }"
    };
    XrXirCompileContext compile = context_new();
    for (size_t i=0; i<sizeof(rejected)/sizeof(*rejected); ++i) {
        XrXirSourceResult result = {0};
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = check_text(&compile, root, authority, "invalid.xr", rejected[i], XR_XIR_PROGRAM,
            NULL, &result, &diagnostic);
        CHECK(status == (i>=5 ? XR_XIR_BAD_VALUE : XR_XIR_BAD_TYPE) && !result.checked && !result.snapshot);
        if (i<2) CHECK(strstr(diagnostic.message,"E0331") && strstr(diagnostic.message,i?"Other":"TestFailure"));
        if (i>=5) CHECK(strstr(diagnostic.message,"does not exist; "));
    }
    /* A single generic type binds both arguments. Keep each mismatch in a
     * fresh source so a failure cannot hide the next argument pair. */
    static const struct {
        const char *arguments;
        int column;
        const char *types;
    } mismatches[] = {{"actual, expected", 25, "`f64` instead of `i64`"},
        {"expected, actual", 27, "`i64` instead of `f64`"}, {"1, 1.0", 20, "`f64` instead of `i64`"}};
    for (size_t i = 0; i < sizeof(mismatches) / sizeof(*mismatches); ++i) {
        char text[256];
        int n = snprintf(text, sizeof(text),
            "@test\nfn probe() {\n    var actual: i64 = 1\n    var expected: f64 = 1.0\n"
            "    expectEqual(%s)\n}\n", mismatches[i].arguments);
        CHECK(n > 0 && (size_t)n < sizeof(text));
        XrXirSourceResult result = {0};
        XrXirSourceDiagnostic diagnostic = {0};
        XrXirStatus status = check_text(&compile, root, authority, "equality.xr", text, XR_XIR_PROGRAM,
            NULL, &result, &diagnostic);
        CHECK(status == XR_XIR_BAD_TYPE && !result.checked && !result.snapshot);
        CHECK(diagnostic.line == 5 && diagnostic.column == mismatches[i].column);
        CHECK(strstr(diagnostic.message, "E0352: this value has another type than this place needs: ") && strstr(diagnostic.message, mismatches[i].types));
    }
    char entry[2048];
    static const char observed[] = "observed.xr";
    int length = snprintf(entry, sizeof(entry), "%s/%s", root, observed);
    CHECK(length > 0 && (size_t)length < sizeof(entry));
    static const char source[] = "enum Other { Refused }\n"
        "fn other() throws(Other) { throw Other.Refused }\n"
        "@test\nfn combined() throws(Other) {\n"
        "    expect(false)\n    expectEqual(b: 2, a: 1)\n    expectThrows(other, \"message\")\n"
        "    assert(true)\n    other()\n}\n"
        "fn actions() throws(TestFailure) { expectThrows(() => { throw Other.Refused })\n"
        "    expectThrows(() => {}) }\n"
        "fn handled() { try { expect(false) } catch (e: TestFailure) { print(1) } }\n";
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(compile.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrXirSourceRequest request = {.session=session, .entry_path=entry, .authority=authority,
        .context=&compile, .stdlib_path=XR_STRICT_SUSPEND_COLD_STDLIB, .linkage_kind=XR_XIR_PROGRAM, .target=XR_XIR_HOST_TARGET};
    XrModuleOverlayInput input = {*authority, "observed.xr", entry, source, sizeof(source)-1};
    XrXirSourceCorpusRequest corpus={&request, &input, 1};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check_corpus(&corpus, &result, &diagnostic, NULL);
    xr_compile_session_free(session);
    if (status != XR_XIR_OK) fprintf(stderr,"expectation corpus %u: %s\n",(unsigned)status,diagnostic.message);
    CHECK(status == XR_XIR_OK);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result.snapshot);
    const XrXirSourceCalls *calls=xr_xir_compile_source_snapshot_calls(result.snapshot);
    CHECK(view && calls);
    uint32_t seen=0;
    for (uint32_t i=0; i<calls->count; ++i) {
        const XrXirSourceCall *call=&calls->items[i];
        uint32_t target=view->references[call->reference].target;
        /* The library function that makes a failure's message has calls too. */
        const char *path=view->modules[call->range.module].path;
        size_t bytes=path ? strlen(path) : 0;
        if (!target || bytes<sizeof(observed) || strcmp(path+bytes-(sizeof(observed)-1),observed)) continue;
        const XrXirSourceDeclaration *decl=&view->declarations[target-1];
        if (decl->kind!=XR_XIR_SOURCE_INTRINSIC || !decl->native_identity) continue;
        const XrCoreIntrinsicDesc *intrinsic=xr_core_intrinsic_by_id((XrCoreBuiltinId)decl->native_identity);
        CHECK(intrinsic && decl->parameter_count==intrinsic->max_arity &&
            call->signature.parameter_count==intrinsic->max_arity && call->argument_binding_known &&
            call->argument_count>=intrinsic->min_arity && call->argument_count<=intrinsic->max_arity);
        if (intrinsic->id==XR_CORE_BUILTIN_EXPECT_EQUAL)
            CHECK(call->argument_count==2 && call->argument_formals[0]==1 && call->argument_formals[1]==0);
        ++seen;
    }
    CHECK(seen==7);
    xr_xir_compile_source_result_free(&result);
    xr_compile_resources_release(compile.resources);
}
/* A test with a deadline can stop where a loop closes, so whatever is open
 * there has an unwind tree. The same loop in another function has one only for
 * a wait, such as the end of a scope, and a packet cannot trade the one for the
 * other. The deadline is no suspension: the first of these tests keeps its
 * promise. */
static void timed_test_trees(const char *root, const XrModuleIdentityAuthority *authority) {
#define LOOP " var n = 0\n defer { print(n) }\n while (n < 9) { n = n + 1 }\n}\n"
#define CHILDREN "{\n for (i in 0..3) { scope { go child(); print(i) } }\n}\n"
    static const char source[] = "fn child() -> i64 { return 1 }\n"
        "@test(timeout: 17)\n@strict(suspend)\nfn cleans() {\n" LOOP "@test\nfn plainly() {\n" LOOP
        "@test(timeout: 17)\nfn joins() " CHILDREN "@test\nfn together() " CHILDREN
        "@test(timeout: 17)\nfn nothing() { while (true) { print(1) } }\n";
#undef LOOP
#undef CHILDREN
    static const struct { const char *name; bool timed, open, waits; XrXirOp entry; } tests[] = {
        {"cleans", true, true, false, XR_XIR_CLEANUP_ENTER}, {"plainly", false, true, false, XR_XIR_CLEANUP_ENTER},
        {"joins", true, true, true, XR_XIR_SCOPE_JOIN}, {"together", false, true, true, XR_XIR_SCOPE_JOIN},
        {"nothing", true, false, false, XR_XIR_UNWIND}};
    enum { TESTS = sizeof(tests) / sizeof(*tests) };
    XrXirCompileContext compile = context_new();
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = check_text(&compile, root, authority, "timed.xr", source, XR_XIR_PROGRAM,
        NULL, &result, &diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr, "timed tests %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    uint32_t found[TESTS] = {0}, seen = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t t = 0; t < TESTS; ++t) {
            if (function->name_length != strlen(tests[t].name) ||
                memcmp(function->name, tests[t].name, function->name_length)) continue;
            found[t] = f;
            ++seen;
            uint32_t trees = 0, ends = 0;
            for (uint32_t i = 0; i < function->instruction_count; ++i)
                ends += function->instructions[i].op == XR_XIR_UNWIND;
            for (uint32_t b = 0; b < function->block_count; ++b) {
                const XrXirBlock *block = &function->blocks[b];
                if (!block->unwind) continue;
                XrXirOp entry = function->instructions[function->blocks[block->unwind - 1].first].op;
                trees += entry == tests[t].entry;
                CHECK(entry == tests[t].entry || entry == XR_XIR_CLEANUP_ABANDON);
            }
            CHECK((trees != 0) == ((tests[t].timed && tests[t].open) || tests[t].waits) && ends == (trees ? 1u : 0u));
        }
    }
    CHECK(seen == TESTS);
    XrXirCheckedPacket packet = {0};
    XrXirArtifact *checked = NULL;
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    size_t timeouts = identity_table(&packet, module) + 28;
    for (uint32_t t = 0; t < TESTS; ++t) {
        uint8_t *field = packet.bytes + timeouts + 48u * found[t];
        write_u32(field, tests[t].timed ? 0 : 17);
        update_packet_digest(packet.bytes, packet.length);
        status = xr_xir_compile_checked_read(&compile, packet.bytes, packet.length, &checked, NULL);
        /* Only the frontend knows of a cleanup that has not begun. */
        bool refused = tests[t].open && (tests[t].timed || tests[t].entry == XR_XIR_SCOPE_JOIN);
        XrXirStatus expected = refused ? XR_XIR_BAD_STRUCTURE : XR_XIR_OK;
        if (status != expected) fprintf(stderr, "timed test %s: %u\n", tests[t].name, (unsigned)status);
        CHECK(status == expected);
        xr_xir_compile_artifact_free(checked);
        checked = NULL;
        write_u32(field, tests[t].timed ? 17 : 0);
    }
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_source_result_free(&result);
    xr_compile_resources_release(compile.resources);
}
static void cold_test_options(const char *root, const XrModuleIdentityAuthority *authority) {
    static const char source[] =
        "@test(panics: \"E0430\")\nfn bounds() { defer { print(9) } }\n"
        "enum Refusal { No }\nfn refuse() throws(Refusal) { throw Refusal.No }\n"
        "@test(timeout: 17)\nfn timed() { expectEqual(3, 3)\n expectThrows(refuse) }\n"
        "@test(skip)\nfn skipped() {}\n"
        "@before_each\nfn setup() { expect(true, \"ready\") }\n";
    XrXirCompileContext producer = context_new(), receiving = context_new();
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    const XrXirTarget unsupported = {0};
    CHECK(!xr_xir_target_supports_test_process(&unsupported));
    CHECK(check_text(&producer, root, authority, "conflict.xr",
        "@test(timeout: 17)\n@test(panics: \"E0430\")\nfn conflict() {}\n",
        XR_XIR_PROGRAM, NULL, &result, &diagnostic) == XR_XIR_BAD_STRUCTURE);
    CHECK(!result.checked && !result.snapshot && !strcmp(diagnostic.message, "conflicting test attributes"));
    diagnostic = (XrXirSourceDiagnostic){0};
    XrXirStatus status = check_text(&producer, root, authority, "roles.xr", source, XR_XIR_PROGRAM,
        NULL, &result, &diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr, "test metadata %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    uint32_t bounds = UINT32_MAX, timed = UINT32_MAX, skip = UINT32_MAX, hook = UINT32_MAX;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunctionIdentity *id = &module->declarations->functions[f];
        if (id->test_panic_code) {
            CHECK(bounds == UINT32_MAX && id->test_role == XR_XIR_TEST_ROLE_TEST &&
                id->test_panic_code == 430 && !id->test_timeout_milliseconds);
            bounds = f;
        } else if (id->test_timeout_milliseconds) {
            CHECK(timed == UINT32_MAX && id->test_role == XR_XIR_TEST_ROLE_TEST && id->test_timeout_milliseconds == 17);
            timed = f;
        } else if (id->test_role == XR_XIR_TEST_ROLE_SKIP) skip = f;
        else if (id->test_role == XR_XIR_TEST_ROLE_BEFORE_EACH) hook = f;
        else CHECK(!id->test_role);
    }
    CHECK(bounds != UINT32_MAX && timed != UINT32_MAX && skip != UINT32_MAX && hook != UINT32_MAX);
    /* The initializer, the entry and the five declarations: a deferred body adds no function. */
    uint32_t own = 0;
    for (uint32_t f = 0; f < module->function_count; ++f)
        own += module->declarations->functions[f].module == module->declarations->root_module;
    CHECK(own == 7);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    size_t codes = identity_table(&packet, module) + 44;
    xr_xir_compile_source_result_free(&result);
    xr_compile_resources_release(producer.resources);
    XrXirArtifact *checked = NULL;
    const size_t offsets[] = {codes + 48u * bounds, codes + 48u * timed, codes + 48u * skip, codes + 48u * hook};
    XrCompileResourceStats before = {0}, after = {0};
    CHECK(xr_compile_resources_stats(receiving.resources, &before) == XR_COMPILE_RESOURCE_OK);
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        uint8_t *field = packet.bytes + offsets[i];
        uint32_t saved = read_u32(field);
        write_u32(field, i ? 430 : 10000);
        update_packet_digest(packet.bytes, packet.length);
        CHECK(xr_xir_compile_checked_read(&receiving, packet.bytes, packet.length, &checked, NULL)
            == XR_XIR_BAD_STRUCTURE && !checked);
        CHECK(xr_compile_resources_stats(receiving.resources, &after) == XR_COMPILE_RESOURCE_OK);
        CHECK(before.held_bytes == after.held_bytes);
        write_u32(field, saved);
    }
    update_packet_digest(packet.bytes, packet.length);
    CHECK(xr_xir_compile_checked_read(&receiving, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
    reject_short_identities(&receiving, &packet, codes - 44, xr_xir_compile_artifact_module(checked)->function_count);
    memset(packet.bytes, 0xa5, packet.length);
    xr_xir_compile_checked_packet_free(&packet);
    module = xr_xir_compile_artifact_module(checked);
    CHECK(module->declarations->functions[bounds].test_panic_code == 430 &&
        module->declarations->functions[timed].test_timeout_milliseconds == 17);
    xr_xir_compile_artifact_free(checked);
    CHECK(xr_compile_resources_stats(receiving.resources, &after) == XR_COMPILE_RESOURCE_OK);
    CHECK(before.held_bytes == after.held_bytes);
    xr_compile_resources_release(receiving.resources);
}

static XrXirStatus library_open(const XrXirCompileContext *receiving,
    const XrXirCheckedPacket *packet, const XrModuleIdentityAuthority *authority, const char *path,
    XrXirLibraryCatalog **catalog) {
    XrXirLibraryModuleInput binding = {*authority, path};
    XrXirLibraryInput input = {.packet = packet->bytes, .length = packet->length,
        .modules = &binding, .module_count = 1};
    xr_sha256(packet->bytes, packet->length, input.sha256);
    return xr_xir_compile_library_catalog_new_v2(receiving, &input, 1, catalog);
}

static void expect_refused(const XrXirCompileContext *receiving, const XrXirCheckedPacket *packet,
    const XrModuleIdentityAuthority *authority, const char *path, XrXirStatus expected,
    XrXirDiagnosticReason reason, uint32_t function) {
    XrXirArtifact *checked = NULL;
    XrXirLibraryCatalog *catalog = NULL;
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus direct = xr_xir_compile_checked_read(receiving, packet->bytes, packet->length, &checked, &diagnostic);
    fprintf(stderr, "cold refusal direct=%u reason=%u function=%u instruction=%u\n",
        (unsigned)direct, (unsigned)diagnostic.reason, diagnostic.function, diagnostic.instruction);
    CHECK(direct == expected && !checked && diagnostic.reason == reason && diagnostic.function == function);
    CHECK(library_open(receiving, packet, authority, path, &catalog) == expected && !catalog);
}

static void forged_implementation(const char *root, const XrModuleIdentityAuthority *authority,
    const char *path, const XrXirCompileContext *producer, const XrXirCompileContext *receiving) {
    static const char source[] =
        "export class Base {\n"
        " value:i64\n"
        " init(value:i64){this.value=value}\n"
        " suspend fn pulse()->i64{return this.value}\n"
        "}\n"
        "export class Child extends Base {\n"
        " init(value:i64){super(value)}\n"
        " override pulse()->i64{const task=go pure();return await task}\n"
        "}\n"
        "fn pure()->i64{return 7}\n";
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = check_text(producer, root, authority, path, source, XR_XIR_LIBRARY,
        NULL, &result, &diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr, "ordinary producer %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    uint32_t base = method(module, false), child = method(module, true);
    size_t promises = identity_table(&packet, module) + 16;
    xr_xir_compile_source_result_free(&result);
    XrXirArtifact *checked = NULL;
    CHECK(xr_xir_compile_checked_read(receiving, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK && checked);
    xr_xir_compile_artifact_free(checked);
    CHECK(read_u32(packet.bytes + promises + 48u * base) == XR_XIR_FUNCTION_SUSPENDS &&
        read_u32(packet.bytes + promises + 48u * child) == XR_XIR_FUNCTION_OVERRIDE);
    /* A method cannot both declare a wait and promise that there is none. */
    write_u32(packet.bytes + promises + 48u * base, XR_XIR_FUNCTION_SUSPENDS | XR_XIR_FUNCTION_NO_SUSPEND);
    update_packet_digest(packet.bytes, packet.length);
    expect_refused(receiving, &packet, authority, path, XR_XIR_BAD_STRUCTURE,
        XR_XIR_DIAGNOSTIC_NONE, UINT32_MAX);
    /* Without the word on the parent, the method that waits has no right to. */
    write_u32(packet.bytes + promises + 48u * base, 0);
    update_packet_digest(packet.bytes, packet.length);
    expect_refused(receiving, &packet, authority, path, XR_XIR_BAD_TYPE,
        XR_XIR_DIAGNOSTIC_NO_SUSPEND, child);
    xr_xir_compile_checked_packet_free(&packet);
}

static void cold_catalog(const char *root, const XrModuleIdentityAuthority *authority,
    const char *path, const char *consumer) {
    static const char source[] =
        "export class Base {\n"
        " value:i64\n"
        " init(value:i64){this.value=value}\n"
        " @strict(suspend)\n"
        " pulse()->i64{return this.value}\n"
        "}\n"
        "export class Child extends Base {\n"
        " init(value:i64){super(value)}\n"
        " override pulse()->i64{return this.value+1}\n"
        "}\n";
    XrModuleIdentityAuthority script = {XR_MODULE_IDENTITY_SCRIPT, NULL, root};
    XrXirCompileContext producer = context_new(), receiving = context_new();
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = check_text(&producer, root, authority, path, source, XR_XIR_LIBRARY, NULL,
        &result, &diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr, "promised producer %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    assert_promises(xr_xir_compile_artifact_module(result.checked));
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    xr_compile_resources_release(producer.resources);
    XrXirArtifact *checked = NULL;
    CHECK(xr_xir_compile_checked_read(&receiving, packet.bytes, packet.length, &checked, NULL) == XR_XIR_OK);
    assert_promises(xr_xir_compile_artifact_module(checked));
    xr_xir_compile_artifact_free(checked);
    CHECK(read_u32(packet.bytes + 12) == XR_XIR_CHECKED_CONTRACT);
    write_u32(packet.bytes + 12, XR_XIR_CHECKED_CONTRACT - 1);
    update_packet_digest(packet.bytes, packet.length);
    expect_refused(&receiving, &packet, authority, path, XR_XIR_BAD_STRUCTURE,
        XR_XIR_DIAGNOSTIC_NONE, UINT32_MAX);
    write_u32(packet.bytes + 12, XR_XIR_CHECKED_CONTRACT);
    update_packet_digest(packet.bytes, packet.length);
    /* This consumer has neither a Source fallback nor an embedded copy. */
    status = check_text(&receiving, root, &script, "consumer.xr", consumer,
        XR_XIR_PROGRAM, NULL, &result, &diagnostic);
    if (status != XR_XIR_UNRESOLVED) fprintf(stderr, "consumer without Catalog %u: %s\n",
        (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_UNRESOLVED && !result.checked && !result.snapshot);
    XrXirLibraryCatalog *catalog = NULL;
    CHECK(library_open(&receiving, &packet, authority, path, &catalog) == XR_XIR_OK && catalog);
    memset(packet.bytes, 0xa5, packet.length);
    xr_xir_compile_checked_packet_free(&packet);
    status = check_text(xr_xir_compile_library_catalog_context(catalog), root, &script, "consumer.xr", consumer,
        XR_XIR_PROGRAM, catalog, &result, &diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr, "cold consumer %u: %s\n", (unsigned)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);
    xr_xir_compile_library_catalog_free(catalog);
    CHECK(xir_artifact_verify(result.checked, NULL, NULL) == XR_XIR_OK);
    assert_promises(xr_xir_compile_artifact_module(result.checked));
    xr_xir_compile_source_result_free(&result);
    xr_compile_resources_release(receiving.resources);

    producer = context_new();
    receiving = context_new();
    forged_implementation(root, authority, path, &producer, &receiving);
    xr_compile_resources_release(receiving.resources);
    xr_compile_resources_release(producer.resources);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    XrXirCompileContext paths = context_new();
    XrOsIoPolicy policy = xr_compile_io_policy(paths.resources);
    char *root = NULL;
    CHECK(xr_realpath_owned(&policy, argv[1], &root) == XR_OS_IO_OK);
    static const char script_consumer[] =
        "import {Base,Child} from \"./provider\"\n"
        "@strict(suspend)\nfn use(receiver:Base)->i64{return receiver.pulse()}\n"
        "print(use(Child(41)))\n";
    XrModuleIdentityAuthority script = {XR_MODULE_IDENTITY_SCRIPT, NULL, root};
    expectation_signatures(root, &script);
    cleanup_waits(root, &script);
    timed_test_trees(root, &script);
    cold_test_options(root, &script);
    puts("Expected panic and timeout metadata survive producer retirement and reject forged roles PASS");
    cold_catalog(root, &script, "provider.xr", script_consumer);
    puts("SCRIPT Checked and cold Catalog promise controls PASS");
    static const char stdlib_consumer[] =
        "import {Base,Child} from \"std/time/strict_suspend_probe\"\n"
        "@strict(suspend)\nfn use(receiver:Base)->i64{return receiver.pulse()}\n"
        "print(use(Child(41)))\n";
    XrModuleIdentityAuthority stdlib = {XR_MODULE_IDENTITY_STDLIB, "time", root};
    cold_catalog(root, &stdlib, "time/strict_suspend_probe.xr", stdlib_consumer);
    puts("STDLIB Checked and cold Catalog promise controls PASS");
    xr_compile_resources_free(root);
    xr_compile_resources_release(paths.resources);
    return 0;
}
