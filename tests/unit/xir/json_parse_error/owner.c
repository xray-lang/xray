/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Check the ordinary JSON namespace from source, borrowed syntax and a cold library.
 */
#include "../../test_win_compat.h"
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
        XR_XIR_BAD_TYPE, "E0351: there is no type with this name here");
}

static const char with_rest_use[] =
    "fn value(parts: JSON.WithRest<i64>) -> i64 { return parts.value }\n"
    "fn remaining<T>(parts: JSON.WithRest<T>) -> JSON.Object { return copy parts.rest }\n"
    "fn across(parts: JSON.WithRest<string>) -> JSON.Object { return remaining(parts) }\n";

static void check_with_rest_identity(const XrXirSourceRequest *request) {
    check_borrowed(request, with_rest_use, NULL, XR_XIR_OK);
    check_borrowed(request,
        "const remaining: JSON.Object = {\"extra\": 7}\n"
        "const constructed = JSON.WithRest<i64>{value: 4, rest: remaining}\n"
        "const known: i64 = constructed.value\n", NULL, XR_XIR_OK);
    check_borrowed_reason(request,
        "class JSON {}\nconst wrong = JSON.WithRest<i64>{value: 4, rest: {}}\n",
        NULL, XR_XIR_BAD_TYPE, "E0352: a struct literal needs the name of a struct");
    check_borrowed_reason(request, "fn wrong(parts: JSON.WithRest<i64, string>) {}\n", NULL,
        XR_XIR_BAD_TYPE, "E0357: this type takes another number of type arguments");
    check_borrowed_reason(request, "fn wrong(parts: JSON.WithRest) {}\n", NULL,
        XR_XIR_BAD_TYPE, "E0357: this generic type needs its type arguments here");
    check_borrowed_reason(request,
        "struct WithRest<T> { value: T }\n"
        "fn wrong(parts: JSON.WithRest<i64>) -> WithRest<i64> { return parts }\n",
        NULL, XR_XIR_BAD_TYPE, NULL);
    check_borrowed_reason(request, "class JSON {}\nfn wrong(parts: JSON.WithRest<i64>) {}\n",
        NULL, XR_XIR_BAD_TYPE, "E0351: there is no type with this name here");
}

static void check_generation(XrXirSourceGenerations *history, const char *source, XrXirStatus expected) {
    XrXirSourceText text = {NULL, source, strlen(source)};
    XrXirSourceDiagnostic diagnostic = {0};
    uint64_t serial = 0;
    XrXirStatus status = xr_xir_compile_source_generation_prepare(history, &text, &serial, &diagnostic);
    if (status != expected) fprintf(stderr, "history status %d for %s: %s\n", (int)status, source, diagnostic.message);
    CHECK(status == expected);
    if (expected != XR_XIR_OK) {
        CHECK(!serial && strstr(diagnostic.message, "module graph build failed"));
        return;
    }
    CHECK(serial && xr_xir_compile_source_generation_publish(history, serial) == XR_XIR_OK);
}

