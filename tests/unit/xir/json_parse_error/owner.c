/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Check the ordinary JSON namespace from source and from a cold library.
 */
#include "../../test_win_compat.h"
#include "base/xmalloc.h"
#include "base/xsha256.h"
#include "toolchain/xcompiler_session.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_library_catalog.h"
#include "xir/xxir_source.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "%d: %s\n", __LINE__, #test); exit(1); } } while (0)

static void check_reason(const XrXirSourceRequest *request, const char *code,
    XrXirStatus expected, const char *reason) {
    XrXirSourceText input = {NULL, code, strlen(code)};
    XrXirSourceResult result = {0};
    XrXirSourceDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_source_check_text(request, &input, &result, &diagnostic, NULL);
    if (status != expected) fprintf(stderr, "status %d: %s\n", (int)status, diagnostic.message);
    CHECK(status == expected);
    if (reason) CHECK(strstr(diagnostic.message, reason));
    CHECK((result.checked != NULL) == (expected == XR_XIR_OK));
    xr_xir_compile_source_result_free(&result);
}

static void check(const XrXirSourceRequest *request, const char *code) {
    check_reason(request, code, XR_XIR_OK, NULL);
}

static void check_encode_identity(const XrXirSourceRequest *request) {
    check(request,
        "fn encodeError() -> JSON.EncodeError { return JSON.EncodeError.NonFiniteNumber }\n");
    check_reason(request,
        "fn wrong() throws(JSON.EncodeError) { throw JSON.ParseError.OutOfRange }\n",
        XR_XIR_BAD_TYPE, "E0331");
    check_reason(request,
        "fn wrong() throws(JSON.ParseError) { throw JSON.EncodeError.NonFiniteNumber }\n",
        XR_XIR_BAD_TYPE, "E0331");
    check_reason(request,
        "enum EncodeError { NonFiniteNumber }\n"
        "fn wrong() throws(JSON.EncodeError) { throw EncodeError.NonFiniteNumber }\n",
        XR_XIR_BAD_TYPE, "E0331");
    check_reason(request,
        "fn missing() -> EncodeError { return EncodeError.NonFiniteNumber }\n", XR_XIR_BAD_TYPE, "E0351: there is no type with this name here");
}

static const char with_rest_use[] =
    "fn value(parts: JSON.WithRest<i64>) -> i64 { return parts.value }\n"
    "fn remaining<T>(parts: JSON.WithRest<T>) -> JSON.Object { return copy parts.rest }\n"
    "fn across(parts: JSON.WithRest<string>) -> JSON.Object { return remaining(parts) }\n";

static void check_with_rest_identity(const XrXirSourceRequest *request) {
    check(request, with_rest_use);
    check(request,
        "const remaining: JSON.Object = {\"extra\": 7}\n"
        "const constructed = JSON.WithRest<i64>{value: 4, rest: remaining}\n"
        "const known: i64 = constructed.value\n");
    check_reason(request, "fn wrong(parts: JSON.WithRest<i64, string>) {}\n", XR_XIR_BAD_TYPE, "E0357: this type takes another number of type arguments");
    check_reason(request, "fn wrong(parts: JSON.WithRest) {}\n", XR_XIR_BAD_TYPE, "E0357: this generic type needs its type arguments here");
    check_reason(request,
        "struct WithRest<T> { value: T }\n"
        "fn wrong(parts: JSON.WithRest<i64>) -> WithRest<i64> { return parts }\n",
        XR_XIR_BAD_TYPE, NULL);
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
    check(&consumer, use);
    check(&consumer, policy);
    const char validator[] = "fn accepts(text: string) -> bool { return JSON.isValid(text) }\n";
    check(&consumer, validator);
    consumer.stdlib_path = XR_JSON_STDLIB_ROOT;
    consumer.libraries = catalog;
    check_encode_identity(&consumer);
    check_with_rest_identity(&consumer);
    check(&consumer, use);
    check(&consumer, policy);
    check(&consumer, validator);
    xr_xir_compile_library_catalog_free(catalog);
    xr_compile_session_free(session);
    xr_compile_resources_release(resources);
    return 0;
}
