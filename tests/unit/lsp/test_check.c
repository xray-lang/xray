/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_check.c - Each mistake is listed once, in its own file, or nothing is listed
 */
#include "lsp_test.h"
#include "../fault_points.h"
#include "app/lsp/xlsp_source_check.h"
/* The same allocator as for JSON, so that one sweep meets every allocation. */
#pragma push_macro("xr_malloc")
#pragma push_macro("xr_calloc")
#pragma push_macro("xr_realloc")
#pragma push_macro("xr_strdup")
#pragma push_macro("xr_free")
#undef xr_malloc
#undef xr_calloc
#undef xr_realloc
#undef xr_strdup
#undef xr_free
#define xr_malloc(n) lsp_json_malloc(n)
#define xr_calloc(n, s) lsp_json_calloc(n, s)
#define xr_realloc(p, n) lsp_json_realloc(p, n)
#define xr_strdup(s) lsp_json_strdup(s)
#define xr_free(p) lsp_json_free(p)
#include "app/lsp/xlsp_source_check.c"
#include "app/lsp/xlsp_source_fixes.c"
#pragma pop_macro("xr_free")
#pragma pop_macro("xr_strdup")
#pragma pop_macro("xr_realloc")
#pragma pop_macro("xr_calloc")
#pragma pop_macro("xr_malloc")

static const char *uris[3]; // The entry, the library and a file that only the disk has
typedef struct CheckCase {
    const char *name;
    const char *texts[2];   // The entry and the library; NULL for one that is not open
    /* uri index, version or -1, then the mistakes as "line:unit message|..." */
    struct { int uri, version; const char *mistakes; } files[3];
    size_t file_count;
    const char *fixes;      // "uri index version line:unit-unit text title|..."
} CheckCase;
#define EMOJI "/* \xf0\x9f\x98\x80 */ "
#define GOOD_ENTRY "import { value } from \"./lib\"\nexport fn result()->i64 { return value() }\n"
#define GOOD_LIBRARY "export fn value()->i64 { return 41 }\n"
static const CheckCase cases[] = {
    {"correct", {GOOD_ENTRY, GOOD_LIBRARY}, {{0, 1, ""}, {1, 7, ""}}, 2},
    /* Three units before the emoji, two for it, four behind it. */
    {"syntax", {EMOJI "var *** = ;\n", GOOD_LIBRARY}, {{0, 1, "0:13 expected variable name"}, {1, 7, ""}}, 2},
    /* A second mistake of the same program, on a line after CRLF. */
    {"types in the library", {GOOD_ENTRY, EMOJI "\r\nexport fn value()->i64 { " EMOJI "return true }\r\nexport fn other()->i64 { return false }\r\n"},
        {{0, 1, ""}, {1, 7, "1:41 E0352: this value has another type than this place needs: `bool` instead of `i64`"
            "|2:32 E0352: this value has another type than this place needs: `bool` instead of `i64`"}}, 2},
    /* The library is broken, so nothing is known about the entry but that. */
    {"syntax in the library", {GOOD_ENTRY, "export fn value()->i64 { return }\nvar *** = ;\n"},
        {{0, 1, ""}, {1, 7, "1:4 expected variable name"}}, 2},
    {"a file that is not open", {"import { value } from \"./disk\"\nvar answer = value()\n", NULL},
        {{0, 1, ""}, {2, -1, "1:34 E0352: this value has another type than this place needs: `bool` instead of `i64`"}}, 2},
    /* One fix belongs to the open library and one to a file that only the disk has. */
    {"mistakes with a fix", {"import { closed } from \"./lib\"\nimport { hidden } from \"./disk\"\n", EMOJI "fn closed() {}\n"},
        {{0, 1, "0:9 E0503: the module exports nothing with the name `closed`"
            "|1:9 E0503: the module exports nothing with the name `hidden`"}, {1, 7, ""},
            {2, -1, "1:34 E0352: this value has another type than this place needs: `bool` instead of `i64`"}}, 3,
        "1 7 0:9-9 'export ' Export `closed`|2 -1 2:0-0 'export ' Export `hidden`"},
};
enum { CASE_COUNT = sizeof(cases) / sizeof(*cases) };

