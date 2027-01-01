/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_query.c - A question answers from its own copy, completely or not at all
 */
#include "lsp_test.h"
#include "../fault_points.h"
#include "app/lsp/xlsp_query.h"
#include "app/lsp/xlsp_token_update.h"

static const char *root_uri, *library_uri, *folder;
/* `return value()` stands at unit 42 of the second line. */
static const char root_text[] = "import { value } from \"./lib\"\nexport fn result()->i64 { /* \xf0\x9f\x98\x80 */ return value() }\n"
    "fn add(a: i64, b: i64)->i64 { return a + b }\nexport const kept = add(result(), 2)\n";
static const char library_text[] = "/* \xf0\x9f\x98\x80 */ export fn value()->i64 { return 41 }\n";
#define AT_VALUE "{\"textDocument\":{\"uri\":\"$R\"},\"position\":{\"line\":1,\"character\":43}"
#define ONE_RANGE(line, from, to) "{\"start\":{\"line\":" line ",\"character\":" from "},\"end\":{\"line\":" line ",\"character\":" to "}}"
typedef struct QueryCase {
    XlspQueryKind kind;
    const char *params, *answer; // $R and $L stand for the two documents
} QueryCase;
static const QueryCase cases[] = {
    {XLSP_QUERY_DEFINITION, AT_VALUE "}", "{\"uri\":\"$L\",\"range\":" ONE_RANGE("0", "19", "24") "}"},
    {XLSP_QUERY_REFERENCES, AT_VALUE ",\"context\":{\"includeDeclaration\":true}}",
        "[{\"uri\":\"$R\",\"range\":" ONE_RANGE("0", "9", "14") "},{\"uri\":\"$R\",\"range\":" ONE_RANGE("1", "42", "47")
        "},{\"uri\":\"$L\",\"range\":" ONE_RANGE("0", "19", "24") "}]"},
    {XLSP_QUERY_HOVER, AT_VALUE "}", "{\"contents\":{\"kind\":\"plaintext\",\"value\":\"export fn value() -> i64\"}}"},
    {XLSP_QUERY_RENAME, AT_VALUE ",\"newName\":\"next\"}",
        "{\"documentChanges\":[{\"textDocument\":{\"uri\":\"$R\",\"version\":1},\"edits\":[{\"range\":" ONE_RANGE("0", "9", "14")
        ",\"newText\":\"value as next\"},{\"range\":" ONE_RANGE("1", "42", "47") ",\"newText\":\"next\"}]}]}"},
    {XLSP_QUERY_CODE_LENS, "{\"textDocument\":{\"uri\":\"$L\"}}",
        "[{\"range\":" ONE_RANGE("0", "19", "24") ",\"command\":{\"title\":\"2 references\",\"command\":\"\"}}]"},
    {XLSP_QUERY_INLAY, "{\"textDocument\":{\"uri\":\"$R\"},\"range\":{\"start\":{\"line\":2,\"character\":0},\"end\":{\"line\":4,\"character\":0}}}",
        "[{\"position\":{\"line\":3,\"character\":17},\"label\":\": i64\",\"kind\":1},"
        "{\"position\":{\"line\":3,\"character\":34},\"label\":\"b:\",\"kind\":2,\"paddingRight\":true}]"},
    {XLSP_QUERY_SEMANTIC_FULL, "{\"textDocument\":{\"uri\":\"$L\"}}", "{\"resultId\":\"1\",\"data\":[0,19,5,12,3]}"},
    {XLSP_QUERY_DOCUMENT_SYMBOLS, "{\"textDocument\":{\"uri\":\"$L\"}}",
        "[{\"name\":\"value\",\"kind\":12,\"range\":" ONE_RANGE("0", "19", "45") ",\"selectionRange\":" ONE_RANGE("0", "19", "24") "}]"},
    {XLSP_QUERY_FORMATTING, "{\"textDocument\":{\"uri\":\"$L\"},\"options\":{\"tabSize\":4,\"insertSpaces\":true}}",
        "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":1,\"character\":0}},\"newText\":"
        "\"/* \xf0\x9f\x98\x80 */ export fn value() -> i64 {\\n    return 41\\n}\\n\"}]"},
};
enum { CASE_COUNT = sizeof(cases) / sizeof(*cases) };

