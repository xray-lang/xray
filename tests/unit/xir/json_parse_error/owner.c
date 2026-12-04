/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Check the ordinary JSON namespace from source, borrowed syntax and a cold library.
 */
#include "base/xfileio.h"
#include "base/xmalloc.h"
#include "base/xsha256.h"
#include "frontend/parser/xparse.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_library_catalog.h"
#include "xir/xxir_source_generation.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); exit(1); } } while (0)

static void check_borrowed_reason(const XrXirSourceRequest *request, const char *code, const char *logical,
    XrXirStatus expected, const char *reason) {
    AstNode *program = NULL;
    CHECK(xr_compile_parse(request->session, code, &program) == XR_PARSE_OK);
    const char provenance[] = "// diagnostic source";
    XrXirSourceAst input = {{logical, provenance, sizeof(provenance) - 1}, program};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check_ast(request, &input, &result, &diagnostic, NULL);
    if (status != expected) fprintf(stderr, "borrowed AST status %d: %s\n", (int)status, diagnostic.message);
    CHECK(status == expected);
    if (reason) CHECK(strstr(diagnostic.message, reason));
    CHECK((result.checked != NULL) == (expected == XR_XIR_OK));
    xr_xir_compile_source_result_free(&result);
    xr_program_destroy(program);
}

static void check_borrowed(const XrXirSourceRequest *request, const char *code, const char *logical,
    XrXirStatus expected) {
    check_borrowed_reason(request, code, logical, expected, NULL);
}

static void check_encode_identity(const XrXirSourceRequest *request) {
    check_borrowed(request,
        "fn encodeError() -> JSON.EncodeError { return JSON.EncodeError.NonFiniteNumber }\n", NULL, XR_XIR_OK);
    check_borrowed_reason(request,
        "fn wrong() throws(JSON.EncodeError) { throw JSON.ParseError.OutOfRange }\n",
        NULL, XR_XIR_BAD_TYPE, "E0331");
    check_borrowed_reason(request,
        "fn wrong() throws(JSON.ParseError) { throw JSON.EncodeError.NonFiniteNumber }\n",
        NULL, XR_XIR_BAD_TYPE, "E0331");
    check_borrowed_reason(request,
        "enum EncodeError { NonFiniteNumber }\n"
        "fn wrong() throws(JSON.EncodeError) { throw EncodeError.NonFiniteNumber }\n",
        NULL, XR_XIR_BAD_TYPE, "E0331");
    check_borrowed_reason(request,
        "fn missing() -> EncodeError { return EncodeError.NonFiniteNumber }\n", NULL,
        XR_XIR_BAD_TYPE, "name does not resolve to an admitted nominal type");
}