static void mistakes_match(const CheckCase *test, const XrJsonValue *list, const char *expected) {
    char actual[1024] = "";
    for (int i = 0; i < list->as.array.count; ++i) {
        XrJsonValue *item = list->as.array.items[i], *start = xjson_get(xjson_get(item, "range"), "start");
        CHECK(xjson_get_int(item, "severity") == 1 && !strcmp(xjson_get_string(item, "source"), "xray"));
        size_t used = strlen(actual);
        snprintf(actual + used, sizeof(actual) - used, "%s%d:%d %s", i ? "|" : "", (int)xjson_get_int(start, "line"),
            (int)xjson_get_int(start, "character"), xjson_get_string(item, "message"));
    }
    if (strcmp(actual, expected)) fprintf(stderr, "%s: got '%s', expected '%s'\n", test->name, actual, expected);
    CHECK(!strcmp(actual, expected));
}
static void fixes_match(const CheckCase *test, const XlspSourceFixes *fixes) {
    const char *expected = test->fixes ? test->fixes : "";
    char actual[1024] = "";
    for (size_t i = 0; i < fixes->count; ++i) {
        const XlspSourceFix *fix = &fixes->items[i];
        const size_t used = strlen(actual);
        int uri = 0;
        while (uri < 3 && strcmp(uris[uri], fix->target)) ++uri;
        CHECK(!strcmp(fix->uri, uris[0]) && fix->place.start.line == fix->place.end.line);
        snprintf(actual + used, sizeof(actual) - used, "%s%d %d %d:%d-%d '%s' %s", i ? "|" : "", uri, fix->open ? fix->version : -1,
            (int)fix->place.start.line, (int)fix->place.start.character, (int)fix->place.end.character, fix->text, fix->title);
    }
    if (strcmp(actual, expected)) fprintf(stderr, "%s: got '%s', expected '%s'\n", test->name, actual, expected);
    CHECK(!strcmp(actual, expected));
}
static void result_matches(const CheckCase *test, const XlspSourceCheck *check) {
    CHECK(check->count == test->file_count && !check->unfinished);
    for (size_t i = 0; i < check->count; ++i) {
        const XlspFileDiagnostics *file = &check->files[i];
        if (strcmp(file->uri, uris[test->files[i].uri])) fprintf(stderr, "%s: file %s\n", test->name, file->uri);
        CHECK(!strcmp(file->uri, uris[test->files[i].uri]) && file->open == (test->files[i].version >= 0));
        CHECK(!file->open || file->version == test->files[i].version);
        mistakes_match(test, file->list, test->files[i].mistakes);
    }
    fixes_match(test, &check->fixes);
}
/* The input dies before the result is read. */
static XrXirStatus check_once(const CheckCase *test, XrCompileRequestControl *control, XlspSourceCheck *result) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) return XR_XIR_OUT_OF_MEMORY;
    XlspSourceDocument documents[2];
    char *copies[4] = {0};
    size_t count = 0;
    for (int i = 0; i < 2; ++i) {
        if (!test->texts[i]) continue;
        copies[i * 2] = xr_strdup(uris[i]);
        copies[i * 2 + 1] = xr_strdup(test->texts[i]);
        documents[count++] = (XlspSourceDocument){copies[i * 2], copies[i * 2 + 1], strlen(uris[i]), strlen(test->texts[i]), i ? 7 : 1};
    }
    XrXirCompileContext context = {resources, xr_xir_compile_default_limits()};
    XrXirStatus status = xlsp_source_check_run(&context, documents, count, control, result);
    for (size_t i = 0; i < 4; ++i) xr_free(copies[i]);
    xr_compile_resources_release(resources);
    CHECK(!runtime_live && !runtime_bytes);
    return status;
}
/* After a refused allocation either the check failed as a whole, or it says
 * which document it knows nothing about. It never claims a correct file. */
static void refused(const CheckCase *test, XrXirStatus status, XlspSourceCheck *result) {
    if (status != XR_XIR_OK) {
        CHECK(status == XR_XIR_OUT_OF_MEMORY && !result->files && !result->count);
        return;
    }
    if (!result->unfinished) {
        result_matches(test, result);
        return;
    }
    size_t unknown = 0;
    for (size_t i = 0; i < result->count; ++i) unknown += !result->files[i].list;
    CHECK(unknown == result->unfinished && result->reason == XR_XIR_OUT_OF_MEMORY);
}
static size_t sweep(const CheckCase *test, size_t *calls, size_t *fail_at) {
    XlspSourceCheck result = {0};
    *calls = 0;
    CHECK(check_once(test, NULL, &result) == XR_XIR_OK);
    size_t sites = *calls;
    CHECK(sites);
    result_matches(test, &result);
    xlsp_source_check_free(&result);
    for (size_t site = 0; site < sites; site = fault_point_next(site, sites)) {
        *calls = 0;
        *fail_at = site;
        XrXirStatus status = check_once(test, NULL, &result);
        *fail_at = SIZE_MAX;
        CHECK(*calls > site);
        refused(test, status, &result);
        xlsp_source_check_free(&result);
        test_all_released();
    }
    return sites;
}
typedef struct CancelAfter { size_t polls, limit; } CancelAfter;
static bool cancel_poll(const void *context) {
    CancelAfter *cancel = (CancelAfter *)(uintptr_t)context;
    return cancel->polls++ >= cancel->limit;
}
/* A cancelled check says nothing, wherever the cancellation meets it. */
static void cancelled(const CheckCase *test) {
    size_t polls = 0;
    for (size_t limit = 0; ; limit = limit ? limit * 3 : 1) {
        CancelAfter cancel = {0, limit};
        XrCompileRequestOptions options = {.cancel_poll = cancel_poll, .cancel_context = &cancel, .deadline_mode = XR_COMPILE_DEADLINE_NONE};
        XrCompileRequestControl control = {0};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        XlspSourceCheck result = {0};
        XrXirStatus status = check_once(test, &control, &result);
        if (status == XR_XIR_OK) {
            CHECK(cancel.polls <= limit && polls);
            result_matches(test, &result);
            xlsp_source_check_free(&result);
            return;
        }
        CHECK(status == XR_XIR_CANCELLED && !result.files && cancel.polls == limit + 1);
        ++polls;
        test_all_released();
    }
}
static void occupied_output(void) {
    XlspFileDiagnostics file = {0};
    XlspSourceCheck result = {.files = &file, .count = 1};
    CHECK(check_once(&cases[0], NULL, &result) == XR_XIR_BAD_STRUCTURE && result.files == &file && result.count == 1);
}
static int run(int argc, char **argv) {
    CHECK(argc == 4);
    for (int i = 0; i < 3; ++i) uris[i] = argv[i + 1];
    xr_compile_resources_release(test_ledger());
    for (size_t i = 0; i < CASE_COUNT; ++i) {
        size_t compiler = sweep(&cases[i], &runtime_attempts, &runtime_fail_at);
        size_t json = sweep(&cases[i], &lsp_json_calls, &lsp_json_fail);
        cancelled(&cases[i]);
        printf("%s: %zu allocations of the compiler, %zu of the lists\n", cases[i].name, compiler, json);
    }
    occupied_output();
    test_all_released();
    return 0;
}
TEST_MAIN(run)