static void check_history_shadow(const XrXirCompileContext *context) {
    char directory[] = "json-history-XXXXXX";
    char root[XR_TEST_PATH_MAX], folder[sizeof(directory) + sizeof("/json")];
    CHECK(xr_test_mkdtemp(directory) && xr_test_realpath_buf(directory, root, sizeof(root)));
    snprintf(folder, sizeof(folder), "%s/json", directory);
    CHECK(xr_test_mkdir(folder) == 0);
    const char *const files[] = {"syntax.xr", "inspection.xr"};
    char paths[2][sizeof(folder) + sizeof("/inspection.xr")];
    for (size_t i = 0; i < sizeof(files) / sizeof(*files); ++i) {
        int n = snprintf(paths[i], sizeof(paths[i]), "%s/%s", folder, files[i]);
        CHECK(n > 0 && (size_t)n < sizeof(paths[i]));
        FILE *file = fopen(paths[i], "wb");
        CHECK(file && fputs("export fn broken(\n", file) >= 0 && fclose(file) == 0);
    }

    XrXirSourceGenerationConfig config = {.context=*context, .namespace_id="json-shadow", .stdlib_path=root};
    XrXirSourceGenerations *history = NULL;
    CHECK(xr_xir_compile_source_generations_new(&config, &history) == XR_XIR_OK);
    check_generation(history, "fn genuineValid()->bool { return JSON.isValid(\"true\") }\n", XR_XIR_BAD_STRUCTURE);
    check_generation(history, "fn genuineInt()->bool { return JSON.isInt(7) }\n", XR_XIR_BAD_STRUCTURE);
    check_generation(history,
        "class JSON { static isValid(n:i64)->i64 { return n+35 } static isInt(n:i64)->i64 { return n+35 } }\n"
        "fn same()->i64 { return JSON.isInt(7) }\n", XR_XIR_OK);
    check_generation(history, "fn historicalValid()->i64 { return JSON.isValid(7) }\n", XR_XIR_OK);
    check_generation(history, "fn historicalInt()->i64 { return JSON.isInt(7) }\n", XR_XIR_OK);
    xr_xir_compile_source_generations_free(history);

    for (size_t i = 0; i < sizeof(files) / sizeof(*files); ++i) CHECK(xr_test_unlink(paths[i]) == 0);
    CHECK(xr_test_rmdir(folder) == 0 && xr_test_rmdir(directory) == 0);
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
    check_with_rest_identity(&consumer);
    check_borrowed(&consumer, use, NULL, XR_XIR_OK);
    check_borrowed(&consumer, policy, NULL, XR_XIR_OK);
    const char validator[] = "fn accepts(text: string) -> bool { return JSON.isValid(text) }\n";
    check_borrowed(&consumer, validator, NULL, XR_XIR_OK);
    consumer.stdlib_path = XR_JSON_STDLIB_ROOT;
    consumer.libraries = catalog;
    check_encode_identity(&consumer);
    check_with_rest_identity(&consumer);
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
        "export enum EncodeError { NonFiniteNumber }\n"
        "export struct WithRest<T> { value: T\n rest: JSON.Object }\n", "json/types.xr", XR_XIR_BAD_STRUCTURE);
    check_borrowed(&provider,
        "export enum ParseError { InvalidSyntax, TypeMismatch, OutOfRange, MissingField, UnknownField, DuplicateField }\n"
        "export enum UnknownFields { Reject, Ignore }\n"
        "export enum EncodeError { OutOfRange }\n"
        "export struct WithRest<T> { value: T\n rest: JSON.Object }\n", "json/types.xr", XR_XIR_BAD_STRUCTURE);
    check_borrowed(&provider,
        "export enum ParseError { InvalidSyntax, TypeMismatch, OutOfRange, MissingField, UnknownField, DuplicateField }\n"
        "export enum UnknownFields { Reject, Ignore }\n"
        "export enum EncodeError { NonFiniteNumber }\n"
        "export struct WithRest<T> { value: T\n rest: Map<string, i64> }\n", "json/types.xr", XR_XIR_BAD_STRUCTURE);

    XrXirSourceGenerationConfig config = {.context=context, .namespace_id="json-history"};
    XrXirSourceGenerations *history = NULL;
    CHECK(xr_xir_compile_source_generations_new(&config, &history) == XR_XIR_OK);
    const char *const snippets[] = {use, validator, with_rest_use, "fn unrelated() -> i64 { return 42 }\n", policy,
        "fn keep(policy: JSON.UnknownFields) -> JSON.UnknownFields { return policy }\n",
        "fn next() -> JSON.ParseError { return JSON.ParseError.OutOfRange }\n",
        "fn again(text: string) -> bool { return accepts(text) && JSON.isValid(text) }\n",
        "fn encodeError() -> JSON.EncodeError { return JSON.EncodeError.NonFiniteNumber }\n",
        "fn sameEncodingError() -> bool { return encodeError() == JSON.EncodeError.NonFiniteNumber }\n"};
    for (size_t i = 0; i < sizeof(snippets) / sizeof(*snippets); ++i) {
        check_generation(history, snippets[i], XR_XIR_OK);
    }
    xr_xir_compile_source_generations_free(history);

    check_history_shadow(&context);

    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_session_free(session);
    xr_compile_resources_release(resources);
    return 0;
}