int main(void) {
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, false};
    XrCompileResources *resources = NULL;
    CHECK(xr_compile_resources_new(&limits, &resources) == XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext context = {.resources=resources, .limits=xr_xir_compile_default_limits()};
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(resources, &session) == XR_COMPILE_RESOURCE_OK);

    XrModuleIdentityAuthority owner = {XR_MODULE_IDENTITY_STDLIB, "json", XR_JSON_STDLIB_ROOT};
    XrXirSourceRequest provider = {.context=&context, .session=session, .authority=&owner,
        .entry_path=XR_JSON_STDLIB_ROOT "/json/types.xr", .linkage_kind=XR_XIR_LIBRARY,
        .target=XR_XIR_HOST_TARGET};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirSourceResult result = {0};
    XrXirStatus status = xr_xir_compile_source_check(&provider, &result, &diagnostic, NULL);
    if (status != XR_XIR_OK) fprintf(stderr, "provider status %d: %s\n", (int)status, diagnostic.message);
    CHECK(status == XR_XIR_OK);

    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(result.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirLibraryModuleInput binding = {owner, "json/types.xr"};
    XrXirLibraryInput input = {.modules=&binding, .module_count=1, .packet=packet.bytes, .length=packet.length};
    xr_sha256(packet.bytes, packet.length, input.sha256);
    XrXirLibraryCatalog *catalog = NULL;
    status = xr_xir_compile_library_catalog_new_v2(&context, &input, 1, &catalog);
    if (status != XR_XIR_OK) fprintf(stderr, "catalog status %d\n", (int)status);
    CHECK(status == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    size_t published = 0;
    const XrModuleResourceBinding *entries = xr_xir_compile_library_catalog_resources_v2(catalog, &published);
    CHECK(entries && published == 1 && entries[0].checked && !entries[0].dependency_count);
    CHECK(!strcmp(entries[0].logical_path, "json/types.xr"));

    XrModuleIdentityAuthority memory = {XR_MODULE_IDENTITY_MEMORY, "json-type-consumer", NULL};
    XrXirSourceRequest consumer = {.context=&context, .session=session, .authority=&memory,
        .linkage_kind=XR_XIR_PROGRAM, .target=XR_XIR_HOST_TARGET};
    const char use[] = "fn error() -> JSON.ParseError { return JSON.ParseError.TypeMismatch }\n";
    const char policy[] = "fn ignore() -> JSON.UnknownFields { return JSON.UnknownFields.Ignore }\n";
    check_encode_identity(&consumer);
    check_borrowed(&consumer, use, NULL, XR_XIR_OK);
    check_borrowed(&consumer, policy, NULL, XR_XIR_OK);
    const char validator[] = "fn accepts(text: string) -> bool { return JSON.isValid(text) }\n";
    check_borrowed(&consumer, validator, NULL, XR_XIR_OK);
    consumer.stdlib_path = XR_JSON_STDLIB_ROOT;
    consumer.libraries = catalog;
    check_encode_identity(&consumer);
    check_borrowed(&consumer, use, NULL, XR_XIR_OK);
    check_borrowed(&consumer, policy, NULL, XR_XIR_OK);
    check_borrowed(&consumer, validator, NULL, XR_XIR_OK);
    size_t length = 0;
    char *decl = xr_file_read_all(provider.entry_path, "rb", &length);
    CHECK(decl && length);
    check_borrowed(&provider, decl, "json/types.xr", XR_XIR_OK);
    xr_free(decl);
    check_borrowed(&provider, "export enum ParseError { Different }\n", "json/types.xr", XR_XIR_BAD_STRUCTURE);
    check_borrowed(&provider,
        "export enum ParseError { InvalidSyntax, TypeMismatch, OutOfRange, MissingField, UnknownField, DuplicateField }\n"
        "export enum UnknownFields { Ignore, Reject }\n"
        "export enum EncodeError { NonFiniteNumber }\n", "json/types.xr", XR_XIR_BAD_STRUCTURE);
    check_borrowed(&provider,
        "export enum ParseError { InvalidSyntax, TypeMismatch, OutOfRange, MissingField, UnknownField, DuplicateField }\n"
        "export enum UnknownFields { Reject, Ignore }\n"
        "export enum EncodeError { OutOfRange }\n", "json/types.xr", XR_XIR_BAD_STRUCTURE);

    XrXirSourceGenerationConfig config = {.context=context, .namespace_id="json-history"};
    XrXirSourceGenerations *history = NULL;
    CHECK(xr_xir_compile_source_generations_new(&config, &history) == XR_XIR_OK);
    const char *const snippets[] = {use, validator, "fn unrelated() -> i64 { return 42 }\n", policy,
        "fn keep(policy: JSON.UnknownFields) -> JSON.UnknownFields { return policy }\n",
        "fn next() -> JSON.ParseError { return JSON.ParseError.OutOfRange }\n",
        "fn again(text: string) -> bool { return accepts(text) && JSON.isValid(text) }\n",
        "fn encodeError() -> JSON.EncodeError { return JSON.EncodeError.NonFiniteNumber }\n",
        "fn sameEncodingError() -> bool { return encodeError() == JSON.EncodeError.NonFiniteNumber }\n"};
    for (size_t i = 0; i < sizeof(snippets) / sizeof(*snippets); ++i) {
        XrXirSourceText text = {NULL, snippets[i], strlen(snippets[i])};
        uint64_t serial = 0;
        status = xr_xir_compile_source_generation_prepare(history, &text, &serial, &diagnostic);
        if (status != XR_XIR_OK) fprintf(stderr, "history %zu status %d: %s\n", i, (int)status, diagnostic.message);
        CHECK(status == XR_XIR_OK && serial);
        CHECK(xr_xir_compile_source_generation_publish(history, serial) == XR_XIR_OK);
    }
    xr_xir_compile_source_generations_free(history);

    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_session_free(session);
    xr_compile_resources_release(resources);
    return 0;
}