static char *expand(const char *text) {
    size_t length = strlen(text) * (strlen(root_uri) + strlen(library_uri) + 1) + 1;
    char *result = xr_malloc(length), *out = result;
    CHECK(result);
    for (; *text; ++text) {
        const char *uri = *text != '$' ? NULL : text[1] == 'R' ? root_uri : library_uri;
        if (!uri) { *out++ = *text; continue; }
        memcpy(out, uri, strlen(uri));
        out += strlen(uri);
        ++text;
    }
    *out = '\0';
    return result;
}
static void answer_matches(const QueryCase *test, XrJsonValue *json) {
    char *expected = expand(test->answer);
    size_t length = 0;
    char *actual = xjson_stringify(json, &length);
    CHECK(actual);
    if (strcmp(actual, expected)) fprintf(stderr, "query %d\n got      %s\n expected %s\n", (int)test->kind, actual, expected);
    CHECK(!strcmp(actual, expected));
    lsp_json_free(actual);
    xr_free(expected);
}
/* Everything that the query was made from is gone before it runs. */
static XlspQueryRefusal capture(const QueryCase *test, XlspQuery **query) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) return XLSP_QUERY_NO_MEMORY;
    size_t json_fault = lsp_json_fail; // The parameters are the client's
    lsp_json_fail = SIZE_MAX;
    char *wire = expand(test->params), *root = xr_strdup(root_text), *library = xr_strdup(library_text);
    XrJsonValue *params = xjson_parse(wire, strlen(wire));
    CHECK(params && root && library);
    XlspSourceDocument documents[] = {{root_uri, root, strlen(root_uri), strlen(root), 1},
        {library_uri, library, strlen(library_uri), strlen(library), 7}};
    XlspWorkspaceFolder folders[] = {{.path = (char *)folder}};
    XlspConfig config = {.inlay_types = true, .inlay_parameters = true};
    XlspOpenTexts *texts = NULL;
    XlspQueryRefusal refusal = XLSP_QUERY_NO_MEMORY;
    if (xlsp_open_texts_copy(resources, documents, 2, &texts) == XR_XIR_OK) {
        XlspQueryInput input = {.context = {resources, xr_xir_compile_default_limits()}, .kind = test->kind, .params = params,
            .texts = &texts, .config = &config, .folders = folders, .folder_count = 1};
        refusal = xlsp_query_new(&input, query);
        CHECK((refusal == XLSP_QUERY_ACCEPTED) == (*query != NULL) && (refusal == XLSP_QUERY_ACCEPTED) == (texts == NULL));
    }
    xlsp_open_texts_free(texts);
    xjson_free(params);
    memset(root, '?', strlen(root));
    memset(library, '?', strlen(library));
    xr_free(wire);
    xr_free(root);
    xr_free(library);
    xr_compile_resources_release(resources);
    lsp_json_fail = json_fault;
    lsp_json_calls = 0;
    return refusal;
}
/* True when there was an answer. */
static bool answer(const QueryCase *test) {
    XlspQuery *query = NULL;
    XlspQueryRefusal refusal = capture(test, &query);
    if (refusal != XLSP_QUERY_ACCEPTED) {
        CHECK(refusal == XLSP_QUERY_NO_MEMORY && !query);
        test_all_released();
        return false;
    }
    _Atomic bool cancel;
    atomic_init(&cancel, false);
    XlspQueryResult result = {0};
    xlsp_query_run(query, &cancel, &result);
    xlsp_query_free(query);
    xlsp_token_update_free(result.token_update);
    CHECK(!runtime_live && !runtime_bytes && !result.cancelled);
    bool answered = result.status == XR_XIR_OK;
    CHECK(answered == (result.json != NULL));
    if (!answered) CHECK(result.status == XR_XIR_OUT_OF_MEMORY && result.problem && !result.refused);
    lsp_json_fail = SIZE_MAX;
    if (answered) answer_matches(test, result.json);
    xjson_free(result.json);
    test_all_released();
    return answered;
}
static size_t sweep(const QueryCase *test, size_t *calls, size_t *fail_at) {
    *calls = 0;
    CHECK(answer(test));
    size_t sites = *calls;
    CHECK(sites);
    /* The comparison of a right answer allocates as well, but refuses nothing. */
    for (size_t site = 0; site < sites; site = fault_point_next(site, sites)) {
        *calls = 0;
        *fail_at = site;
        bool answered = answer(test);
        bool refused = *fail_at == SIZE_MAX ? lsp_json_injected : *calls > site;
        *fail_at = SIZE_MAX;
        lsp_json_injected = false;
        CHECK(!answered || !refused);
    }
    return sites;
}
/* Cancelled before it starts, a query has nothing to say, not even a failure. */
static void cancelled(const QueryCase *test) {
    XlspQuery *query = NULL;
    CHECK(capture(test, &query) == XLSP_QUERY_ACCEPTED);
    _Atomic bool cancel;
    atomic_init(&cancel, true);
    XlspQueryResult result = {0};
    xlsp_query_run(query, &cancel, &result);
    CHECK(result.cancelled && !result.json && !result.token_update);
    xlsp_query_free(query);
    test_all_released();
}
static void refusals(void) {
    static const struct { XlspQueryKind kind; const char *params; XlspQueryRefusal refusal; } bad[] = {
        {XLSP_QUERY_HOVER, "{\"textDocument\":{\"uri\":\"file:///other.xr\"},\"position\":{\"line\":0,\"character\":0}}", XLSP_QUERY_NOT_OPEN},
        {XLSP_QUERY_HOVER, "{\"textDocument\":{\"uri\":\"$R\"}}", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_HOVER, "{\"textDocument\":{\"uri\":\"$R\"},\"position\":{\"line\":-1,\"character\":0}}", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_HOVER, "{\"textDocument\":{\"uri\":\"$R\"},\"position\":{\"line\":0,\"character\":1.5}}", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_HOVER, "[1]", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_RENAME, AT_VALUE "}", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_INLAY, AT_VALUE "}", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_FORMATTING, "{\"textDocument\":{\"uri\":\"$R\"},\"options\":{\"tabSize\":0,\"insertSpaces\":true}}", XLSP_QUERY_BAD_PARAMS},
        {XLSP_QUERY_ON_TYPE, AT_VALUE ",\"ch\":\"x\",\"options\":{\"tabSize\":4,\"insertSpaces\":true}}", XLSP_QUERY_BAD_PARAMS},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        QueryCase test = {bad[i].kind, bad[i].params, NULL};
        XlspQuery *query = NULL;
        CHECK(capture(&test, &query) == bad[i].refusal && !query);
        test_all_released();
    }
}
static int run(int argc, char **argv) {
    CHECK(argc == 4);
    root_uri = argv[1];
    library_uri = argv[2];
    folder = argv[3];
    xr_compile_resources_release(test_ledger());
    for (size_t i = 0; i < CASE_COUNT; ++i) {
        size_t compiler = sweep(&cases[i], &runtime_attempts, &runtime_fail_at);
        size_t json = sweep(&cases[i], &lsp_json_calls, &lsp_json_fail);
        cancelled(&cases[i]);
        printf("query %d: %zu allocations of the compiler, %zu of the answer\n", (int)cases[i].kind, compiler, json);
    }
    refusals();
    return 0;
}
TEST_MAIN(run)
