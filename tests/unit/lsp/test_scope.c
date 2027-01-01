/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_scope.c - Prints which programs contain a file, with every allocation refused once
 *
 *   test_scope FOLDER URI [URI-OF-AN-OPEN-DOCUMENT TEXT]
 */
#include "lsp_test.h"
#include "../fault_points.h"
#include "app/lsp/xlsp_server.h"
#include "app/lsp/xlsp_source_scope.h"

typedef struct ScopeInput {
    const char *folder, *uri;
    XlspSourceDocument document;
    size_t count;
} ScopeInput;
static void scope_print(const XlspSourceCorpus *corpus, const ScopeInput *input) {
    CHECK(corpus->entry < corpus->count && corpus->program_count);
    CHECK(!strcmp(corpus->documents[corpus->entry].uri, input->uri));
    for (size_t i = 0; i < corpus->count; ++i)
        printf("%s %s\n", corpus->known_versions[i] ? "open" : "file", corpus->documents[i].uri);
    for (size_t i = 0; i < corpus->program_count; ++i) printf("program %s\n", corpus->documents[corpus->programs[i]].uri);
}
static XrXirStatus scope_once(const ScopeInput *input, bool print) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrCompileResources *resources = NULL;
    if (xr_compile_resources_new(&limits, &resources) != XR_COMPILE_RESOURCE_OK) return XR_XIR_OUT_OF_MEMORY;
    XrXirCompileContext context = {resources, xr_xir_compile_default_limits()};
    XlspConfig config = {0};
    XlspSourceScopeOptions options = {.context = &context, .documents = &input->document, .count = input->count,
        .uri = input->uri, .uri_length = strlen(input->uri), .folders = &input->folder, .folder_count = 1,
        .maximum_file_bytes = XLSP_SOURCE_MAXIMUM_FILE_BYTES, .configuration = &config};
    XlspSourceScope *scope = NULL;
    XrXirStatus status = xlsp_source_scope_capture(&options, &scope);
    CHECK((status == XR_XIR_OK) == (scope != NULL));
    if (scope) {
        XlspSourceCorpus corpus = xlsp_source_scope_corpus(scope);
        if (print) scope_print(&corpus, input);
    }
    xlsp_source_scope_free(scope);
    xr_compile_resources_release(resources);
    test_all_released();
    return status;
}
static int run(int argc, char **argv) {
    CHECK(argc == 3 || argc == 5);
    ScopeInput input = {.folder = argv[1], .uri = argv[2]};
    if (argc == 5) {
        input.document = (XlspSourceDocument){argv[3], argv[4], strlen(argv[3]), strlen(argv[4]), 3};
        input.count = 1;
    }
    xr_compile_resources_release(test_ledger());
    runtime_attempts = 0;
    CHECK(scope_once(&input, true) == XR_XIR_OK);
    size_t sites = runtime_attempts;
    for (size_t site = 0; site < sites; site = fault_point_next(site, sites)) {
        runtime_attempts = 0;
        runtime_fail_at = site;
        CHECK(scope_once(&input, false) == XR_XIR_OUT_OF_MEMORY);
    }
    return 0;
}
TEST_MAIN(run)
